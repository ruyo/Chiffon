#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "ChiffonSetting.h"
#include "ChiffonMotionPreset.generated.h"

/** A named set of the main motion values that several characters can share. Apply it from the Preset menu of a swing's Motion step. */
UCLASS(BlueprintType)
class CHIFFON_API UChiffonMotionPreset : public UDataAsset
{
	GENERATED_BODY()
public:
	virtual void Serialize(FArchive& Ar) override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(ShowOnlyInnerProperties))
	FChiffonTuningPreset Values;
};
