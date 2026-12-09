#pragma once

#include "CoreMinimal.h"
#include "EditorUndoClient.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Widgets/Views/SListView.h"
#include "UObject/GCObject.h"
#include "ChiffonCooker.h"
#include "ChiffonSetting.h"
#include "ChiffonPreviewGuard.h"
#include "ChiffonPreviewGrabPoint.h"
#include "ChiffonFrameGraph.h"

class FAdvancedPreviewScene;
class IDetailsView;
class SChiffonSettingViewport;
class UChiffonCookCache;
class UChiffonSetting;
class USkeletalMesh;
class USkeletalMeshComponent;
class UProceduralMeshComponent;
class UMaterial;
class UAnimationAsset;
class UChiffonDeformer;
class UPhysicsAsset;
class FPrimitiveDrawInterface;
class FCanvas;
class UFont;

enum class EChiffonMaskView : uint8
{
	Model,
	FinalMask,
	PresetMask,
	/** One layer's own value (the solo layer). */
	Layer,
	Selection,
	SkinWeight,
	PickRange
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

/** Asset editor of UChiffonDeformer (one character): its swings, and for the selected swing the preview, mask views, pin layers and painting. */
class FChiffonSettingEditor : public FAssetEditorToolkit, public FGCObject, public FEditorUndoClient
{
public:
	FChiffonSettingEditor();
	virtual ~FChiffonSettingEditor() override;

	void Init(EToolkitMode::Type Mode, const TSharedPtr<IToolkitHost>& InToolkitHost, UChiffonDeformer* InDeformer);

	// FAssetEditorToolkit
	virtual FName GetToolkitFName() const override;
	virtual FText GetBaseToolkitName() const override;
	virtual FString GetWorldCentricTabPrefix() const override;
	virtual FLinearColor GetWorldCentricTabColorScale() const override;
	virtual void RegisterTabSpawners(const TSharedRef<FTabManager>& InTabManager) override;
	virtual void UnregisterTabSpawners(const TSharedRef<FTabManager>& InTabManager) override;
	virtual void OnClose() override;

	// FEditorUndoClient
	virtual void PostUndo(bool bSuccess) override;
	virtual void PostRedo(bool bSuccess) override;

	// FGCObject
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override { return TEXT("FChiffonSettingEditor"); }

	TSharedRef<SWidget> BuildPostProcessNotification();

