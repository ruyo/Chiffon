#include "ChiffonSettingEditorPrivate.h"
#include "ChiffonCookGeometry.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingEditor"

void FChiffonSettingEditor::BeginRangePick(EChiffonCardMode Mode)
{
	if (!Deformer || !bMeshValid || IsPickingRange() || Comparison.Active()) return;
	Pick = {};
	Pick.Mode = Mode;
	Pick.PreviousView = View;
	const int32 Num = CookMesh.Vertices.Num();
	Pick.Claimed.Init(false, Num);
	Pick.Selected.Init(false, Num);

	// Render vertices split at UV seams can share an island, but material boundaries stay separate.
	ChiffonCook::FUnionFind Islands(Num);
	for (const auto& Seam : WeldMembers)
	{
		TMap<FName, int32> First;
		for (const int32 V : Seam.Value)
		{
			const auto& Vertex = CookMesh.Vertices[V];
			if (!Vertex.bEnabled) continue;
			if (const int32* Other = First.Find(Vertex.MaterialSlot)) Islands.Join(V, *Other);
			else First.Add(Vertex.MaterialSlot, V);
		}
	}
	for (const FIntVector& Triangle : CookMesh.Triangles)
	{
		for (int32 K = 0; K < 3; ++K)
		{
			const int32 A = Triangle[K], B = Triangle[(K+1)%3];
			const auto& VA = CookMesh.Vertices[A];
			const auto& VB = CookMesh.Vertices[B];
			if (VA.bEnabled && VB.bEnabled && VA.MaterialSlot == VB.MaterialSlot) Islands.Join(A, B);
		}
	}
	Pick.Islands.Reserve(Num);
	for (int32 I = 0; I < Num; ++I) Pick.Islands.Add(Islands.Find(I));

	TArray<UChiffonSetting*> Existing;
	for (UChiffonSetting* Swing : Deformer->Settings)
		Existing.Add(Swing);
	if (!Existing.IsEmpty())
	{
		FChiffonCookedData Data;
		if (FChiffonCooker::Cook(CookMesh, bHasBody ? &Body : nullptr, Existing, WeldTolerance, Data, Pick.Error, true, nullptr, false))
		{
			for (int32 I = 0; I < Data.RenderToParticle.Num(); ++I) Pick.Claimed[I] = Data.RenderToParticle[I] != INDEX_NONE;
			for (const auto& Binding : Data.Followers) Pick.Claimed[Binding.Vertices.X] = true;
		}
	}
	SetView(EChiffonMaskView::PickRange);
	if (Viewport) FSlateApplication::Get().SetKeyboardFocus(Viewport);
}

void FChiffonSettingEditor::CancelRangePick()
{
	if (IsPickingRange()) SetView(Pick.PreviousView);
}

void FChiffonSettingEditor::BeginRangeStroke(FIntPoint Pixel, bool bAdd)
{
	Pick.StrokePixel = Pixel;
	Pick.bAddToStroke = bAdd;
}

void FChiffonSettingEditor::UpdateRangeStroke(FIntPoint Pixel, TFunctionRef<void(FIntPoint)> UpdateSampleHover)
{
	if (!IsPickingRange() || !IsRangeStrokeActive()) return;
	const FIntPoint Start = Pick.StrokePixel.GetValue();
	Pick.StrokePixel = Pixel;
	const FIntPoint Delta = Pixel - Start;
	// Mouse events may be many pixels apart. Trace the intervening pixels to catch thin strands.
	const int32 Steps = Pick.bBrush ? 1 : FMath::Max3(1, FMath::Abs(Delta.X), FMath::Abs(Delta.Y));
	bool bChanged = false;
	for (int32 I = 1; I <= Steps; ++I)
	{
		const double T = double(I) / Steps;
		UpdateSampleHover(Start + FIntPoint(FMath::RoundToInt(Delta.X * T), FMath::RoundToInt(Delta.Y * T)));
		bChanged |= PickAtHover();
	}
	if (bChanged) RefreshPickedVertices();
}

