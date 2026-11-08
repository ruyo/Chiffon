#include "ChiffonSettingAssetDefinition.h"
#include "ChiffonSetting.h"
#include "ChiffonSettingEditor.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingAssetDefinition"

FText UAssetDefinition_ChiffonSetting::GetAssetDisplayName() const
{
	return LOCTEXT("AssetName", "Chiffon Setting");
}

FLinearColor UAssetDefinition_ChiffonSetting::GetAssetColor() const
{
	return FLinearColor(0.95f, 0.55f, 0.2f);
}

TSoftClassPtr<UObject> UAssetDefinition_ChiffonSetting::GetAssetClass() const
{
	return UChiffonSetting::StaticClass();
}

TConstArrayView<FAssetCategoryPath> UAssetDefinition_ChiffonSetting::GetAssetCategories() const
{
	static const FAssetCategoryPath Categories[] = { EAssetCategoryPaths::Misc };
	return Categories;
}

EAssetCommandResult UAssetDefinition_ChiffonSetting::OpenAssets(const FAssetOpenArgs& OpenArgs) const
{
	for (UChiffonSetting* Setting : OpenArgs.LoadObjects<UChiffonSetting>())
	{
		const TSharedRef<FChiffonSettingEditor> Editor = MakeShared<FChiffonSettingEditor>();
		Editor->Init(OpenArgs.GetToolkitMode(), OpenArgs.ToolkitHost, Setting);
	}
	return EAssetCommandResult::Handled;
}

#undef LOCTEXT_NAMESPACE
