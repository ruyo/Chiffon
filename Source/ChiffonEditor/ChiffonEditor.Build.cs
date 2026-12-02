using UnrealBuildTool;

public class ChiffonEditor : ModuleRules
{
	public ChiffonEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new[] { "Core", "CoreUObject", "Engine", "Chiffon" });
		PrivateDependencyModuleNames.AddRange(new[] { "Json", "Projects", "Slate", "SlateCore", "AssetTools", "ToolMenus", "ContentBrowser", "PropertyEditor", "AssetRegistry", "PhysicsUtilities", "UnrealEd", "RenderCore", "RHI", "GeometryCore", "DynamicMesh", "MeshDescription", "StaticMeshDescription", "SkeletalMeshDescription", "InputCore", "EditorFramework", "AdvancedPreviewScene", "AssetDefinition", "ProceduralMeshComponent", "EditorWidgets", "EditorStyle" });
	}
}
