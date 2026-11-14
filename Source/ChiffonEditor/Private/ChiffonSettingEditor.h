#pragma once

#include "CoreMinimal.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "UObject/GCObject.h"
#include "ChiffonCooker.h"
#include "ChiffonSetting.h"

class FAdvancedPreviewScene;
class IDetailsView;
class SChiffonSettingViewport;
class UChiffonCookCache;
class UChiffonMaskPaintBuffer;
class UChiffonSetting;
class USkeletalMesh;
class USkeletalMeshComponent;
class UProceduralMeshComponent;
class UMaterial;
class UAnimationAsset;
class UChiffonDeformer;
class FPrimitiveDrawInterface;
class FCanvas;

enum class EChiffonMaskView : uint8
{
	Model,
	FinalMask,
	PresetMask,
	Painted,
	Selection,
	SkinWeight
};

/** What the preview shows for the cloth: plain skinning, the simulation, or both side by side. */
enum class EChiffonClothPreview : uint8
{
	Off,
	Simulated,
	SideBySide
};

/** One-click starting points that replace the non-painted mask layers. */
enum class EChiffonMaskTemplate : uint8
{
	Skirt,
	LongCloth,
	FreeEdges,
	StayNearBody,
	AllFree,
	AllPinned
};

enum class EChiffonBrushMode : uint8
{
	Paint,
	Smooth
};

/** Asset editor of UChiffonSetting: preview of the target mesh, mask views and painting into a vertex color channel. */
class FChiffonSettingEditor : public FAssetEditorToolkit, public FGCObject
{
public:
	virtual ~FChiffonSettingEditor() override;

	void Init(EToolkitMode::Type Mode, const TSharedPtr<IToolkitHost>& InToolkitHost, UChiffonSetting* InSetting);

	// FAssetEditorToolkit
	virtual FName GetToolkitFName() const override;
	virtual FText GetBaseToolkitName() const override;
	virtual FString GetWorldCentricTabPrefix() const override;
	virtual FLinearColor GetWorldCentricTabColorScale() const override;
	virtual void RegisterTabSpawners(const TSharedRef<FTabManager>& InTabManager) override;
	virtual void UnregisterTabSpawners(const TSharedRef<FTabManager>& InTabManager) override;
	virtual void OnClose() override;

	// FGCObject
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override { return TEXT("FChiffonSettingEditor"); }

	// Viewport interface
	void DrawOverlay(FPrimitiveDrawInterface* PDI);
	void DrawHud(FCanvas& Canvas) const;
	void UpdateHover(const FVector& Origin, const FVector& Direction);
	void ClearHover();
	bool IsPaintEnabled() const;
	bool BeginStroke(bool bInvert);
	void ContinueStroke();
	void EndStroke();
	bool IsStroking() const { return bStroking; }
	void ScaleBrush(float Factor);
	/** Diagnostics for automated checks: saves the preview viewport as PNG and describes the editor state. */
	bool SavePreviewImage(const FString& Path, FString& OutInfo);
	void SetView(EChiffonMaskView NewView);
	/** Diagnostics and buttons: mask templates, preset layers and paint resets. */
	void ApplyTemplate(EChiffonMaskTemplate Template);
	void SetPresetLayer(EChiffonMaskSource Source, bool bEnabled);
	FReply ResetPaintToNeutral();
	FReply StartPaintFromPresets();
	/** Adds (or fully enables) a Distance From Piece Root layer so that every piece has a pinned vertex. */
	FReply FixUnpinnedPieces();
	/** Diagnostics: sets the cloth preview mode, animation (may be null) and sway amplitude. */
	void SetMotionPreview(EChiffonClothPreview NewMode, UAnimationAsset* NewAnimation, float NewSwayAmplitude, float NewAnimationSpeed = 1.0f);
	/** Called by the viewport before the preview world ticks. */
	void TickPreview(float DeltaSeconds);
	/** True when the preview is posed or simulated, so the reference-pose mask overlay is hidden. */
	bool IsMotionPreview() const;

private:
	void ReleaseEditorHooks();
	void ResolveTarget();
	void LoadMesh();
	void RefreshMask();
	void RebuildOverlayColors();
	void ApplyDab(const FVector3f& Center);
	void SyncPaintToCookMesh();
	void LoadPaintFromOriginal();
	int32 FindPaintLayer() const;
	void OnObjectPropertyChanged(UObject* Object, struct FPropertyChangedEvent& Event);
	void OnPaintUndoRedo();
	void UpdateMotionPreview();
	void RedrawPreview();
	FVector GetScreenRight() const;
	void RestartSimulation();
	void PlaceComponents();
	FReply TogglePlay();
	FReply RestartMotion();
	FText GetMotionText() const;

