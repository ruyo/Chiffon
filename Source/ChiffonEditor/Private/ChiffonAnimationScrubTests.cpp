#include "ChiffonSettingEditor.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "ChiffonSettingEditorPrivate.h"
#include "Animation/AnimComposite.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Animation/Skeleton.h"
#include "Editor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Components/SkeletalMeshComponent.h"
#include "ChiffonDeformer.h"
#include "Engine/SkeletalMesh.h"
#include "ProceduralMeshComponent.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonExecutionLayoutTest, "Chiffon.Editor.ExecutionStatusLayout", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonExecutionLayoutTest::RunTest(const FString& Parameters)
{
	FText Status = FText::FromString(TEXT("Waiting for simulation"));
	const auto Row = MakeChiffonExecutionStatus(TAttribute<FText>::CreateLambda([&Status]() { return Status; }));
	Row->SlatePrepass(1.f);
	const FVector2D Size = Row->GetDesiredSize();
	TestTrue(TEXT("Two status rows reserve visible space"), Size.Y > 0);
	for (const TCHAR* Value : {TEXT("Solver: GPU Auto -> GPU Early\nAsync Compute: Auto -> ON"),
		TEXT("Solver: GPU Auto -> GPU Normal (Waiting for current LOD skin streams)\nAsync Compute: Auto -> OFF (Graphics)"),
		TEXT("No active cloth instance")})
	{
		Status = FText::FromString(Value);
		Row->SlatePrepass(1.f);
		TestTrue(TEXT("Changing the live status preserves panel dimensions"), Size.Equals(FVector2D(Row->GetDesiredSize())));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonAnimationScrubTest, "Chiffon.Editor.AnimationScrub", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonAnimationScrubTest::RunTest(const FString& Parameters)
{
	FChiffonSettingEditor Editor;
	TestTrue(TEXT("New preview enables cloth"), Editor.ClothPreview == EChiffonClothPreview::Simulated && Editor.bClothInNormalView);
	TestTrue(TEXT("New preview enables overload protection"), Editor.bAutoDisableHeavyCloth);
	TestFalse(TEXT("New preview shows post-process notification"), Editor.bPostProcessNotificationDismissed);
	Editor.Deformer = NewObject<UChiffonDeformer>();
	// Balance the toolkit destructor without opening an editor window.
	GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->NotifyAssetOpened(Editor.Deformer, &Editor);
	const auto Performance = StaticCastSharedRef<SExpandableArea>(Editor.BuildPerformancePanel());
	TestFalse(TEXT("Performance starts collapsed"), Performance->IsExpanded());
	Performance->SlatePrepass(1.f);
	const float HeaderHeight = Performance->GetDesiredSize().Y;
	Performance->SetExpanded(true);
	Performance->SlatePrepass(1.f);
	TestTrue(TEXT("Expanding exposes timing controls"), Performance->GetDesiredSize().Y > HeaderHeight);
	Performance->SetExpanded(false);
	Performance->SlatePrepass(1.f);
	TestEqual(TEXT("Folding restores the original height"), float(Performance->GetDesiredSize().Y), HeaderHeight);
	TestTrue(TEXT("Folding the panel preserves timing and overload protection"), Editor.bShowPerformance && Editor.bAutoDisableHeavyCloth);
	TestEqual(TEXT("No animation has no duration"), Editor.GetAnimationLength(), 0.0f);
	Editor.SetReferencePose(true);
	Editor.SetReferencePose(false);
	TestFalse(TEXT("Animation can be enabled before choosing an asset"), Editor.bReferencePose);
	Editor.SeekAnimation(0.5f);
	Editor.PreviewComponent = NewObject<USkeletalMeshComponent>();
	Editor.CompareComponent = NewObject<USkeletalMeshComponent>();
	Editor.CompareComponent->SetLeaderPoseComponent(Editor.PreviewComponent);
	UAnimComposite* Animation = NewObject<UAnimComposite>();
	Animation->SetCompositeLength(2.0f);
	Editor.PreviewAnimation = Animation;
	UAnimSingleNodeInstance* Single = NewObject<UAnimSingleNodeInstance>(Editor.PreviewComponent);
	Editor.PreviewComponent->AnimScriptInstance = Single;
	Single->CurrentAsset = Animation;
	Editor.SwayTime = 2.5;
	Editor.DeformerState = 1;
	TestEqual(TEXT("Two-second animation"), Editor.GetAnimationLength(), 2.0f);
	for (bool bPlaying : {true, false})
	{
		Editor.bAnimationPlaying = bPlaying;
		Single->SetPlaying(bPlaying);
		Editor.BeginAnimationScrub();
		TestFalse(TEXT("Scrubbing pauses animation"), Single->IsPlaying());
		TestEqual(TEXT("Scrubbing keeps requested playback state"), Editor.bAnimationPlaying, bPlaying);
		Editor.SeekAnimation(0.75f);
		TestEqual(TEXT("Seek sets position"), Editor.GetAnimationPosition(), 1.5f);
		Editor.SeekAnimation(0.25f);
		TestEqual(TEXT("Backward seek sets position"), Editor.GetAnimationPosition(), 0.5f);
		Editor.EndAnimationScrub();
		TestEqual(TEXT("Playback state restored"), Single->IsPlaying(), bPlaying);
		Editor.ResetCloth();
		TestEqual(TEXT("Cloth reset keeps animation time"), Editor.GetAnimationPosition(), 0.5f);
		TestEqual(TEXT("Cloth reset keeps playback state"), Single->IsPlaying(), bPlaying);
		for (bool bEnabled : {false, true})
		{
			Editor.SetPostProcessEnabled(bEnabled);
			TestEqual(TEXT("Post process applied to preview"), Editor.PreviewComponent->GetDisablePostProcessBlueprint(), !bEnabled);
			TestEqual(TEXT("Post process applied to comparison"), Editor.CompareComponent->GetDisablePostProcessBlueprint(), !bEnabled);
			TestEqual(TEXT("Post process toggle keeps position"), Editor.GetAnimationPosition(), 0.5f);
			TestEqual(TEXT("Post process toggle keeps playback state"), Single->IsPlaying(), bPlaying);
			TestEqual(TEXT("Post process toggle keeps sway phase"), Editor.SwayTime, 2.5);
		}
		Editor.SetReferencePose(true);
		TestTrue(TEXT("Reference pose applies to preview"), bool(Editor.PreviewComponent->bForceRefpose));
		TestTrue(TEXT("Reference pose applies to comparison"), bool(Editor.CompareComponent->bForceRefpose));
		TestFalse(TEXT("Reference pose pauses animation"), Single->IsPlaying());
		TestTrue(TEXT("Reference pose retains selected animation"), Editor.PreviewAnimation == Animation && Single->GetCurrentAsset() == Animation);
		Editor.SeekAnimation(0.9f);
		TestEqual(TEXT("Reference pose cannot scrub hidden animation"), Editor.GetAnimationPosition(), 0.5f);
		Editor.EndAnimationScrub();
		TestFalse(TEXT("Capture end cannot resume reference pose animation"), Single->IsPlaying());
		Editor.SetReferencePose(false);
		TestFalse(TEXT("Animation pose restored"), bool(Editor.PreviewComponent->bForceRefpose));
		TestFalse(TEXT("Comparison animation pose restored"), bool(Editor.CompareComponent->bForceRefpose));
		TestEqual(TEXT("Pose toggle preserves animation time"), Editor.GetAnimationPosition(), 0.5f);
		TestEqual(TEXT("Pose toggle restores playback state"), Single->IsPlaying(), bPlaying);
		Editor.TogglePlay();
		TestEqual(TEXT("Play button changes playback"), Single->IsPlaying(), !bPlaying);
		Editor.TogglePlay();
		TestEqual(TEXT("Seek does not restart sway"), Editor.SwayTime, 2.5);
		TestEqual(TEXT("Seek does not change cloth mode"), Editor.DeformerState, 1);
		TestTrue(TEXT("Comparison still follows the same pose"), Editor.CompareComponent->LeaderPoseComponent.Get() == Editor.PreviewComponent.Get());
	}
	Editor.SeekAnimation(-1.0f);
	TestEqual(TEXT("Seek clamps start"), Editor.GetAnimationPosition(), 0.0f);
	Editor.SeekAnimation(2.0f);
	TestEqual(TEXT("Seek clamps end"), Editor.GetAnimationPosition(), 2.0f);
	TestFalse(TEXT("New deformer uses Jacobi"), NewObject<UChiffonDeformer>()->bUseColoredSolver);
	TestEqual(TEXT("New swing distance"), NewObject<UChiffonSetting>()->MaxDistance, 50.0f);
	TestTrue(TEXT("New swing enables self collision"), NewObject<UChiffonSetting>()->bSelfCollision);
	TestFalse(TEXT("New swing disables cloth CCD"), NewObject<UChiffonSetting>()->bContinuousCollisionDetection);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonMaskEditingPreviewTest, "Chiffon.Editor.MaskEditingPreview", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonMaskEditingPreviewTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FChiffonSettingEditor> Owner = MakeShared<FChiffonSettingEditor>();
	FChiffonSettingEditor& Editor = Owner.Get();
	Editor.Deformer = NewObject<UChiffonDeformer>();
	GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->NotifyAssetOpened(Editor.Deformer, &Editor);
	Editor.Mesh = NewObject<USkeletalMesh>();
	Editor.Mesh->SetSkeleton(NewObject<USkeleton>());
	Editor.PreviewComponent = NewObject<USkeletalMeshComponent>();
	Editor.CompareComponent = NewObject<USkeletalMeshComponent>();
	Editor.OverlayComponent = NewObject<UProceduralMeshComponent>();
	Editor.PreviewComponent->SetSkeletalMeshAsset(Editor.Mesh);
	Editor.CompareComponent->SetSkeletalMeshAsset(Editor.Mesh);
	Editor.bAutoRebuild = false;
	Editor.Setting = NewObject<UChiffonSetting>(Editor.Deformer, NAME_None, RF_Transactional);
	Editor.Deformer->Settings.Add(Editor.Setting);
	Editor.Setting->StitchDistance = 0;
	FChiffonMaskLayer& Paint = Editor.Setting->MaskLayers.AddDefaulted_GetRef();
	Paint.Source = EChiffonMaskSource::VertexColor;
	Paint.PaintValues = {1.f, 1.f, 1.f};
	Paint.PaintPositions = {FVector3f(0, 0, 0), FVector3f(2, 0, 0), FVector3f(0, 2, 0)};
	for (int32 Vertex = 0; Vertex < 3; ++Vertex)
	{
		FChiffonCookVertex& Input = Editor.CookMesh.Vertices.AddDefaulted_GetRef();
		Input.Position = Paint.PaintPositions[Vertex];
		Editor.OverlayPositions.Add(FVector(Input.Position));
		Editor.OverlayNormals.Add(FVector::UpVector);
		Editor.WeldRoot.Add(Vertex);
		Editor.WeldMembers.Add(Vertex, {Vertex});
	}
	Editor.CookMesh.Triangles.Add(FIntVector(0, 1, 2));
	Editor.BuildHoverMesh();
	Editor.bMeshValid = true;
	Editor.SelectedLayer = 0;
	Editor.PropertyChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddRaw(&Editor, &FChiffonSettingEditor::OnObjectPropertyChanged);
	TestTrue(TEXT("New editor defaults to Model"), Editor.View == EChiffonMaskView::Model);
	Editor.SetView(EChiffonMaskView::FinalMask);
	TestTrue(TEXT("Final mask shows with With Cloth requested"), Editor.OverlayComponent->IsVisible() && !Editor.IsMotionPreview());
	TestEqual(TEXT("Mask mode does not run cloth"), Editor.DeformerState, 0);
	TestTrue(TEXT("Final mask permits paint"), Editor.IsPaintEnabled());

	UAnimComposite* Animation = NewObject<UAnimComposite>();
	Animation->SetCompositeLength(2.f);
	UAnimSingleNodeInstance* Single = NewObject<UAnimSingleNodeInstance>(Editor.PreviewComponent);
	Editor.PreviewComponent->AnimScriptInstance = Single;
	Single->CurrentAsset = Animation;
	Editor.PreviewAnimation = Animation;
	Editor.ClothPreview = EChiffonClothPreview::SideBySide;
	Editor.SwayAmplitude = 3.f;
	Editor.SwayTime = 2.5;
	Single->SetPosition(0.5f, false);
	Editor.SetView(EChiffonMaskView::Model);
	TestTrue(TEXT("Model resumes animation and comparison"), Single->IsPlaying() && Editor.CompareComponent->IsVisible());
	TestFalse(TEXT("Moving model cannot paint reference geometry"), Editor.IsPaintEnabled());
	Editor.UpdateHover(FVector(0.1, 0.1, 10), -FVector::UpVector);
	TestFalse(TEXT("Moving model skips reference mesh picking"), Editor.bHover);
	for (bool bPlaying : {false, true})
	{
		Editor.bAnimationPlaying = bPlaying;
		for (EChiffonClothPreview Mode : {EChiffonClothPreview::Off, EChiffonClothPreview::Simulated, EChiffonClothPreview::SideBySide})
		{
			Editor.SetMotionPreview(Mode, Animation, 3.f, 3.f);
			TestEqual(TEXT("Preview playback is capped at 1.5x"), Editor.AnimationSpeed, 1.5f);
			TestEqual(TEXT("Cloth mode keeps animation position"), Editor.GetAnimationPosition(), 0.5f);
			TestEqual(TEXT("Cloth mode keeps playback state"), Single->IsPlaying(), bPlaying);
			TestEqual(TEXT("Cloth mode keeps sway phase"), Editor.SwayTime, 2.5);
		}
		Editor.Comparison.Step = 0;
		Editor.Comparison.Animation = Animation;
		FPropertyChangedEvent SolverChanged(UChiffonDeformer::StaticClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UChiffonDeformer, MaxStretchIterations)));
		Editor.OnObjectPropertyChanged(Editor.Deformer, SolverChanged);
		TestFalse(TEXT("Solver change stops the comparison"), Editor.Comparison.Active());
		TestEqual(TEXT("Solver change keeps animation position"), Editor.GetAnimationPosition(), 0.5f);
		TestEqual(TEXT("Solver change keeps playback state"), Single->IsPlaying(), bPlaying);
		TestEqual(TEXT("Solver change keeps sway phase"), Editor.SwayTime, 2.5);
	}
	for (EChiffonMaskView View : {EChiffonMaskView::FinalMask, EChiffonMaskView::PresetMask, EChiffonMaskView::Layer, EChiffonMaskView::Selection, EChiffonMaskView::SkinWeight})
	{
		Editor.SetView(View);
		TestTrue(TEXT("Every mask view shows the overlay"), Editor.OverlayComponent->IsVisible());
		TestFalse(TEXT("Mask view hides animated model"), Editor.PreviewComponent->IsVisible());
		TestFalse(TEXT("Mask view hides comparison"), Editor.CompareComponent->IsVisible());
		TestFalse(TEXT("Mask view pauses playback"), Single->IsPlaying());
		TestTrue(TEXT("Mask view forces reference pose"), bool(Editor.PreviewComponent->bForceRefpose));
		TestTrue(TEXT("Mask view permits selected painted layer"), Editor.IsPaintEnabled());
		Editor.TickPreview(0.25f);
		TestEqual(TEXT("Mask view freezes sway time"), Editor.SwayTime, 2.5);
		TestTrue(TEXT("Mask editing origin matches picking geometry"), Editor.PreviewComponent->GetComponentLocation().IsNearlyZero());
		TestEqual(TEXT("Animation time retained"), Single->GetCurrentTime(), 0.5f);
	}
	Editor.GrabParticle = 0;
	FProperty* Iterations = UChiffonDeformer::StaticClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UChiffonDeformer, SolverIterations));
	for (auto Change : {EPropertyChangeType::Interactive, EPropertyChangeType::ValueSet})
	{
		FPropertyChangedEvent Event(Iterations, Change);
		Editor.OnObjectPropertyChanged(Editor.Deformer, Event);
		TestTrue(TEXT("Editing solver iterations preserves the active cloth grab"), Editor.IsGrabbingCloth());
	}
	Editor.EndClothGrab();

	Editor.SetView(EChiffonMaskView::FinalMask);
	Editor.BrushRadius = 1.f;
	Editor.BrushStrength = 1.f;
	Editor.BrushValue = 0.f;
	Editor.UpdateHover(FVector(0.1, 0.1, -10), FVector::UpVector);
	TestEqual(TEXT("Reference mesh is pickable from the reverse side"), Editor.HoverVertex, 0);
	Editor.UpdateHover(FVector(8, 8, 10), -FVector::UpVector);
	TestFalse(TEXT("Moving into empty space clears the previous hit"), Editor.bHover);
	Editor.UpdateHover(FVector(0.1, 0.1, 10), FVector(0, 0, -1));
	TestTrue(TEXT("Brush hits reference mesh"), Editor.bHover);
	TestTrue(TEXT("Paint stroke starts"), Editor.BeginStroke(false));
	TestTrue(TEXT("Stroke changes painted value"), Editor.Setting->MaskLayers[0].PaintValues[0] < 0.1f);
	TestEqual(TEXT("Stroke does not affect distant vertices"), Editor.Setting->MaskLayers[0].PaintValues[1], 1.f);
	Editor.SetView(EChiffonMaskView::Model);
	TestFalse(TEXT("Switching views ends the stroke"), Editor.bStroking);
	TestTrue(TEXT("Final mask reflects paint"), Editor.Preview.Final[0] < 0.1f);
	const float Painted = Editor.Setting->MaskLayers[0].PaintValues[0];
	TestTrue(TEXT("Undo paint stroke"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo restores original paint"), Editor.Setting->MaskLayers[0].PaintValues[0], 1.f);
	TestTrue(TEXT("Redo paint stroke"), GEditor->RedoTransaction());
	TestEqual(TEXT("Redo restores the dab"), Editor.Setting->MaskLayers[0].PaintValues[0], Painted);
	TestTrue(TEXT("Model resumes original playback"), Single->IsPlaying());
	TestTrue(TEXT("Model restores comparison"), Editor.CompareComponent->IsVisible());
	TestEqual(TEXT("Requested cloth mode retained"), Editor.ClothPreview, EChiffonClothPreview::SideBySide);
	TestEqual(TEXT("Requested sway retained"), Editor.SwayAmplitude, 3.f);
	TestEqual(TEXT("Model resumes from same animation position"), Single->GetCurrentTime(), 0.5f);
	Editor.ToggleSolo(0);
	TestTrue(TEXT("Layer eye also enters static mask view"), Editor.View == EChiffonMaskView::Layer && Editor.OverlayComponent->IsVisible() && !Single->IsPlaying());
	Editor.ClothPreview = EChiffonClothPreview::Off;
	Editor.SwayAmplitude = 0;
	Editor.SetReferencePose(true);
	Editor.SetView(EChiffonMaskView::Model);
	TestFalse(TEXT("Disabled selected animation is not motion"), Editor.IsMotionPreview());
	Editor.SetReferencePose(false);
	TestTrue(TEXT("Enabled selected animation is motion"), Editor.IsMotionPreview());

	const auto Scene = MakeShared<FAdvancedPreviewScene>(FPreviewScene::ConstructionValues());
	const auto Widget = SNew(SChiffonSettingViewport, Owner, Scene);
	const auto Client = Widget->GetClient();
	FSlateThrottleManager& Throttle = FSlateThrottleManager::Get();
	FThrottleRequest Request = Throttle.EnterResponsiveMode();
	if (!Throttle.IsAllowingExpensiveTasks())
	{
		// The engine consumes bNeedsRedraw after each draw, even while the pointer stays down.
		for (EChiffonMaskView View : {EChiffonMaskView::Model, EChiffonMaskView::Model, EChiffonMaskView::FinalMask})
		{
			Editor.View = View;
			Client->bNeedsRedraw = false;
			Widget->Tick(FGeometry(), FPlatformTime::Seconds(), 1.f / 60.f);
			TestEqual(TEXT("Only a moving preview requests each throttled frame"), Client->bNeedsRedraw, View == EChiffonMaskView::Model);
		}
	}
	else
	{
		AddInfo(TEXT("Slate throttling disabled externally, skipped responsive-mode redraw check."));
	}
	Throttle.LeaveResponsiveMode(Request);
	return true;
}
#endif
