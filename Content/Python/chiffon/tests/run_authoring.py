"""Run with UnrealEditor-Cmd -run=pythonscript -script=<this file> -nullrhi.

Reads the project's mannequin mesh; only transient deformers are modified.
"""
import unittest
import sys
import unreal
import chiffon
from chiffon.tests.test_authoring import ChiffonAuthoringTests

assert chiffon.register(), 'ToolsetRegistry and PythonScriptPlugin are required'
ChiffonAuthoringTests.mesh = unreal.load_asset('/Game/Characters/Mannequins/Meshes/SKM_Manny_Simple')
assert ChiffonAuthoringTests.mesh, 'Test fixture mesh is missing'
suite = unittest.defaultTestLoader.loadTestsFromTestCase(ChiffonAuthoringTests)
result = unittest.TextTestRunner(stream=sys.stdout, verbosity=2).run(suite)
if not result.wasSuccessful():
    raise RuntimeError('Chiffon authoring registry tests failed')
unreal.log('CHIFFON_AUTHORING_TESTS_PASSED')
