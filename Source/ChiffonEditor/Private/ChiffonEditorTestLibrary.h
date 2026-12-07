#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "ChiffonEditorTestLibrary.generated.h"

class UAnimationAsset;
class UChiffonDeformer;

/** Hooks for the automated editor checks (Python). Not part of the plugin's API. */
UCLASS()
class UChiffonEditorTestLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()
public:
	/** Saves the preview viewport of the open editor of Deformer as PNG (View: 0 model, 1 final mask, 2 presets, 3 painted, 4 simulated, 5 skin weight). */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Test")
	static bool CapturePreview(UChiffonDeformer* Deformer, int32 View, const FString& Path, FString& Info);
	/** Returns the latest completed GPU surface sample in component space. Poll until ready; pass no vertices to release the readback. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Test")
	static TArray<FVector> SamplePreviewSurface(UChiffonDeformer* Deformer, int32 LOD, const TArray<int32>& Vertices);
	/** Dispatches a passive mouse move and cursor query in the preview at normalized viewport coordinates. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Test")
	static bool MovePreviewPointer(UChiffonDeformer* Deformer, FVector2D Position);
	/** Saves the whole window of the open editor of Deformer as PNG. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Test")
	static bool CaptureWindow(UChiffonDeformer* Deformer, const FString& Path);
	/** Shows a step of the open editor of Deformer: Range, Pin, Motion or Collision. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Test")
	static bool ShowTab(UChiffonDeformer* Deformer, const FString& Name);
	UFUNCTION(BlueprintCallable, Category="Chiffon|Test")
	static bool ToggleSolverComparison(UChiffonDeformer* Deformer);
	/** Sets the motion preview (Mode: 0 normal, 1 with cloth, 2 side by side). Animation may be null. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Test")
	static bool SetMotionPreview(UChiffonDeformer* Deformer, int32 Mode, UAnimationAsset* Animation, float SwayAmplitude, float AnimationSpeed = 1.0f);
	/** Runs a swing action: Select (Arg = index), Add (Arg = template index, -1 = empty), Remove (Arg = index), Move (Arg = from * 100 + insert before), Duplicate. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Test")
	static bool RunSwingAction(UChiffonDeformer* Deformer, const FString& Action, int32 Arg);
	/** Runs a mask action on the selected swing: Template (Arg = template index), PresetOn / PresetOff (Arg = mask source), Neutral, FromPresets, FixUnpinned, AddLayer (Arg = mask source), SelectLayer / Solo / RemoveLayer (Arg = layer index), MoveLayer (Arg = from * 100 + insert before), Fill (Arg = value * 100). */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Test")
	static bool RunMaskAction(UChiffonDeformer* Deformer, const FString& Action, int32 Arg);
	/** Bone picking of the selected swing: PickMode (Arg = 0 / 1), Hover (Arg = vertex under the mouse, -1 = none), Click / ShiftClick (on the hovered vertex), ShowAll (Arg = 0 / 1), Menu (fills the bone list). Returns the state as text, empty on failure. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Test")
	static FString RunBoneAction(UChiffonDeformer* Deformer, const FString& Action, int32 Arg);
	/** Lets the editor keep its full frame rate while its window is in the background, for this run only (not saved). */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Test")
	static void SetBackgroundThrottle(bool bThrottle);
};
