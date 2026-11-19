"""Optional editor automation for Chiffon. No dependency in runtime builds."""
import unreal


def register() -> bool:
    """Register tools and skills when the host provides the tool registry."""
    if not hasattr(unreal, "ToolsetRegistry") or not hasattr(unreal, "AgentSkill"):
        return False
    from .tools import ChiffonTools
    from . import skills
    if not unreal.ToolsetRegistry.is_toolset_class_registered(ChiffonTools):
        unreal.ToolsetRegistry.register_toolset_class(ChiffonTools)
    return True


def unregister() -> None:
    """Remove the tool surface; Python skill classes live until editor shutdown."""
    if hasattr(unreal, "ToolsetRegistry"):
        from .tools import ChiffonTools
        if unreal.ToolsetRegistry.is_toolset_class_registered(ChiffonTools):
            unreal.ToolsetRegistry.unregister_toolset_class(ChiffonTools)
