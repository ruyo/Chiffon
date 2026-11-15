#include "ChiffonDeformer.h"
#include "ChiffonDeformerInstance.h"
#include "Components/SkinnedMeshComponent.h"
#if WITH_EDITOR
#include "Misc/DataValidation.h"
#endif

#if WITH_EDITOR
UChiffonDeformer::FOnCheckCaches UChiffonDeformer::OnCheckCaches;
#endif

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
#if WITH_EDITOR
	// In the editor the cooked data follows the swings and the mesh by itself.
	if (GIsEditor && OnCheckCaches.IsBound())
	{
		OnCheckCaches.Execute(this, true);
	}
#endif
	UChiffonDeformerInstance* Instance = NewObject<UChiffonDeformerInstance>(Component);
	Instance->Initialize(Component, this);
	return Instance;
}

#if WITH_EDITOR
EDataValidationResult UChiffonDeformer::IsDataValid(FDataValidationContext& Context) const
{
	EDataValidationResult Result = Super::IsDataValid(Context);
	if (OnCheckCaches.IsBound() && !HasAnyFlags(RF_ClassDefaultObject))
	{
		const FString Problem = OnCheckCaches.Execute(const_cast<UChiffonDeformer*>(this), false);
		if (!Problem.IsEmpty())
		{
			Context.AddError(FText::FromString(FString::Printf(TEXT("%s: %s Open the asset in the Chiffon editor and save it."), *GetName(), *Problem)));
			Result = EDataValidationResult::Invalid;
		}
	}
	return Result;
}
#endif
