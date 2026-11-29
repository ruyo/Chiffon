#include "ChiffonSettingEditor.h"
#include "MeshAdapter.h"
#include "Spatial/MeshAABBTree3.h"
#include "ChiffonAutomationLibrary.h"
#include "ChiffonPreviewMeshComponent.h"
#include "ChiffonDeformerInstance.h"

#include "AdvancedPreviewScene.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Animation/AnimationAsset.h"
#include "Animation/Skeleton.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "CanvasTypes.h"
#include "CanvasItem.h"
#include "ChiffonCookCache.h"
#include "ChiffonDeformer.h"
#include "ChiffonDeformerInstance.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "IDetailCustomization.h"
#include "Input/DragAndDrop.h"
#include "PropertyHandle.h"
#include "ChiffonSetting.h"
#include "ContentBrowserModule.h"
#include "IContentBrowserSingleton.h"
#include "ChiffonSettingDetails.h"
#include "Components/SkeletalMeshComponent.h"
#include "Editor.h"
#include "EditorViewportClient.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkinnedAssetCommon.h"
#include "IDetailsView.h"
#include "ImageUtils.h"
#include "Misc/FileHelper.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionVertexColor.h"
#include "MeshDescription.h"
#include "Misc/MessageDialog.h"
#include "Misc/SecureHash.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "PrimitiveDrawingUtils.h"
#include "ProceduralMeshComponent.h"
#include "PropertyCustomizationHelpers.h"
#include "PropertyEditorModule.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "SEditorViewport.h"
#include "ToolMenus.h"
#include "ViewportToolbar/UnrealEdViewportToolbar.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Widgets/SOverlay.h"
#include "EditorFontGlyphs.h"
#include "SceneView.h"
#include "ScopedTransaction.h"
#include "SkeletalMeshTypes.h"
#include "StaticMeshAttributes.h"
#include "Styling/AppStyle.h"
#include "UObject/UObjectIterator.h"
#include "Widgets/Docking/SDockTab.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "SEnumCombo.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Input/SSlider.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/Views/STableRow.h"
#include "Widgets/SWindow.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/SInlineEditableTextBlock.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingEditor"

namespace
{
const FName ViewportTabId(TEXT("ChiffonSettingEditor_Viewport"));
const FName InspectorTabId(TEXT("ChiffonSettingEditor_Inspector"));
const FName SwingsTabId(TEXT("ChiffonSettingEditor_Swings"));

/** 0 = pinned (blue) ... 1 = free (red), through cyan, green and yellow. */
FLinearColor MaskColor(float Value)
{
	const float Hue = (1.0f - FMath::Clamp(Value, 0.0f, 1.0f)) * 240.0f;
	return FLinearColor(Hue, 0.85f, 1.0f).HSVToLinearRGB();
}

}

class FChiffonSettingViewportClient : public FEditorViewportClient
{
public:
	FChiffonSettingViewportClient(TWeakPtr<FChiffonSettingEditor> InEditor, FAdvancedPreviewScene* InScene, const TWeakPtr<SEditorViewport>& InWidget)
		: FEditorViewportClient(nullptr, InScene, InWidget)
		, Editor(InEditor)
	{
		SetRealtime(true);
		ViewFOV = FOVAngle = 45.0f;
		// Front three-quarter view for models facing +X as well as +Y.
		SetViewLocation(FVector(250.0, 150.0, 100.0));
		SetViewRotation(FRotator(-10.0, -150.0, 0.0));
	}

	virtual void Tick(float DeltaSeconds) override
	{
		FEditorViewportClient::Tick(DeltaSeconds);
		// Like the static mesh editor: the preview world must tick so components send their render updates.
		if (!GIntraFrameDebuggingGameThread && PreviewScene)
		{
			const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin();
			if (Pinned)
			{
				Pinned->TickPreview(DeltaSeconds);
				if (PendingHover.IsSet())
				{
					const FIntPoint Pixel = PendingHover.GetValue();
					UpdateHover(Pixel.X, Pixel.Y);
				}
			}
			PreviewScene->GetWorld()->Tick(LEVELTICK_All, DeltaSeconds);
			// Play In Editor turns realtime off for every editor viewport; keep drawing while the preview moves.
			if (Pinned && Pinned->IsMotionPreview() && !IsRealtime())
			{
				Invalidate();
			}
		}
	}

	virtual void Draw(const FSceneView* View, FPrimitiveDrawInterface* PDI) override
	{
		FEditorViewportClient::Draw(View, PDI);
		if (const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin())
		{
			Pinned->DrawOverlay(PDI);
		}
	}

	virtual void DrawCanvas(FViewport& InViewport, FSceneView& View, FCanvas& Canvas) override
	{
		FEditorViewportClient::DrawCanvas(InViewport, View, Canvas);
		if (const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin())
		{
			Pinned->DrawHud(Canvas);
		}
	}

	virtual bool InputKey(const FInputKeyEventArgs& EventArgs) override
	{
		const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin();
		if (Pinned && Pinned->IsBonePickEnabled() && EventArgs.Key == EKeys::LeftMouseButton && EventArgs.Event == IE_Pressed && !IsAltPressed())
		{
			// A click beside the mesh still moves the camera.
			UpdateHover(Viewport->GetMouseX(), Viewport->GetMouseY());
			if (Pinned->PickHoverBone(IsShiftPressed()))
			{
				return true;
			}
		}
		if (Pinned && Pinned->IsPaintEnabled())
		{
			if (EventArgs.Key == EKeys::LeftMouseButton && !IsAltPressed())
			{
				if (EventArgs.Event == IE_Pressed)
				{
					UpdateHover(Viewport->GetMouseX(), Viewport->GetMouseY());
					if (Pinned->BeginStroke(IsShiftPressed()))
					{
						return true;
					}
				}
				else if (EventArgs.Event == IE_Released && Pinned->IsStroking())
				{
					Pinned->EndStroke();
					return true;
				}
			}
			if (EventArgs.Event == IE_Pressed && EventArgs.Key == EKeys::LeftBracket)
			{
				Pinned->ScaleBrush(1.0f / 1.25f);
				return true;
			}
			if (EventArgs.Event == IE_Pressed && EventArgs.Key == EKeys::RightBracket)
			{
				Pinned->ScaleBrush(1.25f);
				return true;
			}
		}
		return FEditorViewportClient::InputKey(EventArgs);
	}

	// Passive hover in this preview uses our mesh ray query. The generic cursor path
	// queries GPU hit proxies and may synchronously read back the viewport.
	virtual EMouseCursor::Type GetCursor(FViewport* InViewport, int32 X, int32 Y) override
	{
		if (!IsTracking() && !InViewport->HasMouseCapture() && InViewport->IsCursorVisible())
		{
			return EMouseCursor::Default;
		}
		return FEditorViewportClient::GetCursor(InViewport, X, Y);
	}

	virtual void MouseMove(FViewport* InViewport, int32 X, int32 Y) override
	{
		FEditorViewportClient::MouseMove(InViewport, X, Y);
		const auto Pinned = Editor.Pin();
		if (Pinned && !Pinned->IsMotionPreview()) PendingHover = FIntPoint(X, Y);
	}

	virtual void CapturedMouseMove(FViewport* InViewport, int32 X, int32 Y) override
	{
		const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin();
		if (Pinned && Pinned->IsStroking())
		{
			UpdateHover(X, Y);
			Pinned->ContinueStroke();
			return;
		}
		PendingHover.Reset();
		FEditorViewportClient::CapturedMouseMove(InViewport, X, Y);
	}

	virtual void MouseLeave(FViewport* InViewport) override
	{
		PendingHover.Reset();
		FEditorViewportClient::MouseLeave(InViewport);
		if (const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin())
		{
			Pinned->ClearHover();
		}
		if (!IsRealtime()) Invalidate(false, false);
	}

private:
	TOptional<FIntPoint> PendingHover;

	void UpdateHover(int32 X, int32 Y)
	{
		const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin();
		PendingHover.Reset();
		if (!Pinned || !Viewport || Pinned->IsMotionPreview())
		{
			return;
		}
		// Same as GetCursorWorldLocationFromMousePos, but with the coordinates of the event (also valid while captured).
		FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(Viewport, GetScene(), EngineShowFlags).SetRealtimeUpdate(IsRealtime()));
		FSceneView* View = CalcSceneView(&ViewFamily);
		const FViewportCursorLocation Cursor(View, this, X, Y);
		Pinned->UpdateHover(Cursor.GetOrigin(), Cursor.GetDirection());
		if (!IsRealtime()) Invalidate(false, false);
	}

	TWeakPtr<FChiffonSettingEditor> Editor;
};

class SChiffonSettingViewport : public SEditorViewport
{
public:
	SLATE_BEGIN_ARGS(SChiffonSettingViewport) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, TWeakPtr<FChiffonSettingEditor> InEditor, TSharedPtr<FAdvancedPreviewScene> InScene)
	{
		Editor = InEditor;
		Scene = InScene;
		SEditorViewport::Construct(SEditorViewport::FArguments());
	}

	TSharedPtr<FChiffonSettingViewportClient> GetClient() const { return Client; }

protected:
	virtual TSharedPtr<SWidget> BuildViewportToolbar() override
	{
		const FName MenuName(TEXT("Chiffon.ViewportToolbar"));
		if (!UToolMenus::Get()->IsMenuRegistered(MenuName))
		{
			UToolMenu* Menu = UToolMenus::Get()->RegisterMenu(MenuName, NAME_None, EMultiBoxType::SlimHorizontalToolBar);
			Menu->StyleName = "ViewportToolbar";
			FToolMenuSection& Section = Menu->AddSection("View");
			Section.Alignment = EToolMenuSectionAlign::Last;
			Section.AddEntry(UE::UnrealEd::CreateCameraSubmenu(UE::UnrealEd::FViewportCameraMenuOptions().ShowAll()));
			Section.AddEntry(UE::UnrealEd::CreateViewModesSubmenu());
		}
		FToolMenuContext Context;
		Context.AppendCommandList(GetCommandList());
		Context.AddObject(UE::UnrealEd::CreateViewportToolbarDefaultContext(SharedThis(this)));
		return UToolMenus::Get()->GenerateWidget(MenuName, Context);
	}

	virtual void PopulateViewportOverlays(TSharedRef<SOverlay> Overlay) override
	{
		if (const TSharedPtr<FChiffonSettingEditor> Owner = Editor.Pin())
		{
			Overlay->AddSlot().HAlign(HAlign_Right).VAlign(VAlign_Bottom).Padding(8.0f)
			[
				Owner->BuildPostProcessNotification()
			];
		}
	}

	virtual TSharedRef<FEditorViewportClient> MakeEditorViewportClient() override
	{
		Client = MakeShared<FChiffonSettingViewportClient>(Editor, Scene.Get(), SharedThis(this));
		return Client.ToSharedRef();
	}

private:
	TWeakPtr<FChiffonSettingEditor> Editor;
	/** Shared so the scene outlives the viewport client even if the tab outlives the toolkit. */
	TSharedPtr<FAdvancedPreviewScene> Scene;
	TSharedPtr<FChiffonSettingViewportClient> Client;
};

/** Drag of one row of a reorderable list (swings, pin layers). */
class FChiffonRowDragOp : public FDragDropOperation
{
public:
	DRAG_DROP_OPERATOR_TYPE(FChiffonRowDragOp, FDragDropOperation)

	int32 Index = INDEX_NONE;
	FText Label;
	/** A row of the swing list (else of the pin layer list). */
	bool bSwing = false;

	static TSharedRef<FChiffonRowDragOp> Make(int32 InIndex, const FText& InLabel, bool bInSwing = false)
	{
		const TSharedRef<FChiffonRowDragOp> Operation = MakeShared<FChiffonRowDragOp>();
		Operation->Index = InIndex;
		Operation->Label = InLabel;
		Operation->bSwing = bInSwing;
		Operation->Construct();
		return Operation;
	}

	virtual TSharedPtr<SWidget> GetDefaultDecorator() const override
	{
		return SNew(SBorder).BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder"))).Padding(FMargin(8, 4))[SNew(STextBlock).Text(Label)];
	}
};

/** Details of the listed categories of a setting only. Motion keeps its preset rows. */
class FChiffonCategoryDetails : public IDetailCustomization
{
public:
	explicit FChiffonCategoryDetails(TArray<FName> InKeep) : Keep(MoveTemp(InKeep)) {}

	virtual void CustomizeDetails(IDetailLayoutBuilder& Layout) override
	{
		// Category names, order and the motion presets come from the setting's own customization.
		Shared = FChiffonSettingDetails::MakeInstance();
		Shared->CustomizeDetails(Layout);
		// The layers have their own list, and the other swings are chosen by name.
		Layout.HideProperty(Layout.GetProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, MaskLayers)));
		Layout.HideProperty(Layout.GetProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, CollisionGroups)));
		// The bones are picked in the preview or from a list, under the details of step 1.
		Layout.HideProperty(Layout.GetProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, SelectionBones)));
		TArray<FName> Categories;
		Layout.GetCategoryNames(Categories);
		for (const FName Name : Categories)
		{
			if (!Keep.Contains(Name))
			{
				Layout.HideCategory(Name);
			}
		}
	}

private:
	TArray<FName> Keep;
	TSharedPtr<IDetailCustomization> Shared;
};

/** Details of one mask layer of a setting: its own properties and nothing else. Enabled and Combine are edited in the layer's row. */
class FChiffonLayerDetails : public IDetailCustomization
{
public:
	explicit FChiffonLayerDetails(TFunction<int32()> InIndex) : Index(MoveTemp(InIndex)) {}

	virtual void CustomizeDetails(IDetailLayoutBuilder& Layout) override
	{
		TArray<FName> Categories;
		Layout.GetCategoryNames(Categories);
		const TSharedRef<IPropertyHandle> Layers = Layout.GetProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, MaskLayers));
		const TSharedPtr<IPropertyHandleArray> Array = Layers->AsArray();
		uint32 Num = 0;
		if (Array)
		{
			Array->GetNumElements(Num);
		}
		const int32 Shown = Index();
		IDetailCategoryBuilder& Category = Layout.EditCategory(TEXT("ChiffonLayer"), LOCTEXT("LayerCategory", "Selected Layer"), ECategoryPriority::Important);
		if (Array && Shown >= 0 && uint32(Shown) < Num)
		{
			const TSharedRef<IPropertyHandle> Element = Array->GetElement(Shown);
			uint32 Children = 0;
			Element->GetNumChildren(Children);
			for (uint32 Child = 0; Child < Children; ++Child)
			{
				const TSharedPtr<IPropertyHandle> Handle = Element->GetChildHandle(Child);
				const FProperty* Property = Handle ? Handle->GetProperty() : nullptr;
				if (!Property || Property->GetFName() == GET_MEMBER_NAME_CHECKED(FChiffonMaskLayer, bEnabled) || Property->GetFName() == GET_MEMBER_NAME_CHECKED(FChiffonMaskLayer, Blend))
				{
					continue;
				}
				Category.AddProperty(Handle);
			}
		}
		for (const FName Name : Categories)
		{
			Layout.HideCategory(Name);
		}
	}

private:
	TFunction<int32()> Index;
};

struct FChiffonSettingEditor::FHoverMesh
{
	using FAdapter = UE::Geometry::TIndexVectorMeshArrayAdapter<FIntVector, double>;
	FAdapter Mesh;
	UE::Geometry::TMeshAABBTree3<FAdapter> Tree;

	FHoverMesh(const TArray<FVector>& Positions, const TArray<FIntVector>& Triangles)
		: Mesh(&Positions, &Triangles), Tree(&Mesh) {}
};

FChiffonSettingEditor::FChiffonSettingEditor() = default;

FChiffonSettingEditor::~FChiffonSettingEditor()
{
	// During engine shutdown the delegates and UObjects may already be gone.
	if (UObjectInitialized() && !GExitPurge && !IsEngineExitRequested())
	{
		ReleaseEditorHooks();
	}
}

void FChiffonSettingEditor::OnClose()
{
	ReleaseEditorHooks();
	FAssetEditorToolkit::OnClose();
}

void FChiffonSettingEditor::ReleaseEditorHooks()
{
	if (bStroking && GEditor)
	{
		GEditor->EndTransaction();
		bStroking = false;
	}
	if (PropertyChangedHandle.IsValid())
	{
		FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(PropertyChangedHandle);
		PropertyChangedHandle.Reset();
	}
	if (GEditor)
	{
		GEditor->UnregisterForUndo(this);
	}
}

void FChiffonSettingEditor::Init(EToolkitMode::Type Mode, const TSharedPtr<IToolkitHost>& InToolkitHost, UChiffonDeformer* InDeformer)
{
	Deformer = InDeformer;
	Deformer->SetFlags(RF_Transactional);
	SelectedSwing = Deformer->Settings.IsEmpty() ? INDEX_NONE : 0;
	Setting = Deformer->Settings.IsEmpty() ? nullptr : Deformer->Settings[0].Get();
	SelectedLayer = Setting && !Setting->MaskLayers.IsEmpty() ? 0 : INDEX_NONE;
	for (UChiffonSetting* Swing : Deformer->Settings)
	{
		if (Swing)
		{
			Swing->SetFlags(RF_Transactional);
		}
	}
	GEditor->RegisterForUndo(this);

	PreviewScene = MakeShared<FAdvancedPreviewScene>(FPreviewScene::ConstructionValues());
	PreviewComponent = NewObject<UChiffonPreviewMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	PreviewScene->AddComponent(PreviewComponent, FTransform::Identity);
	PreviewComponent->SetUpdateAnimationInEditor(true);
	CompareComponent = NewObject<USkeletalMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	PreviewScene->AddComponent(CompareComponent, FTransform::Identity);
	CompareComponent->SetUpdateAnimationInEditor(true);
	CompareComponent->SetVisibility(false);
	OverlayComponent = NewObject<UProceduralMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	OverlayComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	OverlayComponent->SetCastShadow(false);
	OverlayMaterial = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
	UMaterialExpressionVertexColor* VertexColor = NewObject<UMaterialExpressionVertexColor>(OverlayMaterial);
	OverlayMaterial->GetExpressionCollection().AddExpression(VertexColor);
	OverlayMaterial->GetEditorOnlyData()->BaseColor.Expression = VertexColor;
	OverlayMaterial->TwoSided = true;
	OverlayMaterial->PostEditChange();
	OverlayComponent->SetMaterial(0, OverlayMaterial);
	PreviewScene->AddComponent(OverlayComponent, FTransform::Identity);

	const TWeakPtr<FChiffonSettingEditor> WeakThis = StaticCastSharedRef<FChiffonSettingEditor>(AsShared());
	Viewport = SNew(SChiffonSettingViewport, WeakThis, PreviewScene);

	ResolveTarget();
	LoadMesh();
	RefreshMask();
	PropertyChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddRaw(this, &FChiffonSettingEditor::OnObjectPropertyChanged);
	RebuildPreviewCache();

	const TSharedRef<FTabManager::FLayout> Layout = FTabManager::NewLayout(TEXT("ChiffonEditor_Layout_v1"))
		->AddArea(FTabManager::NewPrimaryArea()->SetOrientation(Orient_Horizontal)
			->Split(FTabManager::NewStack()->SetSizeCoefficient(0.17f)->SetHideTabWell(true)->AddTab(SwingsTabId, ETabState::OpenedTab))
			->Split(FTabManager::NewStack()->SetSizeCoefficient(0.5f)->SetHideTabWell(true)->AddTab(ViewportTabId, ETabState::OpenedTab))
			->Split(FTabManager::NewStack()->SetSizeCoefficient(0.33f)->SetHideTabWell(true)->AddTab(InspectorTabId, ETabState::OpenedTab)));
	InitAssetEditor(Mode, InToolkitHost, TEXT("ChiffonEditorApp"), Layout, true, true, Deformer);
}

bool FChiffonSettingEditor::SavePreviewImage(const FString& Path, FString& OutInfo)
{
	const TSharedPtr<FChiffonSettingViewportClient> Client = Viewport ? Viewport->GetClient() : nullptr;
	FViewport* Target = Client ? Client->Viewport : nullptr;
	OutInfo = FString::Printf(TEXT("meshValid=%d previewValid=%d view=%d overlayVertices=%d overlayVisible=%d componentVisible=%d camera=%s status=%s"),
		bMeshValid, bPreviewValid, int32(View), OverlayColors.Num(), OverlayComponent && OverlayComponent->IsVisible(), PreviewComponent && PreviewComponent->IsVisible(),
		Client ? *Client->GetViewLocation().ToString() : TEXT("none"), *Status.ToString());
	OutInfo += TEXT(" cache=") + CacheStatus.ToString();
	OutInfo += TEXT(" performance=") + GetPerformanceText().ToString();
	OutInfo += FString::Printf(TEXT(" showPhysicsAsset=%d showPerformance=%d graphSamples=%d graphSpan=%.2f"), bShowPhysicsAsset, bShowPerformance,
		PerformanceHistory.Num(), PerformanceHistory.Num() > 1 ? PerformanceHistory.Last().UpdatedAt - PerformanceHistory[0].UpdatedAt : 0.0);
	OutInfo += FString::Printf(TEXT(" pieces=%d unpinned=%d"), bPreviewValid ? Preview.Pieces : -1, bPreviewValid ? Preview.UnpinnedPieces : -1);
	if (!Target || Target->GetSizeXY().X <= 0 || Target->GetSizeXY().Y <= 0)
	{
		OutInfo += TEXT(" (viewport has no size)");
		return false;
	}
	// Render now: background editors throttle viewport updates.
	Target->Draw(false);
	FlushRenderingCommands();
	TArray<FColor> Pixels;
	if (!Target->ReadPixels(Pixels))
	{
		return false;
	}
	for (FColor& Pixel : Pixels)
	{
		Pixel.A = 255;
	}
	TArray64<uint8> Png;
	FImageUtils::PNGCompressImageArray(Target->GetSizeXY().X, Target->GetSizeXY().Y, Pixels, Png);
	return FFileHelper::SaveArrayToFile(Png, *Path);
}

void FChiffonSettingEditor::SetView(EChiffonMaskView NewView)
{
	if (bStroking) EndStroke();
	if (View != NewView) PerformanceHistory.Reset();
	View = NewView;
	ClearHover();
	if (View == EChiffonMaskView::Layer)
	{
		// The layer's own value is computed on demand.
		SoloLayer = SoloLayer == INDEX_NONE ? SelectedLayer : SoloLayer;
		RefreshMask();
		return;
	}
	UpdateMotionPreview();
	RebuildOverlayColors();
}

FName FChiffonSettingEditor::GetToolkitFName() const
{
	return TEXT("ChiffonEditor");
}

FText FChiffonSettingEditor::GetBaseToolkitName() const
{
	return LOCTEXT("EditorName", "Chiffon Editor");
}

FString FChiffonSettingEditor::GetWorldCentricTabPrefix() const
{
	return TEXT("Chiffon ");
}

FLinearColor FChiffonSettingEditor::GetWorldCentricTabColorScale() const
{
	return FLinearColor(0.95f, 0.55f, 0.2f, 0.5f);
}

