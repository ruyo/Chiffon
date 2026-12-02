#pragma once

#include "CoreMinimal.h"
#include "Commandlets/Commandlet.h"
#include "ChiffonCompatCommandlet.generated.h"

/**
 * Writes the asset samples that Chiffon.Compat loads: -run=ChiffonCompat -Version=v0_1_0
 * Run it only when the saved format changed, right before the release. Never regenerate an existing sample.
 */
UCLASS()
class UChiffonCompatCommandlet : public UCommandlet
{
	GENERATED_BODY()
public:
	UChiffonCompatCommandlet();
	virtual int32 Main(const FString& Params) override;
};
