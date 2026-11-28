#include "ChiffonSettingEditor.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Components/SkeletalMeshComponent.h"

float FChiffonSettingEditor::GetAnimationLength() const
{
	UAnimSingleNodeInstance* Single = PreviewAnimation && PreviewComponent ? PreviewComponent->GetSingleNodeInstance() : nullptr;
	return Single ? Single->GetLength() : 0.0f;
}

float FChiffonSettingEditor::GetAnimationPosition() const
{
	UAnimSingleNodeInstance* Single = PreviewAnimation && PreviewComponent ? PreviewComponent->GetSingleNodeInstance() : nullptr;
	return Single ? Single->GetCurrentTime() : 0.0f;
}

void FChiffonSettingEditor::BeginAnimationScrub()
{
	bAnimationScrubbing = true;
	if (UAnimSingleNodeInstance* Single = PreviewComponent ? PreviewComponent->GetSingleNodeInstance() : nullptr)
	{
		Single->SetPlaying(false);
	}
}

void FChiffonSettingEditor::EndAnimationScrub()
{
	bAnimationScrubbing = false;
	UpdatePreviewPlayback();
}

void FChiffonSettingEditor::UpdatePreviewPlayback()
{
	const bool bForceReference = View != EChiffonMaskView::Model || bReferencePose || !PreviewAnimation;
	for (USkeletalMeshComponent* Component : {PreviewComponent.Get(), CompareComponent.Get()})
	{
		if (Component && bool(Component->bForceRefpose) != bForceReference)
		{
			Component->SetForceRefPose(bForceReference);
		}
	}
	if (UAnimSingleNodeInstance* Single = PreviewComponent ? PreviewComponent->GetSingleNodeInstance() : nullptr)
	{
		Single->SetPlaying(!bForceReference && bAnimationPlaying && !bAnimationScrubbing);
		Single->SetPlayRate(AnimationSpeed);
	}
}

void FChiffonSettingEditor::SetReferencePose(bool bEnabled)
{
	bReferencePose = bEnabled;
	// Retain the chosen animation, playback position and requested play/pause state.
	UpdatePreviewPlayback();
	RedrawPreview();
}

void FChiffonSettingEditor::SeekAnimation(float Fraction)
{
	if (bReferencePose || !FMath::IsFinite(Fraction)) return;
	if (UAnimSingleNodeInstance* Single = PreviewAnimation && PreviewComponent ? PreviewComponent->GetSingleNodeInstance() : nullptr)
	{
		// The comparison follows this component's pose. Keep the existing deformer
		// and its simulation state, and do not fire notifies for skipped frames.
		Single->SetPosition(FMath::Clamp(Fraction, 0.0f, 1.0f) * Single->GetLength(), false);
		RedrawPreview();
	}
}

void FChiffonSettingEditor::SetPostProcessEnabled(bool bEnabled)
{
	bool bChanged = false;
	for (USkeletalMeshComponent* Component : {PreviewComponent.Get(), CompareComponent.Get()})
	{
		if (Component && Component->GetDisablePostProcessBlueprint() == bEnabled)
		{
			Component->SetDisablePostProcessBlueprint(!bEnabled);
			bChanged = true;
		}
	}
	if (bChanged) ResetCloth();
}

void FChiffonSettingEditor::RestartPreviewAnimation()
{
	SwayTime = 0.0;
	if (UAnimSingleNodeInstance* Single = PreviewComponent ? PreviewComponent->GetSingleNodeInstance() : nullptr)
	{
		Single->SetPosition(0.0f, false);
	}
	PlaceComponents();
	ResetCloth();
}

FReply FChiffonSettingEditor::TogglePlay()
{
	bAnimationPlaying = !bAnimationPlaying;
	UpdatePreviewPlayback();
	RedrawPreview();
	return FReply::Handled();
}
