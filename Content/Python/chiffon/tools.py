import unreal
import toolset_registry


@unreal.uclass()
class ChiffonTools(unreal.ToolsetDefinition):
    """Rebuild Chiffon cloth, control its preview and inspect simulation cost.
    Use standard object tools for setting properties and standard asset tools for saving."""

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

        Enable cloth and performance collection first. Wait for warmup, require
        available=true and deduplicate timestamps. Windows arrive at most twice a
        second. Weight averages by frame counts; never treat unavailable zeros as
        measurements. Timing covers this character's Chiffon work, not the whole scene.
        """
        ChiffonTools._require_deformer(deformer)
        return unreal.ChiffonAutomationLibrary.get_performance(deformer)

    @staticmethod
    def _require_deformer(deformer: unreal.ChiffonDeformer) -> None:
        if not isinstance(deformer, unreal.ChiffonDeformer):
            raise ValueError("A Chiffon deformer is required.")
