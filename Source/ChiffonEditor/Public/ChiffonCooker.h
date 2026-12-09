#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "ChiffonCookCache.h"
#include "ChiffonSetting.h"
#include "ChiffonCooker.generated.h"

class UChiffonDeformer;
class UChiffonMotionPreset;
class UPhysicsAsset;

/** Plain input also used by deterministic topology tests. Bone indices are skeleton-global. */
struct FChiffonCookVertex
{
	FVector3f Position = FVector3f::ZeroVector;
	FVector3f Normal = FVector3f::ZeroVector;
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
	const UChiffonSetting* FollowCard = nullptr;
	TArray<FChiffonFollowBinding> FollowBindings;
	/** Final pin mask (0 = pinned, 1 = free) after all layers and UV seam merging. */
	TArray<float> Final;
	/** Mask after the non-painted layers only. */
	TArray<float> Preset;
	/** Summed weight of the bones of the first Skin Weight layer, or of Only Vertices Weighted To. Negative = no bones. */
	TArray<float> SkinWeight;
	FString SkinWeightBones;
	/** Value of the solo layer alone (empty when none was asked for). */
	TArray<float> Solo;
	/** Painted vertices that found no vertex of the current mesh nearby (see FChiffonCooker::ResolvePaint). */
	int32 UnmatchedPaint = 0;
	/** Simulated vertices of pieces without a pinned vertex (mask 0). */
	TArray<bool> Unpinned;
	int32 Pieces = 0;
	int32 UnpinnedPieces = 0;
};

class CHIFFONEDITOR_API FChiffonCooker
{
public:
	/** Topology-safe seam map, shared by the cooker and paint/normal preview. */
	static bool BuildWeldMap(const FChiffonCookMesh& Mesh, float Tolerance, TArray<int32>& Roots, FString& Error);
	static bool ReadMesh(USkeletalMesh* Mesh, int32 LOD, FChiffonCookMesh& Out, FString& Error);
	/** bPreview tolerates non-manifold/inconsistent topology and skips coloring and validation. */
	static bool Cook(const FChiffonCookMesh& Mesh, const FChiffonCookMesh* Body,
		const TArray<UChiffonSetting*>& Settings, float WeldTolerance, FChiffonCookedData& Out, FString& Error, bool bPreview = false, FChiffonMaskPreview* Preview = nullptr,
		bool bIncludeDisabledInPreview = true);
	/** SoloLayer: index of a mask layer whose own value (before combining) is returned in Out.Solo, or INDEX_NONE. */
	static bool ComputePreview(const FChiffonCookMesh& Mesh, const FChiffonCookMesh* Body, UChiffonSetting* Setting,
		float WeldTolerance, FChiffonMaskPreview& Out, FString& Error, int32 SoloLayer = INDEX_NONE,
		TConstArrayView<TObjectPtr<UChiffonSetting>> OrderedSettings = {});
	/** Reads the body inputs of a cache the same way BuildCache does. Returns false only on read errors. */
	static bool ReadBody(const UChiffonCookCache& Cache, FChiffonCookMesh& Body, bool& bHasBody, FString& Error);
	static bool Validate(const FChiffonCookedData& Data, FString& Error);
	/**
	 * Painted values of a layer for the vertices of Mesh. Values painted on another version of the mesh move to the nearest
	 * vertex (within MaxDistance cm); OutUnmatched counts the vertices that found none and got the value 1 (free).
	 * Returns false when the layer is not painted.
	 */
	static bool ResolvePaint(const FChiffonCookMesh& Mesh, const FChiffonMaskLayer& Layer, TArray<float>& Out, int32& OutUnmatched, float MaxDistance = 1.0f);
	/** Fills the painted values of Layer from one vertex color channel of Mesh. */
	static void ImportPaintFromColors(const FChiffonCookMesh& Mesh, EChiffonColorChannel Channel, FChiffonMaskLayer& Layer);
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
	/** Builds one cache in memory and marks it dirty only on success. Prefer BuildDeformer. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Cook")
	static bool BuildCache(UChiffonDeformer* Deformer, UChiffonCookCache* Cache, FString& Error);
	/** Makes the deformer's cooked data match its mesh, LODs and swings. bOnlyIfStale skips LODs that are up to date. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Cook")
	static bool BuildDeformer(UChiffonDeformer* Deformer, bool bOnlyIfStale, FString& Error);
	/** One-time conversion of a deformer made before swings and cooked data moved into the asset: copies its setting assets in, imports painted vertex colors, cooks. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Cook")
	static bool ConvertLegacyDeformer(UChiffonDeformer* Deformer, FString& Report);
	/** The deformer's own cache for one LOD of its mesh, or null. */
	static UChiffonCookCache* FindCache(const UChiffonDeformer* Deformer, int32 LOD);
	/** Creates and removes cache objects so that there is one per simulated LOD, and copies the build inputs into them. */
	static void SyncCaches(UChiffonDeformer* Deformer);
	/** Target of UChiffonDeformer::OnCookCaches: rebuilds what is out of date while a game is packaged. Returns what is wrong (empty = fine). */
	static FString CookDeformer(UChiffonDeformer* Deformer);
	/** Target of UChiffonDeformer::OnCheckCaches: what is wrong with the cooked data (empty = fine); bBuild rebuilds what is out of date first. */
	static FString CheckDeformer(UChiffonDeformer* Deformer, bool bBuild);
	/** Forget which deformers were checked; call after any edit of a mesh, a swing or a deformer. */
	static void InvalidateChecks();
	/** Re-registers the components that run Deformer, so their simulation reads the new cooked data. */
	static void RefreshComponents(const UChiffonDeformer* Deformer, const UObject* Except = nullptr, const UObject* AlsoExcept = nullptr);
	/** Creates a new, empty Chiffon deformer or motion preset asset. Fails if the package already exists. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Cook")
	static UObject* CreateChiffonAsset(const FString& PackageName, UClass* AssetClass);
	/** Applies a built-in preset (by its English name) or a loaded preset asset (by name) with undo. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Tuning")
	static bool ApplyTuningPreset(UChiffonSetting* Setting, const FString& Name);

	/** Saves the current main motion values as a motion preset asset next to the character's asset (MP_<Name>), replacing one with the same name. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Tuning")
	static UChiffonMotionPreset* SaveTuningPreset(UChiffonSetting* Setting, const FString& Name);

	/** Built-in presets with their display names. Max Swing Distance is kept (it depends on the garment size). */
	static const TArray<TPair<FText, FChiffonTuningPreset>>& GetBuiltInTuningPresets();
	static void ApplyTuningPreset(UChiffonSetting& Setting, const FChiffonTuningPreset& Preset);
	/** Saved assets with mode-specific values are offered only for that mode. Older shared presets work for both. */
	static bool CanUsePresetAsset(const UChiffonSetting& Setting, const FChiffonTuningPreset& Preset);
	static FChiffonTuningPreset CaptureTuningPreset(const UChiffonSetting& Setting);
	/** Name of the built-in preset or loaded preset asset whose values equal the setting's, or empty. */
	static FText FindMatchingTuningPreset(const UChiffonSetting& Setting);

	UFUNCTION(BlueprintCallable, Category="Chiffon|Cook")
	static bool IsCacheCurrent(UChiffonDeformer* Deformer, UChiffonCookCache* Cache, FString& Error);
};
