#include "Modules/ModuleManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "ShaderCore.h"
#include "ChiffonRender.h"

class FChiffonModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("Chiffon"));
		check(Plugin.IsValid());
		AddShaderSourceDirectoryMapping(TEXT("/Plugin/Chiffon"), FPaths::Combine(Plugin->GetBaseDir(), TEXT("Shaders")));
		RegisterChiffonComputeSystem();
	}
	virtual void ShutdownModule() override
	{
		UnregisterChiffonComputeSystem();
	}
};

IMPLEMENT_MODULE(FChiffonModule, Chiffon)
