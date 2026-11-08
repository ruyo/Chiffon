#pragma once

#include "CoreMinimal.h"
#include "AssetDefinitionDefault.h"
#include "ChiffonSettingAssetDefinition.generated.h"

/** Opens Chiffon Setting assets in the setting editor (preview, mask views and painting). */
UCLASS()
class UAssetDefinition_ChiffonSetting : public UAssetDefinitionDefault
{
	GENERATED_BODY()

public:
	virtual FText GetAssetDisplayName() const override;
	virtual FLinearColor GetAssetColor() const override;
	virtual TSoftClassPtr<UObject> GetAssetClass() const override;
	virtual TConstArrayView<FAssetCategoryPath> GetAssetCategories() const override;
	virtual EAssetCommandResult OpenAssets(const FAssetOpenArgs& OpenArgs) const override;
};
