using UnrealBuildTool;
using System.Diagnostics;
using System.IO;

public class Chiffon : ModuleRules
{
	public Chiffon(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		if (Target.Platform == UnrealTargetPlatform.Win64)
		{
			PrivateDependencyModuleNames.Add("D3D12RHI");
			AddEngineThirdPartyPrivateStaticDependencies(Target, "DX12");
			string Generator = Path.Combine(ModuleDirectory, "BuildQueueShaders.py");
			string Shaders = Path.Combine(PluginDirectory, "Shaders", "Private");
#if UE_5_9_OR_LATER
			string Python = EnginePythonLocation.GetHostInterpreter()?.FullName
				?? throw new BuildException("Chiffon requires the engine Python interpreter to compile queue shaders.");
#else
			string Python = Path.Combine(EngineDirectory, "Binaries", "ThirdParty", "Python3", "Win64", "python.exe");
#endif
			string Dxc = Path.Combine(Target.WindowsPlatform.WindowsSdkDir!, "bin", Target.WindowsPlatform.WindowsSdkVersion!, "x64", "dxc.exe");
			ExternalDependencies.Add(Generator);
			ExternalDependencies.Add(Path.Combine(ModuleDirectory, "Private", "ChiffonSimulationPasses.h"));
			ExternalDependencies.AddRange(Directory.GetFiles(Shaders, "*.us?"));
			GenerateHeaderFuncs.Add(("ChiffonQueue", (Logger, Directory) =>
			{
				var Info = new ProcessStartInfo(Python) { UseShellExecute = false, CreateNoWindow = true };
				foreach (string Arg in new[] { Generator, Dxc, Shaders, Directory.FullName })
					Info.ArgumentList.Add(Arg);
				using var Process = System.Diagnostics.Process.Start(Info)!;
				Process.WaitForExit();
				if (Process.ExitCode != 0) throw new BuildException("Chiffon dedicated queue shader compilation failed.");
			}));
		}
		// UE 5.8 exposes the required mesh update barrier from Engine/Internal.
		PrivateIncludePaths.Add(System.IO.Path.Combine(GetModuleDirectory("Engine"), "Internal"));
		PublicDependencyModuleNames.AddRange(new[] { "Core", "CoreUObject", "Engine" });
		PrivateDependencyModuleNames.AddRange(new[] { "Projects", "RenderCore", "RHI", "Renderer" });
	}
}
