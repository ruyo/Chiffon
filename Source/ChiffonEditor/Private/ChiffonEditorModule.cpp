#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "ChiffonCookCacheDetails.h"
#include "ChiffonSettingDetails.h"

class FChiffonEditorModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		auto& Properties = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
		Properties.RegisterCustomClassLayout(TEXT("ChiffonSetting"), FOnGetDetailCustomizationInstance::CreateStatic(&FChiffonSettingDetails::MakeInstance));
		Properties.RegisterCustomClassLayout(TEXT("ChiffonCookCache"), FOnGetDetailCustomizationInstance::CreateStatic(&FChiffonCookCacheDetails::MakeInstance));
	}
	virtual void ShutdownModule() override
	{
		if (auto* Properties = FModuleManager::GetModulePtr<FPropertyEditorModule>("PropertyEditor"))
		{
			Properties->UnregisterCustomClassLayout(TEXT("ChiffonSetting"));
			Properties->UnregisterCustomClassLayout(TEXT("ChiffonCookCache"));
		}
	}
};

IMPLEMENT_MODULE(FChiffonEditorModule, ChiffonEditor)