	// Viewport interface
	void DrawOverlay(FPrimitiveDrawInterface* PDI);
	bool IsWindArrowVisible() const;
	void SetWindEditing(bool bEnable);
	void ScrollWindSpeed(float WheelDelta);
	void DragWindDirection(FIntPoint PixelDelta);
	void DrawHud(FCanvas& Canvas, FViewport& InViewport);
	FReply ToggleSolverComparison();
	void UpdateHover(const FVector& Origin, const FVector& Direction);
	void ClearHover();
	bool IsPickingRange() const { return View == EChiffonMaskView::PickRange; }
	bool IsExcludingRange() const { return IsPickingRange() && Pick.bBrush; }
	void BeginRangeStroke(FIntPoint Pixel, bool bAdd);
	void UpdateRangeStroke(FIntPoint Pixel, TFunctionRef<void(FIntPoint)> UpdateSampleHover);
	void EndRangeStroke() { Pick.StrokePixel.Reset(); }
	bool IsRangeStrokeActive() const { return Pick.StrokePixel.IsSet(); }
	void CancelRangePick();
	bool IsPaintEnabled() const;
	bool BeginStroke(bool bInvert);
	void ContinueStroke();
	void EndStroke();
	bool IsStroking() const { return bStroking; }
	void ScaleBrush(float Factor);
	/** Step 1 with Pick in Preview on: a click adds or removes the bone under the mouse. */
	bool IsBonePickEnabled() const;
	bool CanPlaceSoftRegion() const;
	void PlaceSoftRegionAtHover();
	/** Adds the bone that moves the vertex under the mouse most to Only Vertices Weighted To, or removes it when it is listed. False when the mouse is not over the mesh. */
	bool PickHoverBone(bool bWithChildren);
	/** Diagnostics for automated checks: saves the preview viewport as PNG and describes the editor state. */
	bool SavePreviewImage(const FString& Path, FString& OutInfo);
	/** Diagnostics: saves the whole editor window as PNG, so panels can be checked as images. */
	bool SaveWindowImage(const FString& Path);
	/** Diagnostics: shows one of the inspector's steps (Range, Pin, Motion, Collision). */
	bool ShowTab(const FString& Name);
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
	/** True only in Model view when animation, cloth or sway is active. Mask views always edit the reference pose. */
	bool IsMotionPreview() const;
	bool IsGrabToolActive() const;
	bool IsGrabbingCloth() const { return GrabParticle != INDEX_NONE; }
	bool BeginClothGrab(const FVector& Origin, const FVector& Direction, const FVector& ViewNormal);
	void DragCloth(const FVector& Origin, const FVector& Direction);
	void EndClothGrab();
	void AdjustGrabRadius(float DeltaCm);

private:
	friend class UChiffonEditorTestLibrary;
	friend class UChiffonAutomationLibrary;
	friend class FChiffonPhysicsAssetTest;
	friend class FChiffonEditorIssuesTest;
	friend class FChiffonAnimationScrubTest;
	friend class FChiffonPreviewDragTest;
	friend class FChiffonPreviewWindTest;
	friend class FChiffonPreviewMorphTest;
	friend class FChiffonMaskEditingPreviewTest;
	friend class FChiffonPaintDabTest;
	friend class FChiffonCompareDeformerTest;
	friend class FChiffonEditorModule;
	void ReleaseEditorHooks();
	void ResolveTarget();
	void LoadMesh();
	void RefreshMask();
	void RebuildOverlayColors();
	FColor GetOverlayColor(int32 Vertex) const;
	void UpdatePaintOverlay(const TSet<int32>& WeldedRoots);
	void FlushOverlayColors();
	void BeginRangePick(EChiffonCardMode Mode = EChiffonCardMode::Simulate);
	void ConfirmRangePick();
	bool PickAtHover();
	void RefreshPickedVertices();
	TSharedRef<SWidget> BuildRangePickBar();
	friend class FChiffonRangePickTest;

	struct FRangePick
	{
		EChiffonCardMode Mode = EChiffonCardMode::Simulate;
		EChiffonMaskView PreviousView = EChiffonMaskView::Model;
		TArray<int32> Islands;
		TArray<bool> Claimed, Selected;
		TSet<int32> Seeds, Excluded;
		TOptional<FIntPoint> StrokePixel;
		bool bAddToStroke = false;
		TArray<FName> WholeSlots;
		int32 Count = 0, Overlap = 0;
		bool bAllMaterial = false, bBrush = false, bTakePriority = false;
		bool bNeedsSingleLOD = false;
		FString Error;
		bool CanConfirm() const { return Error.IsEmpty() && !bNeedsSingleLOD && Count > (bTakePriority ? 0 : Overlap); }
	} Pick;
	void ApplyDab(const FVector3f& Center);
	/** The selected layer when it is a painted one, else the first painted layer, else INDEX_NONE. */
	int32 FindPaintLayer() const;
	bool IsPaintLayerSelected() const;
	/** Makes the painted values of Layer match the vertices of the preview mesh (moving them from an older mesh, or filling with Unpainted). */
	bool AlignPaint(FChiffonMaskLayer& Layer, float Unpainted) const;
	void RefreshLayerList();
	void SelectLayer(int32 Index);
	void AddLayer(EChiffonMaskSource Source);
	void RemoveLayer(int32 Index);
	/** Moves a layer so that it comes before the layer that is now at InsertBefore. */
	void MoveLayer(int32 From, int32 InsertBefore);
	/** Shows one layer alone in the preview, or goes back to the final mask. */
	void ToggleSolo(int32 Index);
	FReply ImportPaintFromVertexColors();
	TSharedRef<ITableRow> MakeLayerRow(TSharedPtr<int32> Item, const TSharedRef<STableViewBase>& Owner);
	TSharedRef<SWidget> BuildAddLayerMenu();
	TSharedRef<SWidget> BuildBrushPanel();
	void OnObjectPropertyChanged(UObject* Object, struct FPropertyChangedEvent& Event);
	/** bRebuildOverlay = false: the caller rebuilds the overlay colors itself afterwards. */
	void UpdateMotionPreview(bool bRebuildOverlay = true);
	void RedrawPreview();
	FVector GetScreenRight() const;
	void RestartPreviewAnimation();
	void SetPostProcessEnabled(bool bEnabled);
	void ResetCloth();
	void UpdateGrabSource();
	void RebuildGrabNeighbors(const TArray<FVector3f>& Positions);
	void UpdateGrabTarget();
	void DrawGrabOverlay(FPrimitiveDrawInterface* PDI) const;
	float GetPreviewFOV() const;
	void SetPreviewFOV(float Degrees);
	void SetReferencePose(bool bEnabled);
	void UpdatePreviewPlayback();
	float GetAnimationLength() const;
	float GetAnimationPosition() const;
	void BeginAnimationScrub();
	void EndAnimationScrub();
	void SeekAnimation(float Fraction);
	void PlaceComponents();
	FReply TogglePlay();

