#include "ChiffonSettingEditor.h"

#include "AdvancedPreviewScene.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Animation/AnimationAsset.h"
#include "Animation/Skeleton.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "CanvasTypes.h"
#include "ChiffonCookCache.h"
#include "ChiffonDeformer.h"
#include "ChiffonDeformerInstance.h"
#include "ChiffonMaskPaintBuffer.h"
#include "ChiffonSetting.h"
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
#include "PrimitiveDrawingUtils.h"
#include "ProceduralMeshComponent.h"
#include "PropertyCustomizationHelpers.h"
#include "PropertyEditorModule.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "SEditorViewport.h"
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
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingEditor"

namespace
{
const FName ViewportTabId(TEXT("ChiffonSettingEditor_Viewport"));
const FName DetailsTabId(TEXT("ChiffonSettingEditor_Details"));
const FName MaskTabId(TEXT("ChiffonSettingEditor_Mask"));
const FName MotionTabId(TEXT("ChiffonSettingEditor_Motion"));
const FName PaintTabId(TEXT("ChiffonSettingEditor_Paint"));

float GetChannel(const FColor& Color, EChiffonColorChannel Channel)
{
	switch (Channel)
	{
	case EChiffonColorChannel::Red: return Color.R / 255.0f;
	case EChiffonColorChannel::Green: return Color.G / 255.0f;
	case EChiffonColorChannel::Blue: return Color.B / 255.0f;
	default: return Color.A / 255.0f;
	}
}

void SetChannel(FColor& Color, EChiffonColorChannel Channel, float Value)
{
	const uint8 Byte = uint8(FMath::RoundToInt(FMath::Clamp(Value, 0.0f, 1.0f) * 255.0f));
	switch (Channel)
	{
	case EChiffonColorChannel::Red: Color.R = Byte; break;
	case EChiffonColorChannel::Green: Color.G = Byte; break;
	case EChiffonColorChannel::Blue: Color.B = Byte; break;
	default: Color.A = Byte; break;
	}
}

FText ChannelName(EChiffonColorChannel Channel)
{
	return StaticEnum<EChiffonColorChannel>()->GetDisplayNameTextByValue(int64(Channel));
}

/** 0 = pinned (blue) ... 1 = free (red), through cyan, green and yellow. */
FLinearColor MaskColor(float Value)
{
	const float Hue = (1.0f - FMath::Clamp(Value, 0.0f, 1.0f)) * 240.0f;
	return FLinearColor(Hue, 0.85f, 1.0f).HSVToLinearRGB();
}

/** Writes the painted render-vertex colors of a LOD model into its mesh description (same matching as the engine mesh paint tool). */
void PropagateColorsToMeshDescription(USkeletalMesh& Mesh, int32 LODIndex)
{
	if (!Mesh.HasMeshDescription(LODIndex))
	{
		return;
	}
	FSkeletalMeshLODModel& Model = Mesh.GetImportedModel()->LODModels[LODIndex];
	TArray<FSoftSkinVertex> Vertices;
	Model.GetVertices(Vertices);
	auto Key = [](const FVector3f& A, const FVector3f& B, const FVector3f& C)
	{
		FSHA1 Hash;
		Hash.Update(reinterpret_cast<const uint8*>(&A), sizeof(FVector3f));
		Hash.Update(reinterpret_cast<const uint8*>(&B), sizeof(FVector3f));
		Hash.Update(reinterpret_cast<const uint8*>(&C), sizeof(FVector3f));
		Hash.Final();
		FSHAHash Result;
		Hash.GetHash(&Result.Hash[0]);
		return Result;
	};
	TMap<FSHAHash, FIntVector> Triangles;
	for (int32 Index = 0; Index + 2 < Model.IndexBuffer.Num(); Index += 3)
	{
		const FIntVector T(Model.IndexBuffer[Index], Model.IndexBuffer[Index + 1], Model.IndexBuffer[Index + 2]);
		Triangles.Add(Key(Vertices[T.X].Position, Vertices[T.Y].Position, Vertices[T.Z].Position), T);
	}
	FMeshDescription* Description = Mesh.GetMeshDescription(LODIndex);
	FStaticMeshAttributes Attributes(*Description);
	TVertexInstanceAttributesRef<FVector4f> Colors = Attributes.GetVertexInstanceColors();
	for (const FTriangleID Triangle : Description->Triangles().GetElementIDs())
	{
		const TArrayView<const FVertexID> Corners = Description->GetTriangleVertices(Triangle);
		const FIntVector* Match = Triangles.Find(Key(Description->GetVertexPosition(Corners[0]),
			Description->GetVertexPosition(Corners[1]), Description->GetVertexPosition(Corners[2])));
		if (!Match)
		{
			continue;
		}
		const TArrayView<const FVertexInstanceID> Instances = Description->GetTriangleVertexInstances(Triangle);
		for (int32 Corner = 0; Corner < 3; ++Corner)
		{
			Colors.Set(Instances[Corner], FVector4f(Vertices[(*Match)[Corner]].Color.ReinterpretAsLinear()));
		}
	}
	Mesh.CommitMeshDescription(LODIndex);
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

	virtual void MouseMove(FViewport* InViewport, int32 X, int32 Y) override
	{
		FEditorViewportClient::MouseMove(InViewport, X, Y);
		UpdateHover(X, Y);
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
		FEditorViewportClient::CapturedMouseMove(InViewport, X, Y);
	}

	virtual void MouseLeave(FViewport* InViewport) override
	{
		FEditorViewportClient::MouseLeave(InViewport);
		if (const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin())
		{
			Pinned->ClearHover();
		}
		Invalidate();
	}

private:
	void UpdateHover(int32 X, int32 Y)
	{
		const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin();
		if (!Pinned || !Viewport)
		{
			return;
		}
		// Same as GetCursorWorldLocationFromMousePos, but with the coordinates of the event (also valid while captured).
		FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(Viewport, GetScene(), EngineShowFlags).SetRealtimeUpdate(IsRealtime()));
		FSceneView* View = CalcSceneView(&ViewFamily);
		const FViewportCursorLocation Cursor(View, this, X, Y);
		Pinned->UpdateHover(Cursor.GetOrigin(), Cursor.GetDirection());
		// The brush circle and HUD follow the mouse even when the viewport is not realtime (Play In Editor).
		Invalidate();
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
	if (Paint)
	{
		Paint->OnUndoRedo.RemoveAll(this);
	}
}

void FChiffonSettingEditor::Init(EToolkitMode::Type Mode, const TSharedPtr<IToolkitHost>& InToolkitHost, UChiffonSetting* InSetting)
{
	Setting = InSetting;
	Paint = NewObject<UChiffonMaskPaintBuffer>(GetTransientPackage(), NAME_None, RF_Transactional);
	Paint->OnUndoRedo.AddRaw(this, &FChiffonSettingEditor::OnPaintUndoRedo);

	PreviewScene = MakeShared<FAdvancedPreviewScene>(FPreviewScene::ConstructionValues());
	PreviewComponent = NewObject<USkeletalMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	PreviewScene->AddComponent(PreviewComponent, FTransform::Identity);
	PreviewComponent->SetUpdateAnimationInEditor(true);
	CompareComponent = NewObject<USkeletalMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	PreviewScene->AddComponent(CompareComponent, FTransform::Identity);
	CompareComponent->SetUpdateAnimationInEditor(true);
	CompareComponent->SetVisibility(false);
	PreviewDeformer = NewObject<UChiffonDeformer>(GetTransientPackage(), NAME_None, RF_Transient);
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

	FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	FDetailsViewArgs DetailsArgs;
	DetailsArgs.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	DetailsArgs.bHideSelectionTip = true;
	DetailsView = PropertyModule.CreateDetailView(DetailsArgs);
	DetailsView->SetObject(Setting);

	const TWeakPtr<FChiffonSettingEditor> WeakThis = StaticCastSharedRef<FChiffonSettingEditor>(AsShared());
	Viewport = SNew(SChiffonSettingViewport, WeakThis, PreviewScene);

	ResolveTarget();
	LoadMesh();
	RefreshMask();
	PropertyChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddRaw(this, &FChiffonSettingEditor::OnObjectPropertyChanged);
	CheckCacheOnOpen();

	const TSharedRef<FTabManager::FLayout> Layout = FTabManager::NewLayout(TEXT("ChiffonSettingEditor_Layout_v2"))
		->AddArea(FTabManager::NewPrimaryArea()->SetOrientation(Orient_Horizontal)
			->Split(FTabManager::NewStack()->SetSizeCoefficient(0.62f)->SetHideTabWell(true)->AddTab(ViewportTabId, ETabState::OpenedTab))
			->Split(FTabManager::NewSplitter()->SetOrientation(Orient_Vertical)->SetSizeCoefficient(0.38f)
				->Split(FTabManager::NewStack()->SetSizeCoefficient(0.5f)->AddTab(MaskTabId, ETabState::OpenedTab)->AddTab(MotionTabId, ETabState::OpenedTab)
					->AddTab(PaintTabId, ETabState::OpenedTab)->SetForegroundTab(MaskTabId))
				->Split(FTabManager::NewStack()->SetSizeCoefficient(0.5f)->AddTab(DetailsTabId, ETabState::OpenedTab))));
	InitAssetEditor(Mode, InToolkitHost, TEXT("ChiffonSettingEditorApp"), Layout, true, true, Setting);
}

bool FChiffonSettingEditor::SavePreviewImage(const FString& Path, FString& OutInfo)
{
	const TSharedPtr<FChiffonSettingViewportClient> Client = Viewport ? Viewport->GetClient() : nullptr;
	FViewport* Target = Client ? Client->Viewport : nullptr;
	OutInfo = FString::Printf(TEXT("meshValid=%d previewValid=%d view=%d overlayVertices=%d overlayVisible=%d componentVisible=%d camera=%s status=%s"),
		bMeshValid, bPreviewValid, int32(View), OverlayColors.Num(), OverlayComponent && OverlayComponent->IsVisible(), PreviewComponent && PreviewComponent->IsVisible(),
		Client ? *Client->GetViewLocation().ToString() : TEXT("none"), *Status.ToString());
	OutInfo += TEXT(" cache=") + CacheStatus.ToString();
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
	View = NewView;
	RebuildOverlayColors();
}

FName FChiffonSettingEditor::GetToolkitFName() const
{
	return TEXT("ChiffonSettingEditor");
}

FText FChiffonSettingEditor::GetBaseToolkitName() const
{
	return LOCTEXT("ToolkitName", "Chiffon Setting Editor");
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
	WorkspaceMenuCategory = InTabManager->AddLocalWorkspaceMenuCategory(LOCTEXT("WorkspaceMenu", "Chiffon Setting"));
	FAssetEditorToolkit::RegisterTabSpawners(InTabManager);
	InTabManager->RegisterTabSpawner(ViewportTabId, FOnSpawnTab::CreateSP(this, &FChiffonSettingEditor::SpawnViewportTab))
		.SetDisplayName(LOCTEXT("ViewportTab", "Preview"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(MaskTabId, FOnSpawnTab::CreateSP(this, &FChiffonSettingEditor::SpawnMaskTab))
		.SetDisplayName(LOCTEXT("MaskTab", "Mask"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(MotionTabId, FOnSpawnTab::CreateSP(this, &FChiffonSettingEditor::SpawnMotionTab))
		.SetDisplayName(LOCTEXT("MotionTab", "Motion"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(PaintTabId, FOnSpawnTab::CreateSP(this, &FChiffonSettingEditor::SpawnPaintTab))
		.SetDisplayName(LOCTEXT("PaintTabLabel", "Paint"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(DetailsTabId, FOnSpawnTab::CreateSP(this, &FChiffonSettingEditor::SpawnDetailsTab))
		.SetDisplayName(LOCTEXT("DetailsTab", "Details"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef());
}

void FChiffonSettingEditor::UnregisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
	FAssetEditorToolkit::UnregisterTabSpawners(InTabManager);
	InTabManager->UnregisterTabSpawner(ViewportTabId);
	InTabManager->UnregisterTabSpawner(MaskTabId);
	InTabManager->UnregisterTabSpawner(MotionTabId);
	InTabManager->UnregisterTabSpawner(PaintTabId);
	InTabManager->UnregisterTabSpawner(DetailsTabId);
}

void FChiffonSettingEditor::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(Setting);
	Collector.AddReferencedObject(Mesh);
	Collector.AddReferencedObject(Cache);
	Collector.AddReferencedObject(PreviewComponent);
	Collector.AddReferencedObject(OverlayComponent);
	Collector.AddReferencedObject(OverlayMaterial);
	Collector.AddReferencedObject(Paint);
	Collector.AddReferencedObject(PreviewDeformer);
	Collector.AddReferencedObject(CompareComponent);
	Collector.AddReferencedObject(PreviewAnimation);
	Collector.AddReferencedObject(DeformerMesh);
}

TSharedRef<SDockTab> FChiffonSettingEditor::SpawnViewportTab(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab).Label(LOCTEXT("ViewportTab", "Preview"))[Viewport.ToSharedRef()];
}

TSharedRef<SDockTab> FChiffonSettingEditor::SpawnDetailsTab(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab).Label(LOCTEXT("DetailsTab", "Details"))[DetailsView.ToSharedRef()];
}

TSharedRef<SDockTab> FChiffonSettingEditor::SpawnMaskTab(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab).Label(LOCTEXT("MaskTab", "Mask"))[BuildMaskPanel()];
}

TSharedRef<SDockTab> FChiffonSettingEditor::SpawnMotionTab(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab).Label(LOCTEXT("MotionTab", "Motion"))[BuildMotionPanel()];
}

TSharedRef<SDockTab> FChiffonSettingEditor::SpawnPaintTab(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab).Label(LOCTEXT("PaintTabLabel", "Paint"))[BuildPaintPanel()];
}

void FChiffonSettingEditor::ResolveTarget()
{
	Mesh = Setting ? Setting->TargetMesh.Get() : nullptr;
	LOD = Setting ? FMath::Max(0, Setting->TargetLOD) : 0;
	Cache = nullptr;
	bAutoTarget = false;
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	TArray<FAssetData> Assets;
	Registry.GetAssetsByClass(UChiffonCookCache::StaticClass()->GetClassPathName(), Assets);
	UChiffonCookCache* Fallback = nullptr;
	for (const FAssetData& Asset : Assets)
	{
		UChiffonCookCache* Candidate = Cast<UChiffonCookCache>(Asset.GetAsset());
		if (!Candidate || !Candidate->Mesh)
		{
			continue;
		}
		const bool bUsesSetting = Candidate->BuiltSettings.Contains(Setting);
		if (Mesh)
		{
			if (Candidate->Mesh == Mesh && Candidate->LOD == LOD && (bUsesSetting || !Cache))
			{
				Cache = Candidate;
			}
		}
		else if (bUsesSetting && (!Fallback || Candidate->LOD < Fallback->LOD))
		{
			Fallback = Candidate;
		}
	}
	if (!Mesh && Fallback)
	{
		Cache = Fallback;
		Mesh = Fallback->Mesh;
		LOD = Fallback->LOD;
		bAutoTarget = true;
	}
	WeldTolerance = Cache ? Cache->WeldTolerance : 0.0f;
}

void FChiffonSettingEditor::LoadMesh()
{
	bMeshValid = false;
	bPreviewValid = false;
	bHasBody = false;
	bPaintDirty = false;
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
		Status = LOCTEXT("NoTarget", "Set Target Mesh (Target category) to preview and paint this setting.");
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
	TMap<FVector3f, int32> FirstAtPosition;
	WeldRoot.SetNum(NumVertices);
	WeldMembers.Reset();
	for (int32 Vertex = 0; Vertex < NumVertices; ++Vertex)
	{
		FVector3f Position = CookMesh.Vertices[Vertex].Position;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			if (Position[Axis] == 0.0f) Position[Axis] = 0.0f;
		}
		const int32* Root = FirstAtPosition.Find(Position);
		WeldRoot[Vertex] = Root ? *Root : Vertex;
		if (!Root)
		{
			FirstAtPosition.Add(Position, Vertex);
		}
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

	// Painted values start from the mesh's vertex colors; meshes without colors are treated as white (free).
	OriginalColors.SetNum(NumVertices);
	for (int32 Vertex = 0; Vertex < NumVertices; ++Vertex)
	{
		OriginalColors[Vertex] = CookMesh.bHasColors ? CookMesh.Vertices[Vertex].Color : FColor::White;
	}
	CookMesh.bHasColors = true;
	LoadPaintFromOriginal();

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

void FChiffonSettingEditor::LoadPaintFromOriginal()
{
	const int32 Layer = FindPaintLayer();
	PaintChannel = Layer != INDEX_NONE ? Setting->MaskLayers[Layer].Channel : EChiffonColorChannel::Red;
	Paint->Values.SetNum(OriginalColors.Num());
	for (int32 Vertex = 0; Vertex < OriginalColors.Num(); ++Vertex)
	{
		Paint->Values[Vertex] = GetChannel(OriginalColors[Vertex], PaintChannel);
	}
	bPaintDirty = false;
}

int32 FChiffonSettingEditor::FindPaintLayer() const
{
	if (!Setting)
	{
		return INDEX_NONE;
	}
	return Setting->MaskLayers.IndexOfByPredicate([](const FChiffonMaskLayer& Layer) { return Layer.Source == EChiffonMaskSource::VertexColor; });
}

void FChiffonSettingEditor::SyncPaintToCookMesh()
{
	if (!bMeshValid || Paint->Values.Num() != CookMesh.Vertices.Num())
	{
		return;
	}
	for (int32 Vertex = 0; Vertex < CookMesh.Vertices.Num(); ++Vertex)
	{
		FColor Color = OriginalColors[Vertex];
		SetChannel(Color, PaintChannel, Paint->Values[Vertex]);
		CookMesh.Vertices[Vertex].Color = Color;
	}
}

void FChiffonSettingEditor::RefreshMask()
{
	// The cache may have been rebuilt with other settings; keep the simulated preview in step.
	UpdateMotionPreview();
	if (bMeshValid)
	{
		SyncPaintToCookMesh();
		FString Error;
		bPreviewValid = FChiffonCooker::ComputePreview(CookMesh, bHasBody ? &Body : nullptr, Setting, WeldTolerance, Preview, Error);
		if (bPreviewValid)
		{
			int32 Selected = 0;
			for (const bool bSelected : Preview.Selected)
			{
				Selected += bSelected ? 1 : 0;
			}
			Status = FText::Format(LOCTEXT("Summary", "{0} of {1} vertices are simulated."), Selected, Preview.Selected.Num());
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
		case EChiffonMaskView::Painted:
			Color = MaskColor(Paint->Values[Vertex]) * (bSelected ? 1.0f : 0.45f);
			break;
		case EChiffonMaskView::Selection:
			Color = !bSelected ? Unsimulated : Preview.Unpinned[Vertex] ? FLinearColor(0.9f, 0.08f, 0.08f) : FLinearColor(1.0f, 0.55f, 0.1f);
			break;
		case EChiffonMaskView::SkinWeight:
			Color = bPreviewValid && Preview.SkinWeight[Vertex] >= 0.0f ? MaskColor(Preview.SkinWeight[Vertex]) : Unsimulated;
			break;
		default:
			break;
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
	return ClothPreview != EChiffonClothPreview::Off || PreviewAnimation != nullptr || SwayAmplitude > 0.0f;
}

void FChiffonSettingEditor::SetMotionPreview(EChiffonClothPreview NewMode, UAnimationAsset* NewAnimation, float NewSwayAmplitude, float NewAnimationSpeed)
{
	AnimationSpeed = FMath::Clamp(NewAnimationSpeed, 0.05f, 3.0f);
	ClothPreview = NewMode;
	if (NewMode != EChiffonClothPreview::SideBySide)
	{
		bClothInNormalView = NewMode == EChiffonClothPreview::Simulated;
	}
	PreviewAnimation = NewAnimation;
	SwayAmplitude = FMath::Max(0.0f, NewSwayAmplitude);
	bAnimationPlaying = true;
	UpdateMotionPreview();
	RestartSimulation();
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
	if (!PreviewComponent || !CompareComponent || !PreviewDeformer)
	{
		return;
	}
	if (!PreviewComponent->GetSkinnedAsset())
	{
		CompareComponent->SetVisibility(false);
		RedrawPreview();
		return;
	}

	// Animation: single-node playback of the chosen asset, or the reference pose.
	UAnimSingleNodeInstance* Single = PreviewComponent->GetSingleNodeInstance();
	if (!Single || Single->GetCurrentAsset() != PreviewAnimation)
	{
		PreviewComponent->PlayAnimation(PreviewAnimation, true);
		Single = PreviewComponent->GetSingleNodeInstance();
	}
	if (Single)
	{
		Single->SetPlaying(PreviewAnimation && bAnimationPlaying);
		Single->SetPlayRate(AnimationSpeed);
	}

	// Cloth: the deformer must run exactly the settings the cache was built with (their order is the group index).
	const bool bCanSimulate = Cache && Cache->Mesh == Mesh && Cache->LOD == LOD && !Cache->BuiltSettings.IsEmpty();
	const bool bSimulate = bCanSimulate && ClothPreview != EChiffonClothPreview::Off;
	if (bSimulate)
	{
		const bool bChanged = PreviewDeformer->Settings != Cache->BuiltSettings || PreviewDeformer->CookCaches.Num() != 1 || PreviewDeformer->CookCaches[0] != Cache;
		PreviewDeformer->Settings = Cache->BuiltSettings;
		PreviewDeformer->CookCaches = { Cache };
		if (bChanged || DeformerState != 1 || DeformerMesh != Mesh)
		{
			PreviewComponent->SetMeshDeformer(PreviewDeformer);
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
	bWasMotionPreview = IsMotionPreview();

	// Side by side: a plain copy following the same pose; simulated on the screen-right, plain on the screen-left.
	const bool bCompare = ClothPreview == EChiffonClothPreview::SideBySide;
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
	const FVector Sway = SwayAmplitude > 0.0f
		? SwayAxis * (SwayAmplitude * FMath::Sin(UE_TWO_PI * SwayTime / FMath::Max(SwayPeriod, 0.1f)))
		: FVector::ZeroVector;
	PreviewComponent->SetWorldLocation(Sway + CompareOffset);
	CompareComponent->SetWorldLocation(Sway - CompareOffset);
}

void FChiffonSettingEditor::TickPreview(float DeltaSeconds)
{
	if (RebuildDueTime > 0.0 && FPlatformTime::Seconds() >= RebuildDueTime && !bStroking && !bStrengthSliding && !(GEditor && GEditor->IsTransactionActive()))
	{
		RebuildPreviewCache();
	}
	if (IsMotionPreview() != bWasMotionPreview)
	{
		// Sway was turned on or off from its spin box: switch between the mask overlay and the posed model.
		UpdateMotionPreview();
	}
	if (bAnimationPlaying && SwayAmplitude > 0.0f)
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

void FChiffonSettingEditor::RestartSimulation()
{
	SwayTime = 0.0;
	if (UAnimSingleNodeInstance* Single = PreviewComponent ? PreviewComponent->GetSingleNodeInstance() : nullptr)
	{
		Single->SetPosition(0.0f, false);
	}
	PlaceComponents();
	if (PreviewComponent && DeformerState == 1)
	{
		// A new deformer instance starts again from the skinned pose.
		PreviewComponent->SetMeshDeformer(PreviewDeformer);
	}
	RedrawPreview();
}

FReply FChiffonSettingEditor::TogglePlay()
{
	bAnimationPlaying = !bAnimationPlaying;
	UpdateMotionPreview();
	return FReply::Handled();
}

FReply FChiffonSettingEditor::RestartMotion()
{
	RestartSimulation();
	return FReply::Handled();
}

FText FChiffonSettingEditor::GetMotionText() const
{
	if (!Mesh)
	{
		return FText::GetEmpty();
	}
	if (ClothPreview != EChiffonClothPreview::Off && (!Cache || Cache->BuiltSettings.IsEmpty()))
	{
		return LOCTEXT("MotionNoCache", "Cannot simulate: no cook cache is built for this mesh and LOD. Rebuild a cache that uses this setting.");
	}
	TArray<FText> Lines;
	if (ClothPreview != EChiffonClothPreview::Off && Cache)
	{
		if (!Cache->BuiltSettings.Contains(Setting))
		{
			Lines.Add(FText::Format(LOCTEXT("MotionNotInCache", "{0} does not include this setting yet. Rebuild it to see this setting move."), FText::FromString(Cache->GetName())));
		}
		TArray<FString> Others;
		for (const UChiffonSetting* Other : Cache->BuiltSettings)
		{
			if (Other && Other != Setting)
			{
				Others.Add(Other->GetName());
			}
		}
		if (!Others.IsEmpty())
		{
			Lines.Add(FText::Format(LOCTEXT("MotionOthers", "Also simulated (same cache): {0}"), FText::FromString(FString::Join(Others, TEXT(", ")))));
		}
		Lines.Add(LOCTEXT("MotionLive", "Motion and collision values apply immediately. Selection and mask changes rebuild the cook cache automatically."));
	}
	if (IsMotionPreview())
	{
		Lines.Add(LOCTEXT("MotionMaskHidden", "Mask colors and painting are shown only in the reference pose."));
	}
	return FText::Join(FText::FromString(TEXT("\n")), Lines);
}

void FChiffonSettingEditor::DrawHud(FCanvas& Canvas) const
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
	if (bPreviewValid && Preview.Selected.IsValidIndex(HoverVertex))
	{
		FNumberFormattingOptions Format;
		Format.MinimumFractionalDigits = 2;
		Format.MaximumFractionalDigits = 2;
		const float Weight = Preview.SkinWeight[HoverVertex];
		Line(FText::Format(LOCTEXT("HoverVertex", "Vertex {0}: {1}"), HoverVertex,
			Preview.Selected[HoverVertex] ? LOCTEXT("Simulated", "simulated") : LOCTEXT("NotSimulated", "not simulated")));
		Line(FText::Format(LOCTEXT("HoverMask", "Final {0}   Preset {1}   Painted {2}"),
			FText::AsNumber(Preview.Final[HoverVertex], &Format), FText::AsNumber(Preview.Preset[HoverVertex], &Format),
			FText::AsNumber(Paint->Values.IsValidIndex(HoverVertex) ? Paint->Values[HoverVertex] : 1.0f, &Format)));
		if (Weight >= 0.0f)
		{
			Line(FText::Format(LOCTEXT("HoverWeight", "Skin weight {0} ({1})"), FText::AsNumber(Weight, &Format), FText::FromString(Preview.SkinWeightBones)));
		}
	}
	if (ClothPreview == EChiffonClothPreview::SideBySide)
	{
		Line(LOCTEXT("HudSideBySide", "Left: normal skinning   Right: simulated"));
	}
	if (IsPaintEnabled())
	{
		Line(LOCTEXT("PaintHelp", "Left drag: paint   Shift: opposite value   [ ]: brush size   Alt + drag / right drag: camera"));
	}
}

void FChiffonSettingEditor::UpdateHover(const FVector& Origin, const FVector& Direction)
{
	bHover = false;
	HoverVertex = INDEX_NONE;
	if (!bMeshValid)
	{
		return;
	}
	double Best = TNumericLimits<double>::Max();
	int32 BestTriangle = INDEX_NONE;
	const FVector3d RayOrigin(Origin), RayDirection(Direction);
	for (int32 Index = 0; Index < CookMesh.Triangles.Num(); ++Index)
	{
		const FIntVector& Triangle = CookMesh.Triangles[Index];
		const FVector3d A(CookMesh.Vertices[Triangle.X].Position), B(CookMesh.Vertices[Triangle.Y].Position), C(CookMesh.Vertices[Triangle.Z].Position);
		// Moller-Trumbore, two-sided.
		const FVector3d E1 = B - A, E2 = C - A;
		const FVector3d P = FVector3d::CrossProduct(RayDirection, E2);
		const double Det = FVector3d::DotProduct(E1, P);
		if (FMath::Abs(Det) < 1.e-12)
		{
			continue;
		}
		const double InvDet = 1.0 / Det;
		const FVector3d S = RayOrigin - A;
		const double U = FVector3d::DotProduct(S, P) * InvDet;
		if (U < 0.0 || U > 1.0)
		{
			continue;
		}
		const FVector3d Q = FVector3d::CrossProduct(S, E1);
		const double V = FVector3d::DotProduct(RayDirection, Q) * InvDet;
		if (V < 0.0 || U + V > 1.0)
		{
			continue;
		}
		const double T = FVector3d::DotProduct(E2, Q) * InvDet;
		if (T > 0.0 && T < Best)
		{
			Best = T;
			BestTriangle = Index;
		}
	}
	if (BestTriangle == INDEX_NONE)
	{
		return;
	}
	const FIntVector& Triangle = CookMesh.Triangles[BestTriangle];
	HoverPoint = Origin + Direction * Best;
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
}

bool FChiffonSettingEditor::IsPaintEnabled() const
{
	return bPaintMode && bMeshValid && !IsMotionPreview() && FindPaintLayer() != INDEX_NONE;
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
	Paint->Modify();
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
	bPaintDirty = true;
	RefreshMask();
}

void FChiffonSettingEditor::ApplyDab(const FVector3f& Center)
{
	TArray<float>& Values = Paint->Values;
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
	if (!Setting)
	{
		return;
	}
	if (Object == Setting)
	{
		// Only cook inputs are baked into the cook cache; the other motion and collision values are read live.
		const FProperty* Member = Event.MemberProperty;
		if (!Member || FChiffonCooker::IsCookInput(Member))
		{
			ScheduleCacheRebuild();
		}
		const FName Name = Event.GetMemberPropertyName();
		const bool bTargetChanged = Name == GET_MEMBER_NAME_CHECKED(UChiffonSetting, TargetMesh) || Name == GET_MEMBER_NAME_CHECKED(UChiffonSetting, TargetLOD)
			|| Name == NAME_None;
		if (bTargetChanged && (Setting->TargetMesh != (bAutoTarget ? nullptr : Mesh.Get()) || Setting->TargetLOD != (bAutoTarget ? Setting->TargetLOD : LOD)))
		{
			ResolveTarget();
			LoadMesh();
		}
		const int32 Layer = FindPaintLayer();
		const EChiffonColorChannel Channel = Layer != INDEX_NONE ? Setting->MaskLayers[Layer].Channel : EChiffonColorChannel::Red;
		if (bMeshValid && Channel != PaintChannel)
		{
			if (bPaintDirty)
			{
				// Keep unapplied strokes; they move to the new channel.
				PaintChannel = Channel;
			}
			else
			{
				LoadPaintFromOriginal();
			}
		}
		RefreshMask();
	}
	else if (Mesh && Object == Mesh && !bApplying)
	{
		LoadMesh();
		RefreshMask();
	}
}

void FChiffonSettingEditor::OnPaintUndoRedo()
{
	bPaintDirty = true;
	RefreshMask();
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
	if (DetailsView)
	{
		DetailsView->ForceRefresh();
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
	const int32 Layer = FindPaintLayer();
	if (!bMeshValid || Layer == INDEX_NONE)
	{
		return false;
	}
	EChiffonMaskBlend Blend = Setting->MaskLayers[Layer].Blend;
	if (!bAlways && Blend != EChiffonMaskBlend::Override)
	{
		return false;
	}
	Paint->Modify();
	if (Blend == EChiffonMaskBlend::Override)
	{
		// A Replace layer hides every preset change; Multiply by 1 has no effect and follows the presets.
		Setting->Modify();
		Setting->MaskLayers[Layer].Blend = EChiffonMaskBlend::Multiply;
		Blend = EChiffonMaskBlend::Multiply;
	}
	const float Neutral = Blend == EChiffonMaskBlend::Maximum ? 0.0f : 1.0f;
	for (float& Value : Paint->Values)
	{
		Value = Neutral;
	}
	bPaintDirty = true;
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
	Paint->Modify();
	// Copy the preset result first: changing the layers below recomputes Preview.
	const TArray<float> PresetValues = Preview.Preset;
	const TArray<bool> Selected = Preview.Selected;
	int32 Layer = FindPaintLayer();
	if (Layer == INDEX_NONE)
	{
		FChiffonMaskLayer NewLayer;
		NewLayer.Source = EChiffonMaskSource::VertexColor;
		NewLayer.Channel = EChiffonColorChannel::Red;
		Layer = Setting->MaskLayers.Add(NewLayer);
	}
	// Replace, so the painted copy is the result instead of being applied on top of the presets a second time.
	Setting->MaskLayers[Layer].Blend = EChiffonMaskBlend::Override;
	Setting->MaskLayers[Layer].Strength = 1.0f;
	Setting->MaskLayers[Layer].bInvert = false;
	for (int32 Vertex = 0; Vertex < Paint->Values.Num() && Vertex < PresetValues.Num(); ++Vertex)
	{
		if (Selected[Vertex])
		{
			Paint->Values[Vertex] = PresetValues[Vertex];
		}
	}
	// Dirty before notifying, so the channel check keeps these values instead of reloading the mesh colors.
	bPaintDirty = true;
	PaintChannel = Setting->MaskLayers[Layer].Channel;
	NotifySettingEdited();
	return FReply::Handled();
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildPresetRow(EChiffonMaskSource Source, const FText& Label, const FText& ToolTip)
{
	auto HasLayer = [this, Source]() { return FindLayer(Source) != INDEX_NONE; };
	return SNew(SHorizontalBox).ToolTipText(ToolTip)
		+ SHorizontalBox::Slot().FillWidth(0.42f).VAlign(VAlign_Center)
		[
			SNew(SCheckBox)
			.IsChecked_Lambda([HasLayer]() { return HasLayer() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this, Source](ECheckBoxState State) { SetPresetLayer(Source, State == ECheckBoxState::Checked); })
			[SNew(STextBlock).Text(Label)]
		]
		+ SHorizontalBox::Slot().FillWidth(0.33f).Padding(4, 0)
		[
			SNew(SEnumComboBox, StaticEnum<EChiffonMaskBlend>())
			.IsEnabled_Lambda(HasLayer)
			.CurrentValue_Lambda([this, Source]()
			{
				const int32 Index = FindLayer(Source);
				return Index != INDEX_NONE ? int32(Setting->MaskLayers[Index].Blend) : int32(EChiffonMaskBlend::Multiply);
			})
			.OnEnumSelectionChanged_Lambda([this, Source](int32 Value, ESelectInfo::Type)
			{
				const int32 Index = FindLayer(Source);
				if (Index == INDEX_NONE || int32(Setting->MaskLayers[Index].Blend) == Value)
				{
					return;
				}
				const FScopedTransaction Transaction(LOCTEXT("SetPresetBlend", "Change Chiffon Mask Combine"));
				Setting->Modify();
				Setting->MaskLayers[Index].Blend = EChiffonMaskBlend(Value);
				NotifySettingEdited();
			})
		]
		+ SHorizontalBox::Slot().FillWidth(0.25f)
		[
			SNew(SSpinBox<float>).MinValue(0.0f).MaxValue(1.0f).Delta(0.01f)
			.ToolTipText(LOCTEXT("PresetStrengthTip", "Strength of this layer. 0 = no effect, 1 = full effect."))
			.IsEnabled_Lambda(HasLayer)
			.Value_Lambda([this, Source]()
			{
				const int32 Index = FindLayer(Source);
				return Index != INDEX_NONE ? Setting->MaskLayers[Index].Strength : 0.0f;
			})
			.OnBeginSliderMovement_Lambda([this]()
			{
				bStrengthSliding = true;
				GEditor->BeginTransaction(LOCTEXT("SetPresetStrength", "Change Chiffon Mask Strength"));
				Setting->Modify();
			})
			.OnValueChanged_Lambda([this, Source](float Value)
			{
				const int32 Index = FindLayer(Source);
				if (bStrengthSliding && Index != INDEX_NONE)
				{
					Setting->MaskLayers[Index].Strength = Value;
				}
			})
			.OnEndSliderMovement_Lambda([this, Source](float Value)
			{
				const int32 Index = FindLayer(Source);
				if (Index != INDEX_NONE)
				{
					Setting->MaskLayers[Index].Strength = Value;
				}
				bStrengthSliding = false;
				NotifySettingEdited();
				GEditor->EndTransaction();
			})
			.OnValueCommitted_Lambda([this, Source](float Value, ETextCommit::Type)
			{
				const int32 Index = FindLayer(Source);
				if (bStrengthSliding || Index == INDEX_NONE || Setting->MaskLayers[Index].Strength == Value)
				{
					return;
				}
				const FScopedTransaction Transaction(LOCTEXT("SetPresetStrength", "Change Chiffon Mask Strength"));
				Setting->Modify();
				Setting->MaskLayers[Index].Strength = Value;
				NotifySettingEdited();
			})
		];
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildRangeRow(EChiffonMaskSource Source)
{
	const bool bWeight = Source == EChiffonMaskSource::SkinWeight;
	auto Field = [this, Source, bWeight](bool bMax) -> float*
	{
		const int32 Index = FindLayer(Source);
		if (Index == INDEX_NONE) return nullptr;
		FChiffonMaskLayer& Layer = Setting->MaskLayers[Index];
		return bWeight ? (bMax ? &Layer.WeightMax : &Layer.WeightMin) : (bMax ? &Layer.RangeMax : &Layer.RangeMin);
	};
	auto Spin = [this, Field, bWeight](bool bMax)
	{
		return SNew(SSpinBox<float>)
			.MinValue(bWeight ? 0.0f : TOptional<float>()).MaxValue(bWeight ? 1.0f : TOptional<float>())
			.MinSliderValue(bWeight ? 0.0f : -200.0f).MaxSliderValue(bWeight ? 1.0f : 200.0f).Delta(bWeight ? 0.01f : 0.1f)
			.Value_Lambda([Field, bMax]() { const float* Value = Field(bMax); return Value ? *Value : 0.0f; })
			.OnBeginSliderMovement_Lambda([this]()
			{
				bStrengthSliding = true;
				GEditor->BeginTransaction(LOCTEXT("SetPresetRange", "Change Chiffon Mask Range"));
				Setting->Modify();
			})
			.OnValueChanged_Lambda([this, Field, bMax](float NewValue)
			{
				if (float* Value = bStrengthSliding ? Field(bMax) : nullptr) *Value = NewValue;
			})
			.OnEndSliderMovement_Lambda([this, Field, bMax](float NewValue)
			{
				if (float* Value = Field(bMax)) *Value = NewValue;
				bStrengthSliding = false;
				NotifySettingEdited();
				GEditor->EndTransaction();
			})
			.OnValueCommitted_Lambda([this, Field, bMax](float NewValue, ETextCommit::Type)
			{
				float* Value = Field(bMax);
				if (bStrengthSliding || !Value || *Value == NewValue) return;
				const FScopedTransaction Transaction(LOCTEXT("SetPresetRange", "Change Chiffon Mask Range"));
				Setting->Modify();
				*Field(bMax) = NewValue;
				NotifySettingEdited();
			});
	};
	const FText PinnedLabel = bWeight ? LOCTEXT("RangePinnedWeight", "Pinned at weight") : LOCTEXT("RangePinned", "Pinned at (cm)");
	const FText FreeLabel = bWeight ? LOCTEXT("RangeFreeWeight", "Free at weight") : LOCTEXT("RangeFree", "Free at (cm)");
	return SNew(SHorizontalBox)
		.Visibility_Lambda([this, Source]() { return FindLayer(Source) != INDEX_NONE ? EVisibility::Visible : EVisibility::Collapsed; })
		.ToolTipText(LOCTEXT("RangeTip", "The measured value at Pinned At maps to 0 (pinned) and at Free At to 1 (free); values in between blend linearly."))
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(20, 0, 4, 0)[SNew(STextBlock).Text(PinnedLabel).ColorAndOpacity(FSlateColor::UseSubduedForeground())]
		+ SHorizontalBox::Slot().FillWidth(0.5f)[Spin(false)]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0, 4, 0)[SNew(STextBlock).Text(FreeLabel).ColorAndOpacity(FSlateColor::UseSubduedForeground())]
		+ SHorizontalBox::Slot().FillWidth(0.5f)[Spin(true)];
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildPieceRootRow()
{
	return SNew(SHorizontalBox)
		.Visibility_Lambda([this]() { return FindLayer(EChiffonMaskSource::PieceRoot) != INDEX_NONE ? EVisibility::Visible : EVisibility::Collapsed; })
		.ToolTipText(LOCTEXT("PieceRootModeTip", "How the root of each piece is found. Root Bone works for pieces that rise from their root, such as the loops of a ribbon."))
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(20, 0, 4, 0)
		[
			SNew(STextBlock).Text(LOCTEXT("PieceRootMode", "Root")).ColorAndOpacity(FSlateColor::UseSubduedForeground())
		]
		+ SHorizontalBox::Slot().FillWidth(1.0f)
		[
			SNew(SEnumComboBox, StaticEnum<EChiffonPieceRoot>())
			.CurrentValue_Lambda([this]()
			{
				const int32 Index = FindLayer(EChiffonMaskSource::PieceRoot);
				return Index != INDEX_NONE ? int32(Setting->MaskLayers[Index].PieceRoot) : int32(EChiffonPieceRoot::RootBone);
			})
			.OnEnumSelectionChanged_Lambda([this](int32 Value, ESelectInfo::Type)
			{
				const int32 Index = FindLayer(EChiffonMaskSource::PieceRoot);
				if (Index == INDEX_NONE || int32(Setting->MaskLayers[Index].PieceRoot) == Value)
				{
					return;
				}
				const FScopedTransaction Transaction(LOCTEXT("SetPieceRoot", "Change Chiffon Piece Root"));
				Setting->Modify();
				Setting->MaskLayers[Index].PieceRoot = EChiffonPieceRoot(Value);
				NotifySettingEdited();
			})
		];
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

UChiffonDeformer* FChiffonSettingEditor::FindBuildDeformer() const
{
	if (!Cache || !Setting)
	{
		return nullptr;
	}
	// Prefer a deformer asset that uses both this setting and this cache: its setting list is what the game runs.
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	TArray<FAssetData> Assets;
	Registry.GetAssetsByClass(UChiffonDeformer::StaticClass()->GetClassPathName(), Assets);
	for (const FAssetData& Asset : Assets)
	{
		UChiffonDeformer* Deformer = Cast<UChiffonDeformer>(Asset.GetAsset());
		if (Deformer && Deformer->Settings.Contains(Setting) && Deformer->CookCaches.Contains(Cache))
		{
			return Deformer;
		}
	}
	// Otherwise rebuild with the settings the cache already has, if they include this one.
	if (PreviewDeformer && Cache->BuiltSettings.Contains(Setting))
	{
		PreviewDeformer->Settings = Cache->BuiltSettings;
		PreviewDeformer->CookCaches = { Cache };
		return PreviewDeformer;
	}
	return nullptr;
}

void FChiffonSettingEditor::ScheduleCacheRebuild()
{
	if (!bAutoRebuild || !Cache)
	{
		return;
	}
	RebuildDueTime = FPlatformTime::Seconds() + 0.75;
	CacheStatus = LOCTEXT("CacheRebuildSoon", "The mask changed. The cook cache will be rebuilt in a moment.");
}

void FChiffonSettingEditor::RebuildPreviewCache()
{
	RebuildDueTime = 0.0;
	if (!Cache)
	{
		CacheStatus = FText::GetEmpty();
		return;
	}
	UChiffonDeformer* Deformer = FindBuildDeformer();
	if (!Deformer)
	{
		CacheStatus = FText::Format(LOCTEXT("CacheNoDeformer", "Cannot rebuild {0}: no deformer uses both this setting and this cache. Add the setting to a deformer that lists the cache."),
			FText::FromString(Cache->GetName()));
		return;
	}
	const double Start = FPlatformTime::Seconds();
	FString Error;
	if (!UChiffonCookLibrary::BuildCache(Deformer, Cache, Error))
	{
		CacheStatus = FText::Format(LOCTEXT("CacheRebuildFailed", "Rebuilding {0} failed: {1}"), FText::FromString(Cache->GetName()), FText::FromString(Error));
		return;
	}
	const int32 Milliseconds = FMath::RoundToInt((FPlatformTime::Seconds() - Start) * 1000.0);
	CacheStatus = FText::Format(LOCTEXT("CacheRebuilt", "Rebuilt {0} ({1} ms). Save it to keep the change."), FText::FromString(Cache->GetName()), Milliseconds);
	if (bPaintDirty)
	{
		CacheStatus = FText::Format(LOCTEXT("CacheRebuiltPaint", "{0} Unapplied painting is not in the cache yet; Apply writes it."), CacheStatus);
	}
	// The simulation reads the cache when its deformer instance is created: create a new one.
	UpdateMotionPreview();
	if (PreviewComponent && DeformerState == 1)
	{
		PreviewComponent->SetMeshDeformer(PreviewDeformer);
	}
	// Characters in the level that use this cache pick up the new data when re-registered.
	TArray<USkinnedMeshComponent*> Components;
	for (TObjectIterator<USkinnedMeshComponent> It; It; ++It)
	{
		if (!It->IsRegistered() || *It == PreviewComponent || *It == CompareComponent)
		{
			continue;
		}
		for (UMeshDeformerInstance* Instance : It->GetMeshDeformerInstances().DeformerInstances)
		{
			const UChiffonDeformerInstance* ChiffonInstance = Cast<UChiffonDeformerInstance>(Instance);
			const UChiffonDeformer* Source = ChiffonInstance ? ChiffonInstance->GetSourceDeformer() : nullptr;
			if (Source && Source->CookCaches.Contains(Cache))
			{
				Components.Add(*It);
				break;
			}
		}
	}
	for (USkinnedMeshComponent* Component : Components)
	{
		Component->ReregisterComponent();
	}
	RedrawPreview();
}

void FChiffonSettingEditor::CheckCacheOnOpen()
{
	UChiffonDeformer* Deformer = FindBuildDeformer();
	FString Error;
	if (Cache && Deformer && !UChiffonCookLibrary::IsCacheCurrent(Deformer, Cache, Error))
	{
		if (bAutoRebuild)
		{
			RebuildPreviewCache();
		}
		else
		{
			CacheStatus = FText::Format(LOCTEXT("CacheStale", "{0} is out of date: {1}"), FText::FromString(Cache->GetName()), FText::FromString(Error));
		}
	}
}

FReply FChiffonSettingEditor::RebuildCacheNow()
{
	RebuildPreviewCache();
	return FReply::Handled();
}

FReply FChiffonSettingEditor::AddPaintLayer()
{
	if (!Setting || FindPaintLayer() != INDEX_NONE)
	{
		return FReply::Handled();
	}
	const FScopedTransaction Transaction(LOCTEXT("AddPaintLayer", "Add Painted Value Layer"));
	Setting->Modify();
	FChiffonMaskLayer Layer;
	Layer.Source = EChiffonMaskSource::VertexColor;
	Layer.Blend = EChiffonMaskBlend::Multiply;
	Layer.Strength = 1.0f;
	Layer.Channel = EChiffonColorChannel::Red;
	Setting->MaskLayers.Add(Layer);
	Setting->PostEditChange();
	if (DetailsView)
	{
		DetailsView->ForceRefresh();
	}
	return FReply::Handled();
}

FReply FChiffonSettingEditor::FillPaint()
{
	if (!bMeshValid)
	{
		return FReply::Handled();
	}
	const FScopedTransaction Transaction(LOCTEXT("FillPaint", "Fill Chiffon Mask"));
	Paint->Modify();
	for (float& Value : Paint->Values)
	{
		Value = BrushValue;
	}
	bPaintDirty = true;
	RefreshMask();
	return FReply::Handled();
}

FReply FChiffonSettingEditor::RevertPaint()
{
	if (!bMeshValid)
	{
		return FReply::Handled();
	}
	const FScopedTransaction Transaction(LOCTEXT("RevertPaint", "Revert Chiffon Mask"));
	Paint->Modify();
	LoadPaintFromOriginal();
	RefreshMask();
	return FReply::Handled();
}

FReply FChiffonSettingEditor::ApplyPaintToMesh()
{
	if (!bMeshValid || !Mesh || FindPaintLayer() == INDEX_NONE)
	{
		return FReply::Handled();
	}
	const FText Question = FText::Format(LOCTEXT("ApplyConfirm",
		"Write the painted values into the {0} channel of the vertex colors of {1} (LOD {2})?\n\nThis modifies the skeletal mesh asset. Save it afterwards to keep the change."),
		ChannelName(PaintChannel), FText::FromString(Mesh->GetName()), LOD);
	if (FMessageDialog::Open(EAppMsgType::OkCancel, Question) != EAppReturnType::Ok)
	{
		return FReply::Handled();
	}
	FSkeletalMeshRenderData* RenderData = Mesh->GetResourceForRendering();
	FSkeletalMeshModel* Imported = Mesh->GetImportedModel();
	if (!RenderData || !RenderData->LODRenderData.IsValidIndex(LOD) || !Imported || !Imported->LODModels.IsValidIndex(LOD)
		|| RenderData->LODRenderData[LOD].GetNumVertices() != uint32(Paint->Values.Num()))
	{
		Status = LOCTEXT("ApplyMismatch", "The mesh changed since the preview was loaded. Reopen the editor and paint again.");
		return FReply::Handled();
	}
	TGuardValue<bool> Guard(bApplying, true);
	const FScopedTransaction Transaction(LOCTEXT("ApplyPaint", "Apply Chiffon Mask To Mesh"));
	// Same sequence as the engine mesh paint tool (MeshPaintSkeletalMeshAdapter PreEdit/SetVertexColor/PostEdit).
	FlushRenderingCommands();
	Mesh->SetFlags(RF_Transactional);
	Mesh->Modify();
	Mesh->SetHasVertexColors(true);
	Mesh->SetVertexColorGuid(FGuid::NewGuid());
	Mesh->ReleaseResources();
	Mesh->ReleaseResourcesFence.Wait();
	FSkeletalMeshLODRenderData& LODData = RenderData->LODRenderData[LOD];
	FColorVertexBuffer& ColorBuffer = LODData.StaticVertexBuffers.ColorVertexBuffer;
	if (ColorBuffer.GetNumVertices() == 0)
	{
		ColorBuffer.InitFromSingleColor(FColor::White, LODData.GetNumVertices());
	}
	FSkeletalMeshLODModel& Model = Imported->LODModels[LOD];
	for (int32 Vertex = 0; Vertex < Paint->Values.Num(); ++Vertex)
	{
		FColor Color = ColorBuffer.VertexColor(Vertex);
		SetChannel(Color, PaintChannel, Paint->Values[Vertex]);
		ColorBuffer.VertexColor(Vertex) = Color;
		int32 Section = INDEX_NONE, SectionVertex = INDEX_NONE;
		Model.GetSectionFromVertexIndex(Vertex, Section, SectionVertex);
		if (Model.Sections.IsValidIndex(Section) && Model.Sections[Section].SoftVertices.IsValidIndex(SectionVertex))
		{
			Model.Sections[Section].SoftVertices[SectionVertex].Color = Color;
		}
		OriginalColors[Vertex] = Color;
	}
	if (FSkeletalMeshLODInfo* Info = Mesh->GetLODInfo(LOD))
	{
		Info->bHasPerLODVertexColors = true;
	}
	PropagateColorsToMeshDescription(*Mesh, LOD);
	{
		FSkinnedMeshComponentRecreateRenderStateContext RecreateRenderState(Mesh);
		Mesh->InitResources();
	}
	Mesh->GetOnMeshChanged().Broadcast();
	Mesh->MarkPackageDirty();
	bPaintDirty = false;

	FString Report;
	RebuildCachesUsingSetting(Report);
	Status = FText::Format(LOCTEXT("Applied", "Applied to {0}. {1}Save the mesh and the cook caches to keep the change."),
		FText::FromString(Mesh->GetName()), FText::FromString(Report));
	RefreshMask();
	return FReply::Handled();
}

void FChiffonSettingEditor::RebuildCachesUsingSetting(FString& OutReport)
{
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	TArray<FAssetData> Assets;
	Registry.GetAssetsByClass(UChiffonDeformer::StaticClass()->GetClassPathName(), Assets);
	TArray<UChiffonDeformer*> Deformers;
	int32 Built = 0;
	for (const FAssetData& Asset : Assets)
	{
		UChiffonDeformer* Deformer = Cast<UChiffonDeformer>(Asset.GetAsset());
		if (!Deformer || !Deformer->Settings.Contains(Setting))
		{
			continue;
		}
		Deformers.Add(Deformer);
		for (UChiffonCookCache* Target : Deformer->CookCaches)
		{
			FString Error;
			if (!Target)
			{
				continue;
			}
			if (UChiffonCookLibrary::BuildCache(Deformer, Target, Error))
			{
				++Built;
			}
			else
			{
				OutReport += FString::Printf(TEXT("%s: %s. "), *Target->GetName(), *Error);
			}
		}
	}
	TArray<USkinnedMeshComponent*> Components;
	for (TObjectIterator<USkinnedMeshComponent> It; It; ++It)
	{
		if (!It->IsRegistered())
		{
			continue;
		}
		for (UMeshDeformerInstance* Instance : It->GetMeshDeformerInstances().DeformerInstances)
		{
			const UChiffonDeformerInstance* ChiffonInstance = Cast<UChiffonDeformerInstance>(Instance);
			if (ChiffonInstance && Deformers.Contains(ChiffonInstance->GetSourceDeformer()))
			{
				Components.Add(*It);
				break;
			}
		}
	}
	for (USkinnedMeshComponent* Component : Components)
	{
		Component->ReregisterComponent();
	}
	OutReport += FString::Printf(TEXT("%d cook cache(s) rebuilt. "), Built);
}

FText FChiffonSettingEditor::GetTargetText() const
{
	if (!Mesh)
	{
		return LOCTEXT("TargetNone", "No target mesh.");
	}
	FText Text = FText::Format(LOCTEXT("TargetMesh", "Previewing {0}, LOD {1}."), FText::FromString(Mesh->GetName()), LOD);
	if (bAutoTarget)
	{
		Text = FText::Format(LOCTEXT("TargetAuto", "{0} Taken from cook cache {1}; set Target Mesh to make it explicit."), Text, FText::FromString(Cache->GetName()));
	}
	else if (!Cache)
	{
		Text = FText::Format(LOCTEXT("TargetNoCache", "{0} No cook cache uses this mesh and LOD yet (Distance From Body layers need one)."), Text);
	}
	return Text;
}

FText FChiffonSettingEditor::GetLegendText() const
{
	switch (View)
	{
	case EChiffonMaskView::Model:
		return LOCTEXT("LegendModel", "The mesh with its own materials.");
	case EChiffonMaskView::Selection:
		return LOCTEXT("LegendSelection", "Orange: simulated. Red: simulated piece without a pinned vertex. Gray: not simulated.");
	case EChiffonMaskView::SkinWeight:
		return bPreviewValid && !Preview.SkinWeightBones.IsEmpty()
			? FText::Format(LOCTEXT("LegendWeight", "Summed skin weight of {0}. Blue = 0, red = 1."), FText::FromString(Preview.SkinWeightBones))
			: LOCTEXT("LegendWeightNone", "No bones to show. Add bones to a Skin Weight layer or to Only Vertices Weighted To.");
	case EChiffonMaskView::Painted:
		return FText::Format(LOCTEXT("LegendPainted", "Painted value ({0} channel). Blue = pinned (0), red = free (1). Darker: not simulated."), ChannelName(PaintChannel));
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

TSharedRef<SWidget> FChiffonSettingEditor::BuildMaskPanel()
{
	return MakePanel(
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).AutoWrapText(true).Text_Raw(this, &FChiffonSettingEditor::GetTargetText)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 10, 0, 4)[MakeHeading(LOCTEXT("ShowHeading", "Show"))]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SSegmentedControl<EChiffonMaskView>)
			.MaxSegmentsPerLine(3)
			.Value_Lambda([this]() { return View; })
			.OnValueChanged_Lambda([this](EChiffonMaskView NewView) { View = NewView; RebuildOverlayColors(); })
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::FinalMask).Text(LOCTEXT("ViewFinal", "Final Mask"))
				.ToolTip(LOCTEXT("ViewFinalTip", "Pin mask after all layers. This is what the simulation uses."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::PresetMask).Text(LOCTEXT("ViewPreset", "Presets Only"))
				.ToolTip(LOCTEXT("ViewPresetTip", "Pin mask from the non-painted layers only."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::Painted).Text(LOCTEXT("ViewPainted", "Painted"))
				.ToolTip(LOCTEXT("ViewPaintedTip", "The painted values that the Painted Value layer reads."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::Selection).Text(LOCTEXT("ViewSelection", "Simulated"))
				.ToolTip(LOCTEXT("ViewSelectionTip", "Which vertices this setting simulates."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::SkinWeight).Text(LOCTEXT("ViewWeight", "Skin Weight"))
				.ToolTip(LOCTEXT("ViewWeightTip", "Summed skin weight of the bones of the first Skin Weight layer, or of Only Vertices Weighted To."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::Model).Text(LOCTEXT("ViewModel", "Model"))
				.ToolTip(LOCTEXT("ViewModelTip", "The mesh with its own materials."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)[SNew(STextBlock).AutoWrapText(true).Text_Raw(this, &FChiffonSettingEditor::GetLegendText)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 10, 0, 4)[MakeHeading(LOCTEXT("PresetsHeading", "Mask Presets"))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 4)
		[
			SNew(SComboButton)
			.IsEnabled_Lambda([this]() { return Setting != nullptr; })
			.ToolTipText(LOCTEXT("TemplateButtonTip", "Replaces the start value and all preset layers with a template. Painted layers and vertex colors are kept, except that a Replace painted layer is reset to neutral. Ctrl+Z undoes it."))
			.ButtonContent()[SNew(STextBlock).Text(LOCTEXT("TemplateButton", "Reset To Template"))]
			.OnGetMenuContent_Raw(this, &FChiffonSettingEditor::BuildTemplateMenu)
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 2)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(0.42f)[SNew(STextBlock).Text(LOCTEXT("PresetColumn", "Use"))]
			+ SHorizontalBox::Slot().FillWidth(0.33f).Padding(4, 0)[SNew(STextBlock).Text(LOCTEXT("BlendColumn", "Combine"))]
			+ SHorizontalBox::Slot().FillWidth(0.25f)[SNew(STextBlock).Text(LOCTEXT("StrengthColumn", "Strength"))]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 1)[BuildPresetRow(EChiffonMaskSource::Height, LOCTEXT("PresetHeight", "Height"),
			LOCTEXT("PresetHeightTip", "Pinned high, free low. Added with the height range of the simulated part."))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 3)[BuildRangeRow(EChiffonMaskSource::Height)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 1)[BuildPresetRow(EChiffonMaskSource::PieceRoot, LOCTEXT("PresetPieceRoot", "Distance From Piece Root"),
			LOCTEXT("PresetPieceRootTip", "Pins every connected piece where it is attached (stitched pieces count as one). Added with Minimum, so it only pins more."))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 1)[BuildRangeRow(EChiffonMaskSource::PieceRoot)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 3)[BuildPieceRootRow()]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 1)[BuildPresetRow(EChiffonMaskSource::BoundaryDistance, LOCTEXT("PresetEdge", "Distance From Edge"),
			LOCTEXT("PresetEdgeTip", "Surface distance from the open edges of the simulated part."))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 3)[BuildRangeRow(EChiffonMaskSource::BoundaryDistance)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 1)[BuildPresetRow(EChiffonMaskSource::BoneDistance, LOCTEXT("PresetBone", "Distance From Bones"),
			LOCTEXT("PresetBoneTip", "Distance to bones. Added with the bones of Only Vertices Weighted To; change them in Details."))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 3)[BuildRangeRow(EChiffonMaskSource::BoneDistance)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 1)[BuildPresetRow(EChiffonMaskSource::SkinWeight, LOCTEXT("PresetWeight", "Skin Weight"),
			LOCTEXT("PresetWeightTip", "Summed skin weight of bones. Added with the bones of Only Vertices Weighted To; change them in Details."))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 3)[BuildRangeRow(EChiffonMaskSource::SkinWeight)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 1)[BuildPresetRow(EChiffonMaskSource::BodyDistance, LOCTEXT("PresetBody", "Distance From Body"),
			LOCTEXT("PresetBodyTip", "Distance to the body mesh of the cook cache."))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 3)[BuildRangeRow(EChiffonMaskSource::BodyDistance)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 1)[BuildPresetRow(EChiffonMaskSource::Section, LOCTEXT("PresetSlot", "Material Slot"),
			LOCTEXT("PresetSlotTip", "1 inside the listed material slots, 0 elsewhere. Choose the slots in Details."))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Text(LOCTEXT("PresetBonesHint", "Bones and material slots of each layer are in Details > Pin Mask > Layers."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FLinearColor(1.0f, 0.75f, 0.3f))
			.Visibility_Lambda([this]()
			{
				const int32 Layer = FindPaintLayer();
				return Layer != INDEX_NONE && Setting->MaskLayers[Layer].Blend == EChiffonMaskBlend::Override && Setting->MaskLayers[Layer].Strength > 0.0f
					? EVisibility::Visible : EVisibility::Collapsed;
			})
			.Text(LOCTEXT("PresetHiddenHint", "The painted layer is set to Replace, so preset changes do not show. Use Reset To Neutral (Paint) to see them again."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 2)
		[
			SNew(SVerticalBox)
			.Visibility_Lambda([this]()
			{
				return bPreviewValid && Preview.UnpinnedPieces > 0 && Setting && Setting->MaxDistance > 0.0f ? EVisibility::Visible : EVisibility::Collapsed;
			})
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FLinearColor(1.0f, 0.75f, 0.3f))
				.Text_Lambda([this]()
				{
					return FText::Format(LOCTEXT("UnpinnedWarning", "{0} of {1} pieces have no pinned vertex (mask 0). They hang only from Max Swing Distance, so they sink and stretch when it is large. They are red in the Simulated view."),
						FText::AsNumber(Preview.UnpinnedPieces), FText::AsNumber(Preview.Pieces));
				})
			]
			+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Left).Padding(0, 4, 0, 0)
			[
				SNew(SButton)
				.Text(LOCTEXT("FixUnpinned", "Pin Each Piece At Its Root"))
				.ToolTipText(LOCTEXT("FixUnpinnedTip", "Adds a Distance From Piece Root layer (Minimum, pinned at 0 cm, free at 3 cm), or turns the existing one fully on. Choose how the root is found under the layer. Ctrl+Z undoes it."))
				.OnClicked_Raw(this, &FChiffonSettingEditor::FixUnpinnedPieces)
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 10, 0, 0)[SNew(STextBlock).AutoWrapText(true).Text_Raw(this, &FChiffonSettingEditor::GetStatusText)]);
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildMotionPanel()
{
	const TSharedRef<STextBlock> LevelStatus = SNew(STextBlock).AutoWrapText(true);
	return MakePanel(
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 4)[MakeHeading(LOCTEXT("MotionHeading", "Motion Preview"))]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SSegmentedControl<bool>)
			.IsEnabled_Lambda([this]() { return Mesh != nullptr; })
			.Value_Lambda([this]() { return ClothPreview == EChiffonClothPreview::SideBySide; })
			.OnValueChanged_Lambda([this](bool bSideBySide)
			{
				ClothPreview = bSideBySide ? EChiffonClothPreview::SideBySide : (bClothInNormalView ? EChiffonClothPreview::Simulated : EChiffonClothPreview::Off);
				UpdateMotionPreview();
				RestartSimulation();
			})
			+ SSegmentedControl<bool>::Slot(false).Text(LOCTEXT("ViewNormal", "Normal"))
				.ToolTip(LOCTEXT("ViewNormalTip", "One model. Turn on With Cloth to simulate it."))
			+ SSegmentedControl<bool>::Slot(true).Text(LOCTEXT("ClothCompare", "Side By Side"))
				.ToolTip(LOCTEXT("ClothCompareTip", "Normal skinning on the left, simulated on the right, in the same pose."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 0)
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
				RestartSimulation();
			})
			[SNew(STextBlock).Text(LOCTEXT("ClothOn", "With Cloth"))]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 2)
		[
			SNew(SHorizontalBox).ToolTipText(LOCTEXT("AnimationTip", "Animation played in the preview. Only animations of the target mesh's skeleton are listed."))
			+ SHorizontalBox::Slot().FillWidth(0.45f).VAlign(VAlign_Center)[SNew(STextBlock).Text(LOCTEXT("Animation", "Animation"))]
			+ SHorizontalBox::Slot().FillWidth(0.55f)
			[
				SNew(SObjectPropertyEntryBox)
				.IsEnabled_Lambda([this]() { return Mesh != nullptr && Mesh->GetSkeleton() != nullptr; })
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
					PreviewAnimation = Cast<UAnimationAsset>(Asset.GetAsset());
					bAnimationPlaying = true;
					UpdateMotionPreview();
					RestartSimulation();
				})
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)[MakeSpinRow(LOCTEXT("AnimationSpeed", "Playback Speed"),
			LOCTEXT("AnimationSpeedTip", "Play rate of the preview animation. 1 = normal, 0.5 = half speed. The cloth still simulates in real time, so slower playback means gentler motion."),
			0.05f, 3.0f, &AnimationSpeed)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)[MakeSpinRow(LOCTEXT("SwayAmplitude", "Sway (cm)"),
			LOCTEXT("SwayAmplitudeTip", "Moves the preview from side to side so the cloth swings without an animation. 0 = off."), 0.0f, 100.0f, &SwayAmplitude)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)[MakeSpinRow(LOCTEXT("SwayPeriod", "Sway Period (s)"),
			LOCTEXT("SwayPeriodTip", "Time of one sway back and forth."), 0.2f, 5.0f, &SwayPeriod)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 2)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 4, 0)
			[
				SNew(SButton)
				.IsEnabled_Lambda([this]() { return PreviewAnimation != nullptr || SwayAmplitude > 0.0f; })
				.Text_Lambda([this]() { return bAnimationPlaying ? LOCTEXT("Pause", "Pause") : LOCTEXT("Play", "Play"); })
				.OnClicked_Raw(this, &FChiffonSettingEditor::TogglePlay)
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 4, 0)
			[
				SNew(SButton).Text(LOCTEXT("Restart", "Restart"))
				.ToolTipText(LOCTEXT("RestartTip", "Starts the animation and the simulation again from the beginning."))
				.IsEnabled_Lambda([this]() { return IsMotionPreview(); })
				.OnClicked_Raw(this, &FChiffonSettingEditor::RestartMotion)
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SButton).Text(LOCTEXT("StopMotion", "Reference Pose"))
				.ToolTipText(LOCTEXT("StopMotionTip", "Stops the animation, sway and simulation, and shows the mask colors again."))
				.IsEnabled_Lambda([this]() { return IsMotionPreview(); })
				.OnClicked_Lambda([this]() { SetMotionPreview(EChiffonClothPreview::Off, nullptr, 0.0f); return FReply::Handled(); })
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)[SNew(STextBlock).AutoWrapText(true).Text_Raw(this, &FChiffonSettingEditor::GetMotionText)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 10, 0, 4)[MakeHeading(LOCTEXT("CacheHeading", "Cook Cache"))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.ToolTipText(LOCTEXT("AutoRebuildTip", "Rebuilds the cook cache of the preview shortly after a selection or mask change, so the simulation uses the new mask. The cache asset is modified; save it to keep the change."))
				.IsChecked_Lambda([this]() { return bAutoRebuild ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bAutoRebuild = State == ECheckBoxState::Checked; if (!bAutoRebuild) { RebuildDueTime = 0.0; } })
				[SNew(STextBlock).Text(LOCTEXT("AutoRebuild", "Rebuild cache automatically"))]
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SButton).Text(LOCTEXT("RebuildPreviewCache", "Rebuild Preview Cache"))
				.ToolTipText(LOCTEXT("RebuildNowTip", "Rebuilds the cook cache used by the preview now."))
				.IsEnabled_Lambda([this]() { return Cache != nullptr; })
				.OnClicked_Raw(this, &FChiffonSettingEditor::RebuildCacheNow)
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)[SNew(STextBlock).AutoWrapText(true).Text_Lambda([this]() { return CacheStatus; })]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 2)
		[
			SNew(SButton).Text(LOCTEXT("RebuildLevelCaches", "Rebuild Caches In The Open Level"))
			.ToolTipText(LOCTEXT("RebuildLevelCachesTip", "Rebuilds the out-of-date cook caches of characters in the open level that use this setting, so the level shows the new mask."))
			.IsEnabled_Lambda([this]() { return Setting != nullptr; })
			.OnClicked_Lambda([this, LevelStatus]()
			{
				LevelStatus->SetText(UChiffonCookLibrary::RebuildCachesInOpenLevel(Setting));
				return FReply::Handled();
			})
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)[LevelStatus]);
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildPaintPanel()
{
	return MakePanel(
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SButton)
			.Visibility_Lambda([this]() { return bMeshValid && FindPaintLayer() == INDEX_NONE ? EVisibility::Visible : EVisibility::Collapsed; })
			.Text(LOCTEXT("AddLayer", "Add Painted Value Layer"))
			.ToolTipText(LOCTEXT("AddLayerTip", "Painting needs a Painted Value layer. Adds one that multiplies the mask by the Red channel."))
			.OnClicked_Raw(this, &FChiffonSettingEditor::AddPaintLayer)
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(SCheckBox)
			.IsEnabled_Lambda([this]() { return bMeshValid && !IsMotionPreview() && FindPaintLayer() != INDEX_NONE; })
			.IsChecked_Lambda([this]() { return bPaintMode ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this](ECheckBoxState State)
			{
				bPaintMode = State == ECheckBoxState::Checked;
				if (bPaintMode && View != EChiffonMaskView::FinalMask && View != EChiffonMaskView::Painted)
				{
					View = EChiffonMaskView::Painted;
					RebuildOverlayColors();
				}
			})
			[SNew(STextBlock).Text(LOCTEXT("PaintMode", "Paint in the preview"))]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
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
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 4, 0)
			[
				SNew(SButton).Text(LOCTEXT("Fill", "Fill With Brush Value"))
				.IsEnabled_Lambda([this]() { return bMeshValid; })
				.OnClicked_Raw(this, &FChiffonSettingEditor::FillPaint)
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SButton).Text(LOCTEXT("Revert", "Revert"))
				.ToolTipText(LOCTEXT("RevertTip", "Discard unapplied painting and reload the mesh's vertex colors."))
				.IsEnabled_Lambda([this]() { return bMeshValid && bPaintDirty; })
				.OnClicked_Raw(this, &FChiffonSettingEditor::RevertPaint)
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 4, 0)
			[
				SNew(SButton).Text(LOCTEXT("ResetNeutral", "Reset To Neutral"))
				.ToolTipText(LOCTEXT("ResetNeutralTip", "Sets every painted value so that painting has no effect (1 for Multiply and Minimum, 0 for Maximum; a Replace layer is switched to Multiply). The mask becomes the preset result."))
				.IsEnabled_Lambda([this]() { return bMeshValid && FindPaintLayer() != INDEX_NONE; })
				.OnClicked_Raw(this, &FChiffonSettingEditor::ResetPaintToNeutral)
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SButton).Text(LOCTEXT("FromPresets", "Start From Presets"))
				.ToolTipText(LOCTEXT("FromPresetsTip", "Copies the preset result into the painted values and sets the painted layer to Replace, so you can touch up the preset shape by hand."))
				.IsEnabled_Lambda([this]() { return bMeshValid && bPreviewValid; })
				.OnClicked_Raw(this, &FChiffonSettingEditor::StartPaintFromPresets)
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(SButton).Text(LOCTEXT("Apply", "Apply To Mesh And Rebuild Caches"))
			.ToolTipText(LOCTEXT("ApplyTip", "Writes the painted values into the target mesh's vertex colors and rebuilds the cook caches that use this setting."))
			.IsEnabled_Lambda([this]() { return bMeshValid && bPaintDirty && FindPaintLayer() != INDEX_NONE; })
			.OnClicked_Raw(this, &FChiffonSettingEditor::ApplyPaintToMesh)
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 10, 0, 0)[SNew(STextBlock).AutoWrapText(true).Text_Raw(this, &FChiffonSettingEditor::GetStatusText)]);
}

#undef LOCTEXT_NAMESPACE
