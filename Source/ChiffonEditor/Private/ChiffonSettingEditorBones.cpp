#include "ChiffonSettingEditorPrivate.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingEditor"

bool FChiffonSettingEditor::IsBonePickEnabled() const
{
	return !IsPickingRange() && bPickBones && ActiveTab == 0 && bMeshValid && Setting && !IsMotionPreview();
}

int32 FChiffonSettingEditor::FindDominantBone(int32 Vertex) const
{
	int32 Bone = INDEX_NONE;
	float Largest = 0.0f;
	if (bMeshValid && CookMesh.Vertices.IsValidIndex(Vertex))
	{
		for (const TPair<int32, float>& Weight : CookMesh.Vertices[Vertex].Weights)
		{
			if (Weight.Value > Largest && CookMesh.BoneNames.IsValidIndex(Weight.Key))
			{
				Largest = Weight.Value;
				Bone = Weight.Key;
			}
		}
	}
	return Bone;
}

TArray<int32> FChiffonSettingEditor::GetBoneWithChildren(int32 Bone) const
{
	TArray<int32> Result;
	const bool bParents = CookMesh.BoneParents.Num() == CookMesh.BoneNames.Num();
	for (int32 Index = 0; Index < CookMesh.BoneNames.Num(); ++Index)
	{
		int32 Up = Index;
		for (int32 Guard = 0; Up != Bone && Up != INDEX_NONE && bParents && Guard < CookMesh.BoneNames.Num(); ++Guard)
		{
			Up = CookMesh.BoneParents.IsValidIndex(Up) ? CookMesh.BoneParents[Up] : INDEX_NONE;
		}
		if (Up == Bone)
		{
			Result.Add(Index);
		}
	}
	return Result;
}

TArray<int32> FChiffonSettingEditor::CountBoneVertices() const
{
	TArray<int32> Counts;
	Counts.Init(0, CookMesh.BoneNames.Num());
	if (!bMeshValid)
	{
		return Counts;
	}
	for (const FChiffonCookVertex& Vertex : CookMesh.Vertices)
	{
		// The same test as the cook: the bones only narrow the vertices of the material slots.
		if (!Vertex.bEnabled || (Setting && !Setting->MaterialSlots.IsEmpty() && !Setting->MaterialSlots.Contains(Vertex.MaterialSlot)))
		{
			continue;
		}
		for (const TPair<int32, float>& Weight : Vertex.Weights)
		{
			if (Weight.Value > 0.0f && Counts.IsValidIndex(Weight.Key))
			{
				++Counts[Weight.Key];
			}
		}
	}
	return Counts;
}

void FChiffonSettingEditor::SetSelectionBones(const TArray<FName>& Bones)
{
	if (!Setting || Setting->SelectionBones == Bones)
	{
		return;
	}
	// Through the normal property-change path: undo, preview and cache rebuild.
	const FScopedTransaction Transaction(LOCTEXT("SetSelectionBones", "Change Chiffon Swing Bones"));
	Setting->Modify();
	Setting->SelectionBones = Bones;
	FPropertyChangedEvent Event(FindFProperty<FProperty>(UChiffonSetting::StaticClass(), GET_MEMBER_NAME_CHECKED(UChiffonSetting, SelectionBones)), EPropertyChangeType::ValueSet);
	Setting->PostEditChangeProperty(Event);
}

void FChiffonSettingEditor::ChangeSelectionBones(int32 Bone, bool bWithChildren, bool bAdd)
{
	if (!Setting || !CookMesh.BoneNames.IsValidIndex(Bone))
	{
		return;
	}
	TArray<FName> Bones = Setting->SelectionBones;
	for (const int32 Index : bWithChildren ? GetBoneWithChildren(Bone) : TArray<int32>({ Bone }))
	{
		if (bAdd)
		{
			Bones.AddUnique(CookMesh.BoneNames[Index]);
		}
		else
		{
			Bones.Remove(CookMesh.BoneNames[Index]);
		}
	}
	SetSelectionBones(Bones);
}

