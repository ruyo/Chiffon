"""Editor-mode smoke test: -ExecutePythonScript=<this file> -ModelContextProtocolStartServer -ModelContextProtocolPort=8019 -nullrhi.

Use -ChiffonTestPreview with D3D12 instead of NullRHI for live timing checks.
HTTP runs in a worker so the editor can dispatch calls and tick the animated preview.
Only transient objects are modified.
"""
import json
import math
import sys
import threading
import time
import traceback
import unittest
import urllib.request

import unreal
import chiffon
from chiffon.tests.test_authoring import ChiffonAuthoringTests

assert chiffon.register()
ChiffonAuthoringTests.mesh = unreal.load_asset('/Game/Characters/Mannequins/Meshes/SKM_Manny_Simple')
result = unittest.TextTestRunner(stream=sys.stdout, verbosity=2).run(
    unittest.defaultTestLoader.loadTestsFromTestCase(ChiffonAuthoringTests))
assert result.wasSuccessful(), 'Chiffon authoring registry tests failed'
unreal.log('CHIFFON_AUTHORING_TESTS_PASSED')

deformer = unreal.ChiffonDeformer()
deformer.set_editor_property('mesh', ChiffonAuthoringTests.mesh)
deformer_ref = {'refPath': deformer.get_path_name()}
_, _, params = unreal.SystemLibrary.parse_command_line(unreal.SystemLibrary.get_command_line())
chain_mesh_path = params.get("ChiffonChainMesh")
if chain_mesh_path:
    from chiffon.tests.test_bone_chains import run
    chain_mesh = unreal.load_asset(chain_mesh_path)
    assert chain_mesh, chain_mesh_path
    run(chain_mesh)
    chain_deformer = unreal.ChiffonDeformer()
    chain_deformer.set_editor_property("mesh", chain_mesh)
    chain_args = {"deformer": {"refPath": chain_deformer.get_path_name()}}
test_preview = '-ChiffonTestPreview' in unreal.SystemLibrary.get_command_line()
if test_preview:
    preview = unreal.ChiffonDeformer()
    preview.set_editor_property('mesh', ChiffonAuthoringTests.mesh)
    swing = unreal.ChiffonAutomationLibrary.add_swing(preview, 'Preview timing')
    swing.set_editor_property('selection', unreal.ChiffonSelection.MANUAL_VERTICES)
    swing.set_editor_property('selected_vertices', list(range(240)))
    swing.set_editor_property('enable_reduction', False)
    unreal.ChiffonAutomationLibrary.rebuild(preview)
    assert unreal.get_editor_subsystem(unreal.AssetEditorSubsystem).open_editor_for_assets([preview])
    unreal.ChiffonEditorTestLibrary.set_background_throttle(False)
    walk = unreal.load_asset('/Game/Characters/Mannequins/Anims/Unarmed/Walk/MF_Unarmed_Walk_Fwd')
    assert walk
    animation_ref = {'refPath': walk.get_path_name()}
    preview_ref = {'refPath': preview.get_path_name()}
done = threading.Event()
outcome = []
started = time.monotonic()
unreal.EditorPythonScripting.set_keep_python_script_alive(True)


