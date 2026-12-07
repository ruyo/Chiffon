#include "ChiffonEditorTestLibrary.h"
#include "Widgets/SBoxPanel.h"

#include "Animation/AnimationAsset.h"
#include "ChiffonDeformer.h"
#include "ChiffonDeformerInstance.h"
#include "ChiffonSetting.h"
#include "ChiffonSettingEditor.h"
#include "Editor.h"
#include "EditorViewportClient.h"
#include "Components/SkeletalMeshComponent.h"
#include "Editor/EditorPerformanceSettings.h"
#include "Subsystems/AssetEditorSubsystem.h"

namespace
{
FChiffonSettingEditor* FindEditor(UChiffonDeformer* Deformer)
{
	UAssetEditorSubsystem* Editors = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
	IAssetEditorInstance* Instance = Editors && Deformer ? Editors->FindEditorForAsset(Deformer, false) : nullptr;
	return Instance && Instance->GetEditorName() == TEXT("ChiffonEditor") ? static_cast<FChiffonSettingEditor*>(Instance) : nullptr;
}
}

TArray<FVector> UChiffonEditorTestLibrary::SamplePreviewSurface(UChiffonDeformer* Deformer, int32 LOD, const TArray<int32>& Vertices)
{
	FChiffonSettingEditor* Editor = FindEditor(Deformer);
	UChiffonDeformerInstance* Instance = Editor ? Editor->GetPreviewDeformerInstance() : nullptr;
	if (!Instance) return {};
	Instance->SetPreviewGrabPickingEnabled(!Vertices.IsEmpty());
	TArray<FVector3f> Surface;
	if (Vertices.IsEmpty() || !Instance->GetPreviewGrabPositions(LOD, Surface)) return {};
	TArray<FVector> Result;
	Result.Reserve(Vertices.Num());
	for (int32 Vertex : Vertices)
	{
		if (!Surface.IsValidIndex(Vertex)) return {};
		Result.Emplace(Surface[Vertex]);
	}
	return Result;
}

bool UChiffonEditorTestLibrary::MovePreviewPointer(UChiffonDeformer* Deformer, FVector2D Position)
{
	auto* Editor = FindEditor(Deformer);
	if (!Editor || !Editor->PreviewComponent) return false;
	for (FEditorViewportClient* Client : GEditor->GetAllViewportClients())
	{
		if (Client->GetWorld() != Editor->PreviewComponent->GetWorld() || !Client->Viewport) continue;
		const FIntPoint Size = Client->Viewport->GetSizeXY();
		if (Size.X < 1 || Size.Y < 1) return false;
		const int32 X = FMath::RoundToInt(FMath::Clamp(Position.X, 0., 1.) * (Size.X - 1));
		const int32 Y = FMath::RoundToInt(FMath::Clamp(Position.Y, 0., 1.) * (Size.Y - 1));
		Client->MouseMove(Client->Viewport, X, Y);
		Client->GetCursor(Client->Viewport, X, Y);
		return true;
	}
	return false;
}

bool UChiffonEditorTestLibrary::CapturePreview(UChiffonDeformer* Deformer, int32 View, const FString& Path, FString& Info)
{
	FChiffonSettingEditor* Editor = FindEditor(Deformer);
	if (!Editor)
	{
		Info = TEXT("No Chiffon editor is open for this asset");
		return false;
	}
	Editor->SetView(EChiffonMaskView(FMath::Clamp(View, 0, int32(EChiffonMaskView::SkinWeight))));
	return Editor->SavePreviewImage(Path, Info);
}

bool UChiffonEditorTestLibrary::CaptureWindow(UChiffonDeformer* Deformer, const FString& Path)
{
	FChiffonSettingEditor* Editor = FindEditor(Deformer);
	return Editor && Editor->SaveWindowImage(Path);
}

bool UChiffonEditorTestLibrary::ShowTab(UChiffonDeformer* Deformer, const FString& Name)
{
	FChiffonSettingEditor* Editor = FindEditor(Deformer);
	return Editor && Editor->ShowTab(Name);
}

bool UChiffonEditorTestLibrary::ToggleSolverComparison(UChiffonDeformer* Deformer)
{
	auto* Editor = FindEditor(Deformer);
	if (!Editor) return false;
	Editor->ToggleSolverComparison();
	return true;
}

bool UChiffonEditorTestLibrary::SetMotionPreview(UChiffonDeformer* Deformer, int32 Mode, UAnimationAsset* Animation, float SwayAmplitude, float AnimationSpeed)
{
	FChiffonSettingEditor* Editor = FindEditor(Deformer);
	if (!Editor)
	{
		return false;
	}
	Editor->SetMotionPreview(EChiffonClothPreview(FMath::Clamp(Mode, 0, 2)), Animation, SwayAmplitude, AnimationSpeed);
	return true;
}

