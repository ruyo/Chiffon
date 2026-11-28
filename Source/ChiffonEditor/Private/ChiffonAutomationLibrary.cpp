#include "ChiffonAutomationLibrary.h"
#include "ChiffonCooker.h"
#include "ChiffonCookCache.h"
#include "ChiffonDeformer.h"
#include "ChiffonDeformerInstance.h"
#include "ChiffonSetting.h"
#include "ChiffonSettingEditor.h"
#include "ChiffonDiagnostics.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Animation/AnimationAsset.h"
#include "Animation/Skeleton.h"
#include "Components/SkeletalMeshComponent.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Package.h"
#include "ScopedTransaction.h"
#include "UObject/UnrealType.h"

namespace
{
bool RequireOwnedSwings(UChiffonDeformer* Deformer)
{
	if (!IsValid(Deformer))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("A Chiffon deformer is required."));
		return false;
	}
	TSet<UChiffonSetting*> Seen;
	for (UChiffonSetting* Swing : Deformer->Settings)
	{
		if (!IsValid(Swing) || Swing->GetOuter() != Deformer || Seen.Contains(Swing))
		{
			UKismetSystemLibrary::RaiseScriptError(TEXT("Every swing must be unique and owned by this deformer."));
			return false;
		}
		Seen.Add(Swing);
	}
	return true;
}

bool RequireSwing(UChiffonDeformer* Deformer, UChiffonSetting* Swing)
{
	if (!RequireOwnedSwings(Deformer)) return false;
	if (!IsValid(Swing) || !Deformer->Settings.Contains(Swing))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("The swing must belong to this deformer's current swing list."));
		return false;
	}
	return true;
}

void NotifySwingsChanged(UChiffonDeformer* Deformer)
{
	UChiffonCookLibrary::InvalidateChecks();
	FPropertyChangedEvent Event(FindFProperty<FProperty>(UChiffonDeformer::StaticClass(), GET_MEMBER_NAME_CHECKED(UChiffonDeformer, Settings)));
	Deformer->PostEditChangeProperty(Event);
}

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

UChiffonSetting* UChiffonAutomationLibrary::AddSwing(UChiffonDeformer* Deformer, const FString& Name)
{
	if (!RequireOwnedSwings(Deformer)) return nullptr;
	if (Name.TrimStartAndEnd().IsEmpty())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("A non-empty swing name is required."));
		return nullptr;
	}
	const FScopedTransaction Transaction(NSLOCTEXT("ChiffonAutomation", "AddSwing", "Add Chiffon Swing"));
	Deformer->Modify();
	UChiffonSetting* Swing = NewObject<UChiffonSetting>(Deformer, NAME_None, RF_Transactional);
	Swing->SwingName = Name;
	Deformer->Settings.Add(Swing);
	NotifySwingsChanged(Deformer);
	return Swing;
}

UChiffonSetting* UChiffonAutomationLibrary::DuplicateSwing(UChiffonDeformer* Deformer, UChiffonSetting* Source)
{
	if (!RequireSwing(Deformer, Source)) return nullptr;
	const FScopedTransaction Transaction(NSLOCTEXT("ChiffonAutomation", "DuplicateSwing", "Copy Chiffon Swing"));
	Deformer->Modify();
	UChiffonSetting* Swing = DuplicateObject<UChiffonSetting>(Source, Deformer);
	Swing->ClearFlags(RF_Public | RF_Standalone);
	Swing->SetFlags(RF_Transactional);
	Deformer->Settings.Add(Swing);
	NotifySwingsChanged(Deformer);
	return Swing;
}