bool FChiffonSettingEditor::PickHoverBone(bool bWithChildren)
{
	const int32 Bone = bHover ? FindDominantBone(HoverVertex) : INDEX_NONE;
	if (!Setting || Bone == INDEX_NONE)
	{
		return false;
	}
	ChangeSelectionBones(Bone, bWithChildren, !Setting->SelectionBones.Contains(CookMesh.BoneNames[Bone]));
	return true;
}

void FChiffonSettingEditor::UpdateBoneHighlight()
{
	const int32 Bone = bHover && IsBonePickEnabled() ? FindDominantBone(HoverVertex) : INDEX_NONE;
	if (Bone != HighlightBone)
	{
		HighlightBone = Bone;
		if (bMeshValid && View != EChiffonMaskView::Model)
		{
			RebuildOverlayColors();
		}
	}
}

void FChiffonSettingEditor::RebuildSelectionBones()
{
	if (BoneMenuList)
	{
		RefreshBoneMenu();
	}
	if (!SelectionBonesBox)
	{
		return;
	}
	SelectionBonesBox->ClearChildren();
	if (!Setting)
	{
		return;
	}
	if (Setting->SelectionBones.IsEmpty())
	{
		SelectionBonesBox->AddSlot().AutoHeight().Padding(12, 1, 0, 1)
		[
			SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Text(LOCTEXT("NoSelectionBones", "No bones: every vertex of the material slots swings."))
		];
		return;
	}
	const TArray<int32> Counts = CountBoneVertices();
	for (const FName Name : Setting->SelectionBones)
	{
		const int32 Bone = CookMesh.BoneNames.IndexOfByKey(Name);
		const bool bMissing = bMeshValid && Bone == INDEX_NONE;
		SelectionBonesBox->AddSlot().AutoHeight().Padding(12, 0, 0, 0)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
			[
				SNew(STextBlock).Text(FText::FromName(Name))
				.ColorAndOpacity(bMissing ? FSlateColor(FLinearColor(1.0f, 0.3f, 0.3f)) : FSlateColor::UseForeground())
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0, 4, 0)
			[
				SNew(STextBlock).ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.Text(bMissing ? LOCTEXT("BoneMissing", "not in this mesh")
					: FText::Format(LOCTEXT("BoneVertexCount", "{0} vertices"), Counts.IsValidIndex(Bone) ? Counts[Bone] : 0))
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), TEXT("SimpleButton")).ContentPadding(FMargin(2))
				.ToolTipText(LOCTEXT("RemoveBoneTip", "Remove this bone from the list."))
				.OnClicked_Lambda([this, Name]()
				{
					if (Setting)
					{
						TArray<FName> Bones = Setting->SelectionBones;
						Bones.Remove(Name);
						SetSelectionBones(Bones);
					}
					return FReply::Handled();
				})
				[
					SNew(SImage).Image(FAppStyle::GetBrush(TEXT("Icons.Delete"))).ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
		];
	}
}

