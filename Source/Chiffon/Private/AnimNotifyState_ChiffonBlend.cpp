#include "AnimNotifyState_ChiffonBlend.h"
#include "ChiffonDeformerInstance.h"
#include "Components/SkeletalMeshComponent.h"

FString UAnimNotifyState_ChiffonBlend::GetNotifyName_Implementation() const
{
	return FString::Printf(TEXT("Chiffon Blend (%.2f)"), TargetAlpha);
}

void UAnimNotifyState_ChiffonBlend::NotifyBegin(USkeletalMeshComponent* MeshComp, UAnimSequenceBase* Animation, float TotalDuration, const FAnimNotifyEventReference& EventReference)
{
	Super::NotifyBegin(MeshComp, Animation, TotalDuration, EventReference);
	UChiffonDeformerInstance::SetChiffonSimulationBlend(MeshComp, TargetAlpha, BlendInTime);
}

void UAnimNotifyState_ChiffonBlend::NotifyEnd(USkeletalMeshComponent* MeshComp, UAnimSequenceBase* Animation, const FAnimNotifyEventReference& EventReference)
{
	Super::NotifyEnd(MeshComp, Animation, EventReference);
	UChiffonDeformerInstance::SetChiffonSimulationBlend(MeshComp, 1.f, BlendOutTime);
}
