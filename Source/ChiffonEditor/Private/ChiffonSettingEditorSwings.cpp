#include "ChiffonSettingEditorPrivate.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingEditor"

static FText CategoryName(EChiffonCardMode Mode)
{
	return StaticEnum<EChiffonCardMode>()->GetDisplayNameTextByValue(int64(Mode));
}

FText FChiffonSettingEditor::GetSwingName(int32 Index) const
{
	const UChiffonSetting* Swing = Deformer && Deformer->Settings.IsValidIndex(Index) ? Deformer->Settings[Index].Get() : nullptr;
	if (!Swing)
	{
		return FText::GetEmpty();
	}
	return Swing->SwingName.IsEmpty() ? FText::Format(LOCTEXT("SwingUnnamed", "Swing {0}"), Index + 1) : FText::FromString(Swing->SwingName);
}

void FChiffonSettingEditor::SelectSwing(int32 Index, bool bForce)
{
	if (IsPickingRange() && Index != SelectedSwing) CancelRangePick();
	UChiffonSetting* NewSetting = Deformer && Deformer->Settings.IsValidIndex(Index) ? Deformer->Settings[Index].Get() : nullptr;
	if (NewSetting && SwingFilter != INDEX_NONE && SwingFilter != int32(NewSetting->Mode))
	{
		SwingFilter = int32(NewSetting->Mode);
		RebuildSwingItems();
	}
	if (bStroking)
	{
		EndStroke();
	}
	SelectedSwing = NewSetting ? Index : INDEX_NONE;
	if (NewSetting != Setting || bForce)
	{
		Setting = NewSetting;
		if (Setting && Setting->IsFollower()) { ActiveTab = 0; View = EChiffonMaskView::Selection; }
		if (Setting)
		{
			Setting->SetFlags(RF_Transactional);
		}
		for (const TSharedPtr<IDetailsView>& Details : TabDetails)
		{
			if (Details)
			{
				Details->SetObject(Setting);
			}
		}
		if (LayerDetails)
		{
			LayerDetails->SetObject(Setting);
		}
		SelectedLayer = Setting && !Setting->MaskLayers.IsEmpty() ? 0 : INDEX_NONE;
		SoloLayer = INDEX_NONE;
		ShownLayerKey = INDEX_NONE;
		if (View == EChiffonMaskView::Layer)
		{
			View = EChiffonMaskView::FinalMask;
		}
		RefreshLayerList();
		RebuildCollisionGroups();
		RebuildSelectionBones();
		RefreshMask();
	}
	if (SwingList)
	{
		if (const auto* Item = SwingItems.FindByPredicate([this](const auto& Entry) { return *Entry == SelectedSwing; }))
		{
			SwingList->SetSelection(*Item, ESelectInfo::Direct);
		}
		else
		{
			SwingList->ClearSelection();
		}
	}
}

void FChiffonSettingEditor::RebuildSwingItems()
{
	SwingItems.Reset();
	for (int32 Index = 0; Deformer && Index < Deformer->Settings.Num(); ++Index)
	{
		const UChiffonSetting* Swing = Deformer->Settings[Index];
		if (Swing && (SwingFilter == INDEX_NONE || int32(Swing->Mode) == SwingFilter))
		{
			SwingItems.Add(MakeShared<int32>(Index));
		}
	}
	if (SwingList) SwingList->RequestListRefresh();
}

void FChiffonSettingEditor::RefreshSwingList()
{
	RebuildSwingItems();
	const int32 Found = Deformer ? Deformer->Settings.IndexOfByKey(Setting) : INDEX_NONE;
	const int32 Preferred = Found != INDEX_NONE ? Found : SelectedSwing;
	int32 Next = INDEX_NONE;
	for (const auto& Item : SwingItems)
	{
		Next = *Item;
		if (Next >= Preferred) break;
	}
	SelectSwing(Next);
	RebuildCollisionGroups();
}

void FChiffonSettingEditor::ApplySwingOrder(const TArray<UChiffonSetting*>& NewSettings)
{
	UChiffonAutomationLibrary::ApplySwingOrder(Deformer, NewSettings);
}