void FChiffonSettingEditor::RegisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
	WorkspaceMenuCategory = InTabManager->AddLocalWorkspaceMenuCategory(LOCTEXT("WorkspaceMenuName", "Chiffon"));
	FAssetEditorToolkit::RegisterTabSpawners(InTabManager);
	InTabManager->RegisterTabSpawner(ViewportTabId, FOnSpawnTab::CreateSP(this, &FChiffonSettingEditor::SpawnViewportTab))
		.SetDisplayName(LOCTEXT("ViewportTab", "Preview"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(SwingsTabId, FOnSpawnTab::CreateSP(this, &FChiffonSettingEditor::SpawnSwingsTab))
		.SetDisplayName(LOCTEXT("SwingsTab", "Swings"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(InspectorTabId, FOnSpawnTab::CreateSP(this, &FChiffonSettingEditor::SpawnInspectorTab))
		.SetDisplayName(LOCTEXT("InspectorTab", "Swing"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef());
}

void FChiffonSettingEditor::UnregisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
	FAssetEditorToolkit::UnregisterTabSpawners(InTabManager);
	InTabManager->UnregisterTabSpawner(ViewportTabId);
	InTabManager->UnregisterTabSpawner(InspectorTabId);
	InTabManager->UnregisterTabSpawner(SwingsTabId);
}

void FChiffonSettingEditor::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(Setting);
	Collector.AddReferencedObject(Mesh);
	Collector.AddReferencedObject(Cache);
	Collector.AddReferencedObject(PreviewComponent);
	Collector.AddReferencedObject(OverlayComponent);
	Collector.AddReferencedObject(OverlayMaterial);
	Collector.AddReferencedObject(Deformer);
	Collector.AddReferencedObject(CompareComponent);
	Collector.AddReferencedObject(PreviewAnimation);
	Collector.AddReferencedObject(DeformerMesh);
}

TSharedRef<SDockTab> FChiffonSettingEditor::SpawnViewportTab(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab).Label(LOCTEXT("ViewportTab", "Preview"))
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().FillHeight(1.0f)[Viewport.ToSharedRef()]
		+ SVerticalBox::Slot().AutoHeight()[BuildPlaybackBar()]
		+ SVerticalBox::Slot().AutoHeight()[BuildIssuesBar()]
	];
}

TSharedRef<SDockTab> FChiffonSettingEditor::SpawnSwingsTab(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab).Label(LOCTEXT("SwingsTab", "Swings"))[BuildSwingPanel()];
}

TSharedRef<SDockTab> FChiffonSettingEditor::SpawnInspectorTab(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab).Label(LOCTEXT("InspectorTab", "Swing"))[BuildInspector()];
}

void FChiffonSettingEditor::ResolveTarget()
{
	Mesh = Deformer ? Deformer->Mesh.Get() : nullptr;
	// The first simulated LOD is the one that is previewed and painted.
	LOD = Deformer && !Deformer->LODs.IsEmpty() ? FMath::Max(0, Deformer->LODs[0]) : 0;
	UChiffonCookLibrary::SyncCaches(Deformer);
	Cache = UChiffonCookLibrary::FindCache(Deformer, LOD);
	WeldTolerance = Deformer ? Deformer->WeldTolerance : 0.0f;
}

void FChiffonSettingEditor::LoadMesh()
{
	bMeshValid = false;
	bPreviewValid = false;
	bHasBody = false;
	HoverMesh.Reset();
	CookMesh = {};
	Body = {};
	OverlayPositions.Reset();
	OverlayNormals.Reset();
	OverlayColors.Reset();
	bOverlayCreated = false;
	OverlayComponent->ClearAllMeshSections();
	ClearHover();
	PreviewComponent->SetSkeletalMeshAsset(Mesh);
	CompareComponent->SetSkeletalMeshAsset(Mesh);
	if (PreviewAnimation && (!Mesh || !Mesh->GetSkeleton() || !Mesh->GetSkeleton()->IsCompatibleForEditor(PreviewAnimation->GetSkeleton())))
	{
		PreviewAnimation = nullptr;
	}
	if (Mesh)
	{
		PreviewComponent->SetForcedLOD(LOD + 1);
		CompareComponent->SetForcedLOD(LOD + 1);
	}
	UpdateMotionPreview();
	if (!Mesh)
	{
		Status = LOCTEXT("NoMesh", "Set the character's mesh (Character, on the left).");
		return;
	}
	FString Error;
	if (!FChiffonCooker::ReadMesh(Mesh, LOD, CookMesh, Error))
	{
		Status = FText::Format(LOCTEXT("ReadFailed", "Cannot read {0} LOD {1}: {2}"), FText::FromString(Mesh->GetName()), LOD, FText::FromString(Error));
		return;
	}
	if (Cache && !FChiffonCooker::ReadBody(*Cache, Body, bHasBody, Error))
	{
		bHasBody = false;
	}
	bMeshValid = true;

	const int32 NumVertices = CookMesh.Vertices.Num();
	if (!FChiffonCooker::BuildWeldMap(CookMesh, WeldTolerance, WeldRoot, Error))
	{
		bMeshValid = false;
		Status = FText::FromString(Error);
		return;
	}
	WeldMembers.Reset();
	for (int32 Vertex = 0; Vertex < NumVertices; ++Vertex)
	{
		WeldMembers.FindOrAdd(WeldRoot[Vertex]).Add(Vertex);
	}
	Neighbors.Reset();
	Neighbors.SetNum(NumVertices);
	TArray<FVector3f> RootNormals;
	RootNormals.Init(FVector3f::ZeroVector, NumVertices);
	for (const FIntVector& Triangle : CookMesh.Triangles)
	{
		const FVector3f A = CookMesh.Vertices[Triangle.X].Position, B = CookMesh.Vertices[Triangle.Y].Position, C = CookMesh.Vertices[Triangle.Z].Position;
		const FVector3f FaceNormal = FVector3f::CrossProduct(C - A, B - A);
		for (int32 Corner = 0; Corner < 3; ++Corner)
		{
			RootNormals[WeldRoot[Triangle[Corner]]] += FaceNormal;
			Neighbors[Triangle[Corner]].AddUnique(Triangle[(Corner + 1) % 3]);
			Neighbors[Triangle[Corner]].AddUnique(Triangle[(Corner + 2) % 3]);
		}
	}
	Normals.SetNum(NumVertices);
	OverlayPositions.SetNum(NumVertices);
	OverlayNormals.SetNum(NumVertices);
	for (int32 Vertex = 0; Vertex < NumVertices; ++Vertex)
	{
		Normals[Vertex] = RootNormals[WeldRoot[Vertex]].GetSafeNormal();
		OverlayPositions[Vertex] = FVector(CookMesh.Vertices[Vertex].Position);
		OverlayNormals[Vertex] = FVector(Normals[Vertex]);
	}

	BuildHoverMesh();

	FBox Bounds(ForceInit);
	for (const FChiffonCookVertex& Vertex : CookMesh.Vertices)
	{
		Bounds += FVector(Vertex.Position);
	}
	if (Viewport && Viewport->GetClient() && Bounds.IsValid)
	{
		Viewport->GetClient()->FocusViewportOnBox(Bounds, true);
	}
}

void FChiffonSettingEditor::RefreshMask()
{
	// The cache may have been rebuilt with other settings; keep the simulated preview in step.
	UpdateMotionPreview();
	if (bMeshValid && !Setting)
	{
		bPreviewValid = false;
		Status = LOCTEXT("NoSwing", "Add a swing (Swings, on the left).");
	}
	else if (bMeshValid)
	{
		FString Error;
		bPreviewValid = FChiffonCooker::ComputePreview(CookMesh, bHasBody ? &Body : nullptr, Setting, WeldTolerance, Preview, Error,
			View == EChiffonMaskView::Layer ? SoloLayer : INDEX_NONE, Deformer->Settings);
		if (bPreviewValid)
		{
			SelectedCount = PinnedCount = PartialCount = FreeCount = 0;
			for (int32 Vertex = 0; Vertex < Preview.Selected.Num(); ++Vertex)
			{
				if (!Preview.Selected[Vertex])
				{
					continue;
				}
				++SelectedCount;
				const float Value = Preview.Final[Vertex];
				++(Value <= 0.0f ? PinnedCount : Value >= 1.0f ? FreeCount : PartialCount);
			}
			if (Setting->IsFollower())
			{
				int32 Bound = 0;
				for (const auto& Binding : Preview.FollowBindings) Bound += Binding.Vertices.Y != INDEX_NONE;
				Status = FText::Format(LOCTEXT("FollowSummary", "{0} of {1} selected vertices bound to the target."), Bound, SelectedCount);
			}
			else Status = FText::Format(LOCTEXT("Summary", "{0} of {1} vertices are simulated."), SelectedCount, Preview.Selected.Num());
		}
		else
		{
			Status = FText::Format(LOCTEXT("PreviewFailed", "Mask preview failed: {0}"), FText::FromString(Error));
		}
	}
	RebuildOverlayColors();
}

void FChiffonSettingEditor::RebuildOverlayColors()
{
	if (PreviewComponent)
	{
		PreviewComponent->SetVisibility(View == EChiffonMaskView::Model || !bMeshValid || IsMotionPreview());
	}
	OverlayComponent->SetVisibility(bMeshValid && View != EChiffonMaskView::Model && !IsMotionPreview());
	RedrawPreview();
	if (!bMeshValid)
	{
		return;
	}
	const FLinearColor Unsimulated(0.18f, 0.18f, 0.18f);
	const int32 NumVertices = CookMesh.Vertices.Num();
	OverlayColors.SetNum(NumVertices);
	for (int32 Vertex = 0; Vertex < NumVertices; ++Vertex)
	{
		const bool bSelected = bPreviewValid && Preview.Selected[Vertex];
		FLinearColor Color = Unsimulated;
		switch (View)
		{
		case EChiffonMaskView::FinalMask:
			Color = bSelected ? MaskColor(Preview.Final[Vertex]) : Unsimulated;
			break;
		case EChiffonMaskView::PresetMask:
			Color = bSelected ? MaskColor(Preview.Preset[Vertex]) : Unsimulated;
			break;
		case EChiffonMaskView::Layer:
		{
			// A painted layer is read directly, so strokes show at once.
			const FChiffonMaskLayer* Solo = Setting && Setting->MaskLayers.IsValidIndex(SoloLayer) ? &Setting->MaskLayers[SoloLayer] : nullptr;
			float Value = bPreviewValid && Preview.Solo.IsValidIndex(Vertex) ? Preview.Solo[Vertex] : 1.0f;
			if (Solo && Solo->Source == EChiffonMaskSource::VertexColor && Solo->PaintValues.Num() == NumVertices)
			{
				Value = Solo->bInvert ? 1.0f - Solo->PaintValues[Vertex] : Solo->PaintValues[Vertex];
			}
			Color = MaskColor(Value) * (bSelected ? 1.0f : 0.45f);
			break;
		}
		case EChiffonMaskView::Selection:
			Color = !bSelected ? Unsimulated : Preview.Unpinned[Vertex] ? FLinearColor(0.9f, 0.08f, 0.08f) : FLinearColor(1.0f, 0.55f, 0.1f);
			break;
		case EChiffonMaskView::SkinWeight:
			Color = bPreviewValid && Preview.SkinWeight[Vertex] >= 0.0f ? MaskColor(Preview.SkinWeight[Vertex]) : Unsimulated;
			break;
		default:
			break;
		}
		if (HighlightBone != INDEX_NONE)
		{
			float Weight = 0.0f;
			for (const TPair<int32, float>& Pair : CookMesh.Vertices[Vertex].Weights)
			{
				if (Pair.Key == HighlightBone)
				{
					Weight += Pair.Value;
				}
			}
			Color = FMath::Lerp(Color * 0.7f, FLinearColor(0.1f, 0.9f, 1.0f), Weight > 0.0f ? 0.35f + 0.65f * FMath::Min(Weight, 1.0f) : 0.0f);
		}
		OverlayColors[Vertex] = Color;
		OverlayColors[Vertex].A = 1.0f;
	}
	const TArray<FVector2D> NoUV;
	const TArray<FProcMeshTangent> NoTangents;
	if (!bOverlayCreated)
	{
		TArray<int32> Indices;
		Indices.Reserve(CookMesh.Triangles.Num() * 3);
		for (const FIntVector& Triangle : CookMesh.Triangles)
		{
			Indices.Append({ Triangle.X, Triangle.Y, Triangle.Z });
		}
		OverlayComponent->CreateMeshSection_LinearColor(0, OverlayPositions, Indices, OverlayNormals, NoUV, OverlayColors, NoTangents, false, false);
		bOverlayCreated = true;
	}
	else
	{
		OverlayComponent->UpdateMeshSection_LinearColor(0, OverlayPositions, OverlayNormals, NoUV, OverlayColors, NoTangents, false);
	}
}

void FChiffonSettingEditor::DrawOverlay(FPrimitiveDrawInterface* PDI)
{
	if (bPreviewValid && Setting && Setting->IsFollower() && View == EChiffonMaskView::Selection)
	{
		for (const auto& Binding : Preview.FollowBindings)
		{
			const auto& V = Binding.Vertices;
			if (V.Y == INDEX_NONE)
			{
				PDI->DrawPoint(OverlayPositions[V.X], FLinearColor::Red, 4, SDPG_Foreground);
				continue;
			}
			const FVector& A = OverlayPositions[V.Y];
			const FVector& B = OverlayPositions[V.Z];
			const FVector& C = OverlayPositions[V.W];
			const FVector Closest = A + (B - A) * Binding.Coordinates.X + (C - A) * Binding.Coordinates.Y;
			PDI->DrawLine(OverlayPositions[V.X], Closest, FLinearColor::Green, SDPG_Foreground);
			PDI->DrawLine(A, B, FLinearColor::Yellow, SDPG_Foreground);
			PDI->DrawLine(B, C, FLinearColor::Yellow, SDPG_Foreground);
			PDI->DrawLine(C, A, FLinearColor::Yellow, SDPG_Foreground);
		}
	}
	if (ActiveTab == 3 && bShowPhysicsAsset)
	{
		DrawCollisionShapes(PDI);
	}
	if (bHover && IsPaintEnabled())
	{
		FVector AxisX, AxisY;
		HoverNormal.FindBestAxisVectors(AxisX, AxisY);
		const FLinearColor Color = bStrokeInvert && bStroking ? MaskColor(1.0f - BrushValue) : MaskColor(BrushValue);
		DrawCircle(PDI, HoverPoint, AxisX, AxisY, FLinearColor::White, BrushRadius, 48, SDPG_Foreground, 1.5f);
		DrawCircle(PDI, HoverPoint, AxisX, AxisY, Color, BrushRadius * 0.5f, 32, SDPG_Foreground, 1.0f);
	}
}

void FChiffonSettingEditor::RedrawPreview()
{
	if (const TSharedPtr<FChiffonSettingViewportClient> Client = Viewport ? Viewport->GetClient() : nullptr)
	{
		Client->Invalidate();
	}
}

bool FChiffonSettingEditor::IsMotionPreview() const
{
	return View == EChiffonMaskView::Model &&
		(ClothPreview != EChiffonClothPreview::Off || (!bReferencePose && PreviewAnimation != nullptr) || SwayAmplitude > 0.0f);
}

void FChiffonSettingEditor::SetMotionPreview(EChiffonClothPreview NewMode, UAnimationAsset* NewAnimation, float NewSwayAmplitude, float NewAnimationSpeed)
{
	AnimationSpeed = FMath::Clamp(NewAnimationSpeed, 0.05f, 3.0f);
	ClothPreview = NewMode;
	if (NewMode != EChiffonClothPreview::SideBySide)
	{
		bClothInNormalView = NewMode == EChiffonClothPreview::Simulated;
	}
	const bool bAnimationChanged = PreviewAnimation != NewAnimation;
	PreviewAnimation = NewAnimation;
	bReferencePose = NewAnimation == nullptr;
	SwayAmplitude = FMath::Max(0.0f, NewSwayAmplitude);
	if (bAnimationChanged) bAnimationPlaying = true;
	SetView(EChiffonMaskView::Model);
	if (bAnimationChanged) RestartPreviewAnimation();
	else ResetCloth();
}

FVector FChiffonSettingEditor::GetScreenRight() const
{
	if (const TSharedPtr<FChiffonSettingViewportClient> Client = Viewport ? Viewport->GetClient() : nullptr)
	{
		return FRotationMatrix(FRotator(0.0, Client->GetViewRotation().Yaw, 0.0)).GetUnitAxis(EAxis::Y);
	}
	return FVector::RightVector;
}

void FChiffonSettingEditor::UpdateMotionPreview()
{
	if (!PreviewComponent || !CompareComponent || !Deformer)
	{
		return;
	}
	if (!PreviewComponent->GetSkinnedAsset())
	{
		CompareComponent->SetVisibility(false);
		RedrawPreview();
		return;
	}

	if (ClothPreview != EChiffonClothPreview::Off) PreviewGuardWarning = FText::GetEmpty();
	PreviewGuard.Reset();
	GuardSource.Reset();

	// Animation: single-node playback of the chosen asset, or the reference pose.
	UAnimSingleNodeInstance* Single = PreviewComponent->GetSingleNodeInstance();
	if (!Single || Single->GetCurrentAsset() != PreviewAnimation)
	{
		PreviewComponent->PlayAnimation(PreviewAnimation, true);
		Single = PreviewComponent->GetSingleNodeInstance();
	}
	UpdatePreviewPlayback();

	// Cloth: the character's own deformer runs on the preview.
	const bool bCanSimulate = Cache && Cache->Mesh == Mesh && Cache->LOD == LOD && !Cache->BuiltSettings.IsEmpty();
	const bool bSimulate = View == EChiffonMaskView::Model && bCanSimulate && ClothPreview != EChiffonClothPreview::Off;
	if (bSimulate)
	{
		if (DeformerState != 1 || DeformerMesh != Mesh)
		{
			PreviewComponent->SetMeshDeformer(Deformer);
			DeformerState = 1;
		}
	}
	else if (DeformerState != 0 || DeformerMesh != Mesh)
	{
		// Explicitly none, so a default deformer on the mesh asset does not run either.
		PreviewComponent->SetMeshDeformer(nullptr);
		CompareComponent->SetMeshDeformer(nullptr);
		DeformerState = 0;
	}
	DeformerMesh = Mesh;
	if (!bWasMotionPreview && IsMotionPreview()) ClearHover();
	bWasMotionPreview = IsMotionPreview();

	// Side by side: a plain copy following the same pose; simulated on the screen-right, plain on the screen-left.
	const bool bCompare = View == EChiffonMaskView::Model && ClothPreview == EChiffonClothPreview::SideBySide;
	CompareComponent->SetVisibility(bCompare);
	CompareComponent->SetLeaderPoseComponent(bCompare ? PreviewComponent.Get() : nullptr);
	CompareOffset = FVector::ZeroVector;
	if (bCompare)
	{
		const FVector Right = GetScreenRight();
		const FVector Extent = Mesh->GetBounds().BoxExtent;
		const double Width = FMath::Abs(Right.X) * Extent.X + FMath::Abs(Right.Y) * Extent.Y;
		CompareOffset = Right * FMath::Max(Width * 1.1, 20.0);
	}
	SwayAxis = CompareOffset.IsNearlyZero() ? GetScreenRight() : CompareOffset.GetSafeNormal();
	PlaceComponents();
	RebuildOverlayColors();
}

void FChiffonSettingEditor::PlaceComponents()
{
	if (!PreviewComponent || !CompareComponent)
	{
		return;
	}
	const FVector Sway = View == EChiffonMaskView::Model && SwayAmplitude > 0.0f
		? SwayAxis * (SwayAmplitude * FMath::Sin(UE_TWO_PI * SwayTime / FMath::Max(SwayPeriod, 0.1f)))
		: FVector::ZeroVector;
	PreviewComponent->SetWorldLocation(Sway + CompareOffset);
	CompareComponent->SetWorldLocation(Sway - CompareOffset);
}

void FChiffonSettingEditor::TickPreview(float DeltaSeconds)
{
	if (UChiffonDeformerInstance* Instance = GetPreviewDeformerInstance())
	{
		Instance->SetCollectPreviewPerformance((bShowPerformance || bAutoDisableHeavyCloth) && ClothPreview != EChiffonClothPreview::Off);
	}
	if (Viewport && Viewport->GetClient() && !Viewport->GetClient()->IsVisible())
	{
		PerformanceHistory.Reset();
		if (Comparison.Active()) StopComparison(TEXT("Preview hidden. Run comparison again."), false);
	}
	AdvanceComparison();
	UpdatePreviewGuard();
	if (RebuildDueTime > 0.0 && FPlatformTime::Seconds() >= RebuildDueTime && !bStroking && !bStrengthSliding && !(GEditor && GEditor->IsTransactionActive()))
	{
		RebuildPreviewCache();
	}
	if (IsMotionPreview() != bWasMotionPreview)
	{
		// Sway was turned on or off from its spin box: switch between the mask overlay and the posed model.
		UpdateMotionPreview();
	}
	if (View == EChiffonMaskView::Model && !Comparison.Active() && bAnimationPlaying && !bAnimationScrubbing && SwayAmplitude > 0.0f)
	{
		SwayTime += DeltaSeconds;
	}
	if (UAnimSingleNodeInstance* Single = PreviewAnimation && PreviewComponent ? PreviewComponent->GetSingleNodeInstance() : nullptr)
	{
		// Follows the speed spin box while it is dragged.
		Single->SetPlayRate(AnimationSpeed);
	}
	PlaceComponents();
}

float FChiffonSettingEditor::GetPreviewFOV() const
{
	const auto Client = Viewport ? Viewport->GetClient() : nullptr;
	return Client ? Client->ViewFOV : 45.0f;
}

void FChiffonSettingEditor::SetPreviewFOV(float Degrees)
{
	if (const auto Client = Viewport ? Viewport->GetClient() : nullptr)
	{
		Client->ViewFOV = Client->FOVAngle = Degrees;
		Client->Invalidate();
	}
}

void FChiffonSettingEditor::ResetCloth()
{
	if (PreviewComponent && DeformerState == 1)
	{
		// A new deformer instance starts again from the skinned pose.
		PreviewComponent->SetMeshDeformer(Deformer);
	}
	RedrawPreview();
}

