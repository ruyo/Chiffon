#include "ChiffonSettingEditor.h"
#include "Animation/AnimInstance.h"
#include "Animation/MorphTarget.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "SkeletalRenderPublic.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ChiffonPreviewMorph"

void FChiffonSettingEditor::RefreshMorphList()
{
	MorphItems.Reset();
	if (Mesh)
	{
		for (const UMorphTarget* Morph : Mesh->GetMorphTargets())
		{
			if (Morph && (MorphFilter.IsEmpty() || Morph->GetName().Contains(MorphFilter)))
				MorphItems.Add(MakeShared<FName>(Morph->GetFName()));
		}
		MorphItems.Sort([](const auto& A, const auto& B) { return A->LexicalLess(*B); });
	}
	if (MorphList) MorphList->RequestListRefresh();
}

float FChiffonSettingEditor::GetPreviewMorph(FName Name) const
{
	if (!PreviewComponent) return 0.f;
	if (const float* Manual = PreviewComponent->GetMorphTargetCurves().Find(Name)) return *Manual;
	if (const UAnimInstance* Anim = PreviewComponent->GetAnimInstance())
		return Anim->GetAnimationCurveList(EAnimCurveType::MorphTargetCurve).FindRef(Name);
	return 0.f;
}

void FChiffonSettingEditor::SetPreviewMorph(FName Name, TOptional<float> Weight)
{
	if (Comparison.Active() || (Weight.IsSet() && !FMath::IsFinite(*Weight))) return;
	const float Limit = UE::SkeletalRender::Settings::GetMorphTargetMaxBlendWeight();
	const float Value = Weight.IsSet() ? FMath::Clamp(*Weight, -Limit, Limit) : 0.f;
	for (USkeletalMeshComponent* Component : {PreviewComponent.Get(), CompareComponent.Get()})
	{
		// An explicit zero suppresses the animation curve. Only Auto removes the override.
		if (Component) Component->SetMorphTarget(Name, Value, !Weight.IsSet());
	}
	RedrawPreview();
}

void FChiffonSettingEditor::ResetPreviewMorphs()
{
	if (Comparison.Active()) return;
	if (PreviewComponent) PreviewComponent->ClearMorphTargets();
	if (CompareComponent) CompareComponent->ClearMorphTargets();
	RedrawPreview();
}

TSharedRef<SDockTab> FChiffonSettingEditor::SpawnMorphTab(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab).Label(LOCTEXT("Tab", "Morph"))[BuildMorphPanel()];
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildMorphPanel()
{
	RefreshMorphList();
	using FItem = TSharedPtr<FName>;
	return SNew(SVerticalBox)
	+ SVerticalBox::Slot().AutoHeight().Padding(6, 5)
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1)
		[
			SNew(SSearchBox)
			.HintText(LOCTEXT("Search", "Search morph targets"))
			.InitialText(FText::FromString(MorphFilter))
			.OnTextChanged_Lambda([this](const FText& Text)
			{
				MorphFilter = Text.ToString();
				RefreshMorphList();
			})
		]
		+ SHorizontalBox::Slot().AutoWidth().Padding(6, 0, 0, 0)
		[
			SNew(SButton).Text(LOCTEXT("Reset", "Reset All"))
			.ToolTipText(LOCTEXT("ResetHint", "Return all morph targets to animation control, including hidden rows."))
			.IsEnabled_Lambda([this]() { return PreviewComponent && !Comparison.Active() && !PreviewComponent->GetMorphTargetCurves().IsEmpty(); })
			.OnClicked_Lambda([this]() { ResetPreviewMorphs(); return FReply::Handled(); })
		]
	]
	+ SVerticalBox::Slot().AutoHeight().Padding(8, 2)
	[
		SNew(STextBlock).AutoWrapText(true)
		.Visibility_Lambda([this]() { return MorphItems.IsEmpty() || Comparison.Active() || View != EChiffonMaskView::Model ? EVisibility::Visible : EVisibility::Collapsed; })
		.Text_Lambda([this]()
		{
			if (!Mesh || Mesh->GetMorphTargets().IsEmpty()) return LOCTEXT("Empty", "This mesh has no morph targets.");
			if (MorphItems.IsEmpty()) return LOCTEXT("NoResults", "No matching morph targets.");
			if (Comparison.Active()) return LOCTEXT("Comparing", "Stop the solver comparison to edit morph weights.");
			return LOCTEXT("Model", "Switch to Model view to preview morphs.");
		})
	]
	+ SVerticalBox::Slot().FillHeight(1).Padding(4, 0, 4, 4)
	[
		SAssignNew(MorphList, SListView<FItem>)
		.ListItemsSource(&MorphItems)
		.SelectionMode(ESelectionMode::None)
		.IsEnabled_Lambda([this]() { return !Comparison.Active() && View == EChiffonMaskView::Model; })
		.OnGenerateRow_Lambda([this](FItem Item, const TSharedRef<STableViewBase>& Owner)
		{
			const FName Name = *Item;
			const FText Label = FText::FromName(Name);
			return SNew(STableRow<FItem>, Owner)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(5, 2)
				[
					SNew(STextBlock).Text(Label).ToolTipText(Label)
					.HighlightText(FText::FromString(MorphFilter))
					.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(4, 2)
				[
					SNew(SBox).WidthOverride(116)
					[
						SNew(SSpinBox<float>).MinSliderValue(-1.f).MaxSliderValue(1.f).Delta(.01f)
						.Value_Lambda([this, Name]() { return GetPreviewMorph(Name); })
						.OnValueChanged_Lambda([this, Name](float Value) { SetPreviewMorph(Name, Value); })
						.OnValueCommitted_Lambda([this, Name](float Value, ETextCommit::Type Commit)
						{
							if (Commit == ETextCommit::OnEnter || Value != GetPreviewMorph(Name)) SetPreviewMorph(Name, Value);
						})
					]
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(6, 2)
				[
					SNew(SCheckBox)
					.ToolTipText(LOCTEXT("AutoHint", "Follow the animation curve. Uncheck to hold the current weight."))
					.IsChecked_Lambda([this, Name]()
					{
						return PreviewComponent && PreviewComponent->GetMorphTargetCurves().Contains(Name)
							? ECheckBoxState::Unchecked : ECheckBoxState::Checked;
					})
					.OnCheckStateChanged_Lambda([this, Name](ECheckBoxState State)
					{
						SetPreviewMorph(Name, State == ECheckBoxState::Checked ? TOptional<float>() : TOptional<float>(GetPreviewMorph(Name)));
					})
					[SNew(STextBlock).Text(LOCTEXT("Auto", "Auto"))]
				]
			];
		})
	];
}

#undef LOCTEXT_NAMESPACE