void FChiffonSettingEditor::SwingsChanged()
{
	CancelRangePick();
	UChiffonCookLibrary::InvalidateChecks();
	ResolveTarget();
	RefreshSwingList();
	ScheduleCacheRebuild();
}

UChiffonSetting* FChiffonSettingEditor::CreateSwingForMode(EChiffonCardMode Mode)
{
	UChiffonSetting* Swing = NewObject<UChiffonSetting>(Deformer, NAME_None, RF_Transactional);
	Swing->Mode = Mode;
	// Set the starting value only at creation. Older assets can omit the shared class default of 1.
	if (Mode == EChiffonCardMode::SoftBody)
	{
		Swing->WindResponse = 0.2f;
	}
	return Swing;
}

void FChiffonSettingEditor::AddSwing(int32 Template, EChiffonCardMode Mode)
{
	if (!Deformer)
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("AddSwing", "Add Chiffon Swing"));
	Deformer->Modify();
	UChiffonSetting* Swing = CreateSwingForMode(Mode);
	if (Mode == EChiffonCardMode::SoftBody) Swing->Selection = EChiffonSelection::ManualVertices;
	Swing->SwingName = FText::Format(LOCTEXT("SwingUnnamed", "Swing {0}"), Deformer->Settings.Num() + 1).ToString();
	Deformer->Settings.Add(Swing);
	SwingsChanged();
	SelectSwing(Deformer->Settings.Num() - 1);
	if (Template >= 0 && Template <= int32(EChiffonMaskTemplate::AllPinned) && bPreviewValid)
	{
		ApplyTemplate(EChiffonMaskTemplate(Template));
		if (bPreviewValid && Preview.UnpinnedPieces > 0)
		{
			FixUnpinnedPieces();
		}
	}
}

void FChiffonSettingEditor::DuplicateSwing(const UChiffonSetting* Source)
{
	if (!Deformer || !Source)
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("DuplicateSwing", "Copy Chiffon Swing"));
	Deformer->Modify();
	UChiffonSetting* Swing = DuplicateObject<UChiffonSetting>(Source, Deformer);
	Swing->ClearFlags(RF_Public | RF_Standalone);
	Swing->SetFlags(RF_Transactional);
	if (Source->GetOuter() != Deformer)
	{
		// Indices of another character's swings mean nothing here.
		Swing->CollisionGroups.Reset();
		Swing->FollowTarget = INDEX_NONE;
	}
	Deformer->Settings.Add(Swing);
	SwingsChanged();
	SelectSwing(Deformer->Settings.Num() - 1);
}

void FChiffonSettingEditor::RemoveSwing(int32 Index)
{
	if (!Deformer || !Deformer->Settings.IsValidIndex(Index))
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("RemoveSwing", "Remove Chiffon Swing"));
	Deformer->Modify();
	TArray<UChiffonSetting*> NewSettings;
	for (int32 Other = 0; Other < Deformer->Settings.Num(); ++Other)
	{
		if (Other != Index)
		{
			NewSettings.Add(Deformer->Settings[Other]);
		}
	}
	ApplySwingOrder(NewSettings);
	SwingsChanged();
}

void FChiffonSettingEditor::MoveSwing(int32 From, int32 InsertBefore)
{
	if (!Deformer || !Deformer->Settings.IsValidIndex(From) || InsertBefore == From || InsertBefore == From + 1)
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("MoveSwing", "Move Chiffon Swing"));
	Deformer->Modify();
	TArray<UChiffonSetting*> NewSettings;
	for (UChiffonSetting* Swing : Deformer->Settings)
	{
		NewSettings.Add(Swing);
	}
	UChiffonSetting* Moved = NewSettings[From];
	NewSettings.RemoveAt(From);
	NewSettings.Insert(Moved, FMath::Clamp(InsertBefore > From ? InsertBefore - 1 : InsertBefore, 0, NewSettings.Num()));
	ApplySwingOrder(NewSettings);
	SwingsChanged();
}