bool UChiffonEditorTestLibrary::RunMaskAction(UChiffonDeformer* Deformer, const FString& Action, int32 Arg)
{
	FChiffonSettingEditor* Editor = FindEditor(Deformer);
	if (!Editor)
	{
		return false;
	}
	if (Action == TEXT("Template")) { Editor->ApplyTemplate(EChiffonMaskTemplate(FMath::Clamp(Arg, 0, int32(EChiffonMaskTemplate::AllPinned)))); }
	else if (Action == TEXT("PresetOn") || Action == TEXT("PresetOff")) { Editor->SetPresetLayer(EChiffonMaskSource(FMath::Clamp(Arg, 0, int32(EChiffonMaskSource::PieceRoot))), Action == TEXT("PresetOn")); }
	else if (Action == TEXT("FixUnpinned")) { Editor->FixUnpinnedPieces(); }
	else if (Action == TEXT("Neutral")) { Editor->ResetPaintToNeutral(); }
	else if (Action == TEXT("FromPresets")) { Editor->StartPaintFromPresets(); }
	else if (Action == TEXT("AddLayer")) { Editor->AddLayer(EChiffonMaskSource(FMath::Clamp(Arg, 0, int32(EChiffonMaskSource::VertexColor)))); }
	else if (Action == TEXT("SelectLayer")) { Editor->SelectLayer(Arg); }
	else if (Action == TEXT("Solo")) { Editor->ToggleSolo(Arg); }
	else if (Action == TEXT("MoveLayer")) { Editor->MoveLayer(Arg / 100, Arg % 100); }
	else if (Action == TEXT("RemoveLayer")) { Editor->RemoveLayer(Arg); }
	else if (Action == TEXT("Fill")) { Editor->BrushValue = Arg / 100.0f; Editor->FillPaint(); }
	else { return false; }
	return true;
}

bool UChiffonEditorTestLibrary::RunSwingAction(UChiffonDeformer* Deformer, const FString& Action, int32 Arg)
{
	FChiffonSettingEditor* Editor = FindEditor(Deformer);
	if (!Editor)
	{
		return false;
	}
	if (Action == TEXT("Select")) { Editor->SelectSwing(Arg); }
	else if (Action == TEXT("Add")) { Editor->AddSwing(Arg); }
	else if (Action == TEXT("Remove")) { Editor->RemoveSwing(Arg); }
	else if (Action == TEXT("Move")) { Editor->MoveSwing(Arg / 100, Arg % 100); }
	else if (Action == TEXT("Duplicate")) { Editor->DuplicateSwing(Editor->Setting); }
	else if (Action == TEXT("Rebuild")) { Editor->RebuildPreviewCache(); }
	else { return false; }
	return true;
}

FString UChiffonEditorTestLibrary::RunBoneAction(UChiffonDeformer* Deformer, const FString& Action, int32 Arg)
{
	FChiffonSettingEditor* Editor = FindEditor(Deformer);
	if (!Editor || !Editor->Setting)
	{
		return FString();
	}
	bool bClicked = false;
	if (Action == TEXT("PickMode")) { Editor->bPickBones = Arg != 0; Editor->UpdateBoneHighlight(); }
	else if (Action == TEXT("Hover"))
	{
		Editor->bHover = Editor->CookMesh.Vertices.IsValidIndex(Arg);
		Editor->HoverVertex = Editor->bHover ? Arg : INDEX_NONE;
		if (Editor->bHover) { Editor->HoverPoint = FVector(Editor->CookMesh.Vertices[Arg].Position); }
		Editor->UpdateBoneHighlight();
	}
	else if (Action == TEXT("Click")) { bClicked = Editor->IsBonePickEnabled() && Editor->PickHoverBone(false); }
	else if (Action == TEXT("ShiftClick")) { bClicked = Editor->IsBonePickEnabled() && Editor->PickHoverBone(true); }
	else if (Action == TEXT("ShowAll")) { Editor->bShowAllBones = Arg != 0; Editor->RefreshBoneMenu(); }
	else if (Action == TEXT("Menu")) { Editor->RefreshBoneMenu(); }
	else { return FString(); }
	const int32 Bone = Editor->HighlightBone;
	return FString::Printf(TEXT("pick=%d clicked=%d hoverBone=%s listed=%d candidates=%d bones=%d rows=%d selected=%d"),
		Editor->IsBonePickEnabled() ? 1 : 0, bClicked ? 1 : 0,
		Editor->CookMesh.BoneNames.IsValidIndex(Bone) ? *Editor->CookMesh.BoneNames[Bone].ToString() : TEXT("-"),
		Editor->Setting->SelectionBones.Num(), Editor->BoneMenuItems.Num(), Editor->CookMesh.BoneNames.Num(),
		Editor->SelectionBonesBox ? Editor->SelectionBonesBox->NumSlots() : -1, Editor->SelectedCount);
}

void UChiffonEditorTestLibrary::SetBackgroundThrottle(bool bThrottle)
{
	GetMutableDefault<UEditorPerformanceSettings>()->bThrottleCPUWhenNotForeground = bThrottle;
}