void UChiffonAutomationLibrary::ApplySwingOrder(UChiffonDeformer* Deformer, const TArray<UChiffonSetting*>& NewSettings)
{
	TArray<int32> OldToNew;
	for (const UChiffonSetting* Old : Deformer->Settings) OldToNew.Add(NewSettings.IndexOfByKey(Old));
	for (UChiffonSetting* Swing : NewSettings)
	{
		if (!Swing) continue;
		TArray<int32> Groups;
		for (int32 Group : Swing->CollisionGroups)
		{
			if (OldToNew.IsValidIndex(Group) && OldToNew[Group] != INDEX_NONE) Groups.AddUnique(OldToNew[Group]);
		}
		const int32 Target = OldToNew.IsValidIndex(Swing->FollowTarget) ? OldToNew[Swing->FollowTarget] : INDEX_NONE;
		if (Target != Swing->FollowTarget)
		{
			Swing->Modify();
			Swing->FollowTarget = Target;
		}
		if (Groups != Swing->CollisionGroups)
		{
			Swing->Modify();
			Swing->CollisionGroups = MoveTemp(Groups);
		}
	}
	Deformer->Settings.Reset();
	for (UChiffonSetting* Swing : NewSettings) Deformer->Settings.Add(Swing);
}

void UChiffonAutomationLibrary::RemoveSwing(UChiffonDeformer* Deformer, UChiffonSetting* Swing)
{
	if (!RequireSwing(Deformer, Swing)) return;
	const FScopedTransaction Transaction(NSLOCTEXT("ChiffonAutomation", "RemoveSwing", "Remove Chiffon Swing"));
	Deformer->Modify();
	TArray<UChiffonSetting*> Remaining;
	for (UChiffonSetting* Other : Deformer->Settings) if (Other != Swing) Remaining.Add(Other);
	ApplySwingOrder(Deformer, Remaining);
	NotifySwingsChanged(Deformer);
}

void UChiffonAutomationLibrary::MoveSwing(UChiffonDeformer* Deformer, UChiffonSetting* Swing, int32 NewIndex)
{
	if (!RequireSwing(Deformer, Swing)) return;
	if (!Deformer->Settings.IsValidIndex(NewIndex))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("NewIndex must be a valid final position in the swing list."));
		return;
	}
	const int32 OldIndex = Deformer->Settings.IndexOfByKey(Swing);
	if (OldIndex == NewIndex) return;
	const FScopedTransaction Transaction(NSLOCTEXT("ChiffonAutomation", "MoveSwing", "Move Chiffon Swing"));
	Deformer->Modify();
	TArray<UChiffonSetting*> Ordered;
	for (UChiffonSetting* Other : Deformer->Settings) Ordered.Add(Other);
	Ordered.RemoveAt(OldIndex);
	Ordered.Insert(Swing, NewIndex);
	ApplySwingOrder(Deformer, Ordered);
	NotifySwingsChanged(Deformer);
}

FChiffonDiagnostics UChiffonAutomationLibrary::GetDiagnostics(UChiffonDeformer* Deformer, int32 LOD)
{
	if (!RequireOwnedSwings(Deformer)) return {};
	FChiffonCookMesh Mesh, Body;
	FString Error;
	if (!FChiffonCooker::ReadMesh(Deformer->Mesh, LOD, Mesh, Error))
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return {};
	}
	// Copy body inputs into a transient descriptor; reading diagnostics must not sync or dirty real caches.
	UChiffonCookCache* Inputs = NewObject<UChiffonCookCache>();
	Inputs->BodyMesh = Deformer->BodyMesh;
	Inputs->BodyLOD = Deformer->BodyLOD;
	Inputs->BodyToCloth = Deformer->BodyToCloth;
	bool bHasBody = false;
	if (!FChiffonCooker::ReadBody(*Inputs, Body, bHasBody, Error))
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return {};
	}
	TArray<UChiffonSetting*> Settings;
	for (UChiffonSetting* Swing : Deformer->Settings) Settings.Add(Swing);
	FChiffonDiagnostics Result;
	if (!BuildChiffonDiagnostics(Mesh, bHasBody ? &Body : nullptr, Settings, Deformer->WeldTolerance, Result, Error))
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return {};
	}
	return Result;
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
	Editor->SetView(EChiffonMaskView::Model);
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
		Result.Solver = Sample.Solver.ToString();
		Result.CpuSolveMs = Sample.CpuSolveMs;
		Result.Particles = Sample.Particles;
		Result.OriginalParticles = Sample.OriginalParticles;
	}
	return Result;
}