TSharedRef<ITableRow> FChiffonSettingEditor::MakeSwingRow(TSharedPtr<int32> Item, const TSharedRef<STableViewBase>& Owner)
{
	const int32 Index = *Item;
	auto Swing = [this, Index]() { return Deformer && Deformer->Settings.IsValidIndex(Index) ? Deformer->Settings[Index].Get() : nullptr; };
	// Sets one of the on/off values of the row's swing, through the normal property-change path (undo, cache rebuild).
	auto SetFlag = [this, Swing](FName PropertyName, bool bValue, const FText& Description)
	{
		UChiffonSetting* Found = Swing();
		FBoolProperty* Property = FindFProperty<FBoolProperty>(UChiffonSetting::StaticClass(), PropertyName);
		if (Found && Property && Property->GetPropertyValue_InContainer(Found) != bValue)
		{
			const FScopedTransaction Transaction(Description);
			Found->Modify();
			Property->SetPropertyValue_InContainer(Found, bValue);
			FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
			Found->PostEditChangeProperty(Event);
		}
	};
	return SNew(STableRow<TSharedPtr<int32>>, Owner)
		.OnDragDetected_Lambda([this, Index](const FGeometry&, const FPointerEvent& Event)
		{
			return Event.IsMouseButtonDown(EKeys::LeftMouseButton) ? FReply::Handled().BeginDragDrop(FChiffonRowDragOp::Make(Index, GetSwingName(Index), true)) : FReply::Unhandled();
		})
		.OnCanAcceptDrop_Lambda([](const FDragDropEvent& Event, EItemDropZone Zone, TSharedPtr<int32>)
		{
			const TSharedPtr<FChiffonRowDragOp> Operation = Event.GetOperationAs<FChiffonRowDragOp>();
			return Operation.IsValid() && Operation->bSwing ? TOptional<EItemDropZone>(Zone == EItemDropZone::OntoItem ? EItemDropZone::BelowItem : Zone) : TOptional<EItemDropZone>();
		})
		.OnAcceptDrop_Lambda([this, Index](const FDragDropEvent& Event, EItemDropZone Zone, TSharedPtr<int32>)
		{
			const TSharedPtr<FChiffonRowDragOp> Operation = Event.GetOperationAs<FChiffonRowDragOp>();
			if (Operation.IsValid() && Operation->bSwing)
			{
				MoveSwing(Operation->Index, Zone == EItemDropZone::AboveItem ? Index : Index + 1);
				return FReply::Handled();
			}
			return FReply::Unhandled();
		})
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2, 0, 4, 0)
			[
				SNew(SImage).Image(FAppStyle::GetBrush(TEXT("Icons.DragHandle"))).ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.ToolTipText(LOCTEXT("SwingDragTip", "Drag to change the order. A vertex claimed by several swings belongs to the upper one."))
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 4, 0)
			[
				SNew(SCheckBox)
				.ToolTipText(LOCTEXT("SwingEnabledTip", "Off = this swing is not simulated. Its vertices follow the skin, or belong to a swing below that also claims them."))
				.IsChecked_Lambda([Swing]() { const UChiffonSetting* Found = Swing(); return Found && Found->bEnabled ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([SetFlag](ECheckBoxState State)
				{
					SetFlag(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bEnabled), State == ECheckBoxState::Checked, LOCTEXT("SetSwingEnabled", "Turn Chiffon Swing On Or Off"));
				})
			]
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(0, 3)
			[
				SNew(SInlineEditableTextBlock)
				.ColorAndOpacity_Lambda([Swing]() { const UChiffonSetting* Found = Swing(); return Found && !Found->bEnabled ? FSlateColor::UseSubduedForeground() : FSlateColor::UseForeground(); })
				.ToolTipText(LOCTEXT("SwingRenameTip", "Double-click to rename."))
				.Text_Lambda([this, Index]() { return GetSwingName(Index); })
				.OnTextCommitted_Lambda([this, Index](const FText& Text, ETextCommit::Type)
				{
					UChiffonSetting* Swing = Deformer && Deformer->Settings.IsValidIndex(Index) ? Deformer->Settings[Index].Get() : nullptr;
					const FString Name = Text.ToString().TrimStartAndEnd();
					if (Swing && !Name.IsEmpty() && Name != Swing->SwingName)
					{
						const FScopedTransaction Transaction(LOCTEXT("RenameSwing", "Rename Chiffon Swing"));
						Swing->Modify();
						Swing->SwingName = Name;
						RebuildCollisionGroups();
					}
				})
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(STextBlock).ColorAndOpacity(FSlateColor::UseSubduedForeground()).Text_Lambda([Swing]()
				{
					const auto* Found = Swing();
					return Found ? CategoryName(Found->Mode) : FText::GetEmpty();
				})
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), TEXT("SimpleButton")).ContentPadding(FMargin(2))
				.ToolTipText(LOCTEXT("SwingRemoveTip", "Removes this swing. Ctrl+Z brings it back."))
				.OnClicked_Lambda([this, Index]() { RemoveSwing(Index); return FReply::Handled(); })
				[
					SNew(SImage).Image(FAppStyle::GetBrush(TEXT("Icons.Delete"))).ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
		];
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildAddSwingMenu()
{
	FMenuBuilder Menu(true, nullptr);
	auto Add = [this, &Menu](const FText& Label, const FText& Tip, int32 Template, EChiffonCardMode Mode = EChiffonCardMode::Simulate)
	{
		Menu.AddMenuEntry(Label, Tip, FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FChiffonSettingEditor::AddSwing, Template, Mode)));
	};
	auto AddPick = [this, &Menu](EChiffonCardMode Mode)
	{
		Menu.AddMenuEntry(LOCTEXT("PickRangeMenu", "Select on Model"), LOCTEXT("PickRangeMenuTip", "Click a part in the preview to create a swing from it."), FSlateIcon(),
			FUIAction(FExecuteAction::CreateSP(this, &FChiffonSettingEditor::BeginRangePick, Mode),
				FCanExecuteAction::CreateLambda([this]() { return bMeshValid && !Comparison.Active() && !IsPickingRange(); })));
	};
	Menu.BeginSection(NAME_None, CategoryName(EChiffonCardMode::Simulate));
	AddPick(EChiffonCardMode::Simulate);
	Menu.AddMenuEntry(LOCTEXT("GenerateChains", "Generate from Bone Chains..."),
		LOCTEXT("GenerateChainsTip", "Select weighted accessory branches to create cloth swings with root pins."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &FChiffonSettingEditor::OpenBoneChains),
			FCanExecuteAction::CreateLambda([this]() { return bMeshValid && !Comparison.Active() && !IsPickingRange(); })));
	Add(LOCTEXT("TemplateSkirt", "Skirt"), LOCTEXT("TemplateSkirtTip", "Pinned at the top of the simulated part, free from 60% of its height down."), int32(EChiffonMaskTemplate::Skirt));
	Add(LOCTEXT("TemplateLong", "Cape / Long Cloth"), LOCTEXT("TemplateLongTip", "Pinned only near the top, free from 25% of the height down."), int32(EChiffonMaskTemplate::LongCloth));
	Add(LOCTEXT("TemplateEdges", "Frills / Free Edges"), LOCTEXT("TemplateEdgesTip", "Open edges are free; 3 cm or more inside the edge is pinned."), int32(EChiffonMaskTemplate::FreeEdges));
	Add(LOCTEXT("SwingEmpty", "Empty"), LOCTEXT("SwingEmptyTip", "No pin layers; everything is free until you add layers or paint."), INDEX_NONE);
	Menu.EndSection();
	Menu.BeginSection(NAME_None, CategoryName(EChiffonCardMode::SoftBody));
	AddPick(EChiffonCardMode::SoftBody);
	Add(LOCTEXT("SwingEmpty", "Empty"), FText::GetEmpty(), INDEX_NONE, EChiffonCardMode::SoftBody);
	Menu.EndSection();
	Menu.BeginSection(NAME_None, LOCTEXT("CopySwingSection", "Copy"));
	Menu.AddMenuEntry(LOCTEXT("SwingDuplicate", "Duplicate The Selected Swing"), LOCTEXT("SwingDuplicateTip", "Adds a copy of the selected swing."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([this]() { DuplicateSwing(Setting); }), FCanExecuteAction::CreateLambda([this]() { return Setting != nullptr; })));
	Menu.AddSubMenu(LOCTEXT("SwingCopyFrom", "Copy From Another Character"), LOCTEXT("SwingCopyFromTip", "Adds copies of all swings of another Chiffon asset. Remove the ones you do not need."),
		FNewMenuDelegate::CreateLambda([this](FMenuBuilder& SubMenu)
		{
			FAssetPickerConfig Config;
			Config.Filter.ClassPaths.Add(UChiffonDeformer::StaticClass()->GetClassPathName());
			Config.Filter.bRecursiveClasses = true;
			Config.InitialAssetViewType = EAssetViewType::List;
			Config.bAllowNullSelection = false;
			Config.OnAssetSelected = FOnAssetSelected::CreateLambda([this](const FAssetData& Asset)
			{
				FSlateApplication::Get().DismissAllMenus();
				const UChiffonDeformer* Other = Cast<UChiffonDeformer>(Asset.GetAsset());
				if (Other && Other != Deformer)
				{
					const FScopedTransaction Transaction(LOCTEXT("CopySwings", "Copy Chiffon Swings"));
					for (const UChiffonSetting* Swing : Other->Settings)
					{
						DuplicateSwing(Swing);
					}
				}
			});
			FContentBrowserModule& ContentBrowser = FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));
			SubMenu.AddWidget(SNew(SBox).WidthOverride(300.0f).HeightOverride(300.0f)[ContentBrowser.Get().CreateAssetPicker(Config)], FText::GetEmpty(), true);
		}));
	Menu.EndSection();
	return Menu.MakeWidget();
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildSwingPanel()
{
	FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	FDetailsViewArgs Args;
	Args.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	Args.bHideSelectionTip = true;
	Args.bAllowSearch = false;
	Args.bShowOptions = false;
	CharacterDetails = PropertyModule.CreateDetailView(Args);
	ConfigurePhysicsAssetDetails();
	CharacterDetails->SetObject(Deformer);

	SAssignNew(SwingList, SListView<TSharedPtr<int32>>)
		.ListItemsSource(&SwingItems)
		.SelectionMode(ESelectionMode::Single)
		.OnGenerateRow_Raw(this, &FChiffonSettingEditor::MakeSwingRow)
		.OnSelectionChanged_Lambda([this](TSharedPtr<int32> Item, ESelectInfo::Type Info)
		{
			if (Info != ESelectInfo::Direct && Item)
			{
				SelectSwing(*Item);
			}
		});
	RefreshSwingList();

	return MakePanel(
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)[MakeHeading(LOCTEXT("SwingsHeading", "Swings"))]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SComboButton)
				.IsEnabled_Lambda([this]() { return Deformer != nullptr; })
				.ButtonContent()[SNew(STextBlock).Text(LOCTEXT("AddSwingButton", "Add"))]
				.OnGetMenuContent_Raw(this, &FChiffonSettingEditor::BuildAddSwingMenu)
			]
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SSegmentedControl<int32>)
			.Value_Lambda([this]() { return SwingFilter; })
			.OnValueChanged_Lambda([this](int32 Value) { SwingFilter = Value; RefreshSwingList(); })
			+ SSegmentedControl<int32>::Slot(INDEX_NONE).Text(LOCTEXT("AllSwingCategories", "All"))
			+ SSegmentedControl<int32>::Slot(int32(EChiffonCardMode::Simulate)).Text(CategoryName(EChiffonCardMode::Simulate))
			+ SSegmentedControl<int32>::Slot(int32(EChiffonCardMode::SoftBody)).Text(CategoryName(EChiffonCardMode::SoftBody))
			+ SSegmentedControl<int32>::Slot(int32(EChiffonCardMode::Follow)).Text(CategoryName(EChiffonCardMode::Follow))
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SBorder).BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.DarkGroupBorder"))).Padding(2.0f)[SwingList.ToSharedRef()]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Text(LOCTEXT("SwingsHint", "One swing per part that moves by itself (skirt, ribbon, sleeves). Select one to edit it on the right."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 12, 0, 4)[MakeHeading(LOCTEXT("CharacterHeading", "Character"))]
		+ SVerticalBox::Slot().AutoHeight()
		[
			MakeChiffonExecutionStatus(TAttribute<FText>::CreateLambda([this]()
			{
				const auto* Instance = GetPreviewDeformerInstance();
				return Instance ? FText::FromString(Instance->GetExecutionStatus()) : LOCTEXT("NoSolverInstance", "No active cloth instance");
			}))
		]
		+ SVerticalBox::Slot().AutoHeight()[CharacterDetails.ToSharedRef()]);
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildFollowTargetMenu()
{
	FMenuBuilder Menu(true, nullptr);
	auto AddTarget = [&](int32 Target, FText Label)
	{
		Menu.AddMenuEntry(Label, FText::GetEmpty(), FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([this, Target]()
		{
			if (!Setting || Setting->FollowTarget == Target) return;
			const FScopedTransaction Transaction(LOCTEXT("ChangeFollowTarget", "Change follow target"));
			Setting->Modify();
			Setting->FollowTarget = Target;
			FPropertyChangedEvent Event(FindFProperty<FProperty>(UChiffonSetting::StaticClass(), GET_MEMBER_NAME_CHECKED(UChiffonSetting, FollowTarget)));
			Setting->PostEditChangeProperty(Event);
		})));
	};
	AddTarget(INDEX_NONE, LOCTEXT("NoFollowTarget", "None"));
	for (int32 Index = 0; Deformer && Index < Deformer->Settings.Num(); ++Index)
	{
		const UChiffonSetting* Card = Deformer->Settings[Index];
		if (Card && Card != Setting && Card->bEnabled && !Card->IsFollower()) AddTarget(Index, GetSwingName(Index));
	}
	return Menu.MakeWidget();
}

