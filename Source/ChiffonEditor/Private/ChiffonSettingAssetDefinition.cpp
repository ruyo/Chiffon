#include "ChiffonSettingAssetDefinition.h"
#include "ChiffonDeformer.h"
#include "ChiffonSettingEditor.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingAssetDefinition"

FText UAssetDefinition_ChiffonDeformer::GetAssetDisplayName() const
{
	return LOCTEXT("DeformerAssetName", "Chiffon Cloth");
}

FLinearColor UAssetDefinition_ChiffonDeformer::GetAssetColor() const
{
	return FLinearColor(0.95f, 0.55f, 0.2f);
}

TSoftClassPtr<UObject> UAssetDefinition_ChiffonDeformer::GetAssetClass() const
{
	return UChiffonDeformer::StaticClass();
}

TConstArrayView<FAssetCategoryPath> UAssetDefinition_ChiffonDeformer::GetAssetCategories() const
{
	static const FAssetCategoryPath Categories[] = { EAssetCategoryPaths::Animation };
	return Categories;
}

EAssetCommandResult UAssetDefinition_ChiffonDeformer::OpenAssets(const FAssetOpenArgs& OpenArgs) const
{
	for (UChiffonDeformer* Deformer : OpenArgs.LoadObjects<UChiffonDeformer>())
	{
		const TSharedRef<FChiffonSettingEditor> Editor = MakeShared<FChiffonSettingEditor>();
		Editor->Init(OpenArgs.GetToolkitMode(), OpenArgs.ToolkitHost, Deformer);
	}
	return EAssetCommandResult::Handled;
}

#undef LOCTEXT_NAMESPACE