void FChiffonSettingEditor::DrawHud(FCanvas& Canvas)
{
	const UFont* Font = GEngine ? GEngine->GetSmallFont() : nullptr;
	if (!Font)
	{
		return;
	}
	double Y = 36.0;
	auto Line = [&](const FText& Text)
	{
		Canvas.DrawShadowedString(10.0, Y, Text.ToString(), Font, FLinearColor::White);
		Y += 16.0;
	};
	if (bShowPerformance && View == EChiffonMaskView::Model)
	{
		UpdatePerformanceHistory();
		TArray<FString> Lines;
		GetPerformanceText().ToString().ParseIntoArrayLines(Lines);
		for (const FString& Text : Lines) Line(FText::FromString(Text));
		Y += DrawPerformanceGraph(Canvas, Y + 4.0, Font);
		Y += DrawComparison(Canvas, Y + 6.0, Font);
		Y += 8.0;
	}
	if (bPreviewValid && Setting && !Setting->IsFollower() && Preview.Selected.IsValidIndex(HoverVertex))
	{
		FNumberFormattingOptions Format;
		Format.MinimumFractionalDigits = 2;
		Format.MaximumFractionalDigits = 2;
		const float Weight = Preview.SkinWeight[HoverVertex];
		Line(FText::Format(LOCTEXT("HoverVertex", "Vertex {0}: {1}"), HoverVertex,
			Preview.Selected[HoverVertex] ? LOCTEXT("Simulated", "simulated") : LOCTEXT("NotSimulated", "not simulated")));
		Line(FText::Format(LOCTEXT("HoverMaskValues", "Final {0}   Presets {1}"),
			FText::AsNumber(Preview.Final[HoverVertex], &Format), FText::AsNumber(Preview.Preset[HoverVertex], &Format)));
		if (View == EChiffonMaskView::Layer && Preview.Solo.IsValidIndex(HoverVertex))
		{
			Line(FText::Format(LOCTEXT("HoverLayer", "Selected layer {0}"), FText::AsNumber(Preview.Solo[HoverVertex], &Format)));
		}
		if (Weight >= 0.0f)
		{
			Line(FText::Format(LOCTEXT("HoverWeight", "Skin weight {0} ({1})"), FText::AsNumber(Weight, &Format), FText::FromString(Preview.SkinWeightBones)));
		}
	}
	if (IsBonePickEnabled())
	{
		if (CookMesh.BoneNames.IsValidIndex(HighlightBone))
		{
			const FName Bone = CookMesh.BoneNames[HighlightBone];
			Line(FText::Format(Setting->SelectionBones.Contains(Bone) ? LOCTEXT("HudBoneListed", "Bone {0}: in the list (click removes it)") : LOCTEXT("HudBone", "Bone {0} (click adds it)"), FText::FromName(Bone)));
		}
		Line(LOCTEXT("PickHelp", "Click: add or remove the bone under the mouse   Shift: with the bones below it   Alt + drag / right drag: camera"));
	}
	if (View == EChiffonMaskView::Model && ClothPreview == EChiffonClothPreview::SideBySide)
	{
		Line(LOCTEXT("HudSideBySide", "Left: normal skinning   Right: simulated"));
	}
	if (IsPaintEnabled())
	{
		Line(LOCTEXT("PaintHelp", "Left drag: paint   Shift: opposite value   [ ]: brush size   Alt + drag / right drag: camera"));
	}
}

void FChiffonSettingEditor::BuildHoverMesh()
{
	if (!CookMesh.Triangles.IsEmpty())
	{
		HoverMesh = MakeUnique<FHoverMesh>(OverlayPositions, CookMesh.Triangles);
	}
}

void FChiffonSettingEditor::UpdateHover(const FVector& Origin, const FVector& Direction)
{
	ON_SCOPE_EXIT { UpdateBoneHighlight(); };
	bHover = false;
	HoverVertex = INDEX_NONE;
	if (!HoverMesh || IsMotionPreview())
	{
		return;
	}
	const FRay3d Ray(Origin, Direction);
	double Best;
	int32 BestTriangle;
	if (!HoverMesh->Tree.FindNearestHitTriangle(Ray, Best, BestTriangle))
	{
		return;
	}
	const FIntVector& Triangle = CookMesh.Triangles[BestTriangle];
	HoverPoint = Ray.PointAt(Best);
	const FVector3d A(CookMesh.Vertices[Triangle.X].Position), B(CookMesh.Vertices[Triangle.Y].Position), C(CookMesh.Vertices[Triangle.Z].Position);
	HoverNormal = FVector::CrossProduct(B - A, C - A).GetSafeNormal();
	if (FVector::DotProduct(HoverNormal, Direction) > 0.0)
	{
		HoverNormal = -HoverNormal;
	}
	double Nearest = TNumericLimits<double>::Max();
	for (int32 Corner = 0; Corner < 3; ++Corner)
	{
		const double Distance = FVector::DistSquared(HoverPoint, FVector(CookMesh.Vertices[Triangle[Corner]].Position));
		if (Distance < Nearest)
		{
			Nearest = Distance;
			HoverVertex = Triangle[Corner];
		}
	}
	bHover = true;
}

void FChiffonSettingEditor::ClearHover()
{
	bHover = false;
	HoverVertex = INDEX_NONE;
	UpdateBoneHighlight();
}

bool FChiffonSettingEditor::IsPaintEnabled() const
{
	return bPaintMode && ActiveTab == 1 && bMeshValid && !IsMotionPreview() && IsPaintLayerSelected();
}

bool FChiffonSettingEditor::BeginStroke(bool bInvert)
{
	if (!IsPaintEnabled() || !bHover || !GEditor)
	{
		return false;
	}
	bStroking = true;
	bStrokeInvert = bInvert;
	bHasLastDab = false;
	GEditor->BeginTransaction(LOCTEXT("PaintStroke", "Paint Chiffon Mask"));
	Setting->Modify();
	FChiffonMaskLayer& Layer = Setting->MaskLayers[SelectedLayer];
	AlignPaint(Layer, Layer.Blend == EChiffonMaskBlend::Maximum ? 0.0f : 1.0f);
	ContinueStroke();
	return true;
}

void FChiffonSettingEditor::ContinueStroke()
{
	if (!bStroking || !bHover)
	{
		return;
	}
	if (bHasLastDab && FVector::Dist(HoverPoint, LastDab) < BrushRadius * 0.25f)
	{
		return;
	}
	ApplyDab(FVector3f(HoverPoint));
	LastDab = HoverPoint;
	bHasLastDab = true;
	RebuildOverlayColors();
}

void FChiffonSettingEditor::EndStroke()
{
	if (!bStroking)
	{
		return;
	}
	bStroking = false;
	if (GEditor)
	{
		GEditor->EndTransaction();
	}
	// Like any other mask edit: the preview is recomputed and the cook cache rebuilt.
	NotifySettingEdited();
}

void FChiffonSettingEditor::ApplyDab(const FVector3f& Center)
{
	if (!IsPaintLayerSelected() || Setting->MaskLayers[SelectedLayer].PaintValues.Num() != CookMesh.Vertices.Num())
	{
		return;
	}
	TArray<float>& Values = Setting->MaskLayers[SelectedLayer].PaintValues;
	const float Target = bStrokeInvert ? 1.0f - BrushValue : BrushValue;
	const float RadiusSquared = BrushRadius * BrushRadius;
	TArray<int32> Touched;
	TArray<float> Falloff;
	for (int32 Vertex = 0; Vertex < CookMesh.Vertices.Num(); ++Vertex)
	{
		const float DistanceSquared = FVector3f::DistSquared(CookMesh.Vertices[Vertex].Position, Center);
		if (DistanceSquared < RadiusSquared)
		{
			Touched.Add(Vertex);
			Falloff.Add(FMath::Square(1.0f - DistanceSquared / RadiusSquared));
		}
	}
	TArray<float> Goals;
	Goals.SetNum(Touched.Num());
	for (int32 Index = 0; Index < Touched.Num(); ++Index)
	{
		Goals[Index] = Target;
		if (BrushMode == EChiffonBrushMode::Smooth)
		{
			const TArray<int32>& Around = Neighbors[Touched[Index]];
			float Sum = Values[Touched[Index]];
			for (const int32 Other : Around)
			{
				Sum += Values[Other];
			}
			Goals[Index] = Sum / float(Around.Num() + 1);
		}
	}
	TSet<int32> Roots;
	for (int32 Index = 0; Index < Touched.Num(); ++Index)
	{
		float& Value = Values[Touched[Index]];
		Value = FMath::Clamp(Value + (Goals[Index] - Value) * BrushStrength * Falloff[Index], 0.0f, 1.0f);
		Roots.Add(WeldRoot[Touched[Index]]);
	}
	// Vertices that share a position (UV seams) always keep one value.
	for (const int32 Root : Roots)
	{
		const TArray<int32>& Members = WeldMembers[Root];
		float Sum = 0.0f;
		for (const int32 Member : Members)
		{
			Sum += Values[Member];
		}
		for (const int32 Member : Members)
		{
			Values[Member] = Sum / float(Members.Num());
		}
	}
}

void FChiffonSettingEditor::ScaleBrush(float Factor)
{
	BrushRadius = FMath::Clamp(BrushRadius * Factor, 0.2f, 200.0f);
}

void FChiffonSettingEditor::OnObjectPropertyChanged(UObject* Object, FPropertyChangedEvent& Event)
{
	if (!Deformer || !Object)
	{
		return;
	}
	if (Comparison.Active() && (Object == Deformer || Object->GetOuter() == Deformer)) StopComparison(TEXT("Settings changed. Run comparison again."), false);
	if (Object == Deformer)
	{
		const FName Name = Event.GetMemberPropertyName();
		static const FName CookInputs[] = { GET_MEMBER_NAME_CHECKED(UChiffonDeformer, Mesh), GET_MEMBER_NAME_CHECKED(UChiffonDeformer, LODs),
			GET_MEMBER_NAME_CHECKED(UChiffonDeformer, BodyMesh), GET_MEMBER_NAME_CHECKED(UChiffonDeformer, BodyLOD), GET_MEMBER_NAME_CHECKED(UChiffonDeformer, BodyMaterialSlots),
			GET_MEMBER_NAME_CHECKED(UChiffonDeformer, BodyToCloth), GET_MEMBER_NAME_CHECKED(UChiffonDeformer, WeldTolerance) };
		if (Name == GET_MEMBER_NAME_CHECKED(UChiffonDeformer, Settings))
		{
			SwingsChanged();
		}
		else if (Name.IsNone() || std::find(std::begin(CookInputs), std::end(CookInputs), Name) != std::end(CookInputs))
		{
			// The mesh, the simulated LODs or the body changed: read them again and cook.
			ResolveTarget();
			LoadMesh();
			RefreshSwingList();
			RefreshMask();
			RebuildSelectionBones();
			ScheduleCacheRebuild();
		}
		else if (Name == GET_MEMBER_NAME_CHECKED(UChiffonDeformer, bLightweightMode))
		{
			RedrawPreview();
		}
		else
		{
			// Iterations, teleport distance and the physics asset are read when the simulation starts.
			ResetCloth();
		}
	}
	else if (Deformer->Settings.Contains(Object))
	{
		// Only cook inputs are baked into the cooked data; the other motion and collision values are read live.
		if (Event.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UChiffonSetting, Mode))
		{
			RebuildCollisionGroups();
			if (Object == Setting && Setting->IsFollower()) SetActiveTab(0);
			if (TabDetails[0]) TabDetails[0]->ForceRefresh();
		}
		const FProperty* Member = Event.MemberProperty;
		if (!Member || FChiffonCooker::IsCookInput(Member))
		{
			ScheduleCacheRebuild();
			if (Object == Setting)
			{
				RefreshLayerList();
			}
			// Earlier swings own overlapping vertices, even while editing a later swing.
			RefreshMask();
			RebuildSelectionBones();
		}
		else
		{
			RedrawPreview();
		}
	}
	else if (const UPhysicsAsset* Physics = GetEffectivePhysicsAsset(); Physics && (Object == Physics || Object->IsIn(Physics)))
	{
		// Changes made in the standard Physics Asset Editor appear in the cloth preview.
		ResetCloth();
	}
	else if (Mesh && Object == Mesh)
	{
		LoadMesh();
		RefreshMask();
		RebuildSelectionBones();
		ScheduleCacheRebuild();
	}
}

int32 FChiffonSettingEditor::FindLayer(EChiffonMaskSource Source) const
{
	return Setting ? Setting->MaskLayers.IndexOfByPredicate([Source](const FChiffonMaskLayer& Layer) { return Layer.Source == Source; }) : INDEX_NONE;
}

void FChiffonSettingEditor::GetSelectionHeight(float& OutTop, float& OutBottom) const
{
	OutTop = -FLT_MAX;
	OutBottom = FLT_MAX;
	const bool bUseSelection = bPreviewValid && Preview.Selected.Contains(true);
	for (int32 Vertex = 0; Vertex < CookMesh.Vertices.Num(); ++Vertex)
	{
		if (bUseSelection && !Preview.Selected[Vertex])
		{
			continue;
		}
		OutTop = FMath::Max(OutTop, CookMesh.Vertices[Vertex].Position.Z);
		OutBottom = FMath::Min(OutBottom, CookMesh.Vertices[Vertex].Position.Z);
	}
	if (OutTop < OutBottom)
	{
		OutTop = 100.0f;
		OutBottom = 0.0f;
	}
}

FChiffonMaskLayer FChiffonSettingEditor::MakeDefaultLayer(EChiffonMaskSource Source) const
{
	FChiffonMaskLayer Layer;
	Layer.Source = Source;
	Layer.Blend = EChiffonMaskBlend::Multiply;
	Layer.Strength = 1.0f;
	switch (Source)
	{
	case EChiffonMaskSource::Height:
	{
		// Pinned at the top of the simulated part, free from 60% of its height down.
		float Top, Bottom;
		GetSelectionHeight(Top, Bottom);
		Layer.RangeMin = Top;
		Layer.RangeMax = Top - 0.6f * FMath::Max(Top - Bottom, 1.0f);
		break;
	}
	case EChiffonMaskSource::BoundaryDistance:
		Layer.RangeMin = 0.0f;
		Layer.RangeMax = 10.0f;
		break;
	case EChiffonMaskSource::PieceRoot:
		// Only adds pinning: 0 at the root of every piece, the other layers' result from 3 cm on.
		Layer.Blend = EChiffonMaskBlend::Minimum;
		Layer.RangeMin = 0.0f;
		Layer.RangeMax = 3.0f;
		break;
	case EChiffonMaskSource::BoneDistance:
		Layer.RangeMin = 0.0f;
		Layer.RangeMax = 30.0f;
		Layer.BoneNames = Setting ? Setting->SelectionBones : TArray<FName>();
		break;
	case EChiffonMaskSource::SkinWeight:
		Layer.WeightMin = 0.0f;
		Layer.WeightMax = 1.0f;
		Layer.BoneNames = Setting ? Setting->SelectionBones : TArray<FName>();
		break;
	case EChiffonMaskSource::BodyDistance:
		Layer.RangeMin = 0.0f;
		Layer.RangeMax = 5.0f;
		break;
	default:
		break;
	}
	return Layer;
}

void FChiffonSettingEditor::NotifySettingEdited()
{
	Setting->PostEditChange();
	for (const TSharedPtr<IDetailsView>& Details : TabDetails)
	{
		if (Details)
		{
			Details->ForceRefresh();
		}
	}
}

void FChiffonSettingEditor::SetPresetLayer(EChiffonMaskSource Source, bool bEnabled)
{
	if (!Setting || Source == EChiffonMaskSource::VertexColor || (FindLayer(Source) != INDEX_NONE) == bEnabled)
	{
		return;
	}
	const FScopedTransaction Transaction(bEnabled ? LOCTEXT("AddPresetLayer", "Add Chiffon Mask Preset") : LOCTEXT("RemovePresetLayer", "Remove Chiffon Mask Preset"));
	Setting->Modify();
	if (bEnabled)
	{
		// Painted layers are evaluated last anyway; keep them at the bottom of the list too.
		const int32 PaintIndex = FindPaintLayer();
		Setting->MaskLayers.Insert(MakeDefaultLayer(Source), PaintIndex == INDEX_NONE ? Setting->MaskLayers.Num() : PaintIndex);
	}
	else
	{
		Setting->MaskLayers.RemoveAll([Source](const FChiffonMaskLayer& Layer) { return Layer.Source == Source; });
	}
	NotifySettingEdited();
}

void FChiffonSettingEditor::ApplyTemplate(EChiffonMaskTemplate Template)
{
	if (!Setting)
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("ApplyTemplate", "Apply Chiffon Mask Template"));
	Setting->Modify();
	float Top, Bottom;
	GetSelectionHeight(Top, Bottom);
	const float Height = FMath::Max(Top - Bottom, 1.0f);
	TArray<FChiffonMaskLayer> Layers;
	float Start = 1.0f;
	switch (Template)
	{
	case EChiffonMaskTemplate::Skirt:
		Layers.Add(MakeDefaultLayer(EChiffonMaskSource::Height));
		break;
	case EChiffonMaskTemplate::LongCloth:
	{
		FChiffonMaskLayer Layer = MakeDefaultLayer(EChiffonMaskSource::Height);
		Layer.RangeMax = Top - 0.25f * Height;
		Layers.Add(Layer);
		break;
	}
	case EChiffonMaskTemplate::FreeEdges:
	{
		FChiffonMaskLayer Layer = MakeDefaultLayer(EChiffonMaskSource::BoundaryDistance);
		Layer.RangeMin = 3.0f;
		Layer.RangeMax = 0.0f;
		Layers.Add(Layer);
		break;
	}
	case EChiffonMaskTemplate::StayNearBody:
		Layers.Add(MakeDefaultLayer(EChiffonMaskSource::BodyDistance));
		break;
	case EChiffonMaskTemplate::AllPinned:
		Start = 0.0f;
		break;
	default:
		break;
	}
	// Painted layers (and their vertex colors) stay; everything else is replaced.
	for (const FChiffonMaskLayer& Layer : Setting->MaskLayers)
	{
		if (Layer.Source == EChiffonMaskSource::VertexColor)
		{
			Layers.Add(Layer);
		}
	}
	Setting->InitialMask = Start;
	Setting->MaskLayers = MoveTemp(Layers);
	// A Replace painted layer would hide the template completely.
	if (!NeutralizePaint(false))
	{
		NotifySettingEdited();
	}
}

bool FChiffonSettingEditor::NeutralizePaint(bool bAlways)
{
	const int32 Index = FindPaintLayer();
	if (!bMeshValid || Index == INDEX_NONE)
	{
		return false;
	}
	FChiffonMaskLayer& Layer = Setting->MaskLayers[Index];
	if (!bAlways && Layer.Blend != EChiffonMaskBlend::Override)
	{
		return false;
	}
	Setting->Modify();
	if (Layer.Blend == EChiffonMaskBlend::Override)
	{
		// A Replace layer hides every preset change; Multiply by 1 has no effect and follows the presets.
		Layer.Blend = EChiffonMaskBlend::Multiply;
	}
	const float Neutral = Layer.Blend == EChiffonMaskBlend::Maximum ? 0.0f : 1.0f;
	AlignPaint(Layer, Neutral);
	for (float& Value : Layer.PaintValues)
	{
		Value = Neutral;
	}
	NotifySettingEdited();
	return true;
}

FReply FChiffonSettingEditor::ResetPaintToNeutral()
{
	const int32 Layer = FindPaintLayer();
	if (!bMeshValid || Layer == INDEX_NONE)
	{
		return FReply::Handled();
	}
	const FScopedTransaction Transaction(LOCTEXT("ResetPaint", "Reset Chiffon Mask Painting"));
	Setting->Modify();
	NeutralizePaint(true);
	return FReply::Handled();
}

FReply FChiffonSettingEditor::StartPaintFromPresets()
{
	if (!bMeshValid || !bPreviewValid || !Setting)
	{
		return FReply::Handled();
	}
	const FScopedTransaction Transaction(LOCTEXT("PaintFromPresets", "Start Chiffon Mask Painting From Presets"));
	Setting->Modify();
	// Copy the preset result first: changing the layers below recomputes Preview.
	const TArray<float> PresetValues = Preview.Preset;
	const TArray<bool> Selected = Preview.Selected;
	int32 Index = FindPaintLayer();
	if (Index == INDEX_NONE)
	{
		FChiffonMaskLayer NewLayer;
		NewLayer.Source = EChiffonMaskSource::VertexColor;
		Index = Setting->MaskLayers.Add(NewLayer);
	}
	FChiffonMaskLayer& Layer = Setting->MaskLayers[Index];
	// Replace, so the painted copy is the result instead of being applied on top of the presets a second time.
	Layer.Blend = EChiffonMaskBlend::Override;
	Layer.Strength = 1.0f;
	Layer.bInvert = false;
	Layer.bEnabled = true;
	AlignPaint(Layer, 1.0f);
	for (int32 Vertex = 0; Vertex < Layer.PaintValues.Num() && Vertex < PresetValues.Num(); ++Vertex)
	{
		if (Selected[Vertex])
		{
			Layer.PaintValues[Vertex] = PresetValues[Vertex];
		}
	}
	SelectedLayer = Index;
	NotifySettingEdited();
	RefreshLayerList();
	return FReply::Handled();
}

FReply FChiffonSettingEditor::FixUnpinnedPieces()
{
	if (!Setting)
	{
		return FReply::Handled();
	}
	const FScopedTransaction Transaction(LOCTEXT("FixUnpinnedTransaction", "Pin Chiffon Pieces At Their Roots"));
	Setting->Modify();
	const int32 Index = FindLayer(EChiffonMaskSource::PieceRoot);
	if (Index == INDEX_NONE)
	{
		// Painted layers are evaluated last anyway; keep them at the bottom of the list too.
		const int32 PaintIndex = FindPaintLayer();
		Setting->MaskLayers.Insert(MakeDefaultLayer(EChiffonMaskSource::PieceRoot), PaintIndex == INDEX_NONE ? Setting->MaskLayers.Num() : PaintIndex);
	}
	else
	{
		FChiffonMaskLayer& Layer = Setting->MaskLayers[Index];
		Layer.Blend = EChiffonMaskBlend::Minimum;
		Layer.Strength = 1.0f;
		Layer.bInvert = false;
		// The root (distance 0) must map to 0.
		if (Layer.RangeMax <= Layer.RangeMin || Layer.RangeMin < 0.0f)
		{
			Layer.RangeMin = 0.0f;
			Layer.RangeMax = 3.0f;
		}
	}
	NotifySettingEdited();
	return FReply::Handled();
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildTemplateMenu()
{
	FMenuBuilder Menu(true, nullptr);
	auto Add = [this, &Menu](EChiffonMaskTemplate Template, const FText& Label, const FText& ToolTip)
	{
		Menu.AddMenuEntry(Label, ToolTip, FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([this, Template]() { ApplyTemplate(Template); })));
	};
	Add(EChiffonMaskTemplate::Skirt, LOCTEXT("TemplateSkirt", "Skirt"),
		LOCTEXT("TemplateSkirtTip", "Pinned at the top of the simulated part, free from 60% of its height down."));
	Add(EChiffonMaskTemplate::LongCloth, LOCTEXT("TemplateLong", "Cape / Long Cloth"),
		LOCTEXT("TemplateLongTip", "Pinned only near the top, free from 25% of the height down."));
	Add(EChiffonMaskTemplate::FreeEdges, LOCTEXT("TemplateEdges", "Frills / Free Edges"),
		LOCTEXT("TemplateEdgesTip", "Open edges are free; 3 cm or more inside the edge is pinned."));
	Add(EChiffonMaskTemplate::StayNearBody, LOCTEXT("TemplateBody", "Stay Near Body"),
		LOCTEXT("TemplateBodyTip", "Pinned where the cloth touches the body mesh, free from 5 cm away. Needs a body mesh in the cook cache."));
	Add(EChiffonMaskTemplate::AllFree, LOCTEXT("TemplateFree", "All Free"),
		LOCTEXT("TemplateFreeTip", "No preset layers; every simulated vertex is free. Paint to pin."));
	Add(EChiffonMaskTemplate::AllPinned, LOCTEXT("TemplatePinned", "All Pinned"),
		LOCTEXT("TemplatePinnedTip", "Start value 0: everything is pinned. Paint with Maximum or Replace to free parts."));
	return Menu.MakeWidget();
}

void FChiffonSettingEditor::ScheduleCacheRebuild()
{
	if (!Deformer)
	{
		return;
	}
	RebuildDueTime = FPlatformTime::Seconds() + 0.75;
	CacheStatus = LOCTEXT("CacheRebuildPending", "Updating the cloth data in a moment.");
}

