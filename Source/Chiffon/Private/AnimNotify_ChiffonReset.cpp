#include "AnimNotify_ChiffonReset.h"
#include "ChiffonDeformerInstance.h"
#include "Components/SkeletalMeshComponent.h"

FString UAnimNotify_ChiffonReset::GetNotifyName_Implementation() const
{
	return FString::Printf(TEXT("Chiffon Reset (%d)"), WarmupTicks);
}

void UAnimNotify_ChiffonReset::Notify(USkeletalMeshComponent* MeshComp, UAnimSequenceBase* Animation, const FAnimNotifyEventReference& EventReference)
{
	Super::Notify(MeshComp, Animation, EventReference);
	UChiffonDeformerInstance::ResetChiffonSimulation(MeshComp, WarmupTicks);
}