	// Commands
	FReply AddPaintLayer();
	int32 FindLayer(EChiffonMaskSource Source) const;
	/** Deformer whose setting list rebuilds the preview cache: an asset using this setting and cache, else the cache's own settings. */
	UChiffonDeformer* FindBuildDeformer() const;
	void ScheduleCacheRebuild();
	void RebuildPreviewCache();
	void CheckCacheOnOpen();
	FReply RebuildCacheNow();
	/** Sets the painted values to their no-effect value; a Replace layer becomes Multiply. bAlways = false only acts on Replace layers. */
	bool NeutralizePaint(bool bAlways);
	FChiffonMaskLayer MakeDefaultLayer(EChiffonMaskSource Source) const;
	/** Reference-pose height range of the simulated vertices (whole mesh when nothing is selected). */
	void GetSelectionHeight(float& OutTop, float& OutBottom) const;
	void NotifySettingEdited();
	TSharedRef<SWidget> BuildPresetRow(EChiffonMaskSource Source, const FText& Label, const FText& ToolTip);
	TSharedRef<SWidget> BuildTemplateMenu();
	FReply FillPaint();
	FReply RevertPaint();
	FReply ApplyPaintToMesh();
	void RebuildCachesUsingSetting(FString& OutReport);

	TSharedRef<SDockTab> SpawnViewportTab(const FSpawnTabArgs& Args);
	TSharedRef<SDockTab> SpawnDetailsTab(const FSpawnTabArgs& Args);
	TSharedRef<SDockTab> SpawnMaskTab(const FSpawnTabArgs& Args);
	TSharedRef<SDockTab> SpawnMotionTab(const FSpawnTabArgs& Args);
	TSharedRef<SDockTab> SpawnPaintTab(const FSpawnTabArgs& Args);
	/** Right-hand tabs: mask views and presets, motion preview and caches, painting. */
	TSharedRef<SWidget> BuildMaskPanel();
	TSharedRef<SWidget> BuildMotionPanel();
	TSharedRef<SWidget> BuildPaintPanel();
	/** Pinned At / Free At (or the weight range) of the preset layer of Source, shown under its preset row. */
	TSharedRef<SWidget> BuildRangeRow(EChiffonMaskSource Source);
	/** Root mode of the Distance From Piece Root layer. */
	TSharedRef<SWidget> BuildPieceRootRow();
	FText GetTargetText() const;
	FText GetStatusText() const { return Status; }
	FText GetLegendText() const;

