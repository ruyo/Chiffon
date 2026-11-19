#include "ChiffonAutomationLibrary.h"
#include "ChiffonCooker.h"
#include "ChiffonCookCache.h"
#include "ChiffonDeformer.h"
#include "ChiffonDeformerInstance.h"
#include "ChiffonSetting.h"
#include "ChiffonSettingEditor.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Animation/AnimationAsset.h"
#include "Animation/Skeleton.h"
#include "Components/SkeletalMeshComponent.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Package.h"

namespace
{
FChiffonSettingEditor* FindEditor(UChiffonDeformer* Deformer)
{
	UAssetEditorSubsystem* Editors = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
	IAssetEditorInstance* Instance = Editors && IsValid(Deformer) ? Editors->FindEditorForAsset(Deformer, false) : nullptr;
	return Instance && Instance->GetEditorName() == TEXT("ChiffonEditor") ? static_cast<FChiffonSettingEditor*>(Instance) : nullptr;
}

FChiffonSettingEditor* RequireEditor(UChiffonDeformer* Deformer)
{
	FChiffonSettingEditor* Editor = FindEditor(Deformer);
	if (!Editor) UKismetSystemLibrary::RaiseScriptError(TEXT("Open this deformer in the Chiffon asset editor first."));
	return Editor;
}
}

FChiffonAutomationState UChiffonAutomationLibrary::GetState(UChiffonDeformer* Deformer)
{
	FChiffonAutomationState Result;
	if (!IsValid(Deformer))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("A Chiffon deformer is required."));
		return Result;
	}
	Result.Deformer = Deformer;
	Result.Swings = Deformer->Settings;
	Result.bUnsaved = Deformer->GetOutermost()->IsDirty();
	TArray<int32> LODs;
	for (int32 LOD : Deformer->LODs) if (LOD >= 0) LODs.AddUnique(LOD);
	if (LODs.IsEmpty()) LODs.Add(0);
	for (int32 LOD : LODs)
	{
		FChiffonLODStatistics& Stats = Result.LODs.AddDefaulted_GetRef();
		Stats.LOD = LOD;
		UChiffonCookCache* Cache = UChiffonCookLibrary::FindCache(Deformer, LOD);
		if (!Cache) { Stats.CacheIssue = TEXT("No cooked data for this LOD."); continue; }
		Stats.bCurrent = UChiffonCookLibrary::IsCacheCurrent(Deformer, Cache, Stats.CacheIssue);
		Stats.Particles = Cache->Data.Particles.Num();
		Stats.OriginalParticles = FMath::Max(Stats.Particles, Cache->Data.OriginalParticleCount);
		Stats.DistanceConstraints = Cache->Data.Distances.Num();
		Stats.BendConstraints = Cache->Data.Bends.Num();
		Stats.SwingParticles = Cache->Data.GroupParticleCounts;
	}
	return Result;
}

FChiffonAutomationState UChiffonAutomationLibrary::Rebuild(UChiffonDeformer* Deformer)
{
	if (!IsValid(Deformer) || !Deformer->Mesh || Deformer->Settings.IsEmpty())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Rebuild requires a deformer with a mesh and at least one swing."));
		return {};
	}
	const FChiffonAutomationState Before = GetState(Deformer);
	if (!Before.LODs.ContainsByPredicate([](const FChiffonLODStatistics& LOD) { return !LOD.bCurrent; })) return Before;
	UChiffonCookLibrary::InvalidateChecks();
	FString Error;
	if (!UChiffonCookLibrary::BuildDeformer(Deformer, true, Error))
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return {};
	}
	if (FChiffonSettingEditor* Editor = FindEditor(Deformer))
	{
		Editor->RebuildPreviewCache();
	}
	else UChiffonCookLibrary::RefreshComponents(Deformer);
	return GetState(Deformer);
}

FChiffonPreviewOptions UChiffonAutomationLibrary::GetPreview(UChiffonDeformer* Deformer)
{
	FChiffonPreviewOptions Result;
	FChiffonSettingEditor* Editor = RequireEditor(Deformer);
	if (!Editor) return Result;
	Result.Animation = Editor->PreviewAnimation;
	Result.bAnimationEnabled = !Editor->bReferencePose;
	Result.bPlaying = Editor->bAnimationPlaying;
	Result.Position = Editor->GetAnimationPosition();
	Result.Speed = Editor->AnimationSpeed;
	Result.Mode = EChiffonPreviewMode(Editor->ClothPreview);
	Result.FOV = Editor->GetPreviewFOV();
	Result.bPostProcessEnabled = Editor->PreviewComponent && !Editor->PreviewComponent->GetDisablePostProcessBlueprint();
	Result.bCollectPerformance = Editor->bShowPerformance;
	Result.bAutoDisableHeavyCloth = Editor->bAutoDisableHeavyCloth;
	Result.SwayAmplitude = Editor->SwayAmplitude;
	Result.SwayPeriod = Editor->SwayPeriod;
	return Result;
}

