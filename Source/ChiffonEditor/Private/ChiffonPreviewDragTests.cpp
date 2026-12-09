#if WITH_DEV_AUTOMATION_TESTS

#include "ChiffonSettingEditor.h"
#include "ChiffonCookCache.h"
#include "ChiffonDeformer.h"
#include "ChiffonDeformerInstance.h"
#include "ChiffonPreviewMeshComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "Engine/WindDirectionalSource.h"
#include "Components/WindDirectionalSourceComponent.h"
#include "UObject/StrongObjectPtr.h"
#include "Misc/AutomationTest.h"
#include "PreviewScene.h"
#include "ProceduralMeshComponent.h"
#include "RHI.h"
#include "Subsystems/AssetEditorSubsystem.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonLevelWindTest, "Chiffon.Wind.LevelSources",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FChiffonLevelWindTest::RunTest(const FString& Parameters)
{
	const auto Scene = MakeShared<FPreviewScene>(FPreviewScene::ConstructionValues().SetTransactional(false));
	auto* Mesh = NewObject<USkeletalMeshComponent>();
	Scene->AddComponent(Mesh, FTransform(FVector(50, 0, 0)));
	const TStrongObjectPtr<UChiffonDeformerInstance> Instance(NewObject<UChiffonDeformerInstance>(Mesh));
	Instance->Initialize(Mesh, NewObject<UChiffonDeformer>(Mesh));
	TestTrue(TEXT("No source starts in still air"), Instance->GetWindVelocity().IsZero());
	auto* Source = Scene->GetWorld()->SpawnActor<AWindDirectionalSource>();
	if (!TestNotNull(TEXT("Level wind actor spawned"), Source)) return false;
	auto* Wind = Source->GetComponent();
	Wind->SetMobility(EComponentMobility::Movable);
	Wind->SetSpeed(4.f);
	Wind->SetStrength(1.f);

	auto Advance = [this, Scene, Mesh, Instance, Source, Wind, Stage = 0, PreviousFrame = GFrameCounter]() mutable
	{
		if (PreviousFrame == GFrameCounter) return false;
		PreviousFrame = GFrameCounter;
		Scene->GetWorld()->SendAllEndOfFrameUpdates();
		switch (Stage++)
		{
		case 0:
			TestTrue(TEXT("Automatically receives level speed and direction"), Instance->GetWindVelocity().Equals(FVector(4,0,0)));
			Source->SetActorRotation(FRotator(90,0,0));
			Wind->SetSpeed(2.f);
			break;
		case 1:
			TestTrue(TEXT("Tracks changes to source speed and vertical direction"), Instance->GetWindVelocity().Equals(FVector(0,0,2)));
			Instance->SetWindVelocity(FVector(0,5,0));
			break;
		case 2:
			TestTrue(TEXT("Manual override replaces the source"), Instance->GetWindVelocity().Equals(FVector(0,5,0)));
			Instance->SetWindVelocity(FVector::ZeroVector);
			break;
		case 3:
		{
			TestTrue(TEXT("Explicit zero mutes scene wind"), Instance->GetWindVelocity().IsZero());
			auto* SecondSource = Scene->GetWorld()->SpawnActor<AWindDirectionalSource>();
			if (!TestNotNull(TEXT("Second level wind actor spawned"), SecondSource)) return true;
			SecondSource->GetComponent()->SetSpeed(6.f);
			SecondSource->GetComponent()->SetStrength(1.f);
			Instance->UseLevelWind();
			const FVector ExpectedBlend = FVector(1, 0, 1).GetSafeNormal() * 4;
			TestTrue(TEXT("Two equally weighted wind sources blend at the mesh"), Instance->GetWindVelocity().Equals(ExpectedBlend, 1.e-4));
			SecondSource->Destroy();
			Wind->SetWindType(EWindSourceType::Point);
			Wind->SetRadius(100.f);
			Wind->SetSpeed(4.f);
			Instance->UseLevelWind();
			TestTrue(TEXT("Resume samples point source and its falloff immediately"), Instance->GetWindVelocity().Equals(FVector(3,0,0)));
			Mesh->SetWorldLocation(FVector(125,0,0));
			break;
		}
		case 4:
			TestTrue(TEXT("Moving outside the source radius returns still air"), Instance->GetWindVelocity().IsZero());
			Mesh->SetWorldLocation(FVector(0,50,0));
			break;
		case 5:
			TestTrue(TEXT("Moving back inside picks up radial direction"), Instance->GetWindVelocity().Equals(FVector(0,3,0)));
			Source->Destroy();
			break;
		default:
			TestTrue(TEXT("Removing the source clears wind"), Instance->GetWindVelocity().IsZero());
			return true;
		}
		return false;
	};
	FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FFunctionLatentCommand>(MoveTemp(Advance)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonPreviewWindTest, "Chiffon.Editor.PreviewWind",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FChiffonPreviewWindTest::RunTest(const FString& Parameters)
{
	FChiffonSettingEditor Editor;
	Editor.Deformer = NewObject<UChiffonDeformer>();
	GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->NotifyAssetOpened(Editor.Deformer, &Editor);
	Editor.PreviewComponent = NewObject<USkeletalMeshComponent>();
	Editor.View = EChiffonMaskView::Model;
	Editor.ClothPreview = EChiffonClothPreview::Simulated;
	TestTrue(TEXT("New preview is calm"), Editor.AdvancePreviewWind(0).IsZero());
	Editor.GustRemaining = 1.f;
	TestTrue(TEXT("One-shot gust peaks at selected speed"), Editor.AdvancePreviewWind(0.5f).Equals(FVector(-3,0,0)));
	TestTrue(TEXT("One-shot gust leaves still air"), Editor.AdvancePreviewWind(0.5f).IsZero());
	TestFalse(TEXT("Wind off hides adjustment guides"), Editor.IsWindArrowVisible());
	Editor.bPreviewWind = true;
	TestFalse(TEXT("Wind alone leaves the model clear"), Editor.IsWindArrowVisible());
	Editor.SetWindEditing(true);
	TestTrue(TEXT("Icon reveals the guides"), Editor.IsWindArrowVisible());
	Editor.ScrollWindSpeed(1);
	TestEqual(TEXT("One wheel notch adds half a metre per second"), Editor.WindSpeed, 3.5f);
	Editor.ScrollWindSpeed(-100);
	TestEqual(TEXT("Wheel stops at zero"), Editor.WindSpeed, 0.f);
	Editor.ScrollWindSpeed(100);
	TestEqual(TEXT("Wheel uses the same limit as the menu"), Editor.WindSpeed, Editor.MaxWindSpeed);
	Editor.WindSpeed = 3.f;
	Editor.SetWindEditing(false);
	Editor.ScrollWindSpeed(1);
	TestTrue(TEXT("Finishing hides guides and keeps wind running"), !Editor.IsWindArrowVisible() && Editor.bPreviewWind && Editor.WindSpeed == 3.f);
	Editor.SetWindEditing(true);
	Editor.View = EChiffonMaskView::PickRange;
	TestFalse(TEXT("Range selection never shows the wind control"), Editor.IsWindArrowVisible());
	Editor.View = EChiffonMaskView::Model;
	Editor.DragWindDirection(FIntPoint(0,-60));
	TestTrue(TEXT("Dragging up tilts airflow diagonally"), Editor.AdvancePreviewWind(0).Equals(3 * FVector(-1,0,1).GetSafeNormal()));
	Editor.DragWindDirection(FIntPoint(0,-200));
	TestTrue(TEXT("Elevation stops at straight up"), Editor.AdvancePreviewWind(0).Equals(3 * FVector::UpVector));
	Editor.DragWindDirection(FIntPoint(-120,240));
	TestTrue(TEXT("Wind can point straight down"), Editor.AdvancePreviewWind(0).Equals(-3 * FVector::UpVector));
	Editor.DragWindDirection(FIntPoint(0,-120));
	TestTrue(TEXT("Yaw is retained when leaving a pole"), Editor.AdvancePreviewWind(0).Equals(FVector(0,3,0)));
	double Low = Editor.WindSpeed, High = Editor.WindSpeed;
	for (int32 Frame = 0; Frame < 480; ++Frame)
	{
		const double Speed = Editor.AdvancePreviewWind(1.f / 60.f).Y;
		Low = FMath::Min(Low, Speed);
		High = FMath::Max(High, Speed);
	}
	TestTrue(TEXT("Breeze strengthens and weakens around the selected speed"), Low < 2.6 && High > 3.4);
	TestTrue(TEXT("Breeze stays within its range"), Low >= 2.1 - 1.e-6 && High <= 3.9 + 1.e-6);
	const double BeforeGust = Editor.WindTime;
	const FVector BreezeAtPeak = Editor.AdvancePreviewWind(0.5f);
	const FVector BreezeAfterGust = Editor.AdvancePreviewWind(0.5f);
	Editor.WindTime = BeforeGust;
	Editor.GustRemaining = 1.f;
	TestTrue(TEXT("Gust adds to the current breeze"), Editor.AdvancePreviewWind(0.5f).Equals(BreezeAtPeak + FVector(0,3,0)));
	TestTrue(TEXT("Breeze continues after the gust"), Editor.AdvancePreviewWind(0.5f).Equals(BreezeAfterGust));
	Editor.ClothPreview = EChiffonClothPreview::Off;
	TestTrue(TEXT("Plain mesh preview is calm"), Editor.AdvancePreviewWind(0).IsZero());
	return !HasAnyErrors();
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FChiffonPreviewDragTest, "Chiffon.Editor.PreviewDrag",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

void FChiffonPreviewDragTest::GetTests(TArray<FString>& OutNames, TArray<FString>& OutCommands) const
{
	OutNames = { TEXT("GPUAuto"), TEXT("GPUEarlySkippedFrames"), TEXT("GPUNormal"), TEXT("CPUAsync") };
	OutCommands = OutNames;
}

bool FChiffonPreviewDragTest::RunTest(const FString& Parameters)
{
	USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestNotNull(TEXT("Skeletal cube fixture"), Mesh)) return false;
	const auto Scene = MakeShared<FPreviewScene>(FPreviewScene::ConstructionValues().SetTransactional(false));
	const auto Editor = MakeShared<FChiffonSettingEditor>();
	Editor->Deformer = NewObject<UChiffonDeformer>();
	GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->NotifyAssetOpened(Editor->Deformer, &Editor.Get());
	Editor->Deformer->Mesh = Mesh;
	if (Parameters == TEXT("CPUAsync")) Editor->Deformer->SolverMode = EChiffonSolverMode::CPUAsync;
	else if (Parameters == TEXT("GPUEarlySkippedFrames")) Editor->Deformer->SolverMode = EChiffonSolverMode::GPUEarly;
	else if (Parameters == TEXT("GPUNormal")) Editor->Deformer->SolverMode = EChiffonSolverMode::GPUNormal;
	Editor->Setting = NewObject<UChiffonSetting>(Editor->Deformer);
	Editor->Setting->bEnableReduction = false;
	Editor->Setting->bUseTethers = false;
	Editor->Setting->bPhysicsAssetCollision = false;
	Editor->Setting->SkinPositionStiffness = 0.75f;
	Editor->Deformer->Settings.Add(Editor->Setting);
	Editor->PreviewComponent = NewObject<UChiffonPreviewMeshComponent>();
	Editor->PreviewComponent->SetUpdateAnimationInEditor(true);
	Scene->AddComponent(Editor->PreviewComponent, FTransform::Identity);
	Editor->CompareComponent = NewObject<USkeletalMeshComponent>();
	Editor->OverlayComponent = NewObject<UProceduralMeshComponent>();
	Editor->bShowPerformance = Editor->bAutoDisableHeavyCloth = false;
	Editor->ResolveTarget();
	Editor->LoadMesh();
	Editor->RebuildPreviewCache();
	if (!TestTrue(TEXT("Cooked fixture"), Editor->Cache && !Editor->Cache->Data.Particles.IsEmpty())) return false;

	USceneCaptureComponent2D* Camera = NewObject<USceneCaptureComponent2D>();
	Camera->bCaptureEveryFrame = false;
	Camera->bCaptureOnMovement = false;
	Camera->bAlwaysPersistRenderingState = true;
	Camera->TextureTarget = NewObject<UTextureRenderTarget2D>(Camera);
	Camera->TextureTarget->InitAutoFormat(64, 64);
	const FBoxSphereBounds Bounds = Mesh->GetBounds();
	const FVector CameraLocation = Bounds.Origin - FVector::ForwardVector * FMath::Max(40.0, 3.0 * Bounds.SphereRadius);
	Scene->AddComponent(Camera, FTransform(CameraLocation));

	struct FDragRun
	{
		TArray<FVector3f> Rest;
		FVector3f Pull = FVector3f::ZeroVector;
		int32 GrabVertex = INDEX_NONE;
		bool bReleased = false;
		double Start = FPlatformTime::Seconds();
	};
	const auto Run = MakeShared<FDragRun>();
	if (!TestTrue(TEXT("Grab Cloth is enabled when the preview opens"), Editor->bGrabToolEnabled)) return false;
	auto Advance = [this, Scene, Editor, Camera, Run, Parameters]()
	{
		// Reproduce a viewport drawing every other engine frame throughout the drag.
		const bool bSkipFrames = Parameters == TEXT("GPUEarlySkippedFrames");
		if (bSkipFrames && (GFrameCounter & 1)) return false;
		const float Dt = bSkipFrames ? 1.f / 30.f : 1.f / 60.f;
		Editor->TickPreview(Dt);
		Scene->GetWorld()->Tick(LEVELTICK_All, Dt);
		Scene->GetWorld()->SendAllEndOfFrameUpdates();
		Camera->CaptureScene();
		if (FPlatformTime::Seconds() - Run->Start > 60.0)
		{
			AddError(FString::Printf(TEXT("Timed out waiting for %s"), Run->Rest.IsEmpty() ? TEXT("preview readback") :
				(Run->bReleased ? TEXT("release response") : TEXT("held cloth response"))));
			Editor->EndClothGrab();
			return true;
		}
		UChiffonDeformerInstance* Instance = Editor->GetPreviewDeformerInstance();
		TArray<FVector3f> Points;
		if (!Instance || !Instance->GetPreviewGrabPositions(0, Points)) return false;
		if (Run->Rest.IsEmpty())
		{
			const FIntVector T = Editor->CookMesh.Triangles[0];
			const FVector A(Points[T.X]), B(Points[T.Y]), C(Points[T.Z]);
			const FVector Normal = ((B - A) ^ (C - A)).GetSafeNormal();
			const FVector RayOrigin = 0.8 * A + 0.1 * (B + C) + Normal;
			if (!TestTrue(TEXT("Click on the displayed triangle starts a grab"), Editor->BeginClothGrab(RayOrigin, -Normal, Normal))) return true;
			TestEqual(TEXT("Default grab is a single point"), Editor->GrabRadius, 0.f);
			Editor->AdjustGrabRadius(1.f);
			TestEqual(TEXT("Scroll up widens the grab"), Editor->GrabRadius, 1.f);
			TestTrue(TEXT("Wheel shows transient radius feedback"), Editor->GrabRadiusUntil > FPlatformTime::Seconds());
			Editor->AdjustGrabRadius(-2.f);
			TestEqual(TEXT("Scroll down stops at a point"), Editor->GrabRadius, 0.f);
			TestFalse(TEXT("Zero radius releases the neighbors"), Editor->GrabNeighbors.IsValid());
			Run->Rest = MoveTemp(Points);
			Run->GrabVertex = Editor->Cache->Data.Particles[Editor->GrabParticle].RenderVertex;
			Run->Pull = FVector3f((B - A).GetSafeNormal() * 8.0);
			Editor->DragCloth(RayOrigin + FVector(Run->Pull), -Normal);
			return false;
		}
		const FVector3f Displacement = Points[Run->GrabVertex] - Run->Rest[Run->GrabVertex];
		if (!Run->bReleased)
		{
			if (!Displacement.Equals(Run->Pull, 0.5f)) return false;
			// A distinct neighbor must move while the cursor stays still. Weld seam duplicates
			// share the same particle and cannot, by themselves, demonstrate a solver tick.
			for (int32 V = 0; V < Points.Num(); ++V)
			{
				if (Editor->Cache->Data.RenderToParticle[V] == Editor->GrabParticle || Points[V].Equals(Run->Rest[V], 0.02f)) continue;
				if (bSkipFrames)
				{
					const FString Route = Instance->GetExecutionStatus();
					TestTrue(FString::Printf(TEXT("Held cloth uses Early across skipped frames (%s)"), *Route), Route.Contains(TEXT("-> GPU Early")));
				}
				TestTrue(TEXT("Solver moved a neighbor before release"), Editor->IsGrabbingCloth());
				Editor->EndClothGrab();
				TestEqual(TEXT("Release clears cursor feedback"), Editor->GrabRadiusUntil, 0.0);
				Run->bReleased = true;
				break;
			}
			return false;
		}
		if (Displacement.Size() > 4.f) return false;
		if (Parameters == TEXT("CPUAsync"))
			TestTrue(TEXT("Rendered the worker solver output"), Instance->GetExecutionStatus().Contains(TEXT("-> CPU Async")));
		TestFalse(TEXT("Tip is free and the spring pulled it back"), Editor->IsGrabbingCloth());
		Editor->bGrabToolEnabled = false;
		Editor->UpdateGrabSource();
		TestFalse(TEXT("Turning off the tool discards readback"), Instance->GetPreviewGrabPositions(0, Points));
		return true;
	};
	FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FFunctionLatentCommand>(MoveTemp(Advance)));
	return true;
}
#endif
