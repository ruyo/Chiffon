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
#include "Misc/AutomationTest.h"
#include "PreviewScene.h"
#include "ProceduralMeshComponent.h"
#include "RHI.h"
#include "Subsystems/AssetEditorSubsystem.h"

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FChiffonPreviewDragTest, "Chiffon.Editor.PreviewDrag",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

void FChiffonPreviewDragTest::GetTests(TArray<FString>& OutNames, TArray<FString>& OutCommands) const
{
	OutNames = { TEXT("GPUAuto"), TEXT("GPUNormal"), TEXT("CPUAsync") };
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
		constexpr float Dt = 1.f / 60.f;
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
