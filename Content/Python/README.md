# Chiffon editor automation

UE 5.8 loads this package from `init_unreal.py`. Enable PythonScriptPlugin and ToolsetRegistry in the host project to register the tools and Agent Skills. ModelContextProtocol exposes the registered tools to MCP clients. Chiffon's runtime module has no dependency on these plugins; without the registry, registration is skipped.

The toolset is `chiffon.tools.ChiffonTools`. Discover its generated schema before dispatching calls. UObject arguments use the registry's typed references. The two Agent Skills are `ChiffonTuning` and `ChiffonOptimization`, discoverable through the UE Agent Skill registry. They provide guidance, not additional execution capabilities.

| Tool | Purpose |
| --- | --- |
| add_swing | Append a default owned swing (all-free mask); configure range and pins before simulation |
| duplicate_swing | Append an independent copy, including painted layers, within the same deformer |
| remove_swing | Remove a swing and collision references to it; other collision targets are retained |
| move_swing | Move to a final zero-based index; retain collision targets while changing range priority |
| get_diagnostics | Analyze current requested/effective ranges, overlap, mask distribution and pieces without exact pins |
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

Authoring tools work without an open asset editor, participate in Undo, and never save. Use returned references (display names can repeat). An open Chiffon editor refreshes its swing list and schedules its usual recook; without one, call rebuild after configuring the new range and pins. Duplicate keeps the original name and collision targets and initially loses overlapping vertices to the earlier original. Remove and reorder remap collision indices by swing identity. Moving to the same index is a no-op. Generic replacement of the Settings array does not provide this remapping; use the dedicated operations.

Diagnostics recompute current inputs without synchronizing or dirtying saved cook caches. SelectedVertices includes the range of a disabled swing; OverriddenVertices counts vertices already claimed by earlier enabled swings. EffectiveVertices is zero for disabled swings. MaskMin/Max/Mean, Pinned/Partial/FreeVertices and Pieces/UnpinnedPieces describe the effective range only, before simulation reduction. Empty effective ranges return zero statistics. Pins require mask exactly zero; soft tether anchors do not count. Pieces follow distance constraints including stitches. Diagnostics use preview topology handling, so they do not certify a valid production cook. Invalid inputs raise with the offending group when available; they are not silently counted as empty selections.

The new headless integration suite is chiffon.tests.test_authoring.ChiffonAuthoringTests. Supply a readable skeletal mesh through its mesh class attribute. It modifies only transient deformers. The project-local runner tests/run_authoring.py reads the mannequin fixture and runs the suite with ToolsetRegistry dispatch, including every new tool, invalid inputs, registry serialization and Skill retrieval. Native tests Chiffon.Editor.Automation cover collision remapping with Undo/Redo, deep copies of paint, overlap removing pins, disabled priority and mask statistics on deterministic geometry. The existing GPU preview suite remains separate.

## Authoring extension verification (2026-11-19)

The toolset now contains 11 tools and two Agent Skills. The tuning Skill adds symptom-specific checks, garment-specific starting points, effective selection priority, exact pins versus soft anchors, and the limits of cloth CCD. The existing optimization Skill is retained.

Changed implementation files (relative to Plugins/Chiffon):
- Source/ChiffonEditor/Public/ChiffonAutomationLibrary.h and Private/ChiffonAutomationLibrary.cpp: five reflected authoring/diagnostic operations, typed statistics, transactions and shared collision-index remapping.
- Source/ChiffonEditor/Private/ChiffonDiagnostics.h and .cpp: current-input analysis using the existing cooker; no persistent cache mutation.
- Source/ChiffonEditor/Private/ChiffonSettingEditor.cpp: reuse collision-index remapping and refresh the swing list on Settings property notifications.
- Content/Python/chiffon/tools.py and skills/tuning.py: MCP surface and adjustment guidance.
- Source/ChiffonEditor/Private/ChiffonAutomationTests.cpp; Content/Python/chiffon/tests/test_authoring.py, run_authoring.py, run_mcp_smoke.py and test_tools.py: native, registry and HTTP checks; update the existing schema-count assertion.
- Content/Python/README.md: contracts and verification record.

Validation completed:
- UE 5.8 Development Editor build succeeded.
- Three native Chiffon.Editor.Automation specs passed, including collision references with Undo/Redo and deterministic effective-mask diagnostics. NativeAutomationTests.log records exit status 0.
- Six Python registry-dispatch tests passed, including all five new tools, errors, no-cache mutation and both Skill descriptions/instructions.
- The editor-mode run_mcp_smoke.py repeated those six tests successfully and exercised real HTTP discovery, tool dispatch, add/copy/move/remove, diagnostics and both Skills on port 8019. McpSmokeTests.log contains CHIFFON_AUTHORING_TESTS_PASSED and CHIFFON_MCP_HTTP_TEST_PASSED. It modified only transient deformers and exited afterward. Check these markers as well as process status when running the smoke script.
- All plugin Python files parsed. Existing LF, CRLF and mixed line endings were preserved in edited files.

The commandlet run passed its assertions but initially exited with status 1: unittest's default stderr stream was logged as errors, alongside the project's pre-existing missing GameFeatureData Asset Manager rule. The runner now uses stdout; the subsequent editor-mode registry/HTTP run passed. That unrelated project configuration was not changed.

Engine API declarations/implementations checked under D:/Program Files/Epic Games/UE_5.8/Engine/:
- Source/Runtime/CoreUObject/Public/UObject/Object.h (Modify, PostEditChangeProperty), UObjectGlobals.h (NewObject, DuplicateObject), UnrealType.h (FPropertyChangedEvent).
- Source/Editor/UnrealEd/Public/ScopedTransaction.h and Classes/Editor/EditorEngine.h (transactions, UndoTransaction, RedoTransaction).
- Source/Runtime/Engine/Classes/Kismet/KismetSystemLibrary.h (RaiseScriptError).
- Plugins/Experimental/ToolsetRegistry/Source/ToolsetRegistry/Public/ToolsetRegistry/UToolsetRegistry.h and Content/Python/toolset_registry/agent_skill.py (registration, dispatch, Skill registration).
- Plugins/Experimental/ModelContextProtocol/Source/ModelContextProtocolEditorTests/Private/Tests/ModelContextProtocolToolsetRegistryTests.cpp and ModelContextProtocol/Public/ModelContextProtocol.h (HTTP session, meta-tool dispatch, protocol version).
- Plugins/Experimental/PythonScriptPlugin/Source/PythonScriptPlugin/Private/EditorUtilities/EditorPythonScriptingLibrary.h, EditorPythonExecuter.cpp and Private/PySlate.cpp (bounded editor test lifecycle).

Limits: tests used NullRHI; rendered preview quality and GPU performance were not measured. This session has no attached Unreal MCP connector. The real server-side HTTP route was verified, but persistent Codex client configuration was not changed because it lives outside this plugin. No new simulation milestone or solver behavior was introduced.