	// Commands
	int32 FindLayer(EChiffonMaskSource Source) const;
	void ScheduleCacheRebuild();
	void RebuildPreviewCache();
	/** Sets the painted values to their no-effect value; a Replace layer becomes Multiply. bAlways = false only acts on Replace layers. */
	bool NeutralizePaint(bool bAlways);
	FChiffonMaskLayer MakeDefaultLayer(EChiffonMaskSource Source) const;
	/** Reference-pose height range of the simulated vertices (whole mesh when nothing is selected). */
	void GetSelectionHeight(float& OutTop, float& OutBottom) const;
	void NotifySettingEdited();
	TSharedRef<SWidget> BuildTemplateMenu();
	FReply FillPaint();

	TSharedRef<SDockTab> SpawnMorphTab(const FSpawnTabArgs& Args);
	TSharedRef<SWidget> BuildMorphPanel();
	void RefreshMorphList();
	float GetPreviewMorph(FName Name) const;
	void SetPreviewMorph(FName Name, TOptional<float> Weight);
	void ResetPreviewMorphs();
	FString MorphFilter;
	TArray<TSharedPtr<FName>> MorphItems;
	TSharedPtr<SListView<TSharedPtr<FName>>> MorphList;

	TSharedRef<SDockTab> SpawnControlsTab(const FSpawnTabArgs& Args);
	TSharedRef<SDockTab> SpawnViewportTab(const FSpawnTabArgs& Args);
	TSharedRef<SDockTab> SpawnInspectorTab(const FSpawnTabArgs& Args);
	TSharedRef<SDockTab> SpawnSwingsTab(const FSpawnTabArgs& Args);
	/** Left-hand side: the list of swings and the values of the whole character. */
	TSharedRef<SWidget> BuildSwingPanel();
	TSharedRef<SWidget> BuildAddSwingMenu();
	void OpenBoneChains();
	TBitArray<> BoneChainHighlight;
	TSharedRef<ITableRow> MakeSwingRow(TSharedPtr<int32> Item, const TSharedRef<STableViewBase>& Owner);
	FText GetSwingName(int32 Index) const;
	/** Makes Setting the swing at Index (or none) and points every panel at it. */
	void SelectSwing(int32 Index, bool bForce = false);
	void RefreshSwingList();
	UChiffonSetting* CreateSwingForMode(EChiffonCardMode Mode);
	/** Template: an EChiffonMaskTemplate value, or INDEX_NONE for an empty swing. */
	void AddSwing(int32 Template, EChiffonCardMode Mode = EChiffonCardMode::Simulate);
	void DuplicateSwing(const UChiffonSetting* Source);
	void RemoveSwing(int32 Index);
	void MoveSwing(int32 From, int32 InsertBefore);
	/** Replaces the swing list, keeping Collide With Groups of every swing pointing at the same swings. */
	void ApplySwingOrder(const TArray<UChiffonSetting*>& NewSettings);
	/** After the swing list changed: caches, list, selection. */
	void SwingsChanged();
	/** Bone of the preview mesh with the largest weight at Vertex, or INDEX_NONE. */
	int32 FindDominantBone(int32 Vertex) const;
	/** Bone and all bones below it. */
	TArray<int32> GetBoneWithChildren(int32 Bone) const;
	/** Per bone of the preview mesh: vertices of the swing's material slots it has a weight on. */
	TArray<int32> CountBoneVertices() const;
	/** Adds or removes a bone (and, if asked, the bones below it) of Only Vertices Weighted To. */
	void ChangeSelectionBones(int32 Bone, bool bWithChildren, bool bAdd);
	void SetSelectionBones(const TArray<FName>& Bones);
	/** Step 1: the rows of Only Vertices Weighted To. */
	void RebuildSelectionBones();
	TSharedRef<SWidget> BuildSelectionBonesPanel();
	TSharedRef<SWidget> BuildBoneMenu();
	void RefreshBoneMenu();
	/** Highlights the vertices of the bone under the mouse while picking. */
	void UpdateBoneHighlight();
	/** Step 4: one checkbox per other swing this swing collides with. */
	TSharedRef<SWidget> BuildFollowTargetMenu();
	void RebuildCollisionGroups();
	/** Right-hand side: the four steps of one swing (Range, Pin, Motion, Collision) and the view buttons. */
	TSharedRef<SWidget> BuildInspector();
	/** Step 2: the pin layer list, the selected layer's values and the brush. */
	TSharedRef<SWidget> BuildPinPanel();
	/** Shows a step and switches the preview to the view that fits it. */
	void SetActiveTab(int32 Tab);
	/** Step 4: capsules and spheres of the preview's physics asset that this swing collides with. */
	void DrawCollisionShapes(FPrimitiveDrawInterface* PDI) const;
	void ConfigurePhysicsAssetDetails();
	UPhysicsAsset* GetEffectivePhysicsAsset(bool bUseCard = true) const;
	FReply CreatePhysicsAsset();
	FReply EditPhysicsAsset();
	/** ObjectPath is the save dialog result (/Mount/Folder/Asset.Asset). Only successful generation changes the assignment. */
	bool CreateAndAssignPhysicsAsset(const FString& ObjectPath, bool bSphere, float MinBoneSize, FText& OutError);
	TArray<FName> GetPhysicsAssetBones() const;
	FReply SetBonesFromPhysicsAsset();
	class UChiffonDeformerInstance* GetPreviewDeformerInstance() const;
	FText GetPerformanceText() const;
	bool bShowPhysicsAsset = true;
	bool bShowPerformance = true;
	using FPerformancePoint = FChiffonGraphPoint;
	FChiffonComparison Comparison;
	bool bShowWaits = false;
	void AdvanceComparison();
	void StopComparison(const FString& Message, bool bRestoreStart = true);
	double DrawComparison(FCanvas& Canvas, double Y, const UFont* Font) const;
	int32 GraphRangeMs = 20;
	static constexpr double PerformanceHistorySeconds = 5.0;
	TArray<FPerformancePoint> PerformanceHistory;
	void UpdatePerformanceHistory();
	void UpdatePreviewGuard();
	bool bAutoDisableHeavyCloth = true;
	FChiffonPreviewGuard PreviewGuard;
	TWeakObjectPtr<class UChiffonDeformerInstance> GuardSource;
	FText PreviewGuardWarning;
	/** Draw the rolling per-frame traces and return their occupied HUD height. */
	double DrawPerformanceGraph(FCanvas& Canvas, double Y, const UFont* Font) const;
	/** Under the preview: play controls, animation, sway, and the cloth view mode. */
	TSharedRef<SWidget> BuildPlaybackBar();
	TSharedRef<SWidget> BuildPerformancePanel();
	void SetSideBySide(bool bEnabled);
	/** Under the playback bar: counts of the pin mask and one line per problem, with a fix button where there is one. */
	TSharedRef<SWidget> BuildIssuesBar();
	/** True when a problem line is shown (the summary then does not say "No problems"). */
	struct FIssueRule
	{
		TFunction<bool()> IsActive;
		TFunction<FText()> Message;
		FText FixLabel;
		FText FixTip;
		TFunction<void()> Fix;
	};
	TArray<FIssueRule> BuildIssueRules();
	FText GetTargetText() const;
	FText GetStatusText() const { return Status; }
	FText GetLegendText() const;

