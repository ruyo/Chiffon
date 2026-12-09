#include "ChiffonSettingEditor.h"
#include "ChiffonSettingEditorPrivate.h"
#include "ChiffonPreviewMeshComponent.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingEditor"

namespace
{
const FName ViewportTabId(TEXT("ChiffonSettingEditor_Viewport"));
const FName MorphTabId(TEXT("ChiffonSettingEditor_Morph"));
const FName ControlsTabId(TEXT("ChiffonSettingEditor_PreviewControls"));
const FName InspectorTabId(TEXT("ChiffonSettingEditor_Inspector"));
const FName SwingsTabId(TEXT("ChiffonSettingEditor_Swings"));
}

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
	bGrabToolEnabled = false;
	UpdateGrabSource();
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
	// The plain side of the comparison never simulates. Explicitly none (not unset), so the mesh asset's
	// Default Mesh Deformer, often this very Chiffon asset, does not run on it either. The flag survives mesh changes.
	CompareComponent->SetMeshDeformer(nullptr);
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

	const TSharedRef<FTabManager::FLayout> Layout = FTabManager::NewLayout(TEXT("ChiffonEditor_Layout_v2_2"))
		->AddArea(FTabManager::NewPrimaryArea()->SetOrientation(Orient_Horizontal)
			->Split(FTabManager::NewStack()->SetSizeCoefficient(0.245f)->SetHideTabWell(true)->AddTab(SwingsTabId, ETabState::OpenedTab))
			->Split(FTabManager::NewSplitter()->SetOrientation(Orient_Vertical)->SetSizeCoefficient(0.48f)
				->Split(FTabManager::NewStack()->SetSizeCoefficient(0.64f)->SetHideTabWell(true)->AddTab(ViewportTabId, ETabState::OpenedTab))
				->Split(FTabManager::NewStack()->SetSizeCoefficient(0.36f)
					->AddTab(ControlsTabId, ETabState::OpenedTab)->AddTab(MorphTabId, ETabState::OpenedTab)
					->SetForegroundTab(ControlsTabId)))
			->Split(FTabManager::NewStack()->SetSizeCoefficient(0.275f)->SetHideTabWell(true)->AddTab(InspectorTabId, ETabState::OpenedTab)));
	InitAssetEditor(Mode, InToolkitHost, TEXT("ChiffonEditorApp"), Layout, true, true, Deformer);
}

bool FChiffonSettingEditor::SavePreviewImage(const FString& Path, FString& OutInfo)
{
	const TSharedPtr<FChiffonSettingViewportClient> Client = Viewport ? Viewport->GetClient() : nullptr;
	FViewport* Target = Client ? Client->Viewport : nullptr;
	OutInfo = FString::Printf(TEXT("meshValid=%d previewValid=%d view=%d overlayVertices=%d overlayVisible=%d componentVisible=%d camera=%s status=%s"),
		bMeshValid, bPreviewValid, int32(View), OverlaySections.IsEmpty() ? 0 : OverlayPositions.Num(), OverlayComponent && OverlayComponent->IsVisible(), PreviewComponent && PreviewComponent->IsVisible(),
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
	InTabManager->RegisterTabSpawner(ControlsTabId, FOnSpawnTab::CreateSP(this, &FChiffonSettingEditor::SpawnControlsTab))
		.SetDisplayName(LOCTEXT("ControlsTab", "Preview Controls"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(MorphTabId, FOnSpawnTab::CreateSP(this, &FChiffonSettingEditor::SpawnMorphTab))
		.SetDisplayName(LOCTEXT("MorphTab", "Morph"))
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
	InTabManager->UnregisterTabSpawner(ControlsTabId);
	InTabManager->UnregisterTabSpawner(MorphTabId);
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
		+ SVerticalBox::Slot().AutoHeight()[BuildRangePickBar()]
	];
}

TSharedRef<SDockTab> FChiffonSettingEditor::SpawnControlsTab(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab).Label(LOCTEXT("ControlsTab", "Preview Controls"))
	[
		SNew(SScrollBox)
		+ SScrollBox::Slot()
		[
			SNew(SBox).Visibility_Lambda([this]() { return IsPickingRange() ? EVisibility::Collapsed : EVisibility::Visible; })
			[BuildPlaybackBar()]
		]
		+ SScrollBox::Slot()[BuildIssuesBar()]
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
	CancelRangePick();
	bMeshValid = false;
	bPreviewValid = false;
	bHasBody = false;
	HoverMesh.Reset();
	CookMesh = {};
	Body = {};
	OverlayPositions.Reset();
	OverlayNormals.Reset();
	OverlaySections.Reset();
	OverlayCopies.Reset();
	OverlayComponent->ClearAllMeshSections();
	ClearHover();
	PreviewComponent->SetSkeletalMeshAsset(Mesh);
	CompareComponent->SetSkeletalMeshAsset(Mesh);
	if (MorphList) RefreshMorphList();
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
	UpdateMotionPreview(false);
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
				UnboundFollowVertices = Preview.FollowBindings.Num() - Bound;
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

void FChiffonSettingEditor::OnObjectPropertyChanged(UObject* Object, FPropertyChangedEvent& Event)
{
	if (!Deformer || !Object)
	{
		return;
	}
	if (IsPickingRange() && (Object == Deformer || Object->GetOuter() == Deformer)) CancelRangePick();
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
		else if (Name == GET_MEMBER_NAME_CHECKED(UChiffonDeformer, bLightweightMode) || Name == GET_MEMBER_NAME_CHECKED(UChiffonDeformer, bUseBendConstraints)
			|| Event.MemberProperty->IsA<FIntProperty>() || Event.MemberProperty->IsA<FFloatProperty>())
		{
			// Cook inputs were handled above. Frame capture reads the remaining numeric settings live.
			RedrawPreview();
		}
		else
		{
			ResetCloth();
		}
	}
	else if (Deformer->Settings.Contains(Object))
	{
		// Only cook inputs are baked into the cooked data; the other motion and collision values are read live.
		if (Event.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UChiffonSetting, Mode))
		{
			if (Object == Setting && SwingFilter != INDEX_NONE) SwingFilter = int32(Setting->Mode);
			RefreshSwingList();
			if (Object == Setting && Setting->IsFollower()) SetActiveTab(0);
			if (Object == Setting)
			{
				for (const auto& Details : TabDetails)
				{
					if (Details) Details->RequestForceRefresh();
				}
			}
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
	EndClothGrab();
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

void FChiffonSettingEditor::PostUndo(bool bSuccess)
{
	if (bSuccess && Deformer)
	{
		ResetCloth();
		CancelRangePick();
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

#undef LOCTEXT_NAMESPACE
