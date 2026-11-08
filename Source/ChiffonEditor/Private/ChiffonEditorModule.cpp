#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "ChiffonSettingDetails.h"

class FChiffonEditorModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		auto& Properties = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
		Properties.RegisterCustomClassLayout(TEXT("ChiffonSetting"), FOnGetDetailCustomizationInstance::CreateStatic(&FChiffonSettingDetails::MakeInstance));
	}
	virtual void ShutdownModule() override
	{
		if (auto* Properties = FModuleManager::GetModulePtr<FPropertyEditorModule>("PropertyEditor"))
			Properties->UnregisterCustomClassLayout(TEXT("ChiffonSetting"));
	}
};

IMPLEMENT_MODULE(FChiffonEditorModule, ChiffonEditor)