void FChiffonSettingEditor::RebuildPreviewCache()
{
	RebuildDueTime = 0.0;
	bCacheProblem = false;
	CacheStatus = FText::GetEmpty();
	if (!Deformer)
	{
		return;
	}
	UChiffonCookLibrary::InvalidateChecks();
	const double Start = FPlatformTime::Seconds();
	FString Error;
	if (!UChiffonCookLibrary::BuildDeformer(Deformer, true, Error))
	{
		bCacheProblem = true;
		CacheStatus = FText::Format(LOCTEXT("CacheBuildFailed", "The cloth cannot be simulated yet: {0}"), FText::FromString(Error));
	}
	else
	{
		CacheStatus = FText::Format(LOCTEXT("CacheBuilt", "Cloth data up to date ({0} ms)."), FMath::RoundToInt((FPlatformTime::Seconds() - Start) * 1000.0));
	}
	Cache = UChiffonCookLibrary::FindCache(Deformer, LOD);
	// The simulation reads the cooked data when its deformer instance is created: create new ones, here and in the level.
	UpdateMotionPreview();
	if (PreviewComponent && DeformerState == 1)
	{
		PreviewComponent->SetMeshDeformer(Deformer);
	}
	UChiffonCookLibrary::RefreshComponents(Deformer, PreviewComponent, CompareComponent);
	RedrawPreview();
}

FReply FChiffonSettingEditor::FillPaint()
{
	if (!bMeshValid || !IsPaintLayerSelected())
	{
		return FReply::Handled();
	}
	const FScopedTransaction Transaction(LOCTEXT("FillPaint", "Fill Chiffon Mask"));
	Setting->Modify();
	FChiffonMaskLayer& Layer = Setting->MaskLayers[SelectedLayer];
	AlignPaint(Layer, BrushValue);
	for (float& Value : Layer.PaintValues)
	{
		Value = BrushValue;
	}
	NotifySettingEdited();
	return FReply::Handled();
}

FText FChiffonSettingEditor::GetTargetText() const
{
	if (!Mesh)
	{
		return LOCTEXT("NoMesh", "Set the character's mesh (Character, on the left).");
	}
	if (!Setting)
	{
		return LOCTEXT("NoSwing", "Add a swing (Swings, on the left).");
	}
	return FText::Format(LOCTEXT("TargetSwing", "{0} on {1}, LOD {2}."), GetSwingName(SelectedSwing), FText::FromString(Mesh->GetName()), LOD);
}

FText FChiffonSettingEditor::GetLegendText() const
{
	switch (View)
	{
	case EChiffonMaskView::Model:
		return LOCTEXT("LegendModel", "The mesh with its own materials.");
	case EChiffonMaskView::Selection:
		if (Setting && Setting->IsFollower())
			return LOCTEXT("FollowLegend", "Green lines connect the lining to its yellow target faces. Red points are unbound and follow the skin.");
		return LOCTEXT("LegendSelection", "Orange: simulated. Red: simulated piece without a pinned vertex. Gray: not simulated.");
	case EChiffonMaskView::SkinWeight:
		return bPreviewValid && !Preview.SkinWeightBones.IsEmpty()
			? FText::Format(LOCTEXT("LegendWeight", "Summed skin weight of {0}. Blue = 0, red = 1."), FText::FromString(Preview.SkinWeightBones))
			: LOCTEXT("LegendWeightNone", "No bones to show. Add bones to a Skin Weight layer or to Only Vertices Weighted To.");
	case EChiffonMaskView::Layer:
		return LOCTEXT("LegendLayer", "One layer alone, before it is combined. Blue = pinned (0), red = free (1). Darker: not simulated.");
	default:
		return LOCTEXT("LegendMask", "Blue = pinned to the skin (0), red = free (1). Gray: not simulated.");
	}
}

namespace
{
TSharedRef<SWidget> MakeHeading(const FText& Text)
{
	return SNew(STextBlock).Text(Text).Font(FAppStyle::GetFontStyle(TEXT("DetailsView.CategoryFontStyle")));
}

/** Label and spin box editing an editor-only value (not part of the asset). */
TSharedRef<SWidget> MakeSpinRow(const FText& Label, const FText& ToolTip, float Min, float Max, float* Value)
{
	return SNew(SHorizontalBox).ToolTipText(ToolTip)
		+ SHorizontalBox::Slot().FillWidth(0.45f).VAlign(VAlign_Center)[SNew(STextBlock).Text(Label)]
		+ SHorizontalBox::Slot().FillWidth(0.55f)
		[
			SNew(SSpinBox<float>).MinValue(Min).MaxValue(Max).Delta(0.01f)
			.Value_Lambda([Value]() { return *Value; })
			.OnValueChanged_Lambda([Value](float NewValue) { *Value = NewValue; })
		];
}

TSharedRef<SWidget> MakePanel(const TSharedRef<SWidget>& Content)
{
	return SNew(SScrollBox) + SScrollBox::Slot().Padding(8.0f)[Content];
}
}

void FChiffonSettingEditor::PostUndo(bool bSuccess)
{
	if (bSuccess && Deformer)
	{
		ResetCloth();
		// Swings, layers and cache objects may all have changed.
		ResolveTarget();
		RefreshSwingList();
		RefreshLayerList();
		RefreshMask();
		RebuildSelectionBones();
		ScheduleCacheRebuild();
	}
}

void FChiffonSettingEditor::PostRedo(bool bSuccess)
{
	PostUndo(bSuccess);
}

int32 FChiffonSettingEditor::FindPaintLayer() const
{
	if (!Setting)
	{
		return INDEX_NONE;
	}
	if (Setting->MaskLayers.IsValidIndex(SelectedLayer) && Setting->MaskLayers[SelectedLayer].Source == EChiffonMaskSource::VertexColor)
	{
		return SelectedLayer;
	}
	return Setting->MaskLayers.IndexOfByPredicate([](const FChiffonMaskLayer& Layer) { return Layer.Source == EChiffonMaskSource::VertexColor; });
}

bool FChiffonSettingEditor::IsPaintLayerSelected() const
{
	return Setting && Setting->MaskLayers.IsValidIndex(SelectedLayer) && Setting->MaskLayers[SelectedLayer].Source == EChiffonMaskSource::VertexColor;
}

void FChiffonSettingEditor::AlignPaint(FChiffonMaskLayer& Layer, float Unpainted) const
{
	const int32 NumVertices = CookMesh.Vertices.Num();
	TArray<float> Values;
	int32 Unmatched = 0;
	if (!FChiffonCooker::ResolvePaint(CookMesh, Layer, Values, Unmatched))
	{
		Values.Init(Unpainted, NumVertices);
	}
	Layer.PaintValues = MoveTemp(Values);
	Layer.PaintPositions.SetNum(NumVertices);
	for (int32 Vertex = 0; Vertex < NumVertices; ++Vertex)
	{
		Layer.PaintPositions[Vertex] = CookMesh.Vertices[Vertex].Position;
	}
}

void FChiffonSettingEditor::RefreshLayerList()
{
	const int32 Num = Setting ? Setting->MaskLayers.Num() : 0;
	if (LayerItems.Num() != Num)
	{
		LayerItems.Reset();
		for (int32 Index = 0; Index < Num; ++Index)
		{
			LayerItems.Add(MakeShared<int32>(Index));
		}
	}
	SelectedLayer = FMath::Min(SelectedLayer, Num - 1);
	if (SoloLayer >= Num)
	{
		SoloLayer = INDEX_NONE;
		if (View == EChiffonMaskView::Layer)
		{
			View = EChiffonMaskView::FinalMask;
		}
	}
	if (LayerList)
	{
		LayerList->RequestListRefresh();
		if (LayerItems.IsValidIndex(SelectedLayer))
		{
			LayerList->SetSelection(LayerItems[SelectedLayer], ESelectInfo::Direct);
		}
		else
		{
			LayerList->ClearSelection();
		}
	}
	// Rebuilding the details while one of its sliders is dragged would end the drag: only when another layer is shown.
	const int32 Key = Num * 1000 + (SelectedLayer + 1) * 10 + (Setting && Setting->MaskLayers.IsValidIndex(SelectedLayer) ? int32(Setting->MaskLayers[SelectedLayer].Source) : 9);
	if (LayerDetails && Key != ShownLayerKey)
	{
		ShownLayerKey = Key;
		LayerDetails->ForceRefresh();
	}
}

void FChiffonSettingEditor::SelectLayer(int32 Index)
{
	if (Index == SelectedLayer)
	{
		return;
	}
	if (bStroking)
	{
		EndStroke();
	}
	SelectedLayer = Index;
	RefreshLayerList();
}

void FChiffonSettingEditor::AddLayer(EChiffonMaskSource Source)
{
	if (!Setting)
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("AddLayer", "Add Chiffon Pin Layer"));
	Setting->Modify();
	FChiffonMaskLayer Layer = MakeDefaultLayer(Source);
	if (Source == EChiffonMaskSource::VertexColor && bMeshValid)
	{
		// Multiply by 1: no effect until painted.
		AlignPaint(Layer, 1.0f);
	}
	SelectedLayer = Setting->MaskLayers.Add(Layer);
	NotifySettingEdited();
	RefreshLayerList();
}

void FChiffonSettingEditor::RemoveLayer(int32 Index)
{
	if (!Setting || !Setting->MaskLayers.IsValidIndex(Index))
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("RemoveLayer", "Remove Chiffon Pin Layer"));
	Setting->Modify();
	Setting->MaskLayers.RemoveAt(Index);
	SelectedLayer = SelectedLayer > Index ? SelectedLayer - 1 : SelectedLayer;
	SoloLayer = SoloLayer == Index ? INDEX_NONE : SoloLayer > Index ? SoloLayer - 1 : SoloLayer;
	if (SoloLayer == INDEX_NONE && View == EChiffonMaskView::Layer)
	{
		View = EChiffonMaskView::FinalMask;
	}
	ShownLayerKey = INDEX_NONE;
	NotifySettingEdited();
	RefreshLayerList();
}

void FChiffonSettingEditor::MoveLayer(int32 From, int32 InsertBefore)
{
	if (!Setting || !Setting->MaskLayers.IsValidIndex(From) || InsertBefore == From || InsertBefore == From + 1)
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("MoveLayer", "Move Chiffon Pin Layer"));
	Setting->Modify();
	const FChiffonMaskLayer Moved = Setting->MaskLayers[From];
	Setting->MaskLayers.RemoveAt(From);
	const int32 To = FMath::Clamp(InsertBefore > From ? InsertBefore - 1 : InsertBefore, 0, Setting->MaskLayers.Num());
	Setting->MaskLayers.Insert(Moved, To);
	// Selection and solo follow their layers.
	auto Follow = [From, To](int32 Index)
	{
		if (Index == From) return To;
		if (From < Index && Index <= To) return Index - 1;
		if (To <= Index && Index < From) return Index + 1;
		return Index;
	};
	SelectedLayer = Follow(SelectedLayer);
	SoloLayer = SoloLayer == INDEX_NONE ? INDEX_NONE : Follow(SoloLayer);
	ShownLayerKey = INDEX_NONE;
	NotifySettingEdited();
	RefreshLayerList();
}

void FChiffonSettingEditor::ToggleSolo(int32 Index)
{
	if (View == EChiffonMaskView::Layer && SoloLayer == Index)
	{
		SoloLayer = INDEX_NONE;
		SetView(EChiffonMaskView::FinalMask);
	}
	else
	{
		SoloLayer = Index;
		SetView(EChiffonMaskView::Layer);
	}
}

FReply FChiffonSettingEditor::ImportPaintFromVertexColors()
{
	if (!bMeshValid || !IsPaintLayerSelected())
	{
		return FReply::Handled();
	}
	const FScopedTransaction Transaction(LOCTEXT("ImportPaint", "Import Chiffon Painted Values"));
	Setting->Modify();
	FChiffonCooker::ImportPaintFromColors(CookMesh, ImportChannel, Setting->MaskLayers[SelectedLayer]);
	NotifySettingEdited();
	return FReply::Handled();
}

TSharedRef<ITableRow> FChiffonSettingEditor::MakeLayerRow(TSharedPtr<int32> Item, const TSharedRef<STableViewBase>& Owner)
{
	const int32 Index = *Item;
	auto Layer = [this, Index]() -> FChiffonMaskLayer* { return Setting && Setting->MaskLayers.IsValidIndex(Index) ? &Setting->MaskLayers[Index] : nullptr; };
	auto Name = [Layer]()
	{
		const FChiffonMaskLayer* Found = Layer();
		return Found ? StaticEnum<EChiffonMaskSource>()->GetDisplayNameTextByValue(int64(Found->Source)) : FText::GetEmpty();
	};
	return SNew(STableRow<TSharedPtr<int32>>, Owner)
		.OnDragDetected_Lambda([Index, Name](const FGeometry&, const FPointerEvent& Event)
		{
			if (!Event.IsMouseButtonDown(EKeys::LeftMouseButton))
			{
				return FReply::Unhandled();
			}
			return FReply::Handled().BeginDragDrop(FChiffonRowDragOp::Make(Index, Name()));
		})
		.OnCanAcceptDrop_Lambda([](const FDragDropEvent& Event, EItemDropZone Zone, TSharedPtr<int32>)
		{
			const TSharedPtr<FChiffonRowDragOp> Operation = Event.GetOperationAs<FChiffonRowDragOp>();
			return Operation.IsValid() && !Operation->bSwing
				? TOptional<EItemDropZone>(Zone == EItemDropZone::OntoItem ? EItemDropZone::BelowItem : Zone) : TOptional<EItemDropZone>();
		})
		.OnAcceptDrop_Lambda([this, Index](const FDragDropEvent& Event, EItemDropZone Zone, TSharedPtr<int32>)
		{
			const TSharedPtr<FChiffonRowDragOp> Operation = Event.GetOperationAs<FChiffonRowDragOp>();
			if (Operation.IsValid() && !Operation->bSwing)
			{
				MoveLayer(Operation->Index, Zone == EItemDropZone::AboveItem ? Index : Index + 1);
				return FReply::Handled();
			}
			return FReply::Unhandled();
		})
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2, 0, 4, 0)
			[
				SNew(SImage).Image(FAppStyle::GetBrush(TEXT("Icons.DragHandle"))).ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.ToolTipText(LOCTEXT("LayerDragTip", "Drag to change the order of the layers."))
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), TEXT("SimpleButton")).ContentPadding(FMargin(2))
				.ToolTipText(LOCTEXT("LayerSoloTip", "Shows only this layer's own value in the preview. Click again to go back to the final mask."))
				.OnClicked_Lambda([this, Index]() { ToggleSolo(Index); return FReply::Handled(); })
				[
					SNew(SImage)
					.Image_Lambda([this, Index]() { return FAppStyle::GetBrush(View == EChiffonMaskView::Layer && SoloLayer == Index ? TEXT("Icons.Visible") : TEXT("Icons.Hidden")); })
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2, 0)
			[
				SNew(SCheckBox)
				.ToolTipText(LOCTEXT("LayerEnabledTip", "Off = this layer is skipped."))
				.IsChecked_Lambda([Layer]() { const FChiffonMaskLayer* Found = Layer(); return Found && Found->bEnabled ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this, Layer](ECheckBoxState State)
				{
					if (FChiffonMaskLayer* Found = Layer())
					{
						const FScopedTransaction Transaction(LOCTEXT("SetLayerEnabled", "Turn Chiffon Pin Layer On Or Off"));
						Setting->Modify();
						Found->bEnabled = State == ECheckBoxState::Checked;
						NotifySettingEdited();
					}
				})
			]
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(4, 0)
			[
				SNew(STextBlock).Text_Lambda(Name)
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SBox).WidthOverride(120.0f)
				[
					SNew(SEnumComboBox, StaticEnum<EChiffonMaskBlend>())
					.ToolTipText(LOCTEXT("LayerBlendTip", "How this layer combines with the result of the layers above it. Multiply: pins add up. Minimum: only pins more. Maximum: only frees more. Replace: this layer alone."))
					.CurrentValue_Lambda([Layer]() { const FChiffonMaskLayer* Found = Layer(); return Found ? int32(Found->Blend) : 0; })
					.OnEnumSelectionChanged_Lambda([this, Layer](int32 Value, ESelectInfo::Type)
					{
						FChiffonMaskLayer* Found = Layer();
						if (!Found || int32(Found->Blend) == Value)
						{
							return;
						}
						const FScopedTransaction Transaction(LOCTEXT("SetPresetBlend", "Change Chiffon Mask Combine"));
						Setting->Modify();
						Found->Blend = EChiffonMaskBlend(Value);
						NotifySettingEdited();
					})
				]
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), TEXT("SimpleButton")).ContentPadding(FMargin(2))
				.ToolTipText(LOCTEXT("LayerRemoveTip", "Removes this layer. Ctrl+Z brings it back."))
				.OnClicked_Lambda([this, Index]() { RemoveLayer(Index); return FReply::Handled(); })
				[
					SNew(SImage).Image(FAppStyle::GetBrush(TEXT("Icons.Delete"))).ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
		];
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildAddLayerMenu()
{
	FMenuBuilder Menu(true, nullptr);
	const UEnum* Sources = StaticEnum<EChiffonMaskSource>();
	Menu.BeginSection(NAME_None, LOCTEXT("AddLayerSection", "Add Layer"));
	for (const EChiffonMaskSource Source : { EChiffonMaskSource::Height, EChiffonMaskSource::PieceRoot, EChiffonMaskSource::BoundaryDistance, EChiffonMaskSource::BoneDistance,
		EChiffonMaskSource::SkinWeight, EChiffonMaskSource::BodyDistance, EChiffonMaskSource::Section, EChiffonMaskSource::VertexColor })
	{
		Menu.AddMenuEntry(Sources->GetDisplayNameTextByValue(int64(Source)), Sources->GetToolTipTextByIndex(Sources->GetIndexByValue(int64(Source))), FSlateIcon(),
			FUIAction(FExecuteAction::CreateSP(this, &FChiffonSettingEditor::AddLayer, Source)));
	}
	Menu.EndSection();
	return Menu.MakeWidget();
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildBrushPanel()
{
	return SNew(SVerticalBox)
		.Visibility_Lambda([this]() { return IsPaintLayerSelected() ? EVisibility::Visible : EVisibility::Collapsed; })
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 4)[MakeHeading(LOCTEXT("BrushHeading", "Paint"))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(SCheckBox)
			.IsEnabled_Lambda([this]() { return bMeshValid && !IsMotionPreview(); })
			.ToolTipText(LOCTEXT("PaintModeTip", "Left drag in the preview paints the selected layer. Painting works in the reference pose."))
			.IsChecked_Lambda([this]() { return bPaintMode ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bPaintMode = State == ECheckBoxState::Checked; RedrawPreview(); })
			[SNew(STextBlock).Text(LOCTEXT("PaintMode", "Paint in the preview"))]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(SSegmentedControl<EChiffonBrushMode>)
			.Value_Lambda([this]() { return BrushMode; })
			.OnValueChanged_Lambda([this](EChiffonBrushMode Mode) { BrushMode = Mode; })
			+ SSegmentedControl<EChiffonBrushMode>::Slot(EChiffonBrushMode::Paint).Text(LOCTEXT("BrushPaint", "Paint"))
				.ToolTip(LOCTEXT("BrushPaintTip", "Moves values toward Brush Value."))
			+ SSegmentedControl<EChiffonBrushMode>::Slot(EChiffonBrushMode::Smooth).Text(LOCTEXT("BrushSmooth", "Smooth"))
				.ToolTip(LOCTEXT("BrushSmoothTip", "Averages values with neighboring vertices."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)[MakeSpinRow(LOCTEXT("BrushValue", "Brush Value"),
			LOCTEXT("BrushValueTip", "0 = pinned, 1 = free. Hold Shift to paint the opposite value."), 0.0f, 1.0f, &BrushValue)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)[MakeSpinRow(LOCTEXT("BrushRadius", "Brush Radius (cm)"),
			LOCTEXT("BrushRadiusTip", "Radius in reference-pose centimeters. [ and ] change it in the preview."), 0.2f, 200.0f, &BrushRadius)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)[MakeSpinRow(LOCTEXT("BrushStrength", "Brush Strength"),
			LOCTEXT("BrushStrengthTip", "How much one dab moves the value."), 0.0f, 1.0f, &BrushStrength)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 2)
		[
			SNew(SWrapBox).UseAllottedSize(true)
			+ SWrapBox::Slot().Padding(FMargin(0, 2, 4, 2))
			[
				SNew(SButton).Text(LOCTEXT("Fill", "Fill With Brush Value")).OnClicked_Raw(this, &FChiffonSettingEditor::FillPaint)
			]
			+ SWrapBox::Slot().Padding(FMargin(0, 2, 4, 2))
			[
				SNew(SButton).Text(LOCTEXT("ResetNeutral", "Reset To Neutral"))
				.ToolTipText(LOCTEXT("ResetNeutralTip", "Sets every painted value so that painting has no effect (1 for Multiply and Minimum, 0 for Maximum; a Replace layer is switched to Multiply). The mask becomes the preset result."))
				.OnClicked_Raw(this, &FChiffonSettingEditor::ResetPaintToNeutral)
			]
			+ SWrapBox::Slot().Padding(FMargin(0, 2, 4, 2))
			[
				SNew(SButton).Text(LOCTEXT("FromPresets", "Start From Presets"))
				.ToolTipText(LOCTEXT("FromPresetsTip", "Copies the preset result into the painted values and sets the painted layer to Replace, so you can touch up the preset shape by hand."))
				.IsEnabled_Lambda([this]() { return bPreviewValid; })
				.OnClicked_Raw(this, &FChiffonSettingEditor::StartPaintFromPresets)
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(SHorizontalBox)
			.ToolTipText(LOCTEXT("ImportPaintTip", "Replaces the painted values of this layer with one channel of the mesh's vertex colors (black = pinned, white = free), for values painted in another tool."))
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 4, 0)
			[
				SNew(SButton).Text(LOCTEXT("ImportPaint", "Import From Vertex Colors"))
				.IsEnabled_Lambda([this]() { return bMeshValid && CookMesh.bHasColors; })
				.OnClicked_Raw(this, &FChiffonSettingEditor::ImportPaintFromVertexColors)
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SBox).WidthOverride(90.0f)
				[
					SNew(SEnumComboBox, StaticEnum<EChiffonColorChannel>())
					.CurrentValue_Lambda([this]() { return int32(ImportChannel); })
					.OnEnumSelectionChanged_Lambda([this](int32 Value, ESelectInfo::Type) { ImportChannel = EChiffonColorChannel(Value); })
				]
			]
		];
}

FText FChiffonSettingEditor::GetSwingName(int32 Index) const
{
	const UChiffonSetting* Swing = Deformer && Deformer->Settings.IsValidIndex(Index) ? Deformer->Settings[Index].Get() : nullptr;
	if (!Swing)
	{
		return FText::GetEmpty();
	}
	return Swing->SwingName.IsEmpty() ? FText::Format(LOCTEXT("SwingUnnamed", "Swing {0}"), Index + 1) : FText::FromString(Swing->SwingName);
}

void FChiffonSettingEditor::SelectSwing(int32 Index, bool bForce)
{
	UChiffonSetting* NewSetting = Deformer && Deformer->Settings.IsValidIndex(Index) ? Deformer->Settings[Index].Get() : nullptr;
	if (bStroking)
	{
		EndStroke();
	}
	SelectedSwing = NewSetting ? Index : INDEX_NONE;
	if (NewSetting != Setting || bForce)
	{
		Setting = NewSetting;
		if (Setting && Setting->IsFollower()) { ActiveTab = 0; View = EChiffonMaskView::Selection; }
		if (Setting)
		{
			Setting->SetFlags(RF_Transactional);
		}
		for (const TSharedPtr<IDetailsView>& Details : TabDetails)
		{
			if (Details)
			{
				Details->SetObject(Setting);
			}
		}
		if (LayerDetails)
		{
			LayerDetails->SetObject(Setting);
		}
		SelectedLayer = Setting && !Setting->MaskLayers.IsEmpty() ? 0 : INDEX_NONE;
		SoloLayer = INDEX_NONE;
		ShownLayerKey = INDEX_NONE;
		if (View == EChiffonMaskView::Layer)
		{
			View = EChiffonMaskView::FinalMask;
		}
		RefreshLayerList();
		RebuildCollisionGroups();
		RebuildSelectionBones();
		RefreshMask();
	}
	if (SwingList)
	{
		if (SwingItems.IsValidIndex(SelectedSwing))
		{
			SwingList->SetSelection(SwingItems[SelectedSwing], ESelectInfo::Direct);
		}
		else
		{
			SwingList->ClearSelection();
		}
	}
}

void FChiffonSettingEditor::RefreshSwingList()
{
	const int32 Num = Deformer ? Deformer->Settings.Num() : 0;
	if (SwingItems.Num() != Num)
	{
		SwingItems.Reset();
		for (int32 Index = 0; Index < Num; ++Index)
		{
			SwingItems.Add(MakeShared<int32>(Index));
		}
	}
	if (SwingList)
	{
		SwingList->RequestListRefresh();
	}
	// Keep the same swing selected when the list changed around it (undo, reorder).
	const int32 Found = Deformer ? Deformer->Settings.IndexOfByKey(Setting) : INDEX_NONE;
	SelectSwing(Found != INDEX_NONE ? Found : FMath::Min(FMath::Max(SelectedSwing, 0), Num - 1));
	RebuildCollisionGroups();
}

void FChiffonSettingEditor::ApplySwingOrder(const TArray<UChiffonSetting*>& NewSettings)
{
	UChiffonAutomationLibrary::ApplySwingOrder(Deformer, NewSettings);
}

void FChiffonSettingEditor::SwingsChanged()
{
	UChiffonCookLibrary::InvalidateChecks();
	ResolveTarget();
	RefreshSwingList();
	ScheduleCacheRebuild();
}

void FChiffonSettingEditor::AddSwing(int32 Template)
{
	if (!Deformer)
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("AddSwing", "Add Chiffon Swing"));
	Deformer->Modify();
	UChiffonSetting* Swing = NewObject<UChiffonSetting>(Deformer, NAME_None, RF_Transactional);
	Swing->SwingName = FText::Format(LOCTEXT("SwingUnnamed", "Swing {0}"), Deformer->Settings.Num() + 1).ToString();
	Deformer->Settings.Add(Swing);
	SwingsChanged();
	SelectSwing(Deformer->Settings.Num() - 1);
	if (Template >= 0 && Template <= int32(EChiffonMaskTemplate::AllPinned) && bPreviewValid)
	{
		ApplyTemplate(EChiffonMaskTemplate(Template));
		if (bPreviewValid && Preview.UnpinnedPieces > 0)
		{
			FixUnpinnedPieces();
		}
	}
}

