#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "ChiffonMaskPaintBuffer.generated.h"

/** Painted values of the setting editor (one per render vertex), kept in an object so strokes take part in editor undo/redo. */
UCLASS()
class UChiffonMaskPaintBuffer : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY()
	TArray<float> Values;

	FSimpleMulticastDelegate OnUndoRedo;

	virtual void PostEditUndo() override
	{
		Super::PostEditUndo();
		OnUndoRedo.Broadcast();
	}
};
