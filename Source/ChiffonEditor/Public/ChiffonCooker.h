#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "ChiffonCookCache.h"
#include "ChiffonSetting.h"
#include "ChiffonCooker.generated.h"

class UChiffonDeformer;
class UPhysicsAsset;

/** Plain input also used by deterministic topology tests. Bone indices are skeleton-global. */
struct FChiffonCookVertex
{
	FVector3f Position = FVector3f::ZeroVector;
	FVector2f UV = FVector2f::ZeroVector;
	FName MaterialSlot;
	FColor Color = FColor::White;
	bool bEnabled = true;
	TArray<TPair<int32, float>> Weights;
};

struct FChiffonCookMesh
{
	TArray<FChiffonCookVertex> Vertices;
	TArray<FIntVector> Triangles;
	TArray<FName> BoneNames;
	TArray<FVector3f> BonePositions;
	/** Parent bone of each bone (INDEX_NONE for the root). May be empty, then every bone counts as a root. */
	TArray<int32> BoneParents;
	bool bHasColors = false;
	USkeletalMesh* Identity = nullptr;
	int32 LOD = 0;
};

/** Per render vertex results of one setting, for the editor preview. */
struct FChiffonMaskPreview
{
	TArray<bool> Selected;
	/** Final pin mask (0 = pinned, 1 = free) after all layers and UV seam merging. */
	TArray<float> Final;
	/** Mask after the non-painted layers only. */
	TArray<float> Preset;
	/** Summed weight of the bones of the first Skin Weight layer, or of Only Vertices Weighted To. Negative = no bones. */
	TArray<float> SkinWeight;
	FString SkinWeightBones;
	/** Simulated vertices of pieces without a pinned vertex (mask 0). */
	TArray<bool> Unpinned;
	int32 Pieces = 0;
	int32 UnpinnedPieces = 0;
};

class CHIFFONEDITOR_API FChiffonCooker
{
public:
	static bool ReadMesh(USkeletalMesh* Mesh, int32 LOD, FChiffonCookMesh& Out, FString& Error);
	/** bPreview tolerates non-manifold/inconsistent topology and skips coloring and validation. */
	static bool Cook(const FChiffonCookMesh& Mesh, const FChiffonCookMesh* Body,
		const TArray<UChiffonSetting*>& Settings, float WeldTolerance, FChiffonCookedData& Out, FString& Error, bool bPreview = false);
	static bool ComputePreview(const FChiffonCookMesh& Mesh, const FChiffonCookMesh* Body, UChiffonSetting* Setting,
		float WeldTolerance, FChiffonMaskPreview& Out, FString& Error);
	/** Reads the body inputs of a cache the same way BuildCache does. Returns false only on read errors. */
	static bool ReadBody(const UChiffonCookCache& Cache, FChiffonCookMesh& Body, bool& bHasBody, FString& Error);
	static bool Validate(const FChiffonCookedData& Data, FString& Error);
	/** True for setting properties that are baked into the cook cache: the Target, Selection and Mask categories, and properties marked CookInput. */
	static bool IsCookInput(const FProperty* Property);
};

UCLASS()
class CHIFFONEDITOR_API UChiffonCookLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()
public:
	/** Creates capsule geometry in an empty asset. Does not assign the asset to the source mesh. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Cook")
	static UPhysicsAsset* GenerateCapsules(const FString& PackageName, USkeletalMesh* Mesh, const TArray<FName>& StartBones, const TArray<FName>& EndBones, const TArray<float>& Radii);
	/** Builds in memory and marks Cache dirty only on success. Save through the normal asset workflow. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Cook")
	static bool BuildCache(UChiffonDeformer* Deformer, UChiffonCookCache* Cache, FString& Error);
	/** Creates a new, empty Chiffon setting, cook cache or deformer asset. Fails if the package already exists. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Cook")
	static UObject* CreateChiffonAsset(const FString& PackageName, UClass* AssetClass);
	/** Saves the preview viewport of the open setting editor of Setting as PNG (View: 0 model, 1 final mask, 2 presets, 3 painted, 4 simulated, 5 skin weight). */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Editor")
	static bool CaptureSettingEditorPreview(UChiffonSetting* Setting, int32 View, const FString& Path, FString& Info);
	/** Sets the motion preview of the open setting editor of Setting (Mode: 0 normal, 1 with cloth, 2 side by side). Animation may be null. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Editor")
	static bool SetSettingEditorMotionPreview(UChiffonSetting* Setting, int32 Mode, class UAnimationAsset* Animation, float SwayAmplitude, float AnimationSpeed = 1.0f);
	/** Runs a mask action of the open setting editor of Setting: Template (Arg = template index), PresetOn / PresetOff (Arg = mask source), Neutral, FromPresets, FixUnpinned. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Editor")
	static bool RunSettingEditorMaskAction(UChiffonSetting* Setting, const FString& Action, int32 Arg);
	/** Applies a built-in preset (by its English name) or a saved preset (by name) with undo. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Tuning")
	static bool ApplyTuningPreset(UChiffonSetting* Setting, const FString& Name);

	/** Saves the current main motion values into the setting's saved presets, replacing one with the same name. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Tuning")
	static bool SaveTuningPreset(UChiffonSetting* Setting, const FString& Name);

	/** Built-in presets with their display names. Max Swing Distance is kept (it depends on the garment size). */
	static const TArray<TPair<FText, FChiffonTuningPreset>>& GetBuiltInTuningPresets();
	static void ApplyTuningPreset(UChiffonSetting& Setting, const FChiffonTuningPreset& Preset);
	/** Name of the built-in or saved preset whose values equal the setting's, or empty. */
	static FText FindMatchingTuningPreset(const UChiffonSetting& Setting);

	/** Rebuilds the out-of-date cook caches of characters in the editor level that use Setting, and refreshes them. Returns a status message. */
	static FText RebuildCachesInOpenLevel(UChiffonSetting* Setting);
	/** Rebuilds Cache with the first deformer asset that lists it. Returns a status message; bOutSuccess tells whether it was built. */
	static FText RebuildCacheWithItsDeformer(UChiffonCookCache* Cache, bool& bOutSuccess);
	/** First loaded deformer asset that lists Cache, or null. */
	static UChiffonDeformer* FindDeformerForCache(const UChiffonCookCache* Cache);

	UFUNCTION(BlueprintCallable, Category="Chiffon|Cook")
	static bool IsCacheCurrent(UChiffonDeformer* Deformer, UChiffonCookCache* Cache, FString& Error);
};