	TObjectPtr<UChiffonDeformer> Deformer = nullptr;
	/** The selected swing of Deformer, or null. */
	TObjectPtr<UChiffonSetting> Setting = nullptr;
	TObjectPtr<USkeletalMesh> Mesh = nullptr;
	TObjectPtr<UChiffonCookCache> Cache = nullptr;
	TObjectPtr<USkeletalMeshComponent> PreviewComponent = nullptr;
	/** Copy of the reference-pose mesh, colored per vertex by the current view. */
	TObjectPtr<UProceduralMeshComponent> OverlayComponent = nullptr;
	/** Lit, two-sided material using the vertex color as base color, so the overlay is exposed and shaded like the model. */
	TObjectPtr<UMaterial> OverlayMaterial = nullptr;
	/** Plain-skinned copy shown beside the simulated one; follows PreviewComponent's pose. */
	TObjectPtr<USkeletalMeshComponent> CompareComponent = nullptr;
	TObjectPtr<UAnimationAsset> PreviewAnimation = nullptr;
	int32 LOD = 0;

	TSharedPtr<FAdvancedPreviewScene> PreviewScene;
	TSharedPtr<SChiffonSettingViewport> Viewport;
	/** Details of the steps: Range, Pin (start value and seam merge), Motion, Collision. */
	TSharedPtr<IDetailsView> TabDetails[4];
	/** 0 Range, 1 Pin, 2 Motion, 3 Collision. */
	int32 ActiveTab = 1;

