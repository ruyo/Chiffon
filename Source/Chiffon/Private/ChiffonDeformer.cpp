#include "ChiffonDeformer.h"
#include "ChiffonDeformerInstance.h"
#include "ChiffonSetting.h"
#include "Serialization/CustomVersion.h"
#include "Components/SkinnedMeshComponent.h"
#include "ChiffonCookCache.h"
#include "Engine/SkeletalMesh.h"
#if WITH_EDITOR
#include "Cooker/CookDependency.h"
#include "Cooker/CookDependencyContext.h"
#include "Cooker/CookEvents.h"
#include "Misc/DataValidation.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogChiffonDeformer, Log, All);

#if WITH_EDITOR
UChiffonDeformer::FOnCheckCaches UChiffonDeformer::OnCheckCaches;
UChiffonDeformer::FOnCookCaches UChiffonDeformer::OnCookCaches;

namespace
{
void HashChiffonCacheFormat(FCbFieldViewIterator Args, UE::Cook::FCookDependencyContext& Context)
{
	const int32 Version = UChiffonCookCache::CurrentFormatVersion;
	Context.Update(&Version, sizeof(Version));
}
UE_COOK_DEPENDENCY_FUNCTION(ChiffonCacheFormat, HashChiffonCacheFormat);
}

void UChiffonDeformer::BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform)
{
	Super::BeginCacheForCookedPlatformData(TargetPlatform);
	if (HasAnyFlags(RF_ClassDefaultObject))
	{
		return;
	}
	// Packaged games cannot build caches: one from an older plugin or mesh would leave the cloth rigid.
	const FString Problem = OnCookCaches.IsBound() ? OnCookCaches.Execute(this) : FString(TEXT("The ChiffonEditor module is not loaded."));
	if (!Problem.IsEmpty())
	{
		UE_LOG(LogChiffonDeformer, Error, TEXT("%s: the cloth cannot be packaged. %s"), *GetPathName(), *Problem);
	}
}

void UChiffonDeformer::OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext)
{
	Super::OnCookEvent(CookEvent, CookContext);
	if (CookEvent != UE::Cook::ECookEvent::PlatformCookDependencies || !CookContext.IsCooking() || HasAnyFlags(RF_ClassDefaultObject))
	{
		return;
	}
	// Incremental cooks skip this package unless one of the inputs of the cache changed.
	CookContext.AddSaveBuildDependency(UE::Cook::FCookDependency::Function(UE_COOK_DEPENDENCY_FUNCTION_CALL(ChiffonCacheFormat), FCbFieldIterator()));
	for (const USkeletalMesh* Input : { Mesh.Get(), BodyMesh.Get() })
	{
		if (Input)
		{
			CookContext.AddSaveBuildDependency(UE::Cook::FCookDependency::TransitiveBuild(Input->GetPackage()->GetFName()));
		}
	}
}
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
		FMath::Clamp(Card.SkinPositionIterations >= 0 ? Card.SkinPositionIterations : SkinPositionIterations, 0, 32),
		FMath::Clamp(Card.LocalVolumeIterations >= 0 ? Card.LocalVolumeIterations : LocalVolumeIterations, 0, 32)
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
