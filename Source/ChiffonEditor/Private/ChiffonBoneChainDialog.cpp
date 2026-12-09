#include "ChiffonSettingEditorPrivate.h"
#include "ChiffonBoneChains.h"
#include "Widgets/Input/SEditableTextBox.h"

#define LOCTEXT_NAMESPACE "ChiffonBoneChains"

void FChiffonSettingEditor::OpenBoneChains()
{
	EChiffonChainGrouping Grouping = EChiffonChainGrouping::ByRegionAndConnectivity;
	bool bSkip = true;
	int32 Minimum = 2;
	const EChiffonMaskView Previous = View;
	TArray<ChiffonBoneChains::FSelection> Candidates;
	TBitArray<> Checked;
	FString DialogStatus;
	TSharedRef<SVerticalBox> Rows = SNew(SVerticalBox);
	TSharedRef<SWindow> Dialog = SNew(SWindow)
		.Title(LOCTEXT("Title", "Generate from Bone Chains")).ClientSize(FVector2D(700, 450))
		.SupportsMaximize(false).SupportsMinimize(false);

	auto Refresh = [&]()
	{
		Rows->ClearChildren();
		BoneChainHighlight.Empty();
		RebuildOverlayColors();
		DialogStatus.Reset();
		if (!ChiffonBoneChains::Detect(Deformer, Grouping, bSkip, Minimum, Candidates, DialogStatus)) return;
		Checked.Init(true, Candidates.Num());
		if (Candidates.IsEmpty()) DialogStatus = LOCTEXT("NoCandidates", "No weighted branches match these options.").ToString();
		for (int32 I = 0; I < Candidates.Num(); ++I)
		{
			const auto& C = Candidates[I].Card;
			TArray<FString> Slots;
			for (FName Slot : C.MaterialSlots) Slots.Add(Slot.ToString());
			auto Highlight = [&, I]()
			{
				BoneChainHighlight.Init(false, CookMesh.Vertices.Num());
				for (int32 V : Candidates[I].Vertices)
					if (BoneChainHighlight.IsValidIndex(V)) BoneChainHighlight[V] = true;
				RebuildOverlayColors();
			};
			Rows->AddSlot().AutoHeight().Padding(2)[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[
					SNew(SCheckBox).IsChecked(ECheckBoxState::Checked)
					.OnCheckStateChanged_Lambda([&, I](ECheckBoxState State) { Checked[I] = State == ECheckBoxState::Checked; })]
				+ SHorizontalBox::Slot().FillWidth(1).Padding(4, 0)[
					SNew(SEditableTextBox).Text(FText::FromString(C.SuggestedName))
					.OnTextChanged_Lambda([&, I](const FText& Value) { Candidates[I].Card.SuggestedName = Value.ToString(); })]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[
					SNew(STextBlock).Text(FText::Format(LOCTEXT("Stats", "{0} chains · {1} bones · {2} vertices · {3} cm"),
						C.ChainCount, C.ChainBones.Num(), C.VertexCount, FMath::RoundToInt(C.EstimatedLengthCm)))
					.ToolTipText(FText::FromString(FString::Join(Slots, TEXT(", "))))]
				+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0)[
					SNew(SButton).Text(LOCTEXT("Preview", "Preview")).OnHovered_Lambda(Highlight)
					.OnClicked_Lambda([Highlight]() { Highlight(); return FReply::Handled(); })]
			];
		}
	};
	Dialog->SetContent(
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(6)[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth()[
				SNew(SEnumComboBox, StaticEnum<EChiffonChainGrouping>()).CurrentValue_Lambda([&]() { return int32(Grouping); })
				.OnEnumSelectionChanged_Lambda([&](int32 Value, ESelectInfo::Type) { Grouping = EChiffonChainGrouping(Value); Refresh(); })]
			+ SHorizontalBox::Slot().AutoWidth().Padding(8, 0)[
				SNew(SCheckBox).IsChecked(ECheckBoxState::Checked)
				.OnCheckStateChanged_Lambda([&](ECheckBoxState State) { bSkip = State == ECheckBoxState::Checked; Refresh(); })
				[SNew(STextBlock).Text(LOCTEXT("Skip", "Skip claimed vertices"))]]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(STextBlock).Text(LOCTEXT("Minimum", "Minimum chain bones"))]
			+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0)[
				SNew(SSpinBox<int32>).MinValue(1).Value(2)
				.OnValueCommitted_Lambda([&](int32 Value, ETextCommit::Type) { if (Minimum != Value) { Minimum = Value; Refresh(); } })]]
		+ SVerticalBox::Slot().FillHeight(1)[SNew(SScrollBox) + SScrollBox::Slot()[Rows]]
		+ SVerticalBox::Slot().AutoHeight().Padding(6)[SNew(STextBlock).AutoWrapText(true).Text_Lambda([&]() { return FText::FromString(DialogStatus); })]
		+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right).Padding(6)[
			SNew(SButton).Text(LOCTEXT("Create", "Create Swings"))
			.IsEnabled_Lambda([&]() { return !Candidates.IsEmpty() && Checked.Find(true) != INDEX_NONE; })
			.OnClicked_Lambda([&]()
			{
				TArray<FChiffonBoneChainCandidate> Selected;
				for (int32 I = 0; I < Candidates.Num(); ++I) if (Checked[I]) Selected.Add(Candidates[I].Card);
				TArray<UChiffonSetting*> Added;
				if (ChiffonBoneChains::Generate(Deformer, Selected, Added, DialogStatus)) Dialog->RequestDestroyWindow();
				return FReply::Handled();
			})]);
	SetView(EChiffonMaskView::Selection);
	Refresh();
	FSlateApplication::Get().AddModalWindow(Dialog, FSlateApplication::Get().FindBestParentWindowForDialogs(nullptr));
	BoneChainHighlight.Empty();
	SetView(Previous);
}
#undef LOCTEXT_NAMESPACE
