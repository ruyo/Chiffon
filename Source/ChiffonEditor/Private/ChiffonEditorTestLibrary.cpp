#include "ChiffonEditorTestLibrary.h"

#include "Animation/AnimationAsset.h"
#include "ChiffonDeformer.h"
#include "ChiffonSetting.h"
#include "ChiffonSettingEditor.h"
#include "Editor.h"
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

void UChiffonEditorTestLibrary::SetBackgroundThrottle(bool bThrottle)
{
	GetMutableDefault<UEditorPerformanceSettings>()->bThrottleCPUWhenNotForeground = bThrottle;
}