	FChiffonCookMesh CookMesh;
	struct FHoverMesh;
	TUniquePtr<FHoverMesh> HoverMesh;
	void BuildHoverMesh();
	FChiffonCookMesh Body;
	bool bHasBody = false;
	bool bMeshValid = false;
	float WeldTolerance = 0;
	FChiffonMaskPreview Preview;
	bool bPreviewValid = false;
	FText Status;
	/** Simulated render vertices by final mask: 0, between, 1. */
	int32 SelectedCount = 0;
	int32 UnboundFollowVertices = 0;
	int32 PinnedCount = 0;
	int32 PartialCount = 0;
	int32 FreeCount = 0;

	/** Representative vertex of each topology-safe seam group, and the group members. */
	TArray<int32> WeldRoot;
	TMap<int32, TArray<int32>> WeldMembers;
	TArray<TArray<int32>> Neighbors;
	TArray<FVector3f> Normals;
	/** Swing list: one item per swing (its index). */
	void RebuildSwingItems();
	int32 SwingFilter = INDEX_NONE;
	TArray<TSharedPtr<int32>> SwingItems;
	TSharedPtr<SListView<TSharedPtr<int32>>> SwingList;
	TSharedPtr<IDetailsView> CharacterDetails;
	TSharedPtr<class SVerticalBox> CollisionGroupsBox;
	TSharedPtr<class SVerticalBox> SelectionBonesBox;
	/** Add Bones menu: the listed bones (indices into the preview mesh's bones) in hierarchy order, their depth and vertex counts. */
	TArray<TSharedPtr<int32>> BoneMenuItems;
	TSharedPtr<SListView<TSharedPtr<int32>>> BoneMenuList;
	TArray<int32> BoneMenuCounts;
	TArray<int32> BoneMenuDepths;
	FString BoneMenuFilter;
	bool bShowAllBones = false;
	bool bPickBones = false;
	/** Bone whose vertices are highlighted (the bone under the mouse while picking), or INDEX_NONE. */
	int32 HighlightBone = INDEX_NONE;
	int32 SelectedSwing = INDEX_NONE;
	/** Pin layer list: one item per layer (its index), the layer whose details are shown, and the layer shown alone. */
	TArray<TSharedPtr<int32>> LayerItems;
	TSharedPtr<SListView<TSharedPtr<int32>>> LayerList;
	TSharedPtr<IDetailsView> LayerDetails;
	int32 SelectedLayer = INDEX_NONE;
	int32 SoloLayer = INDEX_NONE;
	int32 ShownLayerKey = INDEX_NONE;
	EChiffonColorChannel ImportChannel = EChiffonColorChannel::Red;
	TArray<FVector> OverlayPositions;
	TArray<FVector> OverlayNormals;
	// ProceduralMesh uploads an entire section even for a single changed color.
	struct FOverlaySection
	{
		TArray<FVector> Positions;
		TArray<FColor> Colors;
		TArray<int32> SourceVertices;
		bool bDirty = false;
	};
	TArray<FOverlaySection> OverlaySections;
	TMultiMap<int32, FIntPoint> OverlayCopies; // Source vertex -> (section, local vertex), including shared edges.