void FChiffonSettingEditor::RefreshBoneMenu()
{
	const int32 NumBones = CookMesh.BoneNames.Num();
	BoneMenuCounts = CountBoneVertices();
	BoneMenuDepths.Init(0, NumBones);
	BoneMenuItems.Reset();
	// Hierarchy order, so the indent shows the parent of each bone.
	TArray<int32> Order;
	if (CookMesh.BoneParents.Num() == NumBones)
	{
		TArray<TArray<int32>> Children;
		Children.SetNum(NumBones);
		TArray<int32> Stack;
		for (int32 Bone = NumBones - 1; Bone >= 0; --Bone)
		{
			const int32 Parent = CookMesh.BoneParents[Bone];
			if (Children.IsValidIndex(Parent) && Parent != Bone)
			{
				Children[Parent].Insert(Bone, 0);
			}
			else
			{
				Stack.Add(Bone);
			}
		}
		while (!Stack.IsEmpty() && Order.Num() < NumBones)
		{
			const int32 Bone = Stack.Pop();
			Order.Add(Bone);
			for (int32 Child = Children[Bone].Num() - 1; Child >= 0; --Child)
			{
				BoneMenuDepths[Children[Bone][Child]] = BoneMenuDepths[Bone] + 1;
				Stack.Add(Children[Bone][Child]);
			}
		}
	}
	else
	{
		for (int32 Bone = 0; Bone < NumBones; ++Bone)
		{
			Order.Add(Bone);
		}
	}
	int32 MinDepth = MAX_int32;
	for (const int32 Bone : Order)
	{
		const bool bListed = Setting && Setting->SelectionBones.Contains(CookMesh.BoneNames[Bone]);
		if ((bShowAllBones || bListed || BoneMenuCounts[Bone] > 0)
			&& (BoneMenuFilter.IsEmpty() || CookMesh.BoneNames[Bone].ToString().Contains(BoneMenuFilter)))
		{
			BoneMenuItems.Add(MakeShared<int32>(Bone));
			MinDepth = FMath::Min(MinDepth, BoneMenuDepths[Bone]);
		}
	}
	for (int32& Depth : BoneMenuDepths)
	{
		Depth = FMath::Clamp(Depth - (MinDepth == MAX_int32 ? 0 : MinDepth), 0, 12);
	}
	if (BoneMenuList)
	{
		BoneMenuList->RequestListRefresh();
	}
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildBoneMenu()
{
	BoneMenuFilter.Reset();
	RefreshBoneMenu();
	return SNew(SBox).WidthOverride(360.0f).HeightOverride(420.0f).Padding(6.0f)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SSearchBox)
			.OnTextChanged_Lambda([this](const FText& Text) { BoneMenuFilter = Text.ToString(); RefreshBoneMenu(); })
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
		[
			SNew(SCheckBox)
			.ToolTipText(LOCTEXT("ShowAllBonesTip", "Off = only bones that move vertices of this swing's material slots."))
			.IsChecked_Lambda([this]() { return bShowAllBones ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bShowAllBones = State == ECheckBoxState::Checked; RefreshBoneMenu(); })
			[SNew(STextBlock).Text(LOCTEXT("ShowAllBones", "Show all bones"))]
		]
		+ SVerticalBox::Slot().FillHeight(1.0f)
		[
			SAssignNew(BoneMenuList, SListView<TSharedPtr<int32>>)
			.ListItemsSource(&BoneMenuItems)
			.SelectionMode(ESelectionMode::None)
			.OnGenerateRow_Lambda([this](TSharedPtr<int32> Item, const TSharedRef<STableViewBase>& Owner)
			{
				const int32 Bone = *Item;
				const FName Name = CookMesh.BoneNames.IsValidIndex(Bone) ? CookMesh.BoneNames[Bone] : NAME_None;
				return SNew(STableRow<TSharedPtr<int32>>, Owner)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(BoneMenuDepths.IsValidIndex(Bone) ? BoneMenuDepths[Bone] * 10.0f : 0.0f, 0, 0, 0)
					[
						SNew(SCheckBox)
						.IsChecked_Lambda([this, Name]() { return Setting && Setting->SelectionBones.Contains(Name) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
						.OnCheckStateChanged_Lambda([this, Bone](ECheckBoxState State)
						{
							ChangeSelectionBones(Bone, FSlateApplication::Get().GetModifierKeys().IsShiftDown(), State == ECheckBoxState::Checked);
						})
						[SNew(STextBlock).Text(FText::FromName(Name))]
					]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0, 4, 0)
					[
						SNew(STextBlock).ColorAndOpacity(FSlateColor::UseSubduedForeground())
						.Text(FText::AsNumber(BoneMenuCounts.IsValidIndex(Bone) ? BoneMenuCounts[Bone] : 0))
					]
				];
			})
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 0)
		[
			SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Text(LOCTEXT("BoneMenuHelp", "The number is how many vertices of this swing's material slots the bone moves. Shift + click: also the bones below it."))
		]
	];
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildSelectionBonesPanel()
{
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 8, 0, 2)
		[
			SNew(STextBlock).Text(LOCTEXT("SelectionBones", "Only Vertices Weighted To"))
			.ToolTipText(LOCTEXT("SelectionBonesTip", "If bones are listed, only vertices skinned to them swing (for example the skirt bones). Pick them in the preview, or from the list of bones."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(12, 2, 0, 4)
		[
			SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(8.0, 4.0))
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.ToolTipText(LOCTEXT("PickBonesTip", "Click the mesh in the preview to add the bone that moves that place, or to remove it. Shift + click also takes the bones below it. The vertices of the bone under the mouse light up."))
				.IsChecked_Lambda([this]() { return bPickBones ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State)
				{
					bPickBones = State == ECheckBoxState::Checked;
					if (bPickBones && View == EChiffonMaskView::Model)
					{
						// The highlight is drawn on the colored views.
						SetView(EChiffonMaskView::Selection);
					}
					UpdateBoneHighlight();
					RedrawPreview();
				})
				[SNew(STextBlock).Text(LOCTEXT("PickBones", "Pick in the preview"))]
			]
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(SComboButton)
				.ToolTipText(LOCTEXT("AddBonesTip", "Check bones in a list. It shows the bones that move this swing's material slots."))
				.OnGetMenuContent(FOnGetContent::CreateSP(this, &FChiffonSettingEditor::BuildBoneMenu))
				.OnMenuOpenChanged_Lambda([this](bool bOpen) { if (!bOpen) { BoneMenuList.Reset(); } })
				.ButtonContent()[SNew(STextBlock).Text(LOCTEXT("AddBones", "Add Bones"))]
			]
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(SButton).Text(LOCTEXT("ClearBones", "Clear"))
				.ToolTipText(LOCTEXT("ClearBonesTip", "Removes all bones: every vertex of the material slots swings."))
				.IsEnabled_Lambda([this]() { return Setting && !Setting->SelectionBones.IsEmpty(); })
				.OnClicked_Lambda([this]() { SetSelectionBones(TArray<FName>()); return FReply::Handled(); })
			]
		]
		+ SVerticalBox::Slot().AutoHeight()[SAssignNew(SelectionBonesBox, SVerticalBox)];
}

