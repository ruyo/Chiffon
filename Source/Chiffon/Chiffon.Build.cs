using UnrealBuildTool;

public class Chiffon : ModuleRules
{
	public Chiffon(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		// UE 5.8 exposes the required mesh update barrier from Engine/Internal.
		PrivateIncludePaths.Add(System.IO.Path.Combine(GetModuleDirectory("Engine"), "Internal"));
		PublicDependencyModuleNames.AddRange(new[] { "Core", "CoreUObject", "Engine" });
		PrivateDependencyModuleNames.AddRange(new[] { "Projects", "RenderCore", "RHI", "Renderer" });
	}
}