void FChiffonSettingEditor::DuplicateSwing(const UChiffonSetting* Source)
{
	if (!Deformer || !Source)
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("DuplicateSwing", "Copy Chiffon Swing"));
	Deformer->Modify();
	UChiffonSetting* Swing = DuplicateObject<UChiffonSetting>(Source, Deformer);
	Swing->ClearFlags(RF_Public | RF_Standalone);
	Swing->SetFlags(RF_Transactional);
	if (Source->GetOuter() != Deformer)
	{
		// Indices of another character's swings mean nothing here.
		Swing->CollisionGroups.Reset();
		Swing->FollowTarget = INDEX_NONE;
	}
	Deformer->Settings.Add(Swing);
	SwingsChanged();
	SelectSwing(Deformer->Settings.Num() - 1);
}

void FChiffonSettingEditor::RemoveSwing(int32 Index)
{
	if (!Deformer || !Deformer->Settings.IsValidIndex(Index))
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("RemoveSwing", "Remove Chiffon Swing"));
	Deformer->Modify();
	TArray<UChiffonSetting*> NewSettings;
	for (int32 Other = 0; Other < Deformer->Settings.Num(); ++Other)
	{
		if (Other != Index)
		{
			NewSettings.Add(Deformer->Settings[Other]);
		}
	}
	ApplySwingOrder(NewSettings);
	SwingsChanged();
}

void FChiffonSettingEditor::MoveSwing(int32 From, int32 InsertBefore)
{
	if (!Deformer || !Deformer->Settings.IsValidIndex(From) || InsertBefore == From || InsertBefore == From + 1)
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("MoveSwing", "Move Chiffon Swing"));
	Deformer->Modify();
	TArray<UChiffonSetting*> NewSettings;
	for (UChiffonSetting* Swing : Deformer->Settings)
	{
		NewSettings.Add(Swing);
	}
	UChiffonSetting* Moved = NewSettings[From];
	NewSettings.RemoveAt(From);
	NewSettings.Insert(Moved, FMath::Clamp(InsertBefore > From ? InsertBefore - 1 : InsertBefore, 0, NewSettings.Num()));
	ApplySwingOrder(NewSettings);
	SwingsChanged();
}

TSharedRef<ITableRow> FChiffonSettingEditor::MakeSwingRow(TSharedPtr<int32> Item, const TSharedRef<STableViewBase>& Owner)
{
	const int32 Index = *Item;
	auto Swing = [this, Index]() { return Deformer && Deformer->Settings.IsValidIndex(Index) ? Deformer->Settings[Index].Get() : nullptr; };
	// Sets one of the on/off values of the row's swing, through the normal property-change path (undo, cache rebuild).
	auto SetFlag = [this, Swing](FName PropertyName, bool bValue, const FText& Description)
	{
		UChiffonSetting* Found = Swing();
		FBoolProperty* Property = FindFProperty<FBoolProperty>(UChiffonSetting::StaticClass(), PropertyName);
		if (Found && Property && Property->GetPropertyValue_InContainer(Found) != bValue)
		{
			const FScopedTransaction Transaction(Description);
			Found->Modify();
			Property->SetPropertyValue_InContainer(Found, bValue);
			FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
			Found->PostEditChangeProperty(Event);
		}
	};
	return SNew(STableRow<TSharedPtr<int32>>, Owner)
		.OnDragDetected_Lambda([this, Index](const FGeometry&, const FPointerEvent& Event)
		{
			return Event.IsMouseButtonDown(EKeys::LeftMouseButton) ? FReply::Handled().BeginDragDrop(FChiffonRowDragOp::Make(Index, GetSwingName(Index), true)) : FReply::Unhandled();
		})
		.OnCanAcceptDrop_Lambda([](const FDragDropEvent& Event, EItemDropZone Zone, TSharedPtr<int32>)
		{
			const TSharedPtr<FChiffonRowDragOp> Operation = Event.GetOperationAs<FChiffonRowDragOp>();
			return Operation.IsValid() && Operation->bSwing ? TOptional<EItemDropZone>(Zone == EItemDropZone::OntoItem ? EItemDropZone::BelowItem : Zone) : TOptional<EItemDropZone>();
		})
		.OnAcceptDrop_Lambda([this, Index](const FDragDropEvent& Event, EItemDropZone Zone, TSharedPtr<int32>)
		{
			const TSharedPtr<FChiffonRowDragOp> Operation = Event.GetOperationAs<FChiffonRowDragOp>();
			if (Operation.IsValid() && Operation->bSwing)
			{
				MoveSwing(Operation->Index, Zone == EItemDropZone::AboveItem ? Index : Index + 1);
				return FReply::Handled();
			}
			return FReply::Unhandled();
		})
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2, 0, 4, 0)
			[
				SNew(SImage).Image(FAppStyle::GetBrush(TEXT("Icons.DragHandle"))).ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.ToolTipText(LOCTEXT("SwingDragTip", "Drag to change the order. A vertex claimed by several swings belongs to the upper one."))
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 4, 0)
			[
				SNew(SCheckBox)
				.ToolTipText(LOCTEXT("SwingEnabledTip", "Off = this swing is not simulated. Its vertices follow the skin, or belong to a swing below that also claims them."))
				.IsChecked_Lambda([Swing]() { const UChiffonSetting* Found = Swing(); return Found && Found->bEnabled ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([SetFlag](ECheckBoxState State)
				{
					SetFlag(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bEnabled), State == ECheckBoxState::Checked, LOCTEXT("SetSwingEnabled", "Turn Chiffon Swing On Or Off"));
				})
			]
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(0, 3)
			[
				SNew(SInlineEditableTextBlock)
				.ColorAndOpacity_Lambda([Swing]() { const UChiffonSetting* Found = Swing(); return Found && !Found->bEnabled ? FSlateColor::UseSubduedForeground() : FSlateColor::UseForeground(); })
				.ToolTipText(LOCTEXT("SwingRenameTip", "Double-click to rename."))
				.Text_Lambda([this, Index]() { return GetSwingName(Index); })
				.OnTextCommitted_Lambda([this, Index](const FText& Text, ETextCommit::Type)
				{
					UChiffonSetting* Swing = Deformer && Deformer->Settings.IsValidIndex(Index) ? Deformer->Settings[Index].Get() : nullptr;
					const FString Name = Text.ToString().TrimStartAndEnd();
					if (Swing && !Name.IsEmpty() && Name != Swing->SwingName)
					{
						const FScopedTransaction Transaction(LOCTEXT("RenameSwing", "Rename Chiffon Swing"));
						Swing->Modify();
						Swing->SwingName = Name;
						RebuildCollisionGroups();
					}
				})
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), TEXT("SimpleButton")).ContentPadding(FMargin(2))
				.ToolTipText(LOCTEXT("SwingRemoveTip", "Removes this swing. Ctrl+Z brings it back."))
				.OnClicked_Lambda([this, Index]() { RemoveSwing(Index); return FReply::Handled(); })
				[
					SNew(SImage).Image(FAppStyle::GetBrush(TEXT("Icons.Delete"))).ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
		];
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildAddSwingMenu()
{
	FMenuBuilder Menu(true, nullptr);
	auto Add = [this, &Menu](const FText& Label, const FText& Tip, int32 Template)
	{
		Menu.AddMenuEntry(Label, Tip, FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FChiffonSettingEditor::AddSwing, Template)));
	};
	Menu.BeginSection(NAME_None, LOCTEXT("AddSwingSection", "New Swing"));
	Add(LOCTEXT("TemplateSkirt", "Skirt"), LOCTEXT("TemplateSkirtTip", "Pinned at the top of the simulated part, free from 60% of its height down."), int32(EChiffonMaskTemplate::Skirt));
	Add(LOCTEXT("TemplateLong", "Cape / Long Cloth"), LOCTEXT("TemplateLongTip", "Pinned only near the top, free from 25% of the height down."), int32(EChiffonMaskTemplate::LongCloth));
	Add(LOCTEXT("TemplateEdges", "Frills / Free Edges"), LOCTEXT("TemplateEdgesTip", "Open edges are free; 3 cm or more inside the edge is pinned."), int32(EChiffonMaskTemplate::FreeEdges));
	Add(LOCTEXT("SwingEmpty", "Empty"), LOCTEXT("SwingEmptyTip", "No pin layers; everything is free until you add layers or paint."), INDEX_NONE);
	Menu.EndSection();
	Menu.BeginSection(NAME_None, LOCTEXT("CopySwingSection", "Copy"));
	Menu.AddMenuEntry(LOCTEXT("SwingDuplicate", "Duplicate The Selected Swing"), LOCTEXT("SwingDuplicateTip", "Adds a copy of the selected swing."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([this]() { DuplicateSwing(Setting); }), FCanExecuteAction::CreateLambda([this]() { return Setting != nullptr; })));
	Menu.AddSubMenu(LOCTEXT("SwingCopyFrom", "Copy From Another Character"), LOCTEXT("SwingCopyFromTip", "Adds copies of all swings of another Chiffon asset. Remove the ones you do not need."),
		FNewMenuDelegate::CreateLambda([this](FMenuBuilder& SubMenu)
		{
			FAssetPickerConfig Config;
			Config.Filter.ClassPaths.Add(UChiffonDeformer::StaticClass()->GetClassPathName());
			Config.Filter.bRecursiveClasses = true;
			Config.InitialAssetViewType = EAssetViewType::List;
			Config.bAllowNullSelection = false;
			Config.OnAssetSelected = FOnAssetSelected::CreateLambda([this](const FAssetData& Asset)
			{
				FSlateApplication::Get().DismissAllMenus();
				const UChiffonDeformer* Other = Cast<UChiffonDeformer>(Asset.GetAsset());
				if (Other && Other != Deformer)
				{
					const FScopedTransaction Transaction(LOCTEXT("CopySwings", "Copy Chiffon Swings"));
					for (const UChiffonSetting* Swing : Other->Settings)
					{
						DuplicateSwing(Swing);
					}
				}
			});
			FContentBrowserModule& ContentBrowser = FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));
			SubMenu.AddWidget(SNew(SBox).WidthOverride(300.0f).HeightOverride(300.0f)[ContentBrowser.Get().CreateAssetPicker(Config)], FText::GetEmpty(), true);
		}));
	Menu.EndSection();
	return Menu.MakeWidget();
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildSwingPanel()
{
	FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	FDetailsViewArgs Args;
	Args.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	Args.bHideSelectionTip = true;
	Args.bAllowSearch = false;
	Args.bShowOptions = false;
	CharacterDetails = PropertyModule.CreateDetailView(Args);
	ConfigurePhysicsAssetDetails();
	CharacterDetails->SetObject(Deformer);

	SAssignNew(SwingList, SListView<TSharedPtr<int32>>)
		.ListItemsSource(&SwingItems)
		.SelectionMode(ESelectionMode::Single)
		.OnGenerateRow_Raw(this, &FChiffonSettingEditor::MakeSwingRow)
		.OnSelectionChanged_Lambda([this](TSharedPtr<int32> Item, ESelectInfo::Type Info)
		{
			if (Info != ESelectInfo::Direct && Item)
			{
				SelectSwing(*Item);
			}
		});
	RefreshSwingList();

	return MakePanel(
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)[MakeHeading(LOCTEXT("SwingsHeading", "Swings"))]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SComboButton)
				.IsEnabled_Lambda([this]() { return Deformer != nullptr; })
				.ButtonContent()[SNew(STextBlock).Text(LOCTEXT("AddSwingButton", "Add"))]
				.OnGetMenuContent_Raw(this, &FChiffonSettingEditor::BuildAddSwingMenu)
			]
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SBorder).BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.DarkGroupBorder"))).Padding(2.0f)[SwingList.ToSharedRef()]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Text(LOCTEXT("SwingsHint", "One swing per part that moves by itself (skirt, ribbon, sleeves). Select one to edit it on the right."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 12, 0, 4)[MakeHeading(LOCTEXT("CharacterHeading", "Character"))]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(STextBlock).AutoWrapText(true).Text_Lambda([this]()
			{
				const auto* Instance = GetPreviewDeformerInstance();
				return Instance ? FText::FromString(Instance->GetExecutionStatus()) : LOCTEXT("NoSolverInstance", "No active cloth instance");
			})
		]
		+ SVerticalBox::Slot().AutoHeight()[CharacterDetails.ToSharedRef()]);
}

bool FChiffonSettingEditor::IsBonePickEnabled() const
{
	return bPickBones && ActiveTab == 0 && bMeshValid && Setting && !IsMotionPreview();
}

int32 FChiffonSettingEditor::FindDominantBone(int32 Vertex) const
{
	int32 Bone = INDEX_NONE;
	float Largest = 0.0f;
	if (bMeshValid && CookMesh.Vertices.IsValidIndex(Vertex))
	{
		for (const TPair<int32, float>& Weight : CookMesh.Vertices[Vertex].Weights)
		{
			if (Weight.Value > Largest && CookMesh.BoneNames.IsValidIndex(Weight.Key))
			{
				Largest = Weight.Value;
				Bone = Weight.Key;
			}
		}
	}
	return Bone;
}

TArray<int32> FChiffonSettingEditor::GetBoneWithChildren(int32 Bone) const
{
	TArray<int32> Result;
	const bool bParents = CookMesh.BoneParents.Num() == CookMesh.BoneNames.Num();
	for (int32 Index = 0; Index < CookMesh.BoneNames.Num(); ++Index)
	{
		int32 Up = Index;
		for (int32 Guard = 0; Up != Bone && Up != INDEX_NONE && bParents && Guard < CookMesh.BoneNames.Num(); ++Guard)
		{
			Up = CookMesh.BoneParents.IsValidIndex(Up) ? CookMesh.BoneParents[Up] : INDEX_NONE;
		}
		if (Up == Bone)
		{
			Result.Add(Index);
		}
	}
	return Result;
}

TArray<int32> FChiffonSettingEditor::CountBoneVertices() const
{
	TArray<int32> Counts;
	Counts.Init(0, CookMesh.BoneNames.Num());
	if (!bMeshValid)
	{
		return Counts;
	}
	for (const FChiffonCookVertex& Vertex : CookMesh.Vertices)
	{
		// The same test as the cook: the bones only narrow the vertices of the material slots.
		if (!Vertex.bEnabled || (Setting && !Setting->MaterialSlots.IsEmpty() && !Setting->MaterialSlots.Contains(Vertex.MaterialSlot)))
		{
			continue;
		}
		for (const TPair<int32, float>& Weight : Vertex.Weights)
		{
			if (Weight.Value > 0.0f && Counts.IsValidIndex(Weight.Key))
			{
				++Counts[Weight.Key];
			}
		}
	}
	return Counts;
}

void FChiffonSettingEditor::SetSelectionBones(const TArray<FName>& Bones)
{
	if (!Setting || Setting->SelectionBones == Bones)
	{
		return;
	}
	// Through the normal property-change path: undo, preview and cache rebuild.
	const FScopedTransaction Transaction(LOCTEXT("SetSelectionBones", "Change Chiffon Swing Bones"));
	Setting->Modify();
	Setting->SelectionBones = Bones;
	FPropertyChangedEvent Event(FindFProperty<FProperty>(UChiffonSetting::StaticClass(), GET_MEMBER_NAME_CHECKED(UChiffonSetting, SelectionBones)), EPropertyChangeType::ValueSet);
	Setting->PostEditChangeProperty(Event);
}

void FChiffonSettingEditor::ChangeSelectionBones(int32 Bone, bool bWithChildren, bool bAdd)
{
	if (!Setting || !CookMesh.BoneNames.IsValidIndex(Bone))
	{
		return;
	}
	TArray<FName> Bones = Setting->SelectionBones;
	for (const int32 Index : bWithChildren ? GetBoneWithChildren(Bone) : TArray<int32>({ Bone }))
	{
		if (bAdd)
		{
			Bones.AddUnique(CookMesh.BoneNames[Index]);
		}
		else
		{
			Bones.Remove(CookMesh.BoneNames[Index]);
		}
	}
	SetSelectionBones(Bones);
}

bool FChiffonSettingEditor::PickHoverBone(bool bWithChildren)
{
	const int32 Bone = bHover ? FindDominantBone(HoverVertex) : INDEX_NONE;
	if (!Setting || Bone == INDEX_NONE)
	{
		return false;
	}
	ChangeSelectionBones(Bone, bWithChildren, !Setting->SelectionBones.Contains(CookMesh.BoneNames[Bone]));
	return true;
}

void FChiffonSettingEditor::UpdateBoneHighlight()
{
	const int32 Bone = bHover && IsBonePickEnabled() ? FindDominantBone(HoverVertex) : INDEX_NONE;
	if (Bone != HighlightBone)
	{
		HighlightBone = Bone;
		if (bMeshValid && View != EChiffonMaskView::Model)
		{
			RebuildOverlayColors();
		}
	}
}

void FChiffonSettingEditor::RebuildSelectionBones()
{
	if (BoneMenuList)
	{
		RefreshBoneMenu();
	}
	if (!SelectionBonesBox)
	{
		return;
	}
	SelectionBonesBox->ClearChildren();
	if (!Setting)
	{
		return;
	}
	if (Setting->SelectionBones.IsEmpty())
	{
		SelectionBonesBox->AddSlot().AutoHeight().Padding(12, 1, 0, 1)
		[
			SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Text(LOCTEXT("NoSelectionBones", "No bones: every vertex of the material slots swings."))
		];
		return;
	}
	const TArray<int32> Counts = CountBoneVertices();
	for (const FName Name : Setting->SelectionBones)
	{
		const int32 Bone = CookMesh.BoneNames.IndexOfByKey(Name);
		const bool bMissing = bMeshValid && Bone == INDEX_NONE;
		SelectionBonesBox->AddSlot().AutoHeight().Padding(12, 0, 0, 0)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
			[
				SNew(STextBlock).Text(FText::FromName(Name))
				.ColorAndOpacity(bMissing ? FSlateColor(FLinearColor(1.0f, 0.3f, 0.3f)) : FSlateColor::UseForeground())
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0, 4, 0)
			[
				SNew(STextBlock).ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.Text(bMissing ? LOCTEXT("BoneMissing", "not in this mesh")
					: FText::Format(LOCTEXT("BoneVertexCount", "{0} vertices"), Counts.IsValidIndex(Bone) ? Counts[Bone] : 0))
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), TEXT("SimpleButton")).ContentPadding(FMargin(2))
				.ToolTipText(LOCTEXT("RemoveBoneTip", "Remove this bone from the list."))
				.OnClicked_Lambda([this, Name]()
				{
					if (Setting)
					{
						TArray<FName> Bones = Setting->SelectionBones;
						Bones.Remove(Name);
						SetSelectionBones(Bones);
					}
					return FReply::Handled();
				})
				[
					SNew(SImage).Image(FAppStyle::GetBrush(TEXT("Icons.Delete"))).ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
		];
	}
}