bool FChiffonSettingEditor::PickAtHover()
{
	if (!IsPickingRange() || !bHover || !Pick.Error.IsEmpty() || !Pick.Islands.IsValidIndex(HoverVertex) || !CookMesh.Vertices[HoverVertex].bEnabled) return false;
	const int32 Island = Pick.Islands[HoverVertex];
	if (Pick.bBrush)
	{
		bool bChanged = false;
		for (int32 I = 0; I < Pick.Selected.Num(); ++I)
		{
			if (Pick.Selected[I] && Pick.Islands[I] == Island &&
				FVector::DistSquared(OverlayPositions[I], HoverPoint) <= FMath::Square(BrushRadius))
			{
				Pick.Excluded.Add(I);
				bChanged = true;
			}
		}
		return bChanged;
	}
	if (!Pick.bAddToStroke)
	{
		// Leave the old selection intact until the stroke first touches a selectable surface.
		Pick.Seeds.Reset();
		Pick.Excluded.Reset();
		Pick.bAddToStroke = true;
	}
	if (Pick.Seeds.Contains(Island)) return false;
	Pick.Seeds.Add(Island);
	return true;
}

void FChiffonSettingEditor::RefreshPickedVertices()
{
	TSet<FName> Slots;
	for (int32 Seed : Pick.Seeds) Slots.Add(CookMesh.Vertices[Seed].MaterialSlot);
	TSet<FName> Incomplete;
	Pick.Count = Pick.Overlap = 0;
	for (int32 I = 0; I < CookMesh.Vertices.Num(); ++I)
	{
		const auto& V = CookMesh.Vertices[I];
		const bool bSelected = V.bEnabled && Slots.Contains(V.MaterialSlot) && (Pick.bAllMaterial || Pick.Seeds.Contains(Pick.Islands[I])) && !Pick.Excluded.Contains(I);
		Pick.Selected[I] = bSelected;
		if (bSelected)
		{
			++Pick.Count;
			if (Pick.Claimed[I]) ++Pick.Overlap;
		}
		else if (V.bEnabled) Incomplete.Add(V.MaterialSlot);
	}
	Pick.WholeSlots = Slots.Array();
	if (Pick.WholeSlots.ContainsByPredicate([&Incomplete](FName Slot) { return Incomplete.Contains(Slot); })) Pick.WholeSlots.Reset();
	// Vertex IDs refer to one render LOD. Whole material slots also work on other LODs.
	Pick.bNeedsSingleLOD = Pick.Count > 0 && Pick.WholeSlots.IsEmpty() &&
		Deformer->LODs.ContainsByPredicate([this](int32 Other) { return Other >= 0 && Other != LOD; });
	RebuildOverlayColors();
}

