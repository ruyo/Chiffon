#pragma once
#include "CoreMinimal.h"
#include "Commandlets/Commandlet.h"
#include "ChiffonValidateCommandlet.generated.h"

UCLASS()
class UChiffonValidateCommandlet : public UCommandlet
{
	GENERATED_BODY()
public:
	UChiffonValidateCommandlet();
	virtual int32 Main(const FString& Params) override;
};