	TObjectPtr<UChiffonSetting> Setting = nullptr;
	TObjectPtr<USkeletalMesh> Mesh = nullptr;
	TObjectPtr<UChiffonCookCache> Cache = nullptr;
	TObjectPtr<USkeletalMeshComponent> PreviewComponent = nullptr;
	/** Copy of the reference-pose mesh, colored per vertex by the current view. */
	TObjectPtr<UProceduralMeshComponent> OverlayComponent = nullptr;
	/** Lit, two-sided material using the vertex color as base color, so the overlay is exposed and shaded like the model. */
	TObjectPtr<UMaterial> OverlayMaterial = nullptr;
	TObjectPtr<UChiffonMaskPaintBuffer> Paint = nullptr;
	/** Transient deformer running the cache's settings on PreviewComponent. */
	TObjectPtr<UChiffonDeformer> PreviewDeformer = nullptr;
	/** Plain-skinned copy shown beside the simulated one; follows PreviewComponent's pose. */
	TObjectPtr<USkeletalMeshComponent> CompareComponent = nullptr;
	TObjectPtr<UAnimationAsset> PreviewAnimation = nullptr;
	int32 LOD = 0;
	bool bAutoTarget = false;

	TSharedPtr<FAdvancedPreviewScene> PreviewScene;
	TSharedPtr<SChiffonSettingViewport> Viewport;
	TSharedPtr<IDetailsView> DetailsView;

	FChiffonCookMesh CookMesh;
	FChiffonCookMesh Body;
	bool bHasBody = false;
	bool bMeshValid = false;
	float WeldTolerance = 0;
	FChiffonMaskPreview Preview;
	bool bPreviewValid = false;
	FText Status;

	/** Representative vertex of each exact-position weld group, and the group members. */
	TArray<int32> WeldRoot;
	TMap<int32, TArray<int32>> WeldMembers;
	TArray<TArray<int32>> Neighbors;
	TArray<FVector3f> Normals;
	/** Vertex colors of the mesh as loaded (or last applied); painting replaces one channel. */
	TArray<FColor> OriginalColors;
	EChiffonColorChannel PaintChannel = EChiffonColorChannel::Red;
	bool bApplying = false;
	TArray<FVector> OverlayPositions;
	TArray<FVector> OverlayNormals;
	TArray<FLinearColor> OverlayColors;
	bool bOverlayCreated = false;

	EChiffonMaskView View = EChiffonMaskView::FinalMask;
	EChiffonBrushMode BrushMode = EChiffonBrushMode::Paint;
	bool bPaintMode = false;
	float BrushRadius = 4.0f;
	float BrushStrength = 0.5f;
	float BrushValue = 0.0f;
	bool bPaintDirty = false;

	bool bHover = false;
	FVector HoverPoint = FVector::ZeroVector;
	FVector HoverNormal = FVector::UpVector;
	int32 HoverVertex = INDEX_NONE;
	bool bStroking = false;
	bool bStrokeInvert = false;
	bool bHasLastDab = false;
	FVector LastDab = FVector::ZeroVector;

	EChiffonClothPreview ClothPreview = EChiffonClothPreview::Off;
	/** The With Cloth checkbox of the Normal view, kept while Side By Side is shown. */
	bool bClothInNormalView = false;
	bool bAnimationPlaying = true;
	float SwayAmplitude = 0.0f;
	float SwayPeriod = 1.2f;
	/** Animation play rate in the motion preview. The cloth itself always simulates in real time. */
	float AnimationSpeed = 1.0f;
	double SwayTime = 0.0;
	/** Screen-left axis captured when side by side starts, so the plain copy appears on the left. */
	FVector CompareOffset = FVector::ZeroVector;
	FVector SwayAxis = FVector::RightVector;
	/** Deformer last set on PreviewComponent: -1 = not yet, 0 = none, 1 = PreviewDeformer. */
	int32 DeformerState = -1;
	TObjectPtr<USkeletalMesh> DeformerMesh = nullptr;
	bool bWasMotionPreview = false;

	/** A slider of a preset row (strength or range) is being dragged inside an open transaction. */
	bool bStrengthSliding = false;
	/** Rebuild the preview cache after mask edits; RebuildDueTime is the platform time of the pending rebuild (0 = none). */
	bool bAutoRebuild = true;
	double RebuildDueTime = 0.0;
	FText CacheStatus;

	FDelegateHandle PropertyChangedHandle;
};
