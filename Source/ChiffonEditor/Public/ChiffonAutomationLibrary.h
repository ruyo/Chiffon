#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "ChiffonAutomationLibrary.generated.h"

class UChiffonDeformer;
class UChiffonSetting;
class UAnimationAsset;

UENUM(BlueprintType)
enum class EChiffonChainGrouping : uint8
{
	ByRegionAndConnectivity,
	ByParentAndMaterial,
	PerChain
};

/** An editable name and a snapshot of a branch selection on the first simulated LOD. */
USTRUCT(BlueprintType)
struct FChiffonBoneChainCandidate
{
	GENERATED_BODY()
	UPROPERTY(BlueprintReadWrite, Category="Chiffon") FString SuggestedName;
	/** Identifies this mesh, deformer, LOD and effective vertex set when the selection is submitted. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") FString SelectionId;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") FName AttachmentParentBone;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") TArray<FName> ChainBones;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") TArray<FName> MaterialSlots;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 ChainCount = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 VertexCount = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") float EstimatedLengthCm = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") EChiffonChainGrouping Grouping = EChiffonChainGrouping::ByRegionAndConnectivity;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") bool bSkipClaimedVertices = true;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 MinChainBones = 2;
};

/** Current input diagnostics before simulation reduction; counts are render vertices, not particles. */
USTRUCT(BlueprintType)
struct FChiffonSwingDiagnostics
{
	GENERATED_BODY()
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") TObjectPtr<UChiffonSetting> Swing;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 Group = INDEX_NONE;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") bool bEnabled = false;
	/** Range selected by this swing alone, even when disabled. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 SelectedVertices = 0;
	/** Selected vertices claimed by earlier enabled swings. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 OverriddenVertices = 0;
	/** Zero for disabled swings. All mask and piece statistics below describe this effective range. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 EffectiveVertices = 0;
	/** Effective Follow vertices attached to a target triangle. Zero for simulation swings. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 BoundFollowVertices = 0;
	/** Effective Follow vertices left on skinning because no target surface matched. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 UnboundFollowVertices = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 PinnedVertices = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 PartialVertices = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 FreeVertices = 0;
	/** Min/max/mean are zero when EffectiveVertices is zero. 0 = pinned, 1 = free. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") float MaskMin = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") float MaskMax = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") float MaskMean = 0;
	/** Connected by distance constraints, including stitches. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 Pieces = 0;
	/** Pieces with no exactly-zero mask; soft tether anchors are not fixed pins. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 UnpinnedPieces = 0;
};

/** Read-only analysis of current selection and masks, independent of saved or stale caches. */
USTRUCT(BlueprintType)
struct FChiffonDiagnostics
{
	GENERATED_BODY()
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 LOD = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") TArray<FChiffonSwingDiagnostics> Swings;
};

/** Counts from one cached simulation LOD. Stale counts describe the previous cook. */
USTRUCT(BlueprintType)
struct FChiffonLODStatistics
{
	GENERATED_BODY()
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 LOD = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") bool bCurrent = false;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 Particles = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 OriginalParticles = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 DistanceConstraints = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 BendConstraints = 0;
	/** Simulation particles by swing order. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") TArray<int32> SwingParticles;
	/** Reason the cache is missing or stale; empty when current. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") FString CacheIssue;
};

/** Asset references for standard property tools, and derived cook statistics. */
USTRUCT(BlueprintType)
struct FChiffonAutomationState
{
	GENERATED_BODY()
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") TObjectPtr<UChiffonDeformer> Deformer;
	/** Owned swing references in priority order; names need not be unique. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") TArray<TObjectPtr<UChiffonSetting>> Swings;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") TArray<FChiffonLODStatistics> LODs;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") bool bUnsaved = false;
};

UENUM(BlueprintType)
enum class EChiffonPreviewMode : uint8
{
	Normal,
	WithCloth,
	SideBySide
};

/** Transient preview configuration. Read, modify and apply; never saved to the asset. */
USTRUCT(BlueprintType)
struct FChiffonPreviewOptions
{
	GENERATED_BODY()
	/** Selected animation, retained while disabled. Null displays the reference pose. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Chiffon") TObjectPtr<UAnimationAsset> Animation;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Chiffon") bool bAnimationEnabled = true;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Chiffon") bool bPlaying = true;
	/** Animation position in seconds; blend spaces use normalized time. Applied only when bSeek is true. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Chiffon", meta=(ClampMin="0")) float Position = 0;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Chiffon", meta=(ClampMin="0.05", ClampMax="1.5")) float Speed = 1;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Chiffon") EChiffonPreviewMode Mode = EChiffonPreviewMode::Normal;
	/** Horizontal camera field of view in degrees. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Chiffon", meta=(ClampMin="5", ClampMax="170")) float FOV = 45;
	/** Preview-only post-process animation toggle. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Chiffon") bool bPostProcessEnabled = true;
	/** Enable asynchronous Chiffon GPU timing; allow warmup before collecting samples. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Chiffon") bool bCollectPerformance = false;
	/** Disable cloth after average GPU time stays at or above 1000 ms for 5 seconds. Resets to true on editor open. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Chiffon") bool bAutoDisableHeavyCloth = true;
	/** Side-to-side translation amplitude in centimeters. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Chiffon", meta=(ClampMin="0", ClampMax="100")) float SwayAmplitude = 0;
	/** Seconds per sway cycle. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Chiffon", meta=(ClampMin="0.2", ClampMax="5")) float SwayPeriod = 1.2f;
};

/** One asynchronous GPU timing window, published at most twice a second. */
USTRUCT(BlueprintType)
struct FChiffonPerformanceSample
{
	GENERATED_BODY()
	/** False until a fresh, finite timing window exists. Never interpret unavailable zeros as measurements. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") bool bAvailable = false;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") bool bSupported = false;
	/** Monotonic process timestamp in seconds. Deduplicate repeated reads of the same window. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") double Timestamp = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") double AgeSeconds = 0;
	/** Chiffon GPU milliseconds for this character, including skinning and output. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") double AverageMs = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") double PeakMs = 0;
	/** Frame count behind AverageMs; use this to weight averages across windows. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 Frames = 0;
	/** Execution path actually measured in this window. Empty when unavailable. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") FString Solver;
	/** Mean CPU solver milliseconds per sampled frame. Zero for GPU solvers. */
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") double CpuSolveMs = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 Particles = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon") int32 OriginalParticles = 0;
};

/** Editor automation shared by Python and optional MCP tools. Does not save assets. */
UCLASS()
class CHIFFONEDITOR_API UChiffonAutomationLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()
public:
	/** Inspect weighted accessory branches on the first simulated LOD. Reads the current effective ranges. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Automation")
	static TArray<FChiffonBoneChainCandidate> DetectBoneChainCandidates(UChiffonDeformer* Deformer,
		EChiffonChainGrouping Grouping = EChiffonChainGrouping::ByRegionAndConnectivity, bool bSkipClaimedVertices = true, int32 MinChainBones = 2);

	/** Create selected candidates with root pins in one undo step and rebuild all simulated LODs. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Automation")
	static TArray<UChiffonSetting*> GenerateSwingsFromBoneChains(UChiffonDeformer* Deformer, const TArray<FChiffonBoneChainCandidate>& Candidates);

	/** Append an owned swing with default motion and an all-free mask. Does not cook or save. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Automation")
	static UChiffonSetting* AddSwing(UChiffonDeformer* Deformer, const FString& Name);
	/** Append an independent copy of a swing in this deformer, including painted layers. Does not cook or save. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Automation")
	static UChiffonSetting* DuplicateSwing(UChiffonDeformer* Deformer, UChiffonSetting* Source);
	/** Remove an owned swing and references to it from collision groups. Undoable; does not save. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Automation")
	static void RemoveSwing(UChiffonDeformer* Deformer, UChiffonSetting* Swing);
	/** NewIndex is the final zero-based position. Keeps collision targets, but changes overlapping range priority. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Automation")
	static void MoveSwing(UChiffonDeformer* Deformer, UChiffonSetting* Swing, int32 NewIndex);
	/** Analyze an existing mesh LOD without modifying settings or caches. Preview topology checks are not full cook validation. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Automation")
	static FChiffonDiagnostics GetDiagnostics(UChiffonDeformer* Deformer, int32 LOD = 0);

	/** Shared editor implementation; caller owns the transaction and change notification. */
	static void ApplySwingOrder(UChiffonDeformer* Deformer, const TArray<UChiffonSetting*>& NewSettings);

	UFUNCTION(BlueprintCallable, Category="Chiffon|Automation")
	static FChiffonAutomationState GetState(UChiffonDeformer* Deformer);
	/** Rebuild stale LODs and refresh active previews/components without rewinding animation. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Automation")
	static FChiffonAutomationState Rebuild(UChiffonDeformer* Deformer);
	UFUNCTION(BlueprintCallable, Category="Chiffon|Automation")
	static FChiffonPreviewOptions GetPreview(UChiffonDeformer* Deformer);
	/** Requires the asset editor to be open. Validates all options before applying any. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Automation")
	static FChiffonPreviewOptions ConfigurePreview(UChiffonDeformer* Deformer, const FChiffonPreviewOptions& Options, bool bSeek = false);
	UFUNCTION(BlueprintCallable, Category="Chiffon|Automation")
	static void ResetCloth(UChiffonDeformer* Deformer);
	/** Requires an open, simulated preview with timing enabled. Nonblocking; no game-thread sleeps. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Automation")
	static FChiffonPerformanceSample GetPerformance(UChiffonDeformer* Deformer);
};
