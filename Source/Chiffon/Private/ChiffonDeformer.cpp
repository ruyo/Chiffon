#include "ChiffonDeformer.h"
#include "ChiffonDeformerInstance.h"
#include "Components/SkinnedMeshComponent.h"

UMeshDeformerInstanceSettings* UChiffonDeformer::CreateSettingsInstance(UMeshComponent* InMeshComponent)
{
	if (!ensure(InMeshComponent))
	{
		return nullptr;
	}
	return NewObject<UChiffonDeformerInstanceSettings>(InMeshComponent);
}

UMeshDeformerInstance* UChiffonDeformer::CreateInstance(UMeshComponent* InMeshComponent, UMeshDeformerInstanceSettings* InSettings)
{
	USkinnedMeshComponent* Component = Cast<USkinnedMeshComponent>(InMeshComponent);
	if (!ensure(Component))
	{
		return nullptr;
	}
	UChiffonDeformerInstance* Instance = NewObject<UChiffonDeformerInstance>(Component);
	Instance->Initialize(Component, this);
	return Instance;
}
