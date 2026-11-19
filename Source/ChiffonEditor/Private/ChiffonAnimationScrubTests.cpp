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
	Editor.Deformer = NewObject<UChiffonDeformer>();
	// Balance the toolkit destructor without opening an editor window.
	GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->NotifyAssetOpened(Editor.Deformer, &Editor);
	TestEqual(TEXT("No animation has no duration"), Editor.GetAnimationLength(), 0.0f);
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
	return true;
}
#endif
