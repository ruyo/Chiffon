#pragma once

#include "CoreMinimal.h"
#include "AssetDefinitionDefault.h"
#include "ChiffonSettingAssetDefinition.generated.h"

/** Opens Chiffon assets (one per character) in the Chiffon editor. */
UCLASS()
class UAssetDefinition_ChiffonDeformer : public UAssetDefinitionDefault
{
	GENERATED_BODY()

public:
	virtual FText GetAssetDisplayName() const override;
	virtual FLinearColor GetAssetColor() const override;
	virtual TSoftClassPtr<UObject> GetAssetClass() const override;
	virtual TConstArrayView<FAssetCategoryPath> GetAssetCategories() const override;
	virtual EAssetCommandResult OpenAssets(const FAssetOpenArgs& OpenArgs) const override;
};
