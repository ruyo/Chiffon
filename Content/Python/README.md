# Chiffon editor automation

UE 5.8 loads this package from `init_unreal.py`. PythonScriptPlugin and ToolsetRegistry register `chiffon.tools.ChiffonTools` and its two Agent Skills. ModelContextProtocol exposes them to MCP clients.

Use `describe_toolset` for tool parameters, return fields, units, and editor prerequisites. Use standard object tools for reflected settings and standard asset tools for discovery, opening and saving. A swing belongs to its deformer. Use the returned object reference when names repeat. Use the swing ordering tools to keep collision and Follow references consistent. Save the owning deformer explicitly when requested.

Load `ChiffonTuning` for diagnosing cloth, hair, soft-body motion and Follow bindings, or `ChiffonOptimization` for interpreting timing and comparing reductions.

Use `detect_bone_chain_candidates` on the deformer to inspect accessory ranges. Submit selected rows to `generate_swings_from_bone_chains`; only the suggested name should be edited. The generator appends root-pinned cloth swings, rebuilds the simulated LODs and leaves the asset open for further tuning and saving.

## Verification

- Add `-ChiffonChainMesh=/Game/Path/To/Mesh` to the editor smoke test below. Supply a mesh with multiple accessory branches. It checks grouping, pins, rollback, Undo/Redo and creation over HTTP using transient deformers. Look for `CHAIN_TEST_PASSED` and `CHIFFON_BONE_CHAIN_HTTP_PASSED`.
- Run native automation `Chiffon.Editor.Automation` and `Chiffon.Follow.Cook` for priority, masks, bindings and undo.
- Run `chiffon/tests/run_mcp_smoke.py` in an editor with `-ModelContextProtocolStartServer -ModelContextProtocolPort=8019` and `-ExecutePythonScript=<absolute script path>`. It verifies registry and HTTP dispatch, both Skills and transient authoring. Check for `CHIFFON_AUTHORING_TESTS_PASSED` and `CHIFFON_MCP_HTTP_TEST_PASSED` in the log. Add `-ChiffonTestPreview -d3d12` to exercise live preview timing.
- `chiffon.tests.test_tools.ChiffonToolTests` also exercises opening, saving and resetting previews. Supply a disposable test-copy deformer and compatible animation. This suite saves the copy.
