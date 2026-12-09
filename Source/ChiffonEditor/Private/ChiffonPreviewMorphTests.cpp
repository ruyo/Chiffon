#include "ChiffonSettingEditor.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "ChiffonDeformer.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Animation/MorphTarget.h"
#include "AnimationRuntime.h"
#include "Components/SkeletalMeshComponent.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/AutomationTest.h"
#include "Subsystems/AssetEditorSubsystem.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonPreviewMorphTest, "Chiffon.Editor.PreviewMorph",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FChiffonPreviewMorphTest::RunTest(const FString& Parameters)
{
	FChiffonSettingEditor Editor;
	Editor.Deformer = NewObject<UChiffonDeformer>();
	GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->NotifyAssetOpened(Editor.Deformer, &Editor);
	Editor.PreviewComponent = NewObject<USkeletalMeshComponent>();
	Editor.CompareComponent = NewObject<USkeletalMeshComponent>();
	Editor.View = EChiffonMaskView::Model;
	const auto Panel = Editor.BuildMorphPanel();
	Panel->SlatePrepass(1.f);
	TestTrue(TEXT("Empty preview has no morphs"), Editor.MorphItems.IsEmpty());

	Editor.Mesh = NewObject<USkeletalMesh>();
	const FName Smile(TEXT("Smile")), Blink(TEXT("Blink"));
	Editor.Mesh->SetMorphTargets({NewObject<UMorphTarget>(Editor.Mesh, Smile), NewObject<UMorphTarget>(Editor.Mesh, Blink)});
	Editor.Mesh->InitMorphTargets(true);
	Editor.RefreshMorphList();
	if (!TestEqual(TEXT("All targets listed"), Editor.MorphItems.Num(), 2)) return false;
	TestEqual(TEXT("Alphabetical order"), *Editor.MorphItems[0], Blink);
	Editor.MorphFilter = TEXT("MIL");
	Editor.RefreshMorphList();
	TestTrue(TEXT("Substring search ignores case"), Editor.MorphItems.Num() == 1 && *Editor.MorphItems[0] == Smile);

	auto* Anim = NewObject<UAnimSingleNodeInstance>(Editor.PreviewComponent);
	Editor.PreviewComponent->AnimScriptInstance = Anim;
	Anim->AddCurveValue(Smile, .6f, true);
	TestEqual(TEXT("Auto displays animation curve"), Editor.GetPreviewMorph(Smile), .6f);
	Editor.SetPreviewMorph(Smile, 0.f);
	Anim->AddCurveValue(Smile, .8f, true);
	TestEqual(TEXT("Manual zero stays zero"), Editor.GetPreviewMorph(Smile), 0.f);
	for (auto* Component : {Editor.PreviewComponent.Get(), Editor.CompareComponent.Get()})
	{
		FMorphTargetWeightMap Active;
		TArray<float> Weights;
		FAnimationRuntime::AppendActiveMorphTargets(Editor.Mesh, Anim->GetAnimationCurveList(EAnimCurveType::MorphTargetCurve), Active, Weights);
		FAnimationRuntime::AppendActiveMorphTargets(Editor.Mesh, Component->GetMorphTargetCurves(), Active, Weights);
		TestTrue(TEXT("Both previews override the animated weight with zero"), Weights.Num() == 2 && Weights[0] == 0.f);
	}
	Editor.SetPreviewMorph(Smile, TOptional<float>());
	TestEqual(TEXT("Auto resumes the current animation value"), Editor.GetPreviewMorph(Smile), .8f);
	TestFalse(TEXT("Compare override removed"), Editor.CompareComponent->GetMorphTargetCurves().Contains(Smile));
	Editor.SetPreviewMorph(Blink, -.4f);
	Editor.SetPreviewMorph(Smile, .3f);
	TestEqual(TEXT("Negative weight reaches the comparison mesh"), Editor.CompareComponent->GetMorphTarget(Blink), -.4f);
	Editor.ResetPreviewMorphs();
	TestTrue(TEXT("Reset includes filtered targets on both previews"), Editor.PreviewComponent->GetMorphTargetCurves().IsEmpty()
		&& Editor.CompareComponent->GetMorphTargetCurves().IsEmpty());
	TestEqual(TEXT("Reset restores animation"), Editor.GetPreviewMorph(Smile), .8f);
	return !HasAnyErrors();
}
#endif
