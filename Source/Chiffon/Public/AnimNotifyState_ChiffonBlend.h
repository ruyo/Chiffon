#pragma once

#include "CoreMinimal.h"
#include "Animation/AnimNotifies/AnimNotifyState.h"
#include "AnimNotifyState_ChiffonBlend.generated.h"

/**
 * Blends the animated mesh's Chiffon cloth toward Target Alpha while the state is active (0 = follow the skin,
 * 1 = fully simulated), then back to fully simulated when it ends.
 */
UCLASS(meta=(DisplayName="Chiffon Blend"))
class CHIFFON_API UAnimNotifyState_ChiffonBlend : public UAnimNotifyState
{
	GENERATED_BODY()

public:
	/** Simulation blend held during the state. 0 shows the skinned pose and pauses the solver. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="Chiffon", meta=(ClampMin="0", ClampMax="1", UIMin="0", UIMax="1"))
	float TargetAlpha = 0.f;

	/** Seconds to reach Target Alpha after the state begins. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="Chiffon", meta=(ClampMin="0", UIMin="0", UIMax="2", Units="s"))
	float BlendInTime = 0.15f;

	/** Seconds to return to fully simulated after the state ends. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="Chiffon", meta=(ClampMin="0", UIMin="0", UIMax="2", Units="s"))
	float BlendOutTime = 0.25f;

	virtual FString GetNotifyName_Implementation() const override;
	virtual void NotifyBegin(USkeletalMeshComponent* MeshComp, UAnimSequenceBase* Animation, float TotalDuration, const FAnimNotifyEventReference& EventReference) override;
	virtual void NotifyEnd(USkeletalMeshComponent* MeshComp, UAnimSequenceBase* Animation, const FAnimNotifyEventReference& EventReference) override;
};
