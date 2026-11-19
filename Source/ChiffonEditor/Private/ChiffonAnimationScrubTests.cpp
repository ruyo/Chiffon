#include "ChiffonSettingEditor.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Animation/AnimComposite.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Editor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Components/SkeletalMeshComponent.h"
#include "ChiffonDeformer.h"
#include "Misc/AutomationTest.h"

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
#endif
