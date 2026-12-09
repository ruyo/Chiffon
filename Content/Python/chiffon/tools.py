import unreal
import toolset_registry


@unreal.uclass()
class ChiffonTools(unreal.ToolsetDefinition):
    """Manage owned Chiffon swings, diagnose selection and pins, and inspect preview and simulation cost.
    Use standard object tools for setting properties and standard asset tools for saving."""

    @toolset_registry.tool_call
    @staticmethod
    def detect_bone_chain_candidates(deformer: unreal.ChiffonDeformer,
                                     grouping: unreal.ChiffonChainGrouping = unreal.ChiffonChainGrouping.BY_REGION_AND_CONNECTIVITY,
                                     skip_claimed_vertices: bool = True, min_chain_bones: int = 2) -> list[unreal.ChiffonBoneChainCandidate]:
        """Inspect weighted accessory branches on the first simulated LOD without editing assets.
        Group by connected region, attachment and material, or individual branch.
        By default omit vertices owned by enabled swings. Use a minimum of one to include single-bone accessories.
        """
        ChiffonTools._require_deformer(deformer)
        return unreal.ChiffonAutomationLibrary.detect_bone_chain_candidates(deformer, grouping, skip_claimed_vertices, min_chain_bones)

    @toolset_registry.tool_call
    @staticmethod
    def generate_swings_from_bone_chains(deformer: unreal.ChiffonDeformer,
                                         candidates: list[unreal.ChiffonBoneChainCandidate]) -> list[unreal.ChiffonSetting]:
        """Append selected cloth candidates from one detection, optionally editing suggested names.
        Returns the new swings in selection order. Rechecks ranges, configures pins and rebuilds all LODs
        in one undoable operation. Does not save.
        """
        ChiffonTools._require_deformer(deformer)
        return unreal.ChiffonAutomationLibrary.generate_swings_from_bone_chains(deformer, candidates)

    @toolset_registry.tool_call
    @staticmethod
    def add_swing(deformer: unreal.ChiffonDeformer, name: str) -> unreal.ChiffonSetting:
        """Append an owned swing with default motion and an all-free mask.

        The name must not be blank; duplicate display names are allowed. Configure
        its range and pins before simulating. Undoable; does not save. An open editor
        schedules a recook; otherwise explicitly rebuild after editing.
        """
        ChiffonTools._require_deformer(deformer)
        return unreal.ChiffonAutomationLibrary.add_swing(deformer, name)

    @toolset_registry.tool_call
    @staticmethod
    def duplicate_swing(deformer: unreal.ChiffonDeformer, source: unreal.ChiffonSetting) -> unreal.ChiffonSetting:
        """Append an independent copy of a swing in this deformer, including paint.

        The name and collision targets are retained. The original takes priority
        wherever their ranges overlap. Undoable; does not save.
        """
        ChiffonTools._require_deformer(deformer)
        return unreal.ChiffonAutomationLibrary.duplicate_swing(deformer, source)

    @toolset_registry.tool_call
    @staticmethod
    def remove_swing(deformer: unreal.ChiffonDeformer, swing: unreal.ChiffonSetting) -> None:
        """Remove an owned swing, clearing its collision and Follow references.

        Later swings may acquire the removed range. Undoable; does not save.
        """
        ChiffonTools._require_deformer(deformer)
        unreal.ChiffonAutomationLibrary.remove_swing(deformer, swing)

    @toolset_registry.tool_call
    @staticmethod
    def move_swing(deformer: unreal.ChiffonDeformer, swing: unreal.ChiffonSetting, new_index: int) -> None:
        """Move an owned swing, preserving collision and Follow targets and changing range priority.

        new_index is the final zero-based list position, not an insertion boundary.
        Moving to its current position does nothing. Undoable; does not save.
        """
        ChiffonTools._require_deformer(deformer)
        unreal.ChiffonAutomationLibrary.move_swing(deformer, swing, new_index)

    @toolset_registry.tool_call
    @staticmethod
    def get_diagnostics(deformer: unreal.ChiffonDeformer, lod: int = 0) -> unreal.ChiffonDiagnostics:
        """Analyze current ranges, overlap, simulation pins and Follow surface bindings.

        Counts are render vertices before simulation reduction, not cached particles.
        Selected ranges include disabled swings; effective ranges exclude disabled
        swings and vertices claimed by earlier enabled swings. For Follow, bound and
        unbound counts partition the effective range; unbound vertices stay skinned.
        Mask and piece statistics apply only to simulated swings. Does not change assets or caches and needs no open
        editor. Preview topology checks do not replace a successful full rebuild.
        """
        ChiffonTools._require_deformer(deformer)
        return unreal.ChiffonAutomationLibrary.get_diagnostics(deformer, lod)

    @toolset_registry.tool_call
    @staticmethod
    def get_state(deformer: unreal.ChiffonDeformer) -> unreal.ChiffonAutomationState:
        """Return owned swing references and per-LOD cook statistics without rebuilding.

        Stale particle counts describe the previous cook, not the requested settings.
        """
        ChiffonTools._require_deformer(deformer)
        return unreal.ChiffonAutomationLibrary.get_state(deformer)

    @toolset_registry.tool_call
    @staticmethod
    def rebuild(deformer: unreal.ChiffonDeformer) -> unreal.ChiffonAutomationState:
        """Rebuild stale simulation LODs and refresh active components without saving.

        Recooking resets cloth state; animation position is retained. Requires a mesh
        and at least one swing. An already current cache is left unchanged.
        """
        ChiffonTools._require_deformer(deformer)
        return unreal.ChiffonAutomationLibrary.rebuild(deformer)

    @toolset_registry.tool_call
    @staticmethod
    def get_preview(deformer: unreal.ChiffonDeformer) -> unreal.ChiffonPreviewOptions:
        """Read transient controls from this deformer's open Chiffon asset editor."""
        ChiffonTools._require_deformer(deformer)
        return unreal.ChiffonAutomationLibrary.get_preview(deformer)

    @toolset_registry.tool_call
    @staticmethod
    def configure_preview(deformer: unreal.ChiffonDeformer, options: unreal.ChiffonPreviewOptions, seek: bool = False) -> unreal.ChiffonPreviewOptions:
        """Apply a complete preview configuration and return the effective values.

        Read the preview first and modify that result to retain other controls.
        Requires an open editor and a current cache when enabling cloth. Seeking
        preserves cloth state; switching cloth mode can initialize a new simulation.
        Position is applied only when seek is true and is clamped to animation length. Does not save or edit source meshes.
        """
        ChiffonTools._require_deformer(deformer)
        return unreal.ChiffonAutomationLibrary.configure_preview(deformer, options, seek)

    @toolset_registry.tool_call
    @staticmethod
    def reset_cloth(deformer: unreal.ChiffonDeformer) -> None:
        """Reset the enabled cloth preview without rewinding animation or sway."""
        ChiffonTools._require_deformer(deformer)
        unreal.ChiffonAutomationLibrary.reset_cloth(deformer)

    @toolset_registry.tool_call
    @staticmethod
    def get_performance(deformer: unreal.ChiffonDeformer) -> unreal.ChiffonPerformanceSample:
        """Read the latest nonblocking Chiffon GPU timing window from an open preview.

        Requires cloth and timing enabled. Available windows carry a timestamp, frame
        count, actual solver, GPU mean/peak and mean CPU solve time (milliseconds).
        CPU solve time is zero for GPU solvers. An unavailable window has no
        measurements. Repeated reads can return the same half-second window.
        """
        ChiffonTools._require_deformer(deformer)
        return unreal.ChiffonAutomationLibrary.get_performance(deformer)

    @staticmethod
    def _require_deformer(deformer: unreal.ChiffonDeformer) -> None:
        if not isinstance(deformer, unreal.ChiffonDeformer):
            raise ValueError("A Chiffon deformer is required.")
