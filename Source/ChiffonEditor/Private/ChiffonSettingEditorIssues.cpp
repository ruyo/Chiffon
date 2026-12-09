#include "ChiffonSettingEditorPrivate.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingEditor"

TArray<FChiffonSettingEditor::FIssueRule> FChiffonSettingEditor::BuildIssueRules()
{
	// Rules read the current editor state. Slate can check visibility without formatting messages.
	return {
		{ [this] { return !PreviewGuardWarning.IsEmpty(); }, [this] { return PreviewGuardWarning; } },
		{ [this] { return !bMeshValid || !bPreviewValid; },
			[this] { return Status; } },
		{ [this] { return bPreviewValid && SelectedCount == 0; },
			[] { return LOCTEXT("IssueNothingSelected", "No vertex is simulated. Check the Range step."); } },
		{ [this] { return bPreviewValid && Setting && Setting->IsFollower() && UnboundFollowVertices > 0; },
			[this] { return FText::Format(LOCTEXT("IssueUnboundFollow", "{0} selected vertices have no surface binding. Check the follow target and range."),
				FText::AsNumber(UnboundFollowVertices)); } },
		{ [this] { return bPreviewValid && Setting && !Setting->IsFollower() && Preview.UnpinnedPieces > 0 && Setting->MaxDistance > 0.f; },
			[this] { return FText::Format(LOCTEXT("UnpinnedWarning", "{0} of {1} pieces have no pinned vertex (mask 0). They hang only from Max Swing Distance, so they sink and stretch when it is large. They are red in the Simulated view."),
				FText::AsNumber(Preview.UnpinnedPieces), FText::AsNumber(Preview.Pieces)); },
			LOCTEXT("FixUnpinned", "Pin Each Piece At Its Root"),
			LOCTEXT("FixUnpinnedTip", "Adds a Distance From Piece Root layer (Minimum, pinned at 0 cm, free at 3 cm), or turns the existing one fully on. Choose how the root is found under the layer. Ctrl+Z undoes it."),
			[this] { FixUnpinnedPieces(); } },
		{ [this] { return bCacheProblem; }, [this] { return CacheStatus; },
			LOCTEXT("IssueRebuild", "Rebuild"), LOCTEXT("RebuildNowTip", "Rebuilds the cook cache used by the preview now."),
			[this] { RebuildPreviewCache(); } },
		{ [this] { return Mesh && Setting && !Setting->IsFollower() && Setting->bPhysicsAssetCollision && !GetEffectivePhysicsAsset(); },
			[] { return LOCTEXT("IssueNoPhysicsAssetSet", "The mesh has no physics asset, so the preview has no capsules to collide with. Set Physics Asset (Character, on the left), or the character's own is used in the level."); } },
		{ [this] { return Cache && Cache->Data.Particles.Num() > 10000; },
			[this] { return FText::Format(LOCTEXT("IssueParticles", "{0} particles are simulated on this mesh. The target is about 10,000."), FText::AsNumber(Cache->Data.Particles.Num())); } },
		{ [this] { return Cache && (Cache->Data.NonManifoldEdges > 0 || Cache->Data.DegenerateTriangles > 0); },
			[this] { return FText::Format(LOCTEXT("IssueTopology", "The simulated part has {0} non-manifold edges and {1} degenerate triangles. Bending is skipped there."),
				FText::AsNumber(Cache->Data.NonManifoldEdges), FText::AsNumber(Cache->Data.DegenerateTriangles)); } }
	};
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildIssuesBar()
{
	const auto Rules = MakeShared<TArray<FIssueRule>>(BuildIssueRules());
	const FMargin Line(0, 2);
	const TSharedRef<SVerticalBox> Contents = SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(Line)
		[
			SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(16, 3))
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Visibility_Lambda([this]()
				{
					return bMeshValid && bPreviewValid && (!Setting || !Setting->IsFollower()) && Cache && Cache->Data.OriginalParticleCount > 0
						? EVisibility::Visible : EVisibility::Collapsed;
				})
				.Text_Lambda([this]()
				{
					if (!Cache || Cache->Data.OriginalParticleCount <= 0) return FText::GetEmpty();
					const int32 Count = Cache->Data.Particles.Num();
					const int32 Reduction = FMath::RoundToInt(100.f * (1.f - float(Count) / Cache->Data.OriginalParticleCount));
					return FText::Format(LOCTEXT("ProxyParticleSummary", "Simulation particles: {0} / {1} ({2}% reduction)."),
						FText::AsNumber(Count), FText::AsNumber(Cache->Data.OriginalParticleCount), FText::AsNumber(Reduction));
				})
			]
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(STextBlock).AutoWrapText(true)
				.Visibility_Lambda([this] { return bMeshValid && bPreviewValid ? EVisibility::Visible : EVisibility::Collapsed; })
				.Text_Lambda([this]()
				{
					if (Setting && Setting->IsFollower()) return Status;
					return FText::Format(LOCTEXT("PreviewVertices", "{0} / {1} vertices"), FText::AsNumber(SelectedCount), FText::AsNumber(Preview.Selected.Num()));
				})
				.ToolTipText_Lambda([this]()
				{
					if (Setting && Setting->IsFollower()) return Status;
					return FText::Format(LOCTEXT("IssueSummary", "{0} of {1} vertices simulated: {2} pinned, {3} in between, {4} free. Pieces: {5}."),
						SelectedCount, Preview.Selected.Num(), PinnedCount, PartialCount, FreeCount, Preview.Pieces);
				})
			]
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(STextBlock).ColorAndOpacity(FLinearColor(0.35f, 0.8f, 0.4f))
				.Visibility_Lambda([Rules]()
				{
					return Rules->ContainsByPredicate([](const FIssueRule& Rule) { return Rule.IsActive(); })
						? EVisibility::Collapsed : EVisibility::Visible;
				})
				.Text(LOCTEXT("IssueNone", "No problems"))
			]
		];
	for (int32 Index = 0; Index < Rules->Num(); ++Index)
	{
		const TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox)
			.Visibility_Lambda([Rules, Index] { return (*Rules)[Index].IsActive() ? EVisibility::Visible : EVisibility::Collapsed; })
			+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
			[
				SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FLinearColor(1.f, 0.75f, 0.3f))
				.Text_Lambda([Rules, Index] { const FIssueRule& Rule = (*Rules)[Index]; return Rule.IsActive() ? Rule.Message() : FText::GetEmpty(); })
			];
		const FIssueRule& Rule = (*Rules)[Index];
		if (Rule.Fix)
		{
			Row->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0, 0, 0)
			[
				SNew(SButton).Text(Rule.FixLabel).ToolTipText(Rule.FixTip)
				.OnClicked_Lambda([Rules, Index] { (*Rules)[Index].Fix(); return FReply::Handled(); })
			];
		}
		Contents->AddSlot().AutoHeight().Padding(Line)[Row];
	}
	return SNew(SBorder).BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder"))).Padding(FMargin(8, 4))[Contents];
}

#undef LOCTEXT_NAMESPACE