void FChiffonSettingEditor::RebuildCollisionGroups()
{
	if (!CollisionGroupsBox)
	{
		return;
	}
	CollisionGroupsBox->ClearChildren();
	if (!Deformer || !Setting || Deformer->Settings.Num() < 2)
	{
		return;
	}
	CollisionGroupsBox->AddSlot().AutoHeight().Padding(0, 0, 0, 2)
	[
		SNew(STextBlock).Text(LOCTEXT("CollideWithSwings", "Collide with these swings"))
		.ToolTipText(LOCTEXT("CollideWithSwingsTip", "This swing is pushed out of the triangles of the checked swings (for example an apron over a skirt)."))
	];
	for (int32 Index = 0; Index < Deformer->Settings.Num(); ++Index)
	{
		if (Index == SelectedSwing || !Deformer->Settings[Index] || Deformer->Settings[Index]->IsFollower())
		{
			continue;
		}
		CollisionGroupsBox->AddSlot().AutoHeight().Padding(12, 1, 0, 1)
		[
			SNew(SCheckBox)
			.IsChecked_Lambda([this, Index]() { return Setting && Setting->CollisionGroups.Contains(Index) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this, Index](ECheckBoxState State)
			{
				if (!Setting)
				{
					return;
				}
				const FScopedTransaction Transaction(LOCTEXT("SetCollideWith", "Change Chiffon Swing Collision"));
				Setting->Modify();
				if (State == ECheckBoxState::Checked)
				{
					Setting->CollisionGroups.AddUnique(Index);
				}
				else
				{
					Setting->CollisionGroups.Remove(Index);
				}
				// Read when the simulation starts.
				ResetCloth();
			})
			[SNew(STextBlock).Text_Lambda([this, Index]() { return GetSwingName(Index); })]
		];
		if (Setting->Mode == EChiffonCardMode::SoftBody || Deformer->Settings[Index]->Mode == EChiffonCardMode::SoftBody)
		{
			CollisionGroupsBox->AddSlot().AutoHeight().Padding(30,0,0,2)
			[
				SNew(SCheckBox)
				.IsChecked_Lambda([this,Index]() { return Setting && Setting->CollisionGroups.Contains(Index) &&
					Deformer->Settings[Index]->CollisionGroups.Contains(SelectedSwing) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this,Index](ECheckBoxState State)
				{
					const FScopedTransaction Transaction(LOCTEXT("SoftReciprocal", "Change two-way contact"));
					auto* Other = Deformer->Settings[Index].Get();
					Other->Modify();
					if (State == ECheckBoxState::Checked)
					{
						Setting->Modify();
						Setting->CollisionGroups.AddUnique(Index);
						Other->CollisionGroups.AddUnique(SelectedSwing);
					}
					else Other->CollisionGroups.Remove(SelectedSwing);
					ResetCloth();
				})
				[SNew(STextBlock).Text(LOCTEXT("SoftTwoWay", "Two-way contact"))]
			];
		}
	}
}

#undef LOCTEXT_NAMESPACE