FChiffonPreviewOptions UChiffonAutomationLibrary::ConfigurePreview(UChiffonDeformer* Deformer, const FChiffonPreviewOptions& Options, bool bSeek)
{
	FChiffonSettingEditor* Editor = RequireEditor(Deformer);
	if (!Editor) return {};
	if (!Editor->PreviewComponent || !Editor->CompareComponent || !Editor->Mesh)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("The preview has no mesh."));
		return {};
	}
	if (!FMath::IsFinite(Options.Position) || Options.Position < 0 ||
		!FMath::IsFinite(Options.Speed) || Options.Speed < 0.05f || Options.Speed > 3 ||
		!FMath::IsFinite(Options.FOV) || Options.FOV < 5 || Options.FOV > 170 ||
		!FMath::IsFinite(Options.SwayAmplitude) || Options.SwayAmplitude < 0 || Options.SwayAmplitude > 100 ||
		!FMath::IsFinite(Options.SwayPeriod) || Options.SwayPeriod < 0.2f || Options.SwayPeriod > 5 ||
		uint8(Options.Mode) > uint8(EChiffonPreviewMode::SideBySide))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Preview options contain a non-finite or out-of-range value."));
		return {};
	}
	if (Options.Animation && (!Editor->Mesh->GetSkeleton() || !Editor->Mesh->GetSkeleton()->IsCompatibleForEditor(Options.Animation->GetSkeleton())))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("The animation skeleton is incompatible with the preview mesh."));
		return {};
	}
	if (Options.Mode != EChiffonPreviewMode::Normal)
	{
		FString Error;
		if (!Editor->Cache || !UChiffonCookLibrary::IsCacheCurrent(Deformer, Editor->Cache, Error))
		{
			UKismetSystemLibrary::RaiseScriptError(TEXT("Rebuild the current simulation LOD before enabling cloth preview."));
			return {};
		}
	}
	Editor->PreviewAnimation = Options.Animation;
	Editor->bReferencePose = !Options.bAnimationEnabled;
	Editor->bAnimationPlaying = Options.bPlaying;
	Editor->AnimationSpeed = Options.Speed;
	Editor->ClothPreview = EChiffonClothPreview(Options.Mode);
	if (Options.Mode != EChiffonPreviewMode::SideBySide) Editor->bClothInNormalView = Options.Mode == EChiffonPreviewMode::WithCloth;
	Editor->SwayAmplitude = Options.SwayAmplitude;
	Editor->SwayPeriod = Options.SwayPeriod;
	Editor->bShowPerformance = Options.bCollectPerformance;
	Editor->bAutoDisableHeavyCloth = Options.bAutoDisableHeavyCloth;
	if (!Options.bCollectPerformance) Editor->PerformanceHistory.Reset();
	Editor->PreviewComponent->SetDisablePostProcessBlueprint(!Options.bPostProcessEnabled);
	Editor->CompareComponent->SetDisablePostProcessBlueprint(!Options.bPostProcessEnabled);
	Editor->UpdateMotionPreview();
	if (UAnimSingleNodeInstance* Single = bSeek ? Editor->PreviewComponent->GetSingleNodeInstance() : nullptr)
	{
		Single->SetPosition(FMath::Clamp(Options.Position, 0.f, Single->GetLength()), false);
	}
	Editor->SetPreviewFOV(Options.FOV);
	Editor->RedrawPreview();
	return GetPreview(Deformer);
}

void UChiffonAutomationLibrary::ResetCloth(UChiffonDeformer* Deformer)
{
	FChiffonSettingEditor* Editor = RequireEditor(Deformer);
	if (!Editor) return;
	if (Editor->DeformerState != 1)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Enable cloth preview before resetting it."));
		return;
	}
	Editor->ResetCloth();
}

FChiffonPerformanceSample UChiffonAutomationLibrary::GetPerformance(UChiffonDeformer* Deformer)
{
	FChiffonPerformanceSample Result;
	FChiffonSettingEditor* Editor = RequireEditor(Deformer);
	if (!Editor) return Result;
	UChiffonDeformerInstance* Instance = Editor->GetPreviewDeformerInstance();
	if (!Editor->bShowPerformance || Editor->ClothPreview == EChiffonClothPreview::Off || !Instance)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Enable cloth preview and GPU timing before sampling performance."));
		return Result;
	}
	const FChiffonPreviewPerformance Sample = Instance->GetPreviewPerformance();
	Result.bSupported = Sample.bSupported;
	Result.Timestamp = Sample.UpdatedAt;
	Result.AgeSeconds = FPlatformTime::Seconds() - Sample.UpdatedAt;
	Result.bAvailable = Sample.bSupported && Sample.Samples > 0 && Result.AgeSeconds >= 0 && Result.AgeSeconds <= 2 &&
		FMath::IsFinite(Sample.AverageMs) && FMath::IsFinite(Sample.PeakMs) && Sample.AverageMs >= 0 && Sample.PeakMs >= Sample.AverageMs;
	if (Result.bAvailable)
	{
		Result.AverageMs = Sample.AverageMs;
		Result.PeakMs = Sample.PeakMs;
		Result.Frames = Sample.Samples;
		Result.Particles = Sample.Particles;
		Result.OriginalParticles = Sample.OriginalParticles;
	}
	return Result;
}
