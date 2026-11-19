# Chiffon editor automation

UE 5.8 loads this package from `init_unreal.py`. Enable PythonScriptPlugin and ToolsetRegistry in the host project to register the tools and Agent Skills. ModelContextProtocol exposes the registered tools to MCP clients. Chiffon's runtime module has no dependency on these plugins; without the registry, registration is skipped.

The toolset is `chiffon.tools.ChiffonTools`. Discover its generated schema before dispatching calls. UObject arguments use the registry's typed references. The two Agent Skills are `ChiffonTuning` and `ChiffonOptimization`, discoverable through the UE Agent Skill registry. They provide guidance, not additional execution capabilities.

| Tool | Purpose |
| --- | --- |
| get_state | Owned swing references, current/stale LOD cache state, actual particle and constraint counts, unsaved state |
| rebuild | Rebuild stale caches and refresh components; no disk save; current caches are left alone |
| get_preview | Read transient animation, cloth, camera and GPU timing controls |
| configure_preview | Validate and apply full preview options; position changes only with `seek=true` |
| reset_cloth | Reset the enabled cloth preview while preserving animation position and sway |
| get_performance | Read a fresh asynchronous GPU timing window and its timestamp/frame count |

Use the standard object tools to inspect and edit deformer/swing properties, and standard asset tools for discovery, opening and saving. Get the owned swing reference from `get_state`; do not assume names are unique. Rebuild after cook inputs change, then check actual counts and cache validity. Save the owning deformer explicitly when requested. Preview operations require its Chiffon asset editor to be open; they never change the source skeletal mesh or save the asset.

For timing, enable a simulated preview and performance collection. Align animation position, explicitly reset cloth and warm up before sampling. Ignore unavailable windows and deduplicate timestamps. Weight window averages by frame counts; peaks need equal observation durations. The result measures this character's Chiffon passes, not whole-scene GPU time. Sampling is nonblocking, so the client can wait between calls without blocking the editor's game thread. A settings-only preview update does not implicitly seek. Recooking or switching into simulated mode may initialize new cloth state.

Tests live in `chiffon.tests.test_tools`. In a disposable, GPU-enabled editor process, assign a test-copy deformer to `ChiffonToolTests.deformer` and a compatible animation to `ChiffonToolTests.animation`, then run the class with unittest. The suite saves its test-copy asset through the standard asset tool; never supply an asset containing user work. It checks registry serialization, standard property edits and saving, rebuild results, preview/reset controls, Skill discovery/content, and error paths. Native script-error checks run through ToolsetRegistry dispatch, which is the MCP execution path. The integration smoke run should additionally tick the preview and retrieve distinct available GPU windows.

Each editor opens with With Cloth and Auto Disable Heavy Cloth enabled. The guard disables cloth and leaves a warning when fresh GPU-window averages remain at or above 1000 ms for 5 seconds. It continues timing even with Show GPU Time off. The transient preview option `bAutoDisableHeavyCloth` controls it through MCP; reopening the editor restores protection. GPU timing must be supported, and already-submitted GPU work cannot be interrupted.