void FChiffonSettingEditor::ConfirmRangePick()
{
	if (!IsPickingRange() || !Pick.CanConfirm()) return;
	const FScopedTransaction Transaction(LOCTEXT("CreatePickedSwing", "Create Swing from Selection"));
	Deformer->Modify();
	UChiffonSetting* Swing = NewObject<UChiffonSetting>(Deformer, NAME_None, RF_Transactional);
	Swing->Mode = Pick.Mode;
	Swing->SwingName = FText::Format(LOCTEXT("SwingUnnamed", "Swing {0}"), Deformer->Settings.Num() + 1).ToString();
	if (!Pick.WholeSlots.IsEmpty())
	{
		Swing->MaterialSlots = Pick.WholeSlots;
		Swing->MaterialSlots.Sort(FNameLexicalLess());
	}
	else
	{
		Swing->Selection = EChiffonSelection::ManualVertices;
		for (int32 I = 0; I < Pick.Selected.Num(); ++I)
			if (Pick.Selected[I]) Swing->SelectedVertices.Add(I);
	}
	const bool bFirst = Pick.bTakePriority && Pick.Overlap > 0;
	Deformer->Settings.Add(Swing);
	if (bFirst)
	{
		TArray<UChiffonSetting*> Ordered = {Swing};
		for (UChiffonSetting* Other : Deformer->Settings)
			if (Other != Swing) Ordered.Add(Other);
		ApplySwingOrder(Ordered);
	}
	SetView(EChiffonMaskView::FinalMask);
	SwingsChanged();
	SelectSwing(Deformer->Settings.IndexOfByKey(Swing));
	SetActiveTab(1);
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildRangePickBar()
{
	return SNew(SVerticalBox)
		.Visibility_Lambda([this]() { return IsPickingRange() ? EVisibility::Visible : EVisibility::Collapsed; })
		+ SVerticalBox::Slot().AutoHeight().Padding(4, 2)
		[
			SNew(STextBlock).AutoWrapText(true).Text_Lambda([this]()
			{
				if (!Pick.Error.IsEmpty()) return FText::FromString(Pick.Error);
				if (Pick.bNeedsSingleLOD) return LOCTEXT("PickRangeLOD", "Partial vertex selections need a single simulated LOD. Select a whole material to use several LODs.");
				if (Pick.Seeds.IsEmpty()) return LOCTEXT("PickRangeHelp", "Click or left-drag across visible parts. Hold Shift to add. Esc to cancel.");
				return FText::Format(LOCTEXT("PickRangeSummary", "{0} vertices selected. Cyan: available. Orange: {1} already assigned."), Pick.Count, Pick.Overlap);
			})
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4, 2)
		[
			SNew(SWrapBox).UseAllottedSize(true)
			+ SWrapBox::Slot().Padding(4, 0)
			[
				SNew(SCheckBox).IsChecked_Lambda([this]() { return Pick.bAllMaterial ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { Pick.bAllMaterial = State == ECheckBoxState::Checked; RefreshPickedVertices(); })
				[SNew(STextBlock).Text(LOCTEXT("PickRangeMaterial", "Select all of the same material"))]
			]
			+ SWrapBox::Slot().Padding(4, 0)
			[
				SNew(SCheckBox).IsEnabled_Lambda([this]() { return !Pick.Seeds.IsEmpty(); })
				.IsChecked_Lambda([this]() { return Pick.bBrush ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { Pick.bBrush = State == ECheckBoxState::Checked; RedrawPreview(); })
				[SNew(STextBlock).Text(LOCTEXT("PickRangeBrush", "Exclude with brush"))]
			]
			+ SWrapBox::Slot().Padding(4, 0)
			[
				SNew(SHorizontalBox).Visibility_Lambda([this]() { return Pick.bBrush ? EVisibility::Visible : EVisibility::Collapsed; })
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(STextBlock).Text(LOCTEXT("BrushRadius", "Brush Radius (cm)"))]
				+ SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(64.f)
					[SNew(SSpinBox<float>).MinValue(0.2f).MaxValue(200.f).Value_Lambda([this]() { return BrushRadius; })
						.OnValueChanged_Lambda([this](float Radius) { BrushRadius = Radius; RedrawPreview(); })]]
			]
			+ SWrapBox::Slot().Padding(4, 0)
			[
				SNew(SCheckBox).Visibility_Lambda([this]() { return Pick.Overlap ? EVisibility::Visible : EVisibility::Collapsed; })
				.IsChecked_Lambda([this]() { return Pick.bTakePriority ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { Pick.bTakePriority = State == ECheckBoxState::Checked; })
				[SNew(STextBlock).Text(LOCTEXT("PickRangePriority", "Give the new swing priority"))]
			]
			+ SWrapBox::Slot().Padding(4, 0)
			[
				SNew(SButton).Text(LOCTEXT("PickRangeConfirm", "Create from Selection"))
				.IsEnabled_Lambda([this]() { return Pick.CanConfirm(); })
				.OnClicked_Lambda([this]() { ConfirmRangePick(); return FReply::Handled(); })
			]
			+ SWrapBox::Slot().Padding(4, 0)
			[
				SNew(SButton).Text(LOCTEXT("PickRangeCancel", "Cancel"))
				.OnClicked_Lambda([this]() { CancelRangePick(); return FReply::Handled(); })
			]
		];
}

#undef LOCTEXT_NAMESPACE