void FChiffonSettingEditor::RefreshBoneMenu()
{
	const int32 NumBones = CookMesh.BoneNames.Num();
	BoneMenuCounts = CountBoneVertices();
	BoneMenuDepths.Init(0, NumBones);
	BoneMenuItems.Reset();
	// Hierarchy order, so the indent shows the parent of each bone.
	TArray<int32> Order;
	if (CookMesh.BoneParents.Num() == NumBones)
	{
		TArray<TArray<int32>> Children;
		Children.SetNum(NumBones);
		TArray<int32> Stack;
		for (int32 Bone = NumBones - 1; Bone >= 0; --Bone)
		{
			const int32 Parent = CookMesh.BoneParents[Bone];
			if (Children.IsValidIndex(Parent) && Parent != Bone)
			{
				Children[Parent].Insert(Bone, 0);
			}
			else
			{
				Stack.Add(Bone);
			}
		}
		while (!Stack.IsEmpty() && Order.Num() < NumBones)
		{
			const int32 Bone = Stack.Pop();
			Order.Add(Bone);
			for (int32 Child = Children[Bone].Num() - 1; Child >= 0; --Child)
			{
				BoneMenuDepths[Children[Bone][Child]] = BoneMenuDepths[Bone] + 1;
				Stack.Add(Children[Bone][Child]);
			}
		}
	}
	else
	{
		for (int32 Bone = 0; Bone < NumBones; ++Bone)
		{
			Order.Add(Bone);
		}
	}
	int32 MinDepth = MAX_int32;
	for (const int32 Bone : Order)
	{
		const bool bListed = Setting && Setting->SelectionBones.Contains(CookMesh.BoneNames[Bone]);
		if ((bShowAllBones || bListed || BoneMenuCounts[Bone] > 0)
			&& (BoneMenuFilter.IsEmpty() || CookMesh.BoneNames[Bone].ToString().Contains(BoneMenuFilter)))
		{
			BoneMenuItems.Add(MakeShared<int32>(Bone));
			MinDepth = FMath::Min(MinDepth, BoneMenuDepths[Bone]);
		}
	}
	for (int32& Depth : BoneMenuDepths)
	{
		Depth = FMath::Clamp(Depth - (MinDepth == MAX_int32 ? 0 : MinDepth), 0, 12);
	}
	if (BoneMenuList)
	{
		BoneMenuList->RequestListRefresh();
	}
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildBoneMenu()
{
	BoneMenuFilter.Reset();
	RefreshBoneMenu();
	return SNew(SBox).WidthOverride(360.0f).HeightOverride(420.0f).Padding(6.0f)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SSearchBox)
			.OnTextChanged_Lambda([this](const FText& Text) { BoneMenuFilter = Text.ToString(); RefreshBoneMenu(); })
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
		[
			SNew(SCheckBox)
			.ToolTipText(LOCTEXT("ShowAllBonesTip", "Off = only bones that move vertices of this swing's material slots."))
			.IsChecked_Lambda([this]() { return bShowAllBones ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bShowAllBones = State == ECheckBoxState::Checked; RefreshBoneMenu(); })
			[SNew(STextBlock).Text(LOCTEXT("ShowAllBones", "Show all bones"))]
		]
		+ SVerticalBox::Slot().FillHeight(1.0f)
		[
			SAssignNew(BoneMenuList, SListView<TSharedPtr<int32>>)
			.ListItemsSource(&BoneMenuItems)
			.SelectionMode(ESelectionMode::None)
			.OnGenerateRow_Lambda([this](TSharedPtr<int32> Item, const TSharedRef<STableViewBase>& Owner)
			{
				const int32 Bone = *Item;
				const FName Name = CookMesh.BoneNames.IsValidIndex(Bone) ? CookMesh.BoneNames[Bone] : NAME_None;
				return SNew(STableRow<TSharedPtr<int32>>, Owner)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(BoneMenuDepths.IsValidIndex(Bone) ? BoneMenuDepths[Bone] * 10.0f : 0.0f, 0, 0, 0)
					[
						SNew(SCheckBox)
						.IsChecked_Lambda([this, Name]() { return Setting && Setting->SelectionBones.Contains(Name) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
						.OnCheckStateChanged_Lambda([this, Bone](ECheckBoxState State)
						{
							ChangeSelectionBones(Bone, FSlateApplication::Get().GetModifierKeys().IsShiftDown(), State == ECheckBoxState::Checked);
						})
						[SNew(STextBlock).Text(FText::FromName(Name))]
					]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0, 4, 0)
					[
						SNew(STextBlock).ColorAndOpacity(FSlateColor::UseSubduedForeground())
						.Text(FText::AsNumber(BoneMenuCounts.IsValidIndex(Bone) ? BoneMenuCounts[Bone] : 0))
					]
				];
			})
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 0)
		[
			SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Text(LOCTEXT("BoneMenuHelp", "The number is how many vertices of this swing's material slots the bone moves. Shift + click: also the bones below it."))
		]
	];
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildSelectionBonesPanel()
{
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 8, 0, 2)
		[
			SNew(STextBlock).Text(LOCTEXT("SelectionBones", "Only Vertices Weighted To"))
			.ToolTipText(LOCTEXT("SelectionBonesTip", "If bones are listed, only vertices skinned to them swing (for example the skirt bones). Pick them in the preview, or from the list of bones."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(12, 2, 0, 4)
		[
			SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(8.0, 4.0))
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.ToolTipText(LOCTEXT("PickBonesTip", "Click the mesh in the preview to add the bone that moves that place, or to remove it. Shift + click also takes the bones below it. The vertices of the bone under the mouse light up."))
				.IsChecked_Lambda([this]() { return bPickBones ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State)
				{
					bPickBones = State == ECheckBoxState::Checked;
					if (bPickBones && View == EChiffonMaskView::Model)
					{
						// The highlight is drawn on the colored views.
						SetView(EChiffonMaskView::Selection);
					}
					UpdateBoneHighlight();
					RedrawPreview();
				})
				[SNew(STextBlock).Text(LOCTEXT("PickBones", "Pick in the preview"))]
			]
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(SComboButton)
				.ToolTipText(LOCTEXT("AddBonesTip", "Check bones in a list. It shows the bones that move this swing's material slots."))
				.OnGetMenuContent(FOnGetContent::CreateSP(this, &FChiffonSettingEditor::BuildBoneMenu))
				.OnMenuOpenChanged_Lambda([this](bool bOpen) { if (!bOpen) { BoneMenuList.Reset(); } })
				.ButtonContent()[SNew(STextBlock).Text(LOCTEXT("AddBones", "Add Bones"))]
			]
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(SButton).Text(LOCTEXT("ClearBones", "Clear"))
				.ToolTipText(LOCTEXT("ClearBonesTip", "Removes all bones: every vertex of the material slots swings."))
				.IsEnabled_Lambda([this]() { return Setting && !Setting->SelectionBones.IsEmpty(); })
				.OnClicked_Lambda([this]() { SetSelectionBones(TArray<FName>()); return FReply::Handled(); })
			]
		]
		+ SVerticalBox::Slot().AutoHeight()[SAssignNew(SelectionBonesBox, SVerticalBox)];
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildFollowTargetMenu()
{
	FMenuBuilder Menu(true, nullptr);
	auto AddTarget = [&](int32 Target, FText Label)
	{
		Menu.AddMenuEntry(Label, FText::GetEmpty(), FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([this, Target]()
		{
			if (!Setting || Setting->FollowTarget == Target) return;
			const FScopedTransaction Transaction(LOCTEXT("ChangeFollowTarget", "Change follow target"));
			Setting->Modify();
			Setting->FollowTarget = Target;
			FPropertyChangedEvent Event(FindFProperty<FProperty>(UChiffonSetting::StaticClass(), GET_MEMBER_NAME_CHECKED(UChiffonSetting, FollowTarget)));
			Setting->PostEditChangeProperty(Event);
		})));
	};
	AddTarget(INDEX_NONE, LOCTEXT("NoFollowTarget", "None"));
	for (int32 Index = 0; Deformer && Index < Deformer->Settings.Num(); ++Index)
	{
		const UChiffonSetting* Card = Deformer->Settings[Index];
		if (Card && Card != Setting && Card->bEnabled && !Card->IsFollower()) AddTarget(Index, GetSwingName(Index));
	}
	return Menu.MakeWidget();
}

void FChiffonSettingEditor::RebuildCollisionGroups()
{
	if (!CollisionGroupsBox)
	{
		return;
	}
	CollisionGroupsBox->ClearChildren();
	if (!Deformer || !Setting || Deformer->Settings.Num() < 2)
	{
		return;
	}
	CollisionGroupsBox->AddSlot().AutoHeight().Padding(0, 0, 0, 2)
	[
		SNew(STextBlock).Text(LOCTEXT("CollideWithSwings", "Collide with these swings"))
		.ToolTipText(LOCTEXT("CollideWithSwingsTip", "This swing is pushed out of the triangles of the checked swings (for example an apron over a skirt)."))
	];
	for (int32 Index = 0; Index < Deformer->Settings.Num(); ++Index)
	{
		if (Index == SelectedSwing || !Deformer->Settings[Index] || Deformer->Settings[Index]->IsFollower())
		{
			continue;
		}
		CollisionGroupsBox->AddSlot().AutoHeight().Padding(12, 1, 0, 1)
		[
			SNew(SCheckBox)
			.IsChecked_Lambda([this, Index]() { return Setting && Setting->CollisionGroups.Contains(Index) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this, Index](ECheckBoxState State)
			{
				if (!Setting)
				{
					return;
				}
				const FScopedTransaction Transaction(LOCTEXT("SetCollideWith", "Change Chiffon Swing Collision"));
				Setting->Modify();
				if (State == ECheckBoxState::Checked)
				{
					Setting->CollisionGroups.AddUnique(Index);
				}
				else
				{
					Setting->CollisionGroups.Remove(Index);
				}
				// Read when the simulation starts.
				ResetCloth();
			})
			[SNew(STextBlock).Text_Lambda([this, Index]() { return GetSwingName(Index); })]
		];
	}
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildPinPanel()
{
	FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	FDetailsViewArgs Args;
	Args.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	Args.bHideSelectionTip = true;
	Args.bAllowSearch = false;
	Args.bShowOptions = false;
	LayerDetails = PropertyModule.CreateDetailView(Args);
	LayerDetails->RegisterInstancedCustomPropertyLayout(UChiffonSetting::StaticClass(), FOnGetDetailCustomizationInstance::CreateLambda([this]()
	{
		return MakeShared<FChiffonLayerDetails>([this]() { return SelectedLayer; });
	}));
	LayerDetails->SetObject(Setting);

	SAssignNew(LayerList, SListView<TSharedPtr<int32>>)
		.ListItemsSource(&LayerItems)
		.SelectionMode(ESelectionMode::Single)
		.OnGenerateRow_Raw(this, &FChiffonSettingEditor::MakeLayerRow)
		.OnSelectionChanged_Lambda([this](TSharedPtr<int32> Item, ESelectInfo::Type Info)
		{
			if (Info != ESelectInfo::Direct && Item)
			{
				SelectLayer(*Item);
			}
		});
	RefreshLayerList();

	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)[MakeHeading(LOCTEXT("LayersHeading", "Pin Layers"))]
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 4, 0)
			[
				SNew(SComboButton)
				.IsEnabled_Lambda([this]() { return Setting != nullptr; })
				.ToolTipText(LOCTEXT("TemplateButtonTip", "Replaces the start value and all preset layers with a template. Painted layers are kept, except that a Replace painted layer is reset to neutral. Ctrl+Z undoes it."))
				.ButtonContent()[SNew(STextBlock).Text(LOCTEXT("TemplateButton", "Reset To Template"))]
				.OnGetMenuContent_Raw(this, &FChiffonSettingEditor::BuildTemplateMenu)
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SComboButton)
				.IsEnabled_Lambda([this]() { return Setting != nullptr; })
				.ButtonContent()[SNew(STextBlock).Text(LOCTEXT("AddLayerButton", "Add Layer"))]
				.OnGetMenuContent_Raw(this, &FChiffonSettingEditor::BuildAddLayerMenu)
			]
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SBorder).BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.DarkGroupBorder"))).Padding(2.0f)[LayerList.ToSharedRef()]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Text(LOCTEXT("LayerOrderHint", "Layers combine from top to bottom, starting from the start value. Painted layers always come after the others. 0 = pinned, 1 = free."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 0)[LayerDetails.ToSharedRef()]
		+ SVerticalBox::Slot().AutoHeight()[BuildBrushPanel()];
}

void FChiffonSettingEditor::SetActiveTab(int32 Tab)
{
	if (bStroking)
	{
		EndStroke();
	}
	ActiveTab = Setting && Setting->IsFollower() ? 0 : FMath::Clamp(Tab, 0, 3);
	UpdateBoneHighlight();
	// Each step has the view that shows what it edits; the Show buttons still change it.
	SetView(ActiveTab == 0 ? EChiffonMaskView::Selection : ActiveTab == 1 ? EChiffonMaskView::FinalMask : EChiffonMaskView::Model);
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildInspector()
{
	FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	auto MakeDetails = [this, &PropertyModule](TArray<FName> Keep)
	{
		FDetailsViewArgs Args;
		Args.NameAreaSettings = FDetailsViewArgs::HideNameArea;
		Args.bHideSelectionTip = true;
		Args.bAllowSearch = false;
		Args.bShowOptions = false;
		const TSharedRef<IDetailsView> Details = PropertyModule.CreateDetailView(Args);
		Details->RegisterInstancedCustomPropertyLayout(UChiffonSetting::StaticClass(), FOnGetDetailCustomizationInstance::CreateLambda([Keep]()
		{
			return MakeShared<FChiffonCategoryDetails>(Keep);
		}));
		Details->SetObject(Setting);
		return Details;
	};
	TabDetails[0] = MakeDetails({ TEXT("Swing"), TEXT("Selection") });
	TabDetails[1] = MakeDetails({ TEXT("Mask") });
	TabDetails[2] = MakeDetails({ TEXT("Motion") });
	TabDetails[3] = MakeDetails({ TEXT("Collision") });
	ON_SCOPE_EXIT { RebuildCollisionGroups(); RebuildSelectionBones(); };

	return MakePanel(
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SSegmentedControl<int32>)
			.Visibility_Lambda([this]() { return Setting && Setting->IsFollower() ? EVisibility::Collapsed : EVisibility::Visible; })
			.Value_Lambda([this]() { return ActiveTab; })
			.OnValueChanged_Lambda([this](int32 Tab) { SetActiveTab(Tab); })
			+ SSegmentedControl<int32>::Slot(0).Text(LOCTEXT("TabRange", "1 Range"))
				.ToolTip(LOCTEXT("TabRangeTip", "Which vertices swing."))
			+ SSegmentedControl<int32>::Slot(1).Text(LOCTEXT("TabPin", "2 Pin"))
				.ToolTip(LOCTEXT("TabPinTip", "Where the cloth is pinned to the skin and where it is free: layers and painting."))
			+ SSegmentedControl<int32>::Slot(2).Text(LOCTEXT("TabMotion", "3 Motion"))
				.ToolTip(LOCTEXT("TabMotionTip", "How the cloth moves: softness, swing distance, damping."))
			+ SSegmentedControl<int32>::Slot(3).Text(LOCTEXT("TabCollision", "4 Collision"))
				.ToolTip(LOCTEXT("TabCollisionTip", "What the cloth collides with. The preview shows the collision capsules."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 0)[SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground()).Text_Raw(this, &FChiffonSettingEditor::GetTargetText)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 0)
		[
			SNew(SSegmentedControl<EChiffonMaskView>)
			.Visibility_Lambda([this]() { return Setting && Setting->IsFollower() ? EVisibility::Visible : EVisibility::Collapsed; })
			.Value_Lambda([this]() { return View; })
			.OnValueChanged_Lambda([this](EChiffonMaskView NewView) { SetView(NewView); })
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::Selection).Text(LOCTEXT("FollowBindingsView", "Surface bindings"))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::Model).Text(LOCTEXT("ViewModel", "Model"))
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SSegmentedControl<EChiffonMaskView>)
			.Visibility_Lambda([this]() { return Setting && Setting->IsFollower() ? EVisibility::Collapsed : EVisibility::Visible; })
			.MaxSegmentsPerLine(3)
			.Value_Lambda([this]() { return View; })
			.OnValueChanged_Lambda([this](EChiffonMaskView NewView) { SetView(NewView); })
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::Model).Text(LOCTEXT("ViewModel", "Model"))
				.ToolTip(LOCTEXT("ViewModelTip", "The mesh with its own materials."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::Selection).Text(LOCTEXT("ViewSelection", "Simulated"))
				.ToolTip(LOCTEXT("ViewSelectionTip", "Which vertices this setting simulates."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::SkinWeight).Text(LOCTEXT("ViewWeight", "Skin Weight"))
				.ToolTip(LOCTEXT("ViewWeightTip", "Summed skin weight of the bones of the first Skin Weight layer, or of Only Vertices Weighted To."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::FinalMask).Text(LOCTEXT("ViewFinal", "Final Mask"))
				.ToolTip(LOCTEXT("ViewFinalTip", "Pin mask after all layers. This is what the simulation uses."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::PresetMask).Text(LOCTEXT("ViewPreset", "Presets Only"))
				.ToolTip(LOCTEXT("ViewPresetTip", "Pin mask from the non-painted layers only."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::Layer).Text(LOCTEXT("ViewLayer", "Selected Layer"))
				.ToolTip(LOCTEXT("ViewLayerTip", "The value of one layer alone, before it is combined. The eye button of a layer chooses it."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 8)
		[
			SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground()).Text_Raw(this, &FChiffonSettingEditor::GetLegendText)
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SWidgetSwitcher).WidgetIndex_Lambda([this]() { return ActiveTab; })
			+ SWidgetSwitcher::Slot()
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()[TabDetails[0].ToSharedRef()]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SHorizontalBox)
					.Visibility_Lambda([this]() { return Setting && Setting->IsFollower() ? EVisibility::Visible : EVisibility::Collapsed; })
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
					[SNew(STextBlock).Text(LOCTEXT("FollowTarget", "Follow target"))]
					+ SHorizontalBox::Slot().AutoWidth()
					[
						SNew(SComboButton).OnGetMenuContent_Raw(this, &FChiffonSettingEditor::BuildFollowTargetMenu)
						.ButtonContent()[SNew(STextBlock).Text_Lambda([this]()
						{
							if (Setting && Deformer && Deformer->Settings.IsValidIndex(Setting->FollowTarget))
								return GetSwingName(Setting->FollowTarget);
							return LOCTEXT("NoFollowTarget", "None");
						})]
					]
				]
				+ SVerticalBox::Slot().AutoHeight()[BuildSelectionBonesPanel()]
			]
			+ SWidgetSwitcher::Slot()
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()[BuildPinPanel()]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 8, 0, 0)[TabDetails[1].ToSharedRef()]
			]
			+ SWidgetSwitcher::Slot()[TabDetails[2].ToSharedRef()]
			+ SWidgetSwitcher::Slot()
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 8)
				[
					SAssignNew(CollisionGroupsBox, SVerticalBox)
					.IsEnabled_Lambda([this]() { return Deformer && !Deformer->bLightweightMode; })
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)
				[
					SNew(SCheckBox)
					.IsChecked_Lambda([this]() { return bShowPhysicsAsset ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
					.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bShowPhysicsAsset = State == ECheckBoxState::Checked; RedrawPreview(); })
					.ToolTipText(LOCTEXT("ShowPhysicsAssetTip", "Show the Physics Asset spheres and capsules in this preview. Visibility does not enable or disable collision."))
					[SNew(STextBlock).Text(LOCTEXT("ShowPhysicsAsset", "Show Physics Asset"))]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)
				[
					SNew(SButton).Text(LOCTEXT("SetPhysicsAssetBones", "Set Bones From Physics Asset"))
					.ToolTipText(LOCTEXT("SetPhysicsAssetBonesTip", "Replace Physics Bodies with the bones in the current Physics Asset that have a sphere or capsule supported by Chiffon and exist in this mesh. Empty Physics Bodies already means all bodies. Undo restores the previous list."))
					.IsEnabled_Lambda([this]() { return Setting && !GetPhysicsAssetBones().IsEmpty(); })
					.OnClicked_Raw(this, &FChiffonSettingEditor::SetBonesFromPhysicsAsset)
				]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground())
					.Text_Lambda([this]()
					{
						if (Deformer && Deformer->bLightweightMode)
						{
							const bool bPhysics = Setting && Setting->bPhysicsAssetCollision && Deformer->CapsulePushOutIterations != 0 && GetEffectivePhysicsAsset();
							if (Setting && Setting->UsesSelfCollision(true) && Deformer->MeshPushOutIterations > 0)
								return bPhysics ? LOCTEXT("LightweightSelfAndPhysics", "Lightweight Mode: self collision and Physics Asset spheres and capsules.")
									: LOCTEXT("LightweightSelf", "Lightweight Mode: self collision only.");
							return bPhysics
								? LOCTEXT("LightweightCapsules", "Lightweight Mode: Physics Asset spheres and capsules only.")
								: LOCTEXT("LightweightNoCollision", "Lightweight Mode: this card has no active collision source.");
						}
						return LOCTEXT("ClothTargetsHint", "Cloth CCD and Edge Contacts require Self Collision or another swing in Collide With Groups.");
					})
				]
				+ SVerticalBox::Slot().AutoHeight()[TabDetails[3].ToSharedRef()]
			]
		]);
}

namespace
{
/** Small label and spin box for the playback bar; edits an editor-only value. */
TSharedRef<SWidget> MakeBarSpin(const FText& Label, const FText& ToolTip, float Min, float Max, float* Value)
{
	return SNew(SHorizontalBox).ToolTipText(ToolTip)
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 4, 0)[SNew(STextBlock).Text(Label)]
		+ SHorizontalBox::Slot().AutoWidth()
		[
			SNew(SBox).WidthOverride(64.0f)
			[
				SNew(SSpinBox<float>).MinValue(Min).MaxValue(Max).Delta(0.01f)
				.Value_Lambda([Value]() { return *Value; })
				.OnValueChanged_Lambda([Value](float NewValue) { *Value = NewValue; })
			]
		];
}

const FLinearColor IssueColor(1.0f, 0.75f, 0.3f);
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildPostProcessNotification()
{
	auto GetBlueprint = [this]() -> UClass*
	{
		return Mesh && !Mesh->IsCompiling() ? Mesh->GetPostProcessAnimBlueprint() : nullptr;
	};
	auto IsDisabled = [this]() { return PreviewComponent && PreviewComponent->GetDisablePostProcessBlueprint(); };
	auto GetText = [this, GetBlueprint, IsDisabled]()
	{
		UClass* Blueprint = GetBlueprint();
		const FText Name = FText::FromString(Blueprint && Blueprint->ClassGeneratedBy ? Blueprint->ClassGeneratedBy->GetName() : GetNameSafe(Blueprint));
		if (IsDisabled()) return FText::Format(LOCTEXT("PostProcessDisabled", "Post process Animation Blueprint '{0}' is disabled."), Name);
		return FText::Format(LOCTEXT("PostProcessRunning", "Post process Animation Blueprint '{0}' is running. {1}"), Name,
			PreviewComponent && PreviewComponent->GetPostProcessInstance() && PreviewComponent->GetPostProcessInstance()->HasActiveCurves()
				? LOCTEXT("PostProcessCurves", "Post process modifies curves.") : FText::GetEmpty());
	};
	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("AnimViewport.Notification.Warning"))
		.Visibility_Lambda([this, GetBlueprint]() { return !bPostProcessNotificationDismissed && GetBlueprint() ? EVisibility::Visible : EVisibility::Collapsed; })
		.Padding(4.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Top).Padding(0, 0, 4, 0)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), "AnimViewport.Notification.CloseButton")
				.ToolTipText(LOCTEXT("DismissPostProcessNotification", "Dismiss this notification."))
				.OnClicked_Lambda([this]()
				{
					bPostProcessNotificationDismissed = true;
					return FReply::Handled();
				})
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 4, 0)
			[
				SNew(STextBlock).TextStyle(FAppStyle::Get(), "AnimViewport.MessageText")
				.Font(FAppStyle::Get().GetFontStyle("FontAwesome.9")).Text(FEditorFontGlyphs::Exclamation_Triangle)
			]
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(0, 0, 4, 0)
			[
				SNew(STextBlock).TextStyle(FAppStyle::Get(), "AnimViewport.MessageText").AutoWrapText(true)
				.Text_Lambda(GetText).ToolTipText_Lambda(GetText)
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2, 0)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), "FlatButton.Success").ForegroundColor(FSlateColor::UseForeground())
				.ToolTipText_Lambda([IsDisabled]() { return IsDisabled() ? LOCTEXT("EnablePostProcessTip", "Enable post process animation blueprint.") : LOCTEXT("DisablePostProcessTip", "Disable post process animation blueprint."); })
				.OnClicked_Lambda([this, IsDisabled]()
				{
					SetPostProcessEnabled(IsDisabled());
					return FReply::Handled();
				})
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 4, 0)
					[SNew(STextBlock).TextStyle(FAppStyle::Get(), "AnimViewport.MessageText").Font(FAppStyle::Get().GetFontStyle("FontAwesome.9"))
					.Text_Lambda([IsDisabled]() { return IsDisabled() ? FEditorFontGlyphs::Check : FEditorFontGlyphs::Times; })]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
					[SNew(STextBlock).TextStyle(FAppStyle::Get(), "AnimViewport.MessageText")
					.Text_Lambda([IsDisabled]() { return IsDisabled() ? LOCTEXT("EnablePostProcess", "Enable") : LOCTEXT("DisablePostProcess", "Disable"); })]
				]
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2, 0)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), "FlatButton").ForegroundColor(FSlateColor::UseForeground())
				.ToolTipText(LOCTEXT("EditPostProcessTip", "Edit the post process Animation Blueprint."))
				.IsEnabled_Lambda([GetBlueprint]() { return GetBlueprint() && GetBlueprint()->ClassGeneratedBy; })
				.OnClicked_Lambda([GetBlueprint]()
				{
					if (UClass* Blueprint = GetBlueprint(); Blueprint && Blueprint->ClassGeneratedBy && GEditor)
					{
						GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAssets(TArray<UObject*>({Blueprint->ClassGeneratedBy}));
					}
					return FReply::Handled();
				})
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 4, 0)
					[SNew(STextBlock).TextStyle(FAppStyle::Get(), "AnimViewport.MessageText").Font(FAppStyle::Get().GetFontStyle("FontAwesome.9")).Text(FEditorFontGlyphs::Pencil)]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
					[SNew(STextBlock).TextStyle(FAppStyle::Get(), "AnimViewport.MessageText").Text(LOCTEXT("EditPostProcess", "Edit"))]
				]
			]
		];
}


