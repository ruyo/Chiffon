"""Integration checks. Supply a disposable deformer with a mesh and a compatible animation."""
import json
import unittest
import unreal
from toolset_registry.tests.toolset_testcase import ToolCallTestCase
from chiffon.tools import ChiffonTools


class ChiffonToolTests(ToolCallTestCase):
    deformer = None
    animation = None

    @classmethod
    def setUpClass(cls):
        if cls.deformer is None or cls.animation is None:
            raise RuntimeError("Supply a disposable deformer and compatible animation before running tests.")
        cls.editors = unreal.get_editor_subsystem(unreal.AssetEditorSubsystem)
        assert cls.editors.open_editor_for_assets([cls.deformer])
        unreal.ChiffonAutomationLibrary.rebuild(cls.deformer)

    def setUp(self):
        options = unreal.ChiffonAutomationLibrary.get_preview(self.deformer)
        options.set_editor_property('mode', unreal.ChiffonPreviewMode.NORMAL)
        options.set_editor_property('animation', self.animation)
        options.set_editor_property('animation_enabled', True)
        options.set_editor_property('playing', False)
        options.set_editor_property('position', 0.25)
        options.set_editor_property('collect_performance', False)
        unreal.ChiffonAutomationLibrary.configure_preview(self.deformer, options, True)

    def call(self, name, arguments, toolset='chiffon.tools.ChiffonTools'):
        result = unreal.ToolsetRegistry.execute_tool(toolset, name, json.dumps(arguments))
        self.assertTrue(result.get_editor_property('is_complete'))
        self.assertFalse(result.get_editor_property('error'), result.get_editor_property('error'))
        return json.loads(result.get_editor_property('value')).get('returnValue')

    def assert_native_error(self, name, deformer, options=None):
        arguments = {'deformer': self.ref(deformer)}
        if options is not None:
            arguments['options'] = options
        result = unreal.ToolsetRegistry.execute_tool('chiffon.tools.ChiffonTools', name, json.dumps(arguments))
        self.assertTrue(result.get_editor_property('is_complete'))
        self.assertTrue(result.get_editor_property('error'), 'Native script errors must reach the MCP caller')

    def ref(self, obj):
        return {'refPath': obj.get_path_name()}

    def test_registration_and_skills(self):
        schema = json.loads(unreal.ToolsetRegistry.get_toolset_json_schema(ChiffonTools))
        self.assertEqual(len(schema['tools']), 11)
        skills = self.call('ListSkills', {}, 'ToolsetRegistry.AgentSkillToolset')
        paths = [p for p in skills if p.startswith('/Chiffon/')]
        self.assertEqual(len(paths), 2)
        details = self.call('GetSkills', {'SkillPaths': paths}, 'ToolsetRegistry.AgentSkillToolset')
        for path in paths:
            self.assertIn(path, details)
            self.assertGreater(len(details[path]['instructions']), 200)

    def test_standard_properties_rebuild_and_save(self):
        state = self.call('get_state', {'deformer': self.ref(self.deformer)})
        swing = state['swings'][0]
        result = self.call('set_properties', {'instance': swing, 'values': json.dumps({'SimulationReductionMode':'Percentage', 'SimulationReductionPercent':50.0})}, 'editor_toolset.toolsets.object.ObjectTools')
        self.assertTrue(result)
        self.call('get_properties', {'instance': swing, 'properties':['SimulationReductionPercent']}, 'editor_toolset.toolsets.object.ObjectTools')
        rebuilt = self.call('rebuild', {'deformer': self.ref(self.deformer)})
        self.assertTrue(all(lod['bCurrent'] for lod in rebuilt['lODs']))
        self.assertGreater(rebuilt['lODs'][0]['particles'], 0)
        self.assertLessEqual(rebuilt['lODs'][0]['particles'], rebuilt['lODs'][0]['originalParticles'])
        self.assertEqual(rebuilt, self.call('rebuild', {'deformer': self.ref(self.deformer)}))
        self.assertTrue(self.call('save_assets', {'asset_paths':[self.deformer.get_path_name()]}, 'editor_toolset.toolsets.asset.AssetTools'))
        self.assertFalse(self.call('get_state', {'deformer': self.ref(self.deformer)})['bUnsaved'])

    def test_preview_guard_resets_on_reopen(self):
        options = ChiffonTools.get_preview(self.deformer)
        options.set_editor_property('auto_disable_heavy_cloth', False)
        options.set_editor_property('mode', unreal.ChiffonPreviewMode.NORMAL)
        got = ChiffonTools.configure_preview(self.deformer, options)
        self.assertFalse(got.get_editor_property('auto_disable_heavy_cloth'))
        self.assertEqual(got.get_editor_property('mode'), unreal.ChiffonPreviewMode.NORMAL)
        self.assertTrue(self.call('save_assets', {'asset_paths': [self.deformer.get_path_name()]}, 'editor_toolset.toolsets.asset.AssetTools'))
        self.editors.close_all_editors_for_asset(self.deformer)
        self.assertTrue(self.editors.open_editor_for_assets([self.deformer]))
        reopened = ChiffonTools.get_preview(self.deformer)
        self.assertTrue(reopened.get_editor_property('auto_disable_heavy_cloth'))
        self.assertEqual(reopened.get_editor_property('mode'), unreal.ChiffonPreviewMode.WITH_CLOTH)

    def test_preview_roundtrip_and_reset(self):
        options = ChiffonTools.get_preview(self.deformer)
        options.set_editor_property('fov', 60.0)
        options.set_editor_property('position', 0.5)
        options.set_editor_property('mode', unreal.ChiffonPreviewMode.SIDE_BY_SIDE)
        options.set_editor_property('collect_performance', True)
        options.set_editor_property('post_process_enabled', False)
        got = ChiffonTools.configure_preview(self.deformer, options, True)
        self.assertEqual(got.get_editor_property('fov'), 60.0)
        self.assertAlmostEqual(got.get_editor_property('position'), 0.5, places=4)
        options.set_editor_property('position', 0.0)
        got = ChiffonTools.configure_preview(self.deformer, options)
        self.assertAlmostEqual(got.get_editor_property('position'), 0.5, places=4)
        ChiffonTools.reset_cloth(self.deformer)
        self.assertAlmostEqual(ChiffonTools.get_preview(self.deformer).get_editor_property('position'), 0.5, places=4)
        sample = ChiffonTools.get_performance(self.deformer)
        self.assertIsNotNone(sample)
        options.set_editor_property('animation_enabled', False)
        got = ChiffonTools.configure_preview(self.deformer, options)
        self.assertFalse(got.get_editor_property('animation_enabled'))
        self.assertEqual(got.get_editor_property('animation'), self.animation)

    def test_invalid_deformer(self):
        for function in [ChiffonTools.get_state, ChiffonTools.rebuild, ChiffonTools.get_preview, ChiffonTools.reset_cloth, ChiffonTools.get_performance]:
            with self.subTest(function=function):
                with self.assertToolRaisesRuntimeError():
                    function(None)
        with self.assertToolRaisesRuntimeError():
            ChiffonTools.configure_preview(None, unreal.ChiffonPreviewOptions())

    def test_closed_editor_and_empty_rebuild(self):
        empty = unreal.ChiffonDeformer()
        self.assertIsNotNone(ChiffonTools.get_state(empty))
        for name in ['rebuild', 'get_preview', 'reset_cloth', 'get_performance']:
            self.assert_native_error(name, empty)
        options = self.call('get_preview', {'deformer':self.ref(self.deformer)})
        self.assert_native_error('configure_preview', empty, options)
        empty.set_editor_property('mesh', self.deformer.get_editor_property('mesh'))
        self.assert_native_error('rebuild', empty)

    def test_preview_without_mesh(self):
        empty = unreal.ChiffonDeformer()
        self.assertTrue(self.editors.open_editor_for_assets([empty]))
        try:
            options = self.call('get_preview', {'deformer':self.ref(empty)})
            self.assert_native_error('configure_preview', empty, options)
        finally:
            self.editors.close_all_editors_for_asset(empty)
            self.editors.open_editor_for_assets([self.deformer])

    def test_inactive_cloth_and_timing(self):
        self.assert_native_error('reset_cloth', self.deformer)
        self.assert_native_error('get_performance', self.deformer)

    def test_invalid_preview_options_leave_state(self):
        for field, value in [('fOV', 0.0), ('speed', 0.0), ('position', -1.0), ('swayAmplitude', -1.0), ('swayPeriod', 0.0), ('mode', 'INVALID')]:
            with self.subTest(field=field):
                before = self.call('get_preview', {'deformer':self.ref(self.deformer)})
                options = dict(before)
                options[field] = value
                self.assert_native_error('configure_preview', self.deformer, options)
                after = self.call('get_preview', {'deformer':self.ref(self.deformer)})
                self.assertEqual(after, before)
        incompatible = unreal.AnimComposite()
        options = self.call('get_preview', {'deformer':self.ref(self.deformer)})
        options['animation'] = self.ref(incompatible)
        self.assert_native_error('configure_preview', self.deformer, options)

    def test_stale_cache_blocks_cloth(self):
        swing = self.deformer.get_editor_property('settings')[0]
        old = swing.get_editor_property('simulation_mask_tolerance_percent')
        swing.set_editor_property('simulation_mask_tolerance_percent', 100.0 if old != 100.0 else 0.0)
        try:
            options = self.call('get_preview', {'deformer':self.ref(self.deformer)})
            options['mode'] = 'WithCloth'
            self.assert_native_error('configure_preview', self.deformer, options)
        finally:
            swing.set_editor_property('simulation_mask_tolerance_percent', old)
            ChiffonTools.rebuild(self.deformer)

    def test_invalid_cook_reports_failure(self):
        old = list(self.deformer.get_editor_property('lo_ds'))
        try:
            self.deformer.set_editor_property('lo_ds', [999])
            self.assert_native_error('rebuild', self.deformer)
        finally:
            self.deformer.set_editor_property('lo_ds', old)
            ChiffonTools.rebuild(self.deformer)
