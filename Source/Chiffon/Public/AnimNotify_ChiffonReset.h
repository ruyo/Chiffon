#pragma once

#include "CoreMinimal.h"
#include "Animation/AnimNotifies/AnimNotify.h"
#include "AnimNotify_ChiffonReset.generated.h"

/** Restarts the Chiffon simulation of the animated mesh at the current pose, e.g. on a cut inside a montage. */
UCLASS(meta=(DisplayName="Chiffon Reset"))
class CHIFFON_API UAnimNotify_ChiffonReset : public UAnimNotify
{
	GENERATED_BODY()

public:
	/** Fixed 1/60 s ticks solved at the new pose in the same frame, so the cloth starts hanging instead of falling. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="Chiffon", meta=(ClampMin="0", ClampMax="32", UIMin="0", UIMax="32"))
	int32 WarmupTicks = 8;

	virtual FString GetNotifyName_Implementation() const override;
	virtual void Notify(USkeletalMeshComponent* MeshComp, UAnimSequenceBase* Animation, const FAnimNotifyEventReference& EventReference) override;
};
