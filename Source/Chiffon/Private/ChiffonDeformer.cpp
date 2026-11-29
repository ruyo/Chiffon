#include "ChiffonDeformer.h"
#include "ChiffonDeformerInstance.h"
#include "ChiffonSetting.h"
#include "Serialization/CustomVersion.h"
#include "Components/SkinnedMeshComponent.h"
#if WITH_EDITOR
#include "Misc/DataValidation.h"
#endif

#if WITH_EDITOR
UChiffonDeformer::FOnCheckCaches UChiffonDeformer::OnCheckCaches;
#endif

namespace
{
const FGuid ChiffonDeformerVersion(0x7B37E6C1, 0x2A2845DC, 0x95E908D6, 0x468FCBD2);
FCustomVersionRegistration RegisterChiffonDeformerVersion(ChiffonDeformerVersion, 3, TEXT("ChiffonDeformer"));
}

void UChiffonDeformer::Serialize(FArchive& Ar)
{
	Ar.UsingCustomVersion(ChiffonDeformerVersion);
	if (Ar.IsLoading() && Ar.IsPersistent() && !Ar.IsTransacting() && Ar.CustomVer(ChiffonDeformerVersion) < 1)
	{
		// Old assets may omit the former default; saved overrides load afterwards.
		bUseColoredSolver = true;
	}
	const bool bLegacySolverDefaults = Ar.IsLoading() && Ar.IsPersistent() && !Ar.IsTransacting() && Ar.CustomVer(ChiffonDeformerVersion) < 2;
	if (bLegacySolverDefaults)
	{
		// A tagged package omits values equal to the old CDO. Explicit saved values load over these.
		MaxStretchIterations = -1;
	}
	if (Ar.IsLoading() && Ar.IsPersistent() && !Ar.IsTransacting() && Ar.CustomVer(ChiffonDeformerVersion) < 3)
	{
		// Old packages can omit the previous false default. Load any saved override over it.
		bLightweightMode = false;
	}
	Super::Serialize(Ar);
	if (bLegacySolverDefaults)
	{
		ShapeIterations = SkinPositionIterations = FMath::Clamp(SolverIterations, 1, 32);
	}
	if (Ar.IsLoading())
	{
		MaxUpdatesPerFrame = ClampChiffonMaxUpdatesPerFrame(MaxUpdatesPerFrame);
	}
}

FChiffonCardSolverCounts UChiffonDeformer::ResolveSolverCounts(const UChiffonSetting& Card) const
{
	return {
		FMath::Clamp(Card.Substeps > 0 ? Card.Substeps : Substeps, 1, 16),
		FMath::Clamp(Card.ShapeIterations >= 0 ? Card.ShapeIterations : ShapeIterations, 0, 32),
		FMath::Clamp(Card.SkinPositionIterations >= 0 ? Card.SkinPositionIterations : SkinPositionIterations, 0, 32)
	};
}

FIntPoint UChiffonDeformer::GetSpringIterations(const UChiffonSetting& Card) const
{
	const FChiffonCardSolverCounts Counts = ResolveSolverCounts(Card);
	return FIntPoint(Counts.ShapeIterations, Counts.SkinPositionIterations);
}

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
