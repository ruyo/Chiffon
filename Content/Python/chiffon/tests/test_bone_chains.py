"""Registry integration check for a mesh with multiple weighted accessory chains. Uses transient objects."""
import json
import unreal


def run(mesh):
    deformer = unreal.new_object(unreal.ChiffonDeformer)
    deformer.set_editor_property("mesh", mesh)
    ref = {"refPath": deformer.get_path_name()}

    def call(tool, expect_error=False, **arguments):
        arguments["deformer"] = ref
        reply = unreal.ToolsetRegistry.execute_tool("chiffon.tools.ChiffonTools", tool, json.dumps(arguments))
        error = reply.get_editor_property("error")
        if expect_error:
            assert error, tool
            return
        assert not error, (tool, error)
        return json.loads(reply.get_editor_property("value"))["returnValue"]

    detect = "detect_bone_chain_candidates"
    generate = "generate_swings_from_bone_chains"
    candidates = call(detect)
    assert len(candidates) >= 2, candidates
    assert not deformer.get_editor_property("settings")
    unreal.log("CHAIN_CANDIDATES " + str([(c["suggestedName"], c["chainCount"], c["vertexCount"]) for c in candidates]))
    assert all(not any(any(token in b.lower() for token in ("breast", "bust", "handring", "thumb", "indexfinger")) for b in c["chainBones"]) for c in candidates)
    individual = call(detect, grouping="PerChain")
    assert len(individual) >= len(candidates) and all(c["chainCount"] == 1 for c in individual)
    assert call(detect, grouping="ByParentAndMaterial")
    call(detect, expect_error=True, min_chain_bones=0)
    call(generate, expect_error=True, candidates=[candidates[0], candidates[0]])
    call(generate, expect_error=True, candidates=[dict(candidates[0], suggestedName=" ")])
    assert not deformer.get_editor_property("settings")
    candidates[0]["suggestedName"] = "Renamed chain"
    deformer.set_editor_property("LODs", [0, 999])
    call(generate, expect_error=True, candidates=candidates[:1])
    assert not deformer.get_editor_property("settings")
    deformer.set_editor_property("LODs", [0])
    added = call(generate, candidates=candidates)
    assert len(added) == len(candidates)
    swings = deformer.get_editor_property("settings")
    assert swings[0].get_editor_property("swing_name") == "Renamed chain"
    assert all(len(s.get_editor_property("mask_layers")) == 2 for s in swings)
    diag = unreal.ChiffonAutomationLibrary.get_diagnostics(deformer)
    stats = [(s.effective_vertices, s.pinned_vertices, s.unpinned_pieces) for s in diag.swings]
    unreal.log("CHAIN_DIAGNOSTICS " + str(stats))
    assert all(v > 0 and p > 0 and u == 0 for v, p, u in stats)
    assert not call(detect)
    assert call(detect, skip_claimed_vertices=False)
    call(generate, expect_error=True, candidates=candidates)
    assert len(deformer.get_editor_property("settings")) == len(added)
    assert all(item["bCurrent"] for item in call("get_state")["lODs"])
    world = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()
    unreal.SystemLibrary.execute_console_command(world, "TRANSACTION UNDO")
    assert not deformer.get_editor_property("settings"), "One undo should remove the generated batch"
    unreal.SystemLibrary.execute_console_command(world, "TRANSACTION REDO")
    assert len(deformer.get_editor_property("settings")) == len(added)
    unreal.log("CHAIN_TEST_PASSED")