TArray<FName> FChiffonSettingEditor::GetPhysicsAssetBones() const
{
	TArray<FName> Bones;
	const UPhysicsAsset* Asset = GetEffectivePhysicsAsset();
	if (Asset && PreviewComponent) for (const USkeletalBodySetup* BodySetup : Asset->SkeletalBodySetups)
	{
		if (BodySetup && (!BodySetup->AggGeom.SphereElems.IsEmpty() || !BodySetup->AggGeom.SphylElems.IsEmpty())
			&& PreviewComponent->GetBoneIndex(BodySetup->BoneName) != INDEX_NONE) Bones.AddUnique(BodySetup->BoneName);
	}
	return Bones;
}

FReply FChiffonSettingEditor::SetBonesFromPhysicsAsset()
{
	const TArray<FName> Bones = GetPhysicsAssetBones();
	if (!Setting || Bones.IsEmpty() || Setting->CollisionBones == Bones) return FReply::Handled();
	const FScopedTransaction Transaction(LOCTEXT("SetPhysicsAssetBonesTransaction", "Set Chiffon Bones From Physics Asset"));
	Setting->Modify();
	FProperty* Property = FindFProperty<FProperty>(UChiffonSetting::StaticClass(), GET_MEMBER_NAME_CHECKED(UChiffonSetting, CollisionBones));
	Setting->PreEditChange(Property);
	Setting->CollisionBones = Bones;
	FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
	Setting->PostEditChangeProperty(Event);
	TabDetails[3]->ForceRefresh();
	RedrawPreview();
	return FReply::Handled();
}

#undef LOCTEXT_NAMESPACE