def probe():
    headers = {'Content-Type': 'application/json', 'Accept': 'application/json, text/event-stream'}
    endpoint = 'http://127.0.0.1:8019/mcp'
    serial = 0

    def rpc(method, params, notification=False):
        nonlocal serial
        serial += 1
        message = {'jsonrpc': '2.0', 'method': method, 'params': params}
        if not notification:
            message['id'] = serial
        request = urllib.request.Request(endpoint, json.dumps(message).encode(), headers)
        with urllib.request.urlopen(request, timeout=10) as response:
            session = response.headers.get('Mcp-Session-Id')
            if session:
                headers['Mcp-Session-Id'] = session
            if notification:
                return None
            if 'text/event-stream' in response.headers.get('Content-Type', ''):
                for line in response:
                    if line.startswith(b'data:'):
                        value = json.loads(line[5:])
                        if value.get('id') == serial:
                            break
                else:
                    raise RuntimeError('Missing MCP response event')
            else:
                value = json.load(response)
        assert 'error' not in value, value
        return value['result']

    def meta(name, arguments):
        value = rpc('tools/call', {'name': name, 'arguments': arguments})
        assert not value.get('isError'), value
        return '\n'.join(item['text'] for item in value['content'] if item['type'] == 'text')

    def call(name, arguments, toolset='chiffon.tools.ChiffonTools'):
        value = json.loads(meta('call_tool', {'toolset_name': toolset, 'tool_name': name, 'arguments': arguments}))
        return value.get('returnValue')

    try:
        initialized = rpc('initialize', {'protocolVersion': '2025-11-25', 'capabilities': {},
                                         'clientInfo': {'name': 'ChiffonSmokeTest', 'version': '1'}})
        headers['MCP-Protocol-Version'] = initialized['protocolVersion']
        rpc('notifications/initialized', {}, True)
        names = {tool['name'] for tool in rpc('tools/list', {})['tools']}
        assert {'list_toolsets', 'describe_toolset', 'call_tool'} <= names, names
        assert 'chiffon.tools.ChiffonTools' in meta('list_toolsets', {})
        schema = meta('describe_toolset', {'toolset_name': 'chiffon.tools.ChiffonTools'})
        for name in ['get_state', 'add_swing', 'duplicate_swing', 'remove_swing', 'move_swing', 'get_diagnostics']:
            assert name in schema, name
        meta('describe_toolset', {'toolset_name': 'ToolsetRegistry.AgentSkillToolset'})
        skills = call('ListSkills', {}, 'ToolsetRegistry.AgentSkillToolset')
        paths = [path for path in skills if path.startswith('/Chiffon/')]
        assert len(paths) == 2, paths
        details = call('GetSkills', {'SkillPaths': paths}, 'ToolsetRegistry.AgentSkillToolset')
        assert any('実効範囲' in entry['instructions'] for entry in details.values())
        if chain_mesh_path:
            suggestions = call('detect_bone_chain_candidates', chain_args)
            assert suggestions
            created = call('generate_swings_from_bone_chains', dict(chain_args, candidates=suggestions[:1]))
            assert len(created) == 1 and call('get_state', chain_args)['swings'] == created
            print('CHIFFON_BONE_CHAIN_HTTP_PASSED', flush=True)
        args = {'deformer': deformer_ref}
        a = call('add_swing', dict(args, name='HTTP cloth'))
        b = call('duplicate_swing', dict(args, source=a))
        call('move_swing', dict(args, swing=b, new_index=0))
        state = call('get_state', args)
        assert state['swings'] == [b, a], state
        diagnostic = call('get_diagnostics', dict(args, lod=0))
        assert diagnostic['swings'][0]['boundFollowVertices'] == 0
        assert diagnostic['swings'][0]['unboundFollowVertices'] == 0
        assert diagnostic['swings'][0]['effectiveVertices'] > 0
        assert diagnostic['swings'][1]['effectiveVertices'] == 0
        properties = {'Mode': 'Follow', 'Selection': 'ManualVertices', 'SelectedVertices': [0, 1, 2], 'FollowTarget': 1}
        assert call('set_properties', {'instance': b, 'values': json.dumps(properties)},
                    'editor_toolset.toolsets.object.ObjectTools')
        follow = call('get_diagnostics', dict(args, lod=0))['swings'][0]
        assert follow['boundFollowVertices'] == 3 and follow['unboundFollowVertices'] == 0, follow
        call('remove_swing', dict(args, swing=a))
        follow = call('get_diagnostics', dict(args, lod=0))['swings'][0]
        assert follow['boundFollowVertices'] == 0 and follow['unboundFollowVertices'] == 3, follow
        call('remove_swing', dict(args, swing=b))
        assert call('get_state', args)['swings'] == []
        if test_preview:
            preview_args = {'deformer': preview_ref}
            options = call('get_preview', preview_args)
            options.update(mode='WithCloth', animation=animation_ref, bAnimationEnabled=True, bPlaying=True, bCollectPerformance=True)
            call('configure_preview', dict(preview_args, options=options))
            for requested, actual in [('GPUNormal', 'GPU Normal'), ('CPUAsync', 'CPU Async')]:
                assert call('set_properties', {'instance': preview_ref, 'values': json.dumps({'SolverMode': requested})},
                            'editor_toolset.toolsets.object.ObjectTools')
                stamps = set()
                deadline = time.monotonic() + 25
                while time.monotonic() < deadline and len(stamps) < 2:
                    sample = call('get_performance', preview_args)
                    if sample['bAvailable'] and sample['solver'] == actual and sample['timestamp'] not in stamps:
                        assert 0 <= sample['averageMs'] <= sample['peakMs'] and sample['frames'] > 0, sample
                        assert math.isfinite(sample['cpuSolveMs']), sample
                        if actual == 'CPU Async':
                            assert sample['cpuSolveMs'] > 0, sample
                        else:
                            assert sample['cpuSolveMs'] == 0, sample
                        stamps.add(sample['timestamp'])
                        print('CHIFFON_MCP_WINDOW ' + json.dumps(sample), flush=True)
                    time.sleep(0.12)
                assert len(stamps) == 2, (requested, sample)
        outcome.append('CHIFFON_MCP_HTTP_TEST_PASSED: discovery, authoring, diagnostics and two Skills')
    except Exception:
        outcome.append('CHIFFON_MCP_HTTP_TEST_FAILED: ' + traceback.format_exc())
    finally:
        done.set()


def tick(delta_seconds):
    if done.is_set() or time.monotonic() - started > (100 if test_preview else 60):
        unreal.unregister_slate_post_tick_callback(tick_handle)
        if done.is_set() and outcome[0].startswith('CHIFFON_MCP_HTTP_TEST_PASSED'):
            unreal.log(outcome[0])
        else:
            unreal.log_error(outcome[0] if outcome else 'CHIFFON_MCP_HTTP_TEST_FAILED: timeout')
        unreal.EditorPythonScripting.set_keep_python_script_alive(False)


tick_handle = unreal.register_slate_post_tick_callback(tick)
threading.Thread(target=probe, daemon=True).start()