TSharedRef<SWidget> FChiffonSettingEditor::BuildPlaybackBar()
{
	const FMargin Gap(0, 2, 12, 2);
	return SNew(SBorder).BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder"))).Padding(FMargin(8, 4))
		.IsEnabled_Lambda([this]() { return View == EChiffonMaskView::Model; })
		.ToolTipText(LOCTEXT("MaskPausesMotion", "Mask views pause animation and cloth for editing. Select Model to resume the preview."))
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
		SNew(SWrapBox).UseAllottedSize(true)
		+ SWrapBox::Slot().Padding(FMargin(0, 2, 4, 2)).VAlign(VAlign_Center)
		[
			SNew(SButton)
			.IsEnabled_Lambda([this]() { return (!bReferencePose && PreviewAnimation != nullptr) || SwayAmplitude > 0.0f; })
			.ToolTipText_Lambda([this]() { return bAnimationPlaying ? LOCTEXT("PausePreview", "Pause preview playback") : LOCTEXT("PlayPreview", "Play preview"); })
			.OnClicked_Raw(this, &FChiffonSettingEditor::TogglePlay)
			[
				SNew(SImage).Image_Lambda([this]() { return FAppStyle::GetBrush(bAnimationPlaying ? TEXT("Animation.Pause") : TEXT("Animation.Forward")); })
			]
		]
		+ SWrapBox::Slot().Padding(FMargin(0, 2, 4, 2)).VAlign(VAlign_Center)
		[
			SNew(SButton).Text(LOCTEXT("ResetCloth", "Reset"))
			.ToolTipText(LOCTEXT("ResetClothTip", "Reset the cloth to the current pose without changing animation time or playback state."))
			.IsEnabled_Lambda([this]() { return PreviewComponent != nullptr && DeformerState == 1; })
			.OnClicked_Lambda([this]() { ResetCloth(); return FReply::Handled(); })
		]
		+ SWrapBox::Slot().Padding(Gap).VAlign(VAlign_Center)
		[
			SNew(SCheckBox)
			.IsEnabled_Lambda([this]() { return Mesh != nullptr && Mesh->GetSkeleton() != nullptr; })
			.IsChecked_Lambda([this]() { return bReferencePose ? ECheckBoxState::Unchecked : ECheckBoxState::Checked; })
			.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { SetReferencePose(State != ECheckBoxState::Checked); })
			.ToolTipText(LOCTEXT("EnableAnimationTip", "Enable the selected animation. Off shows the reference pose and retains the animation selection and playback position."))
			[SNew(STextBlock).Text(LOCTEXT("EnableAnimation", "Animation"))]
		]
		+ SWrapBox::Slot().Padding(Gap).VAlign(VAlign_Center)
		[
			SNew(SBox).WidthOverride(200.0f)
			.ToolTipText(LOCTEXT("AnimationTip", "Animation played in the preview. Only animations of the target mesh's skeleton are listed."))
			[
				SNew(SObjectPropertyEntryBox)
				.IsEnabled_Lambda([this]() { return !bReferencePose && Mesh != nullptr && Mesh->GetSkeleton() != nullptr; })
				.AllowedClass(UAnimationAsset::StaticClass())
				.AllowClear(true)
				.DisplayThumbnail(false)
				.ObjectPath_Lambda([this]() { return PreviewAnimation ? PreviewAnimation->GetPathName() : FString(); })
				.OnShouldFilterAsset_Lambda([this](const FAssetData& Asset)
				{
					const USkeleton* Skeleton = Mesh ? Mesh->GetSkeleton() : nullptr;
					return !Skeleton || !Skeleton->IsCompatibleForEditor(Asset);
				})
				.OnObjectChanged_Lambda([this](const FAssetData& Asset)
				{
					UAnimationAsset* NewAnimation = Cast<UAnimationAsset>(Asset.GetAsset());
					if (PreviewAnimation == NewAnimation) return;
					PreviewAnimation = NewAnimation;
					bAnimationPlaying = true;
					UpdateMotionPreview();
					RestartPreviewAnimation();
				})
			]
		]
		+ SWrapBox::Slot().Padding(Gap).VAlign(VAlign_Center)[MakeBarSpin(LOCTEXT("AnimationSpeedShort", "Speed"),
			LOCTEXT("AnimationSpeedTip", "Play rate of the preview animation. 1 = normal, 0.5 = half speed. The cloth still simulates in real time, so slower playback means gentler motion."),
			0.05f, 3.0f, &AnimationSpeed)]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 0)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
			[
				SNew(SSlider)
				.IsEnabled_Lambda([this]() { return !bReferencePose && GetAnimationLength() > 0.0f; })
				.ToolTipText(LOCTEXT("AnimationSeekTip", "Scrub the animation without resetting the cloth. Playback pauses while dragging and resumes its previous state afterwards."))
				.Value_Lambda([this]() { const float Length = GetAnimationLength(); return Length > 0.0f ? GetAnimationPosition() / Length : 0.0f; })
				.OnMouseCaptureBegin_Raw(this, &FChiffonSettingEditor::BeginAnimationScrub)
				.OnMouseCaptureEnd_Raw(this, &FChiffonSettingEditor::EndAnimationScrub)
				.OnControllerCaptureBegin_Raw(this, &FChiffonSettingEditor::BeginAnimationScrub)
				.OnControllerCaptureEnd_Raw(this, &FChiffonSettingEditor::EndAnimationScrub)
				.OnValueChanged_Raw(this, &FChiffonSettingEditor::SeekAnimation)
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(12, 0, 0, 0)
			[
				SNew(STextBlock)
				.Text_Lambda([this]() { return FText::FromString(FString::Printf(TEXT("%.2f / %.2f s"), GetAnimationPosition(), GetAnimationLength())); })
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 0)
		[
		SNew(SWrapBox).UseAllottedSize(true)
		+ SWrapBox::Slot().Padding(Gap).VAlign(VAlign_Center)[MakeBarSpin(LOCTEXT("SwayAmplitude", "Sway (cm)"),
			LOCTEXT("SwayAmplitudeTip", "Moves the preview from side to side so the cloth swings without an animation. 0 = off."), 0.0f, 100.0f, &SwayAmplitude)]
		+ SWrapBox::Slot().Padding(Gap).VAlign(VAlign_Center)[MakeBarSpin(LOCTEXT("SwayPeriod", "Sway Period (s)"),
			LOCTEXT("SwayPeriodTip", "Time of one sway back and forth."), 0.2f, 5.0f, &SwayPeriod)]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 0)
		[
		SNew(SWrapBox).UseAllottedSize(true)
		+ SWrapBox::Slot().Padding(Gap).VAlign(VAlign_Center)
		[
			SNew(SCheckBox)
			.ToolTipText(LOCTEXT("WithClothTip", "Runs the cloth simulation with the settings of the cook cache. Off: plain skinning, as without the deformer. Side By Side always simulates the right model."))
			.IsEnabled_Lambda([this]() { return Mesh != nullptr && ClothPreview != EChiffonClothPreview::SideBySide; })
			.IsChecked_Lambda([this]()
			{
				return ClothPreview == EChiffonClothPreview::SideBySide || ClothPreview == EChiffonClothPreview::Simulated ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
			})
			.OnCheckStateChanged_Lambda([this](ECheckBoxState State)
			{
				bClothInNormalView = State == ECheckBoxState::Checked;
				ClothPreview = bClothInNormalView ? EChiffonClothPreview::Simulated : EChiffonClothPreview::Off;
				UpdateMotionPreview();
				ResetCloth();
			})
			[SNew(STextBlock).Text(LOCTEXT("ClothOn", "With Cloth"))]
		]
		+ SWrapBox::Slot().Padding(FMargin(0, 2)).VAlign(VAlign_Center)
		[
			SNew(SSegmentedControl<bool>)
			.IsEnabled_Lambda([this]() { return Mesh != nullptr; })
			.Value_Lambda([this]() { return ClothPreview == EChiffonClothPreview::SideBySide; })
			.OnValueChanged_Lambda([this](bool bSideBySide)
			{
				ClothPreview = bSideBySide ? EChiffonClothPreview::SideBySide : (bClothInNormalView ? EChiffonClothPreview::Simulated : EChiffonClothPreview::Off);
				UpdateMotionPreview();
				ResetCloth();
			})
			+ SSegmentedControl<bool>::Slot(false).Text(LOCTEXT("ViewNormal", "Normal"))
				.ToolTip(LOCTEXT("ViewNormalTip", "One model. Turn on With Cloth to simulate it."))
			+ SSegmentedControl<bool>::Slot(true).Text(LOCTEXT("ClothCompare", "Side By Side"))
				.ToolTip(LOCTEXT("ClothCompareTip", "Normal skinning on the left, simulated on the right, in the same pose."))
		]
		+ SWrapBox::Slot().Padding(FMargin(12, 2, 0, 2)).VAlign(VAlign_Center)
		[
			SNew(SCheckBox)
			.ToolTipText(LOCTEXT("ShowFrameTimingTip", "Show five seconds of per-frame viewport, whole GPU and cloth timings."))
			.IsChecked_Lambda([this]() { return bShowPerformance ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this](ECheckBoxState State)
			{
				bShowPerformance = State == ECheckBoxState::Checked;
				if (!bShowPerformance) PerformanceHistory.Reset();
				if (UChiffonDeformerInstance* Instance = GetPreviewDeformerInstance())
				{
					Instance->SetCollectPreviewPerformance((bShowPerformance || bAutoDisableHeavyCloth) && ClothPreview != EChiffonClothPreview::Off);
				}
				RedrawPreview();
			})
			[SNew(STextBlock).Text(LOCTEXT("ShowClothTiming", "Show Cloth Timing"))]
		]
		+ SWrapBox::Slot().Padding(Gap).VAlign(VAlign_Center)
		[
			SNew(SCheckBox).IsEnabled_Lambda([this]{ return bShowPerformance; })
			.IsChecked_Lambda([this]{ return bShowWaits ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this](ECheckBoxState State){ bShowWaits = State == ECheckBoxState::Checked; })
			[SNew(STextBlock).Text(LOCTEXT("SyncDetails", "Sync details"))]
		]
		+ SWrapBox::Slot().Padding(Gap).VAlign(VAlign_Center)
		[
			SNew(SComboButton).IsEnabled_Lambda([this]{ return bShowPerformance; })
			.ToolTipText(LOCTEXT("GraphRangeTip", "Fixed time range. Marks at the top show frames above the range."))
			.ButtonContent()[SNew(STextBlock).Text_Lambda([this]{ return FText::Format(LOCTEXT("GraphRange", "Scale: {0} ms"), FText::AsNumber(GraphRangeMs)); })]
			.OnGetMenuContent_Lambda([this]
			{
				FMenuBuilder Menu(true, nullptr);
				for (int32 Range : {20, 40, 80, 160})
				{
					Menu.AddMenuEntry(FText::Format(LOCTEXT("GraphMs", "{0} ms"), FText::AsNumber(Range)), FText(), FSlateIcon(),
						FUIAction(FExecuteAction::CreateLambda([this, Range]{ GraphRangeMs = Range; RedrawPreview(); })));
				}
				return Menu.MakeWidget();
			})
		]
		+ SWrapBox::Slot().Padding(Gap).VAlign(VAlign_Center)
		[
			SNew(SButton).Text_Lambda([this]{ return Comparison.Active() ? LOCTEXT("CancelSolverComparison","Cancel comparison") : LOCTEXT("SolverOnOffComparison","Solver ON/OFF 比較"); })
			.ToolTipText(LOCTEXT("SolverComparisonTip","Compare live cloth with two replays of the same geometry. Keep the preview camera and settings fixed."))
			.IsEnabled_Lambda([this]{ return Comparison.Active() || (bShowPerformance && GetPreviewDeformerInstance() && ClothPreview != EChiffonClothPreview::Off); })
			.OnClicked_Raw(this, &FChiffonSettingEditor::ToggleSolverComparison)
		]
		+ SWrapBox::Slot().Padding(Gap).VAlign(VAlign_Center)
		[
			SNew(SCheckBox)
			.ToolTipText(LOCTEXT("AutoDisableHeavyClothTip", "Warns and turns off cloth when its average GPU time stays at or above 1 second for 5 seconds. Enabled each time this editor opens. Requires GPU timing support."))
			.IsChecked_Lambda([this]() { return bAutoDisableHeavyCloth ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this](ECheckBoxState State)
			{
				bAutoDisableHeavyCloth = State == ECheckBoxState::Checked;
				PreviewGuard.Reset();
				GuardSource.Reset();
			})
			[SNew(STextBlock).Text(LOCTEXT("AutoDisableHeavyCloth", "Auto Disable Heavy Cloth"))]
		]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 0)
		[
			SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FLinearColor(1.0f, 0.6f, 0.1f))
			.Visibility_Lambda([this]() { return PreviewGuardWarning.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
			.Text_Lambda([this]() { return PreviewGuardWarning; })
		]
	];
}

FText FChiffonSettingEditor::GetCacheIssueText() const
{
	return bCacheProblem ? CacheStatus : FText::GetEmpty();
}

