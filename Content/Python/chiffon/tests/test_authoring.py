"""Registry-dispatch tests using only transient deformers. Works with NullRHI."""
import json
import unittest
import unreal

from chiffon.tools import ChiffonTools
from toolset_registry.tests.toolset_testcase import ToolCallTestCase


class ChiffonAuthoringTests(ToolCallTestCase):
    # The runner may supply any readable skeletal mesh; it is never edited or saved.
    mesh = None

    def setUp(self):
        self.deformer = unreal.ChiffonDeformer()

    @staticmethod
    def ref(obj):
        return {'refPath': obj.get_path_name()}

    def dispatch(self, name, arguments, error=None):
        result = unreal.ToolsetRegistry.execute_tool('chiffon.tools.ChiffonTools', name, json.dumps(arguments))
        self.assertTrue(result.get_editor_property('is_complete'))
        message = result.get_editor_property('error')
        if error is not None:
            self.assertIn(error, message)
            return None
        self.assertFalse(message, message)
        return json.loads(result.get_editor_property('value')).get('returnValue')

    def add(self, name='Cloth'):
        reference = self.dispatch('add_swing', {'deformer': self.ref(self.deformer), 'name': name})
        swing = self.deformer.get_editor_property('settings')[-1]
        self.assertEqual(reference, self.ref(swing))
        return swing

    def test_discovery_and_skills(self):
        schema = json.loads(unreal.ToolsetRegistry.get_toolset_json_schema(ChiffonTools))
        self.assertEqual({tool['name'].removeprefix('chiffon.tools.ChiffonTools.') for tool in schema['tools']}, {
            'detect_bone_chain_candidates', 'generate_swings_from_bone_chains',
            'add_swing', 'duplicate_swing', 'move_swing', 'remove_swing', 'get_state', 'rebuild',
            'get_diagnostics', 'get_preview', 'configure_preview', 'reset_cloth', 'get_performance',
            'start_inspection', 'get_inspection', 'cancel_inspection',
        })
        result = unreal.ToolsetRegistry.execute_tool('ToolsetRegistry.AgentSkillToolset', 'ListSkills', '{}')
        self.assertFalse(result.get_editor_property('error'))
        descriptions = json.loads(result.get_editor_property('value'))['returnValue']
        paths = [path for path in descriptions if path.startswith('/Chiffon/')]
        self.assertTrue(all(descriptions[path].strip() for path in paths))
        result = unreal.ToolsetRegistry.execute_tool('ToolsetRegistry.AgentSkillToolset', 'GetSkills', json.dumps({'SkillPaths': paths}))
        self.assertFalse(result.get_editor_property('error'))
        skills = json.loads(result.get_editor_property('value'))['returnValue']
        self.assertEqual(set(skills), set(paths))
        instructions = {path.rsplit('.', 1)[-1]: value['instructions'] for path, value in skills.items()}
        expected = {
            'ChiffonTuning': ['追従先', '実効範囲', '連続衝突', 'リボン', 'フリル', '完全固定',
                              '曲げ剛性の初期値は 0', 'ChiffonInspection', '目視',
                              'カクつき', 'ChiffonOptimization', 'リダクションの自動調整'],
            'ChiffonInspection': ['18通り', '1 mm', '1.5', '新規交差', '未検査'],
            'ChiffonOptimization': ['CPUソルバ時間', 'ChiffonInspection', '変更前後', 'ChiffonTuning',
                                    'リダクションの自動調整', 'bEnableReduction', 'SimulationReductionPercent',
                                    '全体の GPU 時間', '再クック', '元に戻す'],
        }
        self.assertCountEqual([path.rsplit('.', 1)[-1] for path in paths], expected)
        for name, topics in expected.items():
            for topic in topics:
                with self.subTest(skill=name, topic=topic):
                    self.assertIn(topic, instructions[name])

    def test_reduction_trial_is_local_and_reversible(self):
        self.deformer.set_editor_property('mesh', self.mesh)
        other, target = self.add(), self.add()
        other.set_editor_property('selection', unreal.ChiffonSelection.MANUAL_VERTICES)
        other.set_editor_property('selected_vertices', list(range(240)))
        target.set_editor_property('enable_reduction', True)
        target.set_editor_property('simulation_reduction_percent', 50.0)
        args = {'deformer': self.ref(self.deformer)}

        def cook():
            state = self.dispatch('rebuild', args)
            self.assertEqual(state['swings'], [self.ref(other), self.ref(target)])
            lod = state['lODs'][0]
            self.assertTrue(lod['bCurrent'], lod)
            return lod['swingParticles']

        baseline = cook()
        self.assertTrue(all(n > 0 for n in baseline))
        target.set_editor_property('enable_reduction', False)
        full = cook()
        self.assertEqual(full[0], baseline[0])
        self.assertGreater(full[1], baseline[1])
        target.set_editor_property('enable_reduction', True)
        target.set_editor_property('simulation_reduction_percent', 45.0)
        self.assertEqual(cook()[0], baseline[0])
        target.set_editor_property('simulation_reduction_percent', 50.0)
        self.assertEqual(cook(), baseline)

    def test_management_through_registry(self):
        a, b = self.add(), self.add()  # Display names are deliberately identical.
        a.set_editor_property('collision_groups', [1])
        b.set_editor_property('collision_groups', [0])
        args = {'deformer': self.ref(self.deformer)}
        self.dispatch('move_swing', dict(args, swing=self.ref(a), new_index=1))
        self.assertEqual(list(self.deformer.get_editor_property('settings')), [b, a])
        self.assertEqual(list(b.get_editor_property('collision_groups')), [1])
        self.dispatch('move_swing', dict(args, swing=self.ref(a), new_index=1))
        copy_ref = self.dispatch('duplicate_swing', dict(args, source=self.ref(a)))
        copy = self.deformer.get_editor_property('settings')[-1]
        self.assertEqual(copy_ref, self.ref(copy))
        self.assertNotEqual(copy, a)
        self.assertEqual(list(copy.get_editor_property('collision_groups')), [0])
        copy.set_editor_property('damping', 0.77)
        self.assertNotAlmostEqual(a.get_editor_property('damping'), 0.77)
        self.dispatch('remove_swing', dict(args, swing=self.ref(b)))
        self.assertEqual(list(a.get_editor_property('collision_groups')), [])
        self.assertEqual(list(copy.get_editor_property('collision_groups')), [])
        self.dispatch('remove_swing', dict(args, swing=self.ref(a)))
        self.dispatch('remove_swing', dict(args, swing=copy_ref))
        self.assertEqual(list(self.deformer.get_editor_property('settings')), [])

    def test_follow_diagnostics_and_target_identity(self):
        self.deformer.set_editor_property('mesh', self.mesh)
        lining, disabled, driver = self.add(), self.add(), self.add()
        lining.set_editor_property('mode', unreal.ChiffonCardMode.FOLLOW)
        lining.set_editor_property('selection', unreal.ChiffonSelection.MANUAL_VERTICES)
        lining.set_editor_property('selected_vertices', [0, 1, 2])
        lining.set_editor_property('follow_target', 2)
        disabled.set_editor_property('enabled', False)
        args = {'deformer': self.ref(self.deformer)}
        before = self.dispatch('get_state', args)
        stats = self.dispatch('get_diagnostics', dict(args, lod=0))['swings'][0]
        self.assertEqual(stats['boundFollowVertices'], 3)
        self.assertEqual(stats['unboundFollowVertices'], 0)
        self.assertEqual(self.dispatch('get_state', args), before)
        self.dispatch('move_swing', dict(args, swing=self.ref(driver), new_index=1))
        self.assertEqual(lining.get_editor_property('follow_target'), 1)
        self.dispatch('remove_swing', dict(args, swing=self.ref(driver)))
        self.assertEqual(lining.get_editor_property('follow_target'), -1)
        stats = self.dispatch('get_diagnostics', dict(args, lod=0))['swings'][0]
        self.assertEqual(stats['unboundFollowVertices'], stats['effectiveVertices'])
        self.assertEqual(stats['unboundFollowVertices'], 3)

    def test_management_errors_do_not_change_list(self):
        a = self.add()
        foreign = unreal.ChiffonSetting()
        args = {'deformer': self.ref(self.deformer)}
        self.dispatch('add_swing', dict(args, name='  '), 'non-empty')
        self.dispatch('duplicate_swing', dict(args, source=self.ref(foreign)), 'must belong')
        self.dispatch('remove_swing', dict(args, swing=self.ref(foreign)), 'must belong')
        self.dispatch('move_swing', dict(args, swing=self.ref(foreign), new_index=0), 'must belong')
        for index in [-1, 1]:
            self.dispatch('move_swing', dict(args, swing=self.ref(a), new_index=index), 'final position')
        self.assertEqual(list(self.deformer.get_editor_property('settings')), [a])
        # Shared validation rejects malformed lists before any mutation, including diagnostics.
        for malformed in [[a, a], [foreign], [None]]:
            self.deformer.set_editor_property('settings', malformed)
            for name, extra in [('add_swing', {'name': 'X'}), ('duplicate_swing', {'source': self.ref(a)}),
                                ('remove_swing', {'swing': self.ref(a)}), ('move_swing', {'swing': self.ref(a), 'new_index': 0}),
                                ('get_diagnostics', {'lod': 0})]:
                with self.subTest(name=name, malformed=malformed):
                    self.dispatch(name, dict(args, **extra), 'unique and owned')
            self.assertEqual(list(self.deformer.get_editor_property('settings')), malformed)

    def test_invalid_deformer_and_missing_swing(self):
        a = self.add()
        for function, args in [(ChiffonTools.add_swing, (None, 'X')), (ChiffonTools.duplicate_swing, (None, a)),
                               (ChiffonTools.remove_swing, (None, a)), (ChiffonTools.move_swing, (None, a, 0)),
                               (ChiffonTools.get_diagnostics, (None,))]:
            with self.subTest(function=function):
                with self.assertToolRaisesRuntimeError():
                    function(*args)
        args = {'deformer': self.ref(self.deformer)}
        self.dispatch('remove_swing', dict(args, swing=self.ref(a)))
        for name, extra in [('duplicate_swing', {'source': self.ref(a)}), ('remove_swing', {'swing': self.ref(a)}),
                            ('move_swing', {'swing': self.ref(a), 'new_index': 0})]:
            self.dispatch(name, dict(args, **extra), 'must belong')

    def test_diagnostics_requires_readable_inputs(self):
        args = {'deformer': self.ref(self.deformer), 'lod': 0}
        self.dispatch('get_diagnostics', args, 'mesh')
        self.assertIsNotNone(self.mesh, 'Supply ChiffonAuthoringTests.mesh')
        self.deformer.set_editor_property('mesh', self.mesh)
        self.dispatch('get_diagnostics', dict(args, lod=-1), 'LOD')
        self.dispatch('get_diagnostics', dict(args, lod=999), 'LOD')
        a = self.add()
        a.set_editor_property('material_slots', ['__MissingChiffonTestSlot__'])
        self.dispatch('get_diagnostics', args, 'Group 0')
        a.set_editor_property('material_slots', [])
        self.deformer.set_editor_property('body_mesh', self.mesh)
        self.deformer.set_editor_property('body_lod', 999)
        self.dispatch('get_diagnostics', args, 'LOD')

    def test_diagnostics_are_current_and_do_not_build_caches(self):
        self.assertIsNotNone(self.mesh, 'Supply ChiffonAuthoringTests.mesh')
        self.deformer.set_editor_property('mesh', self.mesh)
        args = {'deformer': self.ref(self.deformer), 'lod': 0}
        empty = self.dispatch('get_diagnostics', args)
        self.assertEqual(empty['swings'], [])
        a, b = self.add(), self.add()
        a.set_editor_property('initial_mask', 0.0)
        before = self.dispatch('get_state', {'deformer': self.ref(self.deformer)})
        diag = self.dispatch('get_diagnostics', args)
        first, second = diag['swings']
        self.assertGreater(first['effectiveVertices'], 0)
        self.assertEqual(first['pinnedVertices'], first['effectiveVertices'])
        self.assertEqual(second['effectiveVertices'], 0)
        self.assertEqual(second['overriddenVertices'], second['selectedVertices'])
        self.assertEqual(second['maskMean'], 0)
        self.assertEqual(self.dispatch('get_state', {'deformer': self.ref(self.deformer)}), before)
        self.assertEqual(list(self.deformer.get_editor_property('cook_caches')), [])
        a.set_editor_property('enabled', False)
        diag = self.dispatch('get_diagnostics', args)
        self.assertEqual(diag['swings'][0]['effectiveVertices'], 0)
        self.assertGreater(diag['swings'][1]['effectiveVertices'], 0)
        self.assertEqual(diag['swings'][1]['freeVertices'], diag['swings'][1]['effectiveVertices'])
        self.assertEqual(diag['swings'][1]['unpinnedPieces'], diag['swings'][1]['pieces'])
