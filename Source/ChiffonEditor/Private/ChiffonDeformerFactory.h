#pragma once

#include "CoreMinimal.h"
#include "Factories/Factory.h"
#include "ChiffonDeformerFactory.generated.h"

/** Content Browser > Add > Animation > Chiffon Cloth: a new, empty character asset. */
UCLASS()
class UChiffonDeformerFactory : public UFactory
{
	GENERATED_BODY()

public:
	UChiffonDeformerFactory();
	virtual UObject* FactoryCreateNew(UClass* InClass, UObject* InParent, FName InName, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn) override;
};