bool FChiffonSettingEditor::HasIssues() const
{
	if (!Mesh || !bMeshValid || !bPreviewValid || SelectedCount == 0 || !GetCacheIssueText().IsEmpty())
	{
		return true;
	}
	if (Setting && Setting->IsFollower()) return Preview.Unpinned.Contains(true);
	if (Preview.UnpinnedPieces > 0 && Setting && Setting->MaxDistance > 0.0f)
	{
		return true;
	}
	if (Setting && Setting->bPhysicsAssetCollision && !GetEffectivePhysicsAsset())
	{
		return true;
	}
	return Cache && (Cache->Data.Particles.Num() > 10000 || Cache->Data.NonManifoldEdges > 0 || Cache->Data.DegenerateTriangles > 0);
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildIssuesBar()
{
	// One line per problem; each is collapsed while its condition does not hold.
	auto Row = [](TFunction<FText()> Text, const FText& FixLabel = FText::GetEmpty(), const FText& FixTip = FText::GetEmpty(), TFunction<void()> Fix = nullptr)
	{
		const TSharedRef<SHorizontalBox> Box = SNew(SHorizontalBox)
			.Visibility_Lambda([Text]() { return Text().IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
			[
				SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(IssueColor).Text_Lambda([Text]() { return Text(); })
			];
		if (Fix)
		{
			Box->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0, 0, 0)
			[
				SNew(SButton).Text(FixLabel).ToolTipText(FixTip).OnClicked_Lambda([Fix]() { Fix(); return FReply::Handled(); })
			];
		}
		return Box;
	};
	const FMargin Line(0, 2);
	return SNew(SBorder).BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder"))).Padding(FMargin(8, 4))
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(Line)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
			[
				SNew(STextBlock).AutoWrapText(true).Text_Lambda([this]()
				{
					if (!bMeshValid || !bPreviewValid)
					{
						return FText::GetEmpty();
					}
					if (Setting && Setting->IsFollower()) return Status;
					return FText::Format(LOCTEXT("IssueSummary", "{0} of {1} vertices simulated: {2} pinned, {3} in between, {4} free. Pieces: {5}."),
						SelectedCount, Preview.Selected.Num(), PinnedCount, PartialCount, FreeCount, Preview.Pieces);
				})
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0, 0, 0)
			[
				SNew(STextBlock).ColorAndOpacity(FLinearColor(0.35f, 0.8f, 0.4f))
				.Visibility_Lambda([this]() { return HasIssues() ? EVisibility::Collapsed : EVisibility::Visible; })
				.Text(LOCTEXT("IssueNone", "No problems"))
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(Line)
		[
			SNew(STextBlock).Text_Lambda([this]()
			{
				if ((Setting && Setting->IsFollower()) || !Cache || Cache->Data.OriginalParticleCount<=0) return FText::GetEmpty();
				return FText::Format(LOCTEXT("ProxyParticleSummary", "Simulation particles: {0} / {1} ({2}% reduction)."),
					FText::AsNumber(Cache->Data.Particles.Num()), FText::AsNumber(Cache->Data.OriginalParticleCount),
					FText::AsNumber(FMath::RoundToInt(100.f*(1.f-float(Cache->Data.Particles.Num())/Cache->Data.OriginalParticleCount))));
			})
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(Line)[Row([this]() { return !bMeshValid || !bPreviewValid ? Status : FText::GetEmpty(); })]
		+ SVerticalBox::Slot().AutoHeight().Padding(Line)[Row([this]()
		{
			return bPreviewValid && SelectedCount == 0 ? LOCTEXT("IssueNothingSelected", "No vertex is simulated. Check the Range step.") : FText::GetEmpty();
		})]
		+ SVerticalBox::Slot().AutoHeight().Padding(Line)[Row([this]()
			{
				return bPreviewValid && Preview.UnpinnedPieces > 0 && Setting && Setting->MaxDistance > 0.0f
					? FText::Format(LOCTEXT("UnpinnedWarning", "{0} of {1} pieces have no pinned vertex (mask 0). They hang only from Max Swing Distance, so they sink and stretch when it is large. They are red in the Simulated view."),
						FText::AsNumber(Preview.UnpinnedPieces), FText::AsNumber(Preview.Pieces))
					: FText::GetEmpty();
			},
			LOCTEXT("FixUnpinned", "Pin Each Piece At Its Root"),
			LOCTEXT("FixUnpinnedTip", "Adds a Distance From Piece Root layer (Minimum, pinned at 0 cm, free at 3 cm), or turns the existing one fully on. Choose how the root is found under the layer. Ctrl+Z undoes it."),
			[this]() { FixUnpinnedPieces(); })]
		+ SVerticalBox::Slot().AutoHeight().Padding(Line)[Row([this]() { return GetCacheIssueText(); },
			LOCTEXT("IssueRebuild", "Rebuild"), LOCTEXT("RebuildNowTip", "Rebuilds the cook cache used by the preview now."),
			[this]() { RebuildPreviewCache(); })]
		+ SVerticalBox::Slot().AutoHeight().Padding(Line)[Row([this]()
		{
			return Mesh && Setting && !Setting->IsFollower() && Setting->bPhysicsAssetCollision && !GetEffectivePhysicsAsset()
				? LOCTEXT("IssueNoPhysicsAssetSet", "The mesh has no physics asset, so the preview has no capsules to collide with. Set Physics Asset (Character, on the left), or the character's own is used in the level.") : FText::GetEmpty();
		})]
		+ SVerticalBox::Slot().AutoHeight().Padding(Line)[Row([this]()
		{
			return Cache && Cache->Data.Particles.Num() > 10000
				? FText::Format(LOCTEXT("IssueParticles", "{0} particles are simulated on this mesh. The target is about 10,000."), FText::AsNumber(Cache->Data.Particles.Num())) : FText::GetEmpty();
		})]
		+ SVerticalBox::Slot().AutoHeight().Padding(Line)[Row([this]()
		{
			return Cache && (Cache->Data.NonManifoldEdges > 0 || Cache->Data.DegenerateTriangles > 0)
				? FText::Format(LOCTEXT("IssueTopology", "The simulated part has {0} non-manifold edges and {1} degenerate triangles. Bending is skipped there."),
					FText::AsNumber(Cache->Data.NonManifoldEdges), FText::AsNumber(Cache->Data.DegenerateTriangles))
				: FText::GetEmpty();
		})]
	];
}

bool FChiffonSettingEditor::SaveWindowImage(const FString& Path)
{
	const TSharedPtr<SWindow> Window = Viewport ? FSlateApplication::Get().FindWidgetWindow(Viewport.ToSharedRef()) : nullptr;
	if (!Window)
	{
		return false;
	}
	// Background editors throttle viewport updates: draw the preview now so the image is current.
	if (const TSharedPtr<FChiffonSettingViewportClient> Client = Viewport->GetClient())
	{
		if (Client->Viewport && Client->Viewport->GetSizeXY().X > 0)
		{
			Client->Viewport->Draw(false);
			FlushRenderingCommands();
		}
	}
	TArray<FColor> Pixels;
	FIntVector Size;
	if (!FSlateApplication::Get().TakeScreenshot(Window.ToSharedRef(), Pixels, Size) || Size.X <= 0 || Size.Y <= 0)
	{
		return false;
	}
	for (FColor& Pixel : Pixels)
	{
		Pixel.A = 255;
	}
	TArray64<uint8> Png;
	FImageUtils::PNGCompressImageArray(Size.X, Size.Y, Pixels, Png);
	return FFileHelper::SaveArrayToFile(Png, *Path);
}

bool FChiffonSettingEditor::ShowTab(const FString& Name)
{
	const int32 Tab = Name == TEXT("Range") ? 0 : Name == TEXT("Pin") ? 1 : Name == TEXT("Motion") ? 2 : Name == TEXT("Collision") ? 3 : INDEX_NONE;
	if (Tab == INDEX_NONE)
	{
		return false;
	}
	SetActiveTab(Tab);
	return true;
}

UChiffonDeformerInstance* FChiffonSettingEditor::GetPreviewDeformerInstance() const
{
	UMeshDeformerInstance* Instance = PreviewComponent ? PreviewComponent->GetMeshDeformerInstanceForLOD(LOD) : nullptr;
	return Instance ? Cast<UChiffonDeformerInstance>(Instance->GetInstanceForSourceDeformer()) : nullptr;
}

void FChiffonSettingEditor::UpdatePreviewGuard()
{
	UChiffonDeformerInstance* Instance = GetPreviewDeformerInstance();
	if (!bAutoDisableHeavyCloth || ClothPreview == EChiffonClothPreview::Off || !Instance)
	{
		PreviewGuard.Reset();
		GuardSource.Reset();
		return;
	}
	if (GuardSource.Get() != Instance)
	{
		PreviewGuard.Reset();
		GuardSource = Instance;
	}
	if (PreviewGuard.Observe(Instance->GetPreviewPerformance(), FPlatformTime::Seconds()))
	{
		PreviewGuardWarning = LOCTEXT("ClothAutoDisabledWarning", "Cloth preview was turned off: its average GPU time stayed at or above 1 second for 5 seconds. Reduce the load, then enable With Cloth to retry. Auto Disable Heavy Cloth can be unchecked to bypass this protection.");
		ClothPreview = EChiffonClothPreview::Off;
		bClothInNormalView = false;
		UpdateMotionPreview();
		RedrawPreview();
	}
}

FReply FChiffonSettingEditor::ToggleSolverComparison()
{
	if (Comparison.Active())
	{
		StopComparison(TEXT("Comparison cancelled"));
		return FReply::Handled();
	}
	auto* Instance = GetPreviewDeformerInstance();
	const auto Client = Viewport ? Viewport->GetClient() : nullptr;
	if (!Instance || !Client || !Client->Viewport || !bShowPerformance || View != EChiffonMaskView::Model) return FReply::Handled();
	Comparison = {};
	Comparison.Run = GFrameCounter + 1;
	Comparison.Step = 0;
	Comparison.Instance = Instance;
	Comparison.Camera = Client->GetViewLocation();
	Comparison.Rotation = Client->GetViewRotation();
	Comparison.ViewSize = Client->Viewport->GetSizeXY();
	Comparison.SavedFOV = Client->ViewFOV;
	Comparison.Animation = PreviewAnimation;
	Comparison.AnimationStart = GetAnimationPosition();
	Comparison.SwayStart = SwayTime;
	Comparison.bPlaying = bAnimationPlaying;
	Comparison.bReference = bReferencePose;
	Comparison.PlaySpeed = AnimationSpeed;
	Comparison.SwaySpeed = SwayPeriod;
	Comparison.SwayAmount = SwayAmplitude;
	Comparison.RequestedMode = Deformer->SolverMode;
	Comparison.RequestedQueue = Deformer->AsyncCompute;
	Comparison.Gpu.Init(-1, Comparison.End);
	Comparison.Wall.Init(-1, Comparison.End);
	return FReply::Handled();
}

void FChiffonSettingEditor::StopComparison(const FString& Message, bool bRestoreStart)
{
	if (auto* Instance = Comparison.Instance.Get()) Instance->SetPreviewComparison(0, INDEX_NONE);
	Comparison.Step = INDEX_NONE;
	Comparison.Status = Message;
	if (bRestoreStart)
	{
		SwayTime = Comparison.SwayStart;
		if (PreviewAnimation == Comparison.Animation.Get() && PreviewComponent)
			if (auto* Single = PreviewComponent->GetSingleNodeInstance()) Single->SetPosition(Comparison.AnimationStart, false);
	}
	UpdatePreviewPlayback();
}

void FChiffonSettingEditor::AdvanceComparison()
{
	if (!Comparison.Active() || Comparison.LastTick == GFrameCounter) return;
	auto* Instance = GetPreviewDeformerInstance();
	auto Client = Viewport ? Viewport->GetClient() : nullptr;
	if (!bShowPerformance || View != EChiffonMaskView::Model || !Instance || Instance != Comparison.Instance.Get() ||
		!Client || !Client->Viewport || !Client->GetViewLocation().Equals(Comparison.Camera) ||
		!Client->GetViewRotation().Equals(Comparison.Rotation) || Comparison.ViewSize != Client->Viewport->GetSizeXY() ||
		Client->ViewFOV != Comparison.SavedFOV || Comparison.Animation.Get() != PreviewAnimation || bAnimationScrubbing ||
		Comparison.bPlaying != bAnimationPlaying || Comparison.bReference != bReferencePose || Comparison.PlaySpeed != AnimationSpeed ||
		Comparison.SwayAmount != SwayAmplitude || Comparison.SwaySpeed != SwayPeriod ||
		Comparison.RequestedMode != Deformer->SolverMode || Comparison.RequestedQueue != Deformer->AsyncCompute)
	{
		StopComparison(TEXT("Preview changed. Run comparison again."), false);
		return;
	}
	if (Comparison.LastTick != MAX_uint64 && Comparison.Step < Comparison.End) ++Comparison.Step;
	Comparison.LastTick = GFrameCounter;
	if (Comparison.Step == Comparison.End)
	{
		Instance->SetPreviewComparison(0, INDEX_NONE);
		if (Comparison.StartedAt == 0) Comparison.StartedAt = FPlatformTime::Seconds();
		if (Comparison.Summarize())
		{
			StopComparison(TEXT("Complete"));
			UE_LOG(LogTemp, Display, TEXT("CHIFFON_COMPARE solver=%s async=%d pairs=%d off=%.4f on=%.4f delta=%.4f p95=%.4f band=%.4f wallDelta=%.4f"),
				*Comparison.ActualMode.ToString(), Comparison.bActualAsync, Comparison.Delta.Num(), Comparison.OffMedian, Comparison.OnMedian, Comparison.Median, Comparison.P95, Comparison.Noise, Comparison.WallDelta);
		}
		else if (FPlatformTime::Seconds() - Comparison.StartedAt > 3)
			StopComparison(TEXT("Missing matched frames or recording unavailable. Run comparison again."));
		return;
	}
	const int32 Slot = Comparison.Step % Comparison.Count;
	const float T = Comparison.bPlaying ? Slot / 60.f : 0;
	if (auto* Single = PreviewComponent->GetSingleNodeInstance())
	{
		Single->SetPlaying(false);
		const float Length = GetAnimationLength();
		if (Length > 0 && !bReferencePose)
			Single->SetPosition(FMath::Fmod(Comparison.AnimationStart + T * AnimationSpeed + Length, Length), false);
	}
	SwayTime = Comparison.SwayStart + T;
	Instance->SetPreviewComparison(Comparison.Run, Comparison.Step);
}

void FChiffonSettingEditor::UpdatePerformanceHistory()
{
	const double Now = FPlatformTime::Seconds();
	const int32 Expired = PerformanceHistory.IndexOfByPredicate([Now](const auto& P){ return P.UpdatedAt >= Now - PerformanceHistorySeconds; });
	if (Expired == INDEX_NONE) PerformanceHistory.Reset();
	else if (Expired) PerformanceHistory.RemoveAt(0, Expired, EAllowShrinking::No);
	if (PerformanceHistory.IsEmpty() || PerformanceHistory.Last().Frame != GFrameCounter)
	{
		double Elapsed = -1;
		if (!PerformanceHistory.IsEmpty() && (PerformanceHistory.Last().Frame + 1 == GFrameCounter || Now - PerformanceHistory.Last().UpdatedAt < 1.0))
			Elapsed = 1000 * (Now - PerformanceHistory.Last().UpdatedAt);
		auto& P = PerformanceHistory.AddDefaulted_GetRef();
		P.Frame = GFrameCounter;
		P.FrameMs = Elapsed;
		P.UpdatedAt = Now;
		P.Ticket = MarkChiffonViewportFrame();
	}
	auto* Instance = GetPreviewDeformerInstance();
	if (Instance)
	{
		TArray<FChiffonPreviewFrame> Returned;
		Instance->TakePreviewFrames(Returned);
		for (const auto& Result : Returned)
		{
			const int32 Index = PerformanceHistory.FindLastByPredicate([&](const auto& V){ return V.Frame == Result.Frame; });
			if (Index != INDEX_NONE) static_cast<FChiffonPreviewFrame&>(PerformanceHistory[Index]) = Result;
		}
	}
	for (auto& P : PerformanceHistory)
	{
		if (P.Ticket && P.Ticket->Ready.load(std::memory_order_acquire))
		{
			uint64 Cycles;
			const auto Result = P.Ticket->Cursor.PopFrameCycles(Cycles);
			if (Result == FRHIGPUFrameTimeHistory::EResult::Ok) P.GpuMs = FPlatformTime::ToMilliseconds64(Cycles);
			if (Result != FRHIGPUFrameTimeHistory::EResult::Empty) P.Ticket.Reset();
		}
		const int32 S = P.ComparisonStep;
		if (!Comparison.Active() || P.ComparisonRun != Comparison.Run || !Comparison.Gpu.IsValidIndex(S) ||
			P.GpuMs < 0 || P.FrameMs < 0 || P.bReplayed != (S >= Comparison.Count)) continue;
		if (S >= 12 && S < Comparison.Count)
		{
			if (Comparison.ActualMode.IsNone()) { Comparison.ActualMode = P.Solver; Comparison.bActualAsync = P.bAsync; }
			if (Comparison.ActualMode != P.Solver || Comparison.bActualAsync != P.bAsync || P.Solver == FName(TEXT("Skin only")))
			{
				StopComparison(TEXT("Solver route changed. Run comparison again."));
				break;
			}
		}
		Comparison.Gpu[S] = P.GpuMs;
		Comparison.Wall[S] = P.FrameMs;
	}
}

double FChiffonSettingEditor::DrawPerformanceGraph(FCanvas& Canvas, double Y, const UFont* Font) const
{
	const auto Client = Viewport ? Viewport->GetClient() : nullptr;
	const double Width = Client && Client->Viewport ? FMath::Min(360.0, double(Client->Viewport->GetSizeXY().X) - 20.0) : 360.0;
	if (Width < 180.0) return 0.0;
	struct FSeries
	{
		const TCHAR* Label;
		FLinearColor Color;
		double FPerformancePoint::*Value;
	};
	const FSeries Series[] = {
		{TEXT("Frame"), FLinearColor(.35f,.95f,.55f), &FPerformancePoint::FrameMs},
		{TEXT("Whole GPU"), FLinearColor::White, &FPerformancePoint::GpuMs},
		{TEXT("Cloth GPU"), FLinearColor(.1f,.8f,1), &FPerformancePoint::ClothMs},
		{TEXT("Graphics wait"), FLinearColor(1,.78f,.25f), &FPerformancePoint::GraphicsWait},
		{TEXT("Compute wait"), FLinearColor(.8f,.53f,1), &FPerformancePoint::ComputeWait},
		{TEXT("CPU solver"), FLinearColor(.4f,.7f,1), &FPerformancePoint::CpuMs},
		{TEXT("Render wait"), FLinearColor(1,.43f,.46f), &FPerformancePoint::RenderWait},
	};
	const bool bHasCpu = PerformanceHistory.ContainsByPredicate([](const auto& P){ return P.CpuMs >= 0; });
	const int32 NumSeries = bShowWaits ? (bHasCpu ? 7 : 5) : 3;
	const int32 Columns = Width >= 338 ? 3 : Width >= 232 ? 2 : 1;
	const int32 Rows = FMath::DivideAndRoundUp(NumSeries, Columns);
	const double Left = 56, Right = Width, Top = Y + 6 + Rows * 17, Bottom = Top + 90;
	const double Height = Bottom - Y + 24;
	const FLinearColor AxisColor(0.55f, 0.6f, 0.65f), TargetColor(0.9f, 0.85f, 0.35f);
	Canvas.DrawTile(10.0, Y, Width, Height, 0, 0, 1, 1, FLinearColor(0.015f, 0.02f, 0.03f, 0.8f));
	auto Label = [&](double X, double AtY, const FText& Text, const FLinearColor& Color)
	{
		Canvas.DrawShadowedString(X, AtY, Text.ToString(), Font, Color);
	};
	auto Segment = [&](FVector2D A, FVector2D B, const FLinearColor& Color)
	{
		FCanvasLineItem Item(A, B);
		Item.SetColor(Color);
		Canvas.DrawItem(Item);
	};
	const double MaxMs = GraphRangeMs;
	for (int32 I = 0; I < NumSeries; ++I)
	{
		const auto& S = Series[I];
		Label(18 + (I % Columns) * ((Width - 16) / Columns), Y + 3 + (I / Columns) * 17, FText::FromString(S.Label), S.Color);
	}
	const double Now = FPlatformTime::Seconds();
	auto PlotY = [&](double Ms) { return Bottom - FMath::Clamp(Ms / MaxMs, 0.0, 1.0) * (Bottom - Top); };
	auto PlotX = [&](double Time) { return Right - FMath::Clamp((Now - Time) / PerformanceHistorySeconds, 0.0, 1.0) * (Right - Left); };
	Segment(FVector2D(Left, Top), FVector2D(Left, Bottom), AxisColor);
	Segment(FVector2D(Left, Bottom), FVector2D(Right, Bottom), AxisColor);
	Segment(FVector2D(Left, PlotY(1000./60)), FVector2D(Right, PlotY(1000./60)), TargetColor);
	Label(12.0, PlotY(1000./60)-6, FText::FromString(TEXT("16.67")), TargetColor);
	Segment(FVector2D(Left, PlotY(5.0)), FVector2D(Right, PlotY(5.0)), TargetColor);
	Label(14.0, Top - 6.0, FText::Format(LOCTEXT("GraphMs", "{0} ms"), FText::AsNumber(MaxMs)), AxisColor);
	Label(14.0, PlotY(5.0) - 6.0, LOCTEXT("GraphTarget", "5 ms"), TargetColor);
	Label(32.0, Bottom - 6.0, FText::AsNumber(0), AxisColor);
	Label(Left, Bottom + 5.0, LOCTEXT("GraphHistoryFive", "-5 s"), AxisColor);
	Label(Right - 26.0, Bottom + 5.0, LOCTEXT("GraphNow", "Now"), AxisColor);
	const FSeries* OverflowSeries = nullptr;
	double HighestMs = MaxMs;
	for (int32 Index = 0; Index < PerformanceHistory.Num(); ++Index)
	{
		const FPerformancePoint& Point = PerformanceHistory[Index];
		const double X = PlotX(Point.UpdatedAt);
		const FPerformancePoint* Prev = Index > 0 ? &PerformanceHistory[Index-1] : nullptr;
		for (int32 I = 0; I < NumSeries; ++I)
		{
			const auto& S = Series[I];
			if (Point.*S.Value < 0) continue;
			const double ValueY = PlotY(Point.*S.Value);
			if (Prev && Prev->Frame+1 == Point.Frame && (*Prev).*S.Value >= 0 && (I < 2 || (Prev->Solver == Point.Solver && Prev->bAsync == Point.bAsync)))
				Segment(FVector2D(PlotX(Prev->UpdatedAt), PlotY((*Prev).*S.Value)), FVector2D(X, ValueY), S.Color);
			if (Point.*S.Value > MaxMs)
			{
				Segment(FVector2D(X - 2, Top + 3), FVector2D(X, Top), S.Color);
				Segment(FVector2D(X, Top), FVector2D(X + 2, Top + 3), S.Color);
				if (Point.*S.Value > HighestMs)
				{
					HighestMs = Point.*S.Value;
					OverflowSeries = &S;
				}
			}
			else
			{
				Canvas.DrawTile(X - 1, ValueY - 1, 2, 2, 0, 0, 1, 1, S.Color);
			}
		}
	}
	if (OverflowSeries)
	{
		Label(Left + 28, Bottom + 5.0, FText::FromString(FString::Printf(TEXT("%s %.1f ms"), OverflowSeries->Label, HighestMs)), OverflowSeries->Color);
	}
	return Height + 4.0;
}

double FChiffonSettingEditor::DrawComparison(FCanvas& Canvas, double Y, const UFont* Font) const
{
	if (Comparison.Active() || Comparison.Delta.IsEmpty()) return 0;
	const double Right = FMath::Min(360., double(Canvas.GetRenderTarget()->GetSizeXY().X) - 10.);
	if (Right < 180) return 0;
	constexpr double Left = 52, HalfHeight = 25;
	const double Zero = Y + 56;
	const FLinearColor Ink(.25f,.9f,1), White = FLinearColor::White;
	Canvas.DrawTile(10,Y,Right,110,0,0,1,1,FLinearColor(.015f,.02f,.03f,.84f));
	Canvas.DrawShadowedString(16,Y+2,FString::Printf(TEXT("GPU delta   median %+.2f   P95 %+.2f ms"),Comparison.Median,Comparison.P95),Font,White);
	Canvas.DrawShadowedString(16,Y+16,FString::Printf(TEXT("OFF repeat band  +/− %.2f ms"),Comparison.Noise),Font,White);
	double Range = FMath::Max(.1, Comparison.Noise);
	for (double D : Comparison.Delta) Range = FMath::Max(Range, FMath::Abs(D));
	const double Band = Comparison.Noise / Range * HalfHeight;
	Canvas.DrawTile(Left,Zero-Band,Right-Left,FMath::Max(1.,2*Band),0,0,1,1,FLinearColor(.19f,.27f,.37f,.82f));
	Canvas.DrawTile(Left,Zero,Right-Left,1,0,0,1,1,FLinearColor(.6f,.65f,.7f));
	Canvas.DrawShadowedString(14,Zero-7,TEXT("0 ms"),Font,White);
	Canvas.DrawShadowedString(14,Zero-HalfHeight-6,FString::Printf(TEXT("+%.1f"),Range),Font,White);
	const TCHAR* Interpretation = Comparison.Median > Comparison.Noise ? TEXT("Median above OFF variation") :
		Comparison.P95 > Comparison.Noise ? TEXT("P95 above OFF variation") :
		Comparison.Median < -Comparison.Noise ? TEXT("Median below OFF variation") : TEXT("Within OFF variation (median and P95)");
	Canvas.DrawShadowedString(16,Y+90,Interpretation,Font,White);
	FVector2D Prev;
	for (int32 I = 0; I < Comparison.Delta.Num(); ++I)
	{
		const FVector2D V(Left+(Right-Left)*I/(Comparison.Delta.Num()-1), Zero-HalfHeight*Comparison.Delta[I]/Range);
		if (I) { FCanvasLineItem Line(Prev,V); Line.SetColor(Ink); Canvas.DrawItem(Line); }
		Prev = V;
	}
	return 115;
}

FText FChiffonSettingEditor::GetPerformanceText() const
{
	auto Time = [](double Ms){return Ms >= 0 ? FString::Printf(TEXT("%.2f ms"),Ms) : FString(TEXT("—"));};
	const auto* Instance = GetPreviewDeformerInstance();
	const bool bCloth = Instance && ClothPreview != EChiffonClothPreview::Off;
	FString Text;
	if (!PerformanceHistory.IsEmpty())
	{
		const auto& Last = PerformanceHistory.Last();
		const int32 Index = bCloth ? PerformanceHistory.FindLastByPredicate([&](const auto& P){ return P.GpuMs >= 0 && P.ClothMs >= 0 && Last.UpdatedAt-P.UpdatedAt <= 1; }) : INDEX_NONE;
		const int32 GPU = Index != INDEX_NONE ? Index : PerformanceHistory.FindLastByPredicate([&](const auto& P){ return P.GpuMs >= 0 && Last.UpdatedAt-P.UpdatedAt <= 1; });
		Text = Last.FrameMs > 0 ? FString::Printf(TEXT("%.1f FPS  |  Frame %.2f ms"),1000/Last.FrameMs,Last.FrameMs) : TEXT("Waiting for preview frames");
		Text += FString::Printf(TEXT("\nWhole GPU %s  |  Cloth GPU %s"), *Time(GPU >= 0 ? PerformanceHistory[GPU].GpuMs : -1),
			*Time(Index >= 0 ? PerformanceHistory[Index].ClothMs : -1));
	}
	if (!Text.IsEmpty()) Text += TEXT("\n");
	Text += bCloth ? Instance->GetExecutionStatus() : TEXT("No active cloth instance");
	if (Comparison.Active())
		Text += FString::Printf(TEXT("\nSolver ON/OFF 比較   %s   %d / %d"), Comparison.Step < Comparison.Count ? TEXT("ON") :
			Comparison.Step < Comparison.End ? TEXT("OFF replay") : TEXT("Collecting"), FMath::Min(Comparison.Step+1,Comparison.End),Comparison.End);
	else if (!Comparison.Delta.IsEmpty())
		Text += FString::Printf(TEXT("\nComparison: %s%s  |  OFF %.2f ms  |  ON %.2f ms\nViewport frame delta %+.2f ms"), *Comparison.ActualMode.ToString(), Comparison.bActualAsync ? TEXT(" (Async Compute)") : TEXT(""), Comparison.OffMedian, Comparison.OnMedian, Comparison.WallDelta);
	else if (!Comparison.Status.IsEmpty()) Text += TEXT("\n") + Comparison.Status;
	return FText::FromString(Text);
}

TArray<FName> FChiffonSettingEditor::GetPhysicsAssetBones() const
{
	TArray<FName> Bones;
	const UPhysicsAsset* Asset = GetEffectivePhysicsAsset();
	if (Asset && PreviewComponent) for (const USkeletalBodySetup* BodySetup : Asset->SkeletalBodySetups)
	{
		if (BodySetup && (!BodySetup->AggGeom.SphereElems.IsEmpty() || !BodySetup->AggGeom.SphylElems.IsEmpty())
			&& PreviewComponent->GetBoneIndex(BodySetup->BoneName) != INDEX_NONE) Bones.AddUnique(BodySetup->BoneName);
	}
	return Bones;
}

FReply FChiffonSettingEditor::SetBonesFromPhysicsAsset()
{
	const TArray<FName> Bones = GetPhysicsAssetBones();
	if (!Setting || Bones.IsEmpty() || Setting->CollisionBones == Bones) return FReply::Handled();
	const FScopedTransaction Transaction(LOCTEXT("SetPhysicsAssetBonesTransaction", "Set Chiffon Bones From Physics Asset"));
	Setting->Modify();
	FProperty* Property = FindFProperty<FProperty>(UChiffonSetting::StaticClass(), GET_MEMBER_NAME_CHECKED(UChiffonSetting, CollisionBones));
	Setting->PreEditChange(Property);
	Setting->CollisionBones = Bones;
	FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
	Setting->PostEditChangeProperty(Event);
	TabDetails[3]->ForceRefresh();
	RedrawPreview();
	return FReply::Handled();
}

void FChiffonSettingEditor::DrawCollisionShapes(FPrimitiveDrawInterface* PDI) const
{
	const UPhysicsAsset* Asset = GetEffectivePhysicsAsset();
	if (!Asset || !Setting || !PreviewComponent)
	{
		return;
	}
	const FLinearColor Color(0.2f, 0.9f, 1.0f);
	for (const USkeletalBodySetup* BodySetup : Asset->SkeletalBodySetups)
	{
		const int32 Bone = BodySetup ? PreviewComponent->GetBoneIndex(BodySetup->BoneName) : INDEX_NONE;
		if (Bone == INDEX_NONE || (!Setting->CollisionBones.IsEmpty() && !Setting->CollisionBones.Contains(BodySetup->BoneName)))
		{
			continue;
		}
		const FTransform BoneTransform = PreviewComponent->GetBoneTransform(Bone);
		for (const FKSphylElem& Capsule : BodySetup->AggGeom.SphylElems)
		{
			const FTransform Shape = Capsule.GetTransform() * BoneTransform;
			DrawWireCapsule(PDI, Shape.GetLocation(), Shape.GetUnitAxis(EAxis::X), Shape.GetUnitAxis(EAxis::Y), Shape.GetUnitAxis(EAxis::Z),
				Color, Capsule.Radius, Capsule.Length * 0.5f + Capsule.Radius, 16, SDPG_Foreground, 0.5f);
		}
		for (const FKSphereElem& Sphere : BodySetup->AggGeom.SphereElems)
		{
			DrawWireSphere(PDI, BoneTransform.TransformPosition(Sphere.Center), Color, Sphere.Radius, 16, SDPG_Foreground, 0.5f);
		}
	}
}

#undef LOCTEXT_NAMESPACE