	EChiffonMaskView View = EChiffonMaskView::Model;
	EChiffonBrushMode BrushMode = EChiffonBrushMode::Paint;
	bool bPaintMode = true;
	float BrushRadius = 4.0f;
	float BrushStrength = 0.5f;
	float BrushValue = 0.0f;

	bool bHover = false;
	FVector HoverPoint = FVector::ZeroVector;
	FVector HoverNormal = FVector::UpVector;
	int32 HoverVertex = INDEX_NONE;
	bool bStroking = false;
	bool bStrokeInvert = false;
	bool bHasLastDab = false;
	FVector LastDab = FVector::ZeroVector;

	EChiffonClothPreview ClothPreview = EChiffonClothPreview::Simulated;
	/** The With Cloth checkbox of the Normal view, kept while Side By Side is shown. */
	bool bClothInNormalView = true;
	bool bAnimationPlaying = true;
	bool bReferencePose = false;
	bool bPostProcessNotificationDismissed = false;
	bool bAnimationScrubbing = false;
	static constexpr float MaxGrabRadius = 100.f;
	float GrabRadius = 0.f;
	double GrabHintUntil = 0.0;
	double GrabRadiusUntil = 0.0;
	TArray<float> GrabSurfaceDistances;
	TSharedPtr<const TArray<FChiffonPreviewGrabPoint>> GrabNeighbors;
	bool bGrabToolEnabled = true;
	bool bPressSoftBodies = true, bShowSoftVolume = true;
	int32 SoftPressGroup = INDEX_NONE;
	float SoftPressRadius = 2.f;
	TWeakObjectPtr<UChiffonDeformerInstance> GrabSource;
	int32 GrabParticle = INDEX_NONE;
	FVector GrabPlaneOrigin = FVector::ZeroVector;
	FVector GrabPlaneNormal = FVector::ForwardVector;
	FVector GrabOffset = FVector::ZeroVector;
	FVector GrabWorldTarget = FVector::ZeroVector;
	bool bPreviewWind = false;
	bool bEditingWind = false;
	static constexpr float MaxWindSpeed = 30.f;
	float WindSpeed = 3.f;
	double WindTime = 0.0;
	float GustRemaining = 0.f;
	FRotator WindRotation = FRotator(0, 180, 0);
	FVector AdvancePreviewWind(float DeltaSeconds);
	float SwayAmplitude = 0.0f;
	float SwayPeriod = 1.2f;
	/** Animation play rate in the motion preview. The cloth itself always simulates in real time. */
	float AnimationSpeed = 1.0f;
	static constexpr float MaxAnimationSpeed = 1.5f;
	double SwayTime = 0.0;
	/** Screen-left axis captured when side by side starts, so the plain copy appears on the left. */
	FVector CompareOffset = FVector::ZeroVector;
	FVector SwayAxis = FVector::RightVector;
	/** Deformer last set on PreviewComponent: -1 = not yet, 0 = none, 1 = Deformer. */
	int32 DeformerState = -1;
	TObjectPtr<USkeletalMesh> DeformerMesh = nullptr;
	bool bWasMotionPreview = false;

	/** A slider of a preset row (strength or range) is being dragged inside an open transaction. */
	bool bStrengthSliding = false;
	/** Rebuild the preview cache after mask edits; RebuildDueTime is the platform time of the pending rebuild (0 = none). */
	bool bAutoRebuild = true;
	double RebuildDueTime = 0.0;
	FText CacheStatus;
	/** The preview cache is out of date or could not be rebuilt; CacheStatus says why. */
	bool bCacheProblem = false;

	FDelegateHandle PropertyChangedHandle;
};
