#include "ChiffonSettingEditorPrivate.h"
#include "Widgets/Layout/SExpandableArea.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingEditor"

/** Details of the listed categories of a setting only. Motion keeps its preset rows. */
class FChiffonCategoryDetails : public IDetailCustomization
{
public:
	explicit FChiffonCategoryDetails(TArray<FName> InKeep) : Keep(MoveTemp(InKeep)) {}

	virtual void CustomizeDetails(IDetailLayoutBuilder& Layout) override
	{
		// Category names, order and the motion presets come from the setting's own customization.
		Shared = FChiffonSettingDetails::MakeInstance();
		Shared->CustomizeDetails(Layout);
		// The layers have their own list, and the other swings are chosen by name.
		Layout.HideProperty(Layout.GetProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, MaskLayers)));
		Layout.HideProperty(Layout.GetProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, CollisionGroups)));
		// The bones are picked in the preview or from a list, under the details of step 1.
		Layout.HideProperty(Layout.GetProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, SelectionBones)));
		TArray<FName> Categories;
		Layout.GetCategoryNames(Categories);
		for (const FName Name : Categories)
		{
			if (!Keep.Contains(Name))
			{
				Layout.HideCategory(Name);
			}
		}
	}

private:
	TArray<FName> Keep;
	TSharedPtr<IDetailCustomization> Shared;
};

void FChiffonSettingEditor::SetActiveTab(int32 Tab)
{
	if (bStroking)
	{
		EndStroke();
	}
	ActiveTab = Setting && Setting->IsFollower() ? 0 : FMath::Clamp(Tab, 0, 3);
	UpdateBoneHighlight();
	// Each step has the view that shows what it edits; the Show buttons still change it.
	SetView(ActiveTab == 0 ? EChiffonMaskView::Selection : ActiveTab == 1 ? EChiffonMaskView::FinalMask : EChiffonMaskView::Model);
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildInspector()
{
	FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	auto MakeDetails = [this, &PropertyModule](TArray<FName> Keep)
	{
		FDetailsViewArgs Args;
		Args.NameAreaSettings = FDetailsViewArgs::HideNameArea;
		Args.bHideSelectionTip = true;
		Args.bAllowSearch = false;
		Args.bShowOptions = false;
		const TSharedRef<IDetailsView> Details = PropertyModule.CreateDetailView(Args);
		Details->RegisterInstancedCustomPropertyLayout(UChiffonSetting::StaticClass(), FOnGetDetailCustomizationInstance::CreateLambda([Keep]()
		{
			return MakeShared<FChiffonCategoryDetails>(Keep);
		}));
		Details->SetObject(Setting);
		return Details;
	};
	TabDetails[0] = MakeDetails({ TEXT("Swing"), TEXT("Selection") });
	TabDetails[1] = MakeDetails({ TEXT("Mask") });
	TabDetails[2] = MakeDetails({ TEXT("Motion") });
	TabDetails[3] = MakeDetails({ TEXT("Collision") });
	ON_SCOPE_EXIT { RebuildCollisionGroups(); RebuildSelectionBones(); };

	return MakePanel(
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SSegmentedControl<int32>)
			.Visibility_Lambda([this]() { return Setting && Setting->IsFollower() ? EVisibility::Collapsed : EVisibility::Visible; })
			.Value_Lambda([this]() { return ActiveTab; })
			.OnValueChanged_Lambda([this](int32 Tab) { SetActiveTab(Tab); })
			+ SSegmentedControl<int32>::Slot(0).Text(LOCTEXT("TabRange", "1 Range"))
				.ToolTip(LOCTEXT("TabRangeTip", "Which vertices swing."))
			+ SSegmentedControl<int32>::Slot(1).Text(LOCTEXT("TabPin", "2 Pin"))
				.ToolTip(LOCTEXT("TabPinTip", "Where the cloth is pinned to the skin and where it is free: layers and painting."))
			// The motion step shows only the values of the swing's mode, so its name follows the mode too.
			+ SSegmentedControl<int32>::Slot(2).Text_Lambda([this]()
				{
					return Setting && Setting->Mode == EChiffonCardMode::SoftBody ? LOCTEXT("TabSoftness", "3 Softness") : LOCTEXT("TabMotion", "3 Motion");
				})
				.ToolTip_Lambda([this]()
				{
					return Setting && Setting->Mode == EChiffonCardMode::SoftBody
						? LOCTEXT("TabSoftnessTip", "How the soft body moves: softness, volume, viscosity, damping.")
						: LOCTEXT("TabMotionTip", "How the cloth moves: softness, swing distance, damping.");
				})
			+ SSegmentedControl<int32>::Slot(3).Text(LOCTEXT("TabCollision", "4 Collision"))
				.ToolTip(LOCTEXT("TabCollisionTip", "What the cloth collides with. The preview shows the collision capsules."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 0)[SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground()).Text_Raw(this, &FChiffonSettingEditor::GetTargetText)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 0)
		[
			SNew(SSegmentedControl<EChiffonMaskView>)
			.Visibility_Lambda([this]() { return Setting && Setting->IsFollower() ? EVisibility::Visible : EVisibility::Collapsed; })
			.Value_Lambda([this]() { return View; })
			.OnValueChanged_Lambda([this](EChiffonMaskView NewView) { SetView(NewView); })
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::Selection).Text(LOCTEXT("FollowBindingsView", "Surface bindings"))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::Model).Text(LOCTEXT("ViewModel", "Model"))
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SSegmentedControl<EChiffonMaskView>)
			.Visibility_Lambda([this]() { return Setting && Setting->IsFollower() ? EVisibility::Collapsed : EVisibility::Visible; })
			.MaxSegmentsPerLine(3)
			.Value_Lambda([this]() { return View; })
			.OnValueChanged_Lambda([this](EChiffonMaskView NewView) { SetView(NewView); })
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::Model).Text(LOCTEXT("ViewModel", "Model"))
				.ToolTip(LOCTEXT("ViewModelTip", "The mesh with its own materials."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::Selection).Text(LOCTEXT("ViewSelection", "Simulated"))
				.ToolTip(LOCTEXT("ViewSelectionTip", "Which vertices this setting simulates."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::SkinWeight).Text(LOCTEXT("ViewWeight", "Skin Weight"))
				.ToolTip(LOCTEXT("ViewWeightTip", "Summed skin weight of the bones of the first Skin Weight layer, or of Only Vertices Weighted To."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::FinalMask).Text(LOCTEXT("ViewFinal", "Final Mask"))
				.ToolTip(LOCTEXT("ViewFinalTip", "Pin mask after all layers. This is what the simulation uses."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::PresetMask).Text(LOCTEXT("ViewPreset", "Presets Only"))
				.ToolTip(LOCTEXT("ViewPresetTip", "Pin mask from the non-painted layers only."))
			+ SSegmentedControl<EChiffonMaskView>::Slot(EChiffonMaskView::Layer).Text(LOCTEXT("ViewLayer", "Selected Layer"))
				.ToolTip(LOCTEXT("ViewLayerTip", "The value of one layer alone, before it is combined. The eye button of a layer chooses it."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 8)
		[
			SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground()).Text_Raw(this, &FChiffonSettingEditor::GetLegendText)
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SWidgetSwitcher).WidgetIndex_Lambda([this]() { return ActiveTab; })
			+ SWidgetSwitcher::Slot()
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()[TabDetails[0].ToSharedRef()]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SHorizontalBox)
					.Visibility_Lambda([this]() { return Setting && Setting->Mode == EChiffonCardMode::SoftBody ? EVisibility::Visible : EVisibility::Collapsed; })
					+ SHorizontalBox::Slot().AutoWidth()[SNew(SButton).Text(LOCTEXT("FitSoftRegion", "Fit region to selection"))
					.ToolTipText(LOCTEXT("PlaceSoftRegionTip", "Ctrl-click the skin in selection view to place the region. Set the radii to adjust its size."))
					.OnClicked_Lambda([this]()
					{
						FBox Bounds(ForceInit);
						for (int32 V = 0; V < Preview.Selected.Num(); ++V)
							if (Preview.Selected[V]) Bounds += FVector(CookMesh.Vertices[V].Position);
						if (Bounds.IsValid)
						{
							const FScopedTransaction Transaction(LOCTEXT("FitSoftRegionTx", "Fit soft body region"));
							Setting->Modify();
							Setting->bLimitSoftRegion = true;
							Setting->SoftRegionCenter = Bounds.GetCenter();
							const FVector Extent = Bounds.GetExtent();
							const int32 Axis = Extent.GetMax() == Extent.X ? 0 : (Extent.GetMax() == Extent.Y ? 1 : 2);
							Setting->SoftCapsuleRadius = FMath::Max(.1, FMath::Sqrt(FMath::Square(Extent[(Axis+1)%3]) + FMath::Square(Extent[(Axis+2)%3])));
							Setting->SoftCapsuleHalfAxis = FVector::ZeroVector;
							Setting->SoftCapsuleHalfAxis[Axis] = Extent[Axis];
							Setting->SoftRegionRadii = (Bounds.GetExtent() * FMath::Sqrt(3.)).ComponentMax(FVector(.1));
							Setting->PostEditChange();
						}
						return FReply::Handled();
					})]
					+ SHorizontalBox::Slot().AutoWidth()[SNew(SComboButton)
					.IsEnabled_Lambda([this]() { return Setting && Setting->bLimitSoftRegion; })
					.ButtonContent()[SNew(STextBlock).Text(LOCTEXT("MirrorSoftRegion", "Create mirrored region"))]
					.OnGetMenuContent_Lambda([this]()
					{
						FMenuBuilder Menu(true,nullptr);
						for (int32 Axis = 0; Axis < 3; ++Axis)
						{
							Menu.AddMenuEntry(FText::FromString(FString::Chr(TEXT('X') + Axis)),
								LOCTEXT("MirrorSoftRegionTip", "Create a new region across the component origin. Copy material slots, depth and elasticity. Paint and bone filters can be set independently."),
								FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([this,Axis]()
								{
									const FScopedTransaction Transaction(LOCTEXT("MirrorSoftRegionTx", "Create mirrored soft body region"));
									Deformer->Modify();
									auto* Other = NewObject<UChiffonSetting>(Deformer, NAME_None, RF_Transactional);
									Other->Mode = EChiffonCardMode::SoftBody;
									Other->SwingName = Setting->SwingName + TEXT(" (Mirror)");
									Other->MaterialSlots = Setting->MaterialSlots;
									Other->SoftBackingMode = Setting->SoftBackingMode;
									Other->SoftBodyDepth = Setting->SoftBodyDepth;
									Other->SoftBackingDirection = Setting->SoftBackingDirection;
									Other->SoftBackingDirection[Axis] *= -1;
									Other->SoftBodySoftness = Setting->SoftBodySoftness;
									Other->VolumePreservation = Setting->VolumePreservation;
									Other->LocalVolumeIterations = Setting->LocalVolumeIterations;
									Other->SoftBodyViscosity = Setting->SoftBodyViscosity;
									Other->bSoftBodyLump = Setting->bSoftBodyLump;
									Other->SoftLumpStrength = Setting->SoftLumpStrength;
									Other->SoftLumpFrequency = Setting->SoftLumpFrequency;
									Other->SoftLumpDamping = Setting->SoftLumpDamping;
									Other->SoftLumpMaxDistance = Setting->SoftLumpMaxDistance;
									Other->SoftLumpFeedback = Setting->SoftLumpFeedback;
									Other->Damping = Setting->Damping;
									Other->WindResponse = Setting->WindResponse;
									Other->bLimitSoftRegion = true;
									Other->SoftRegionRadii = Setting->SoftRegionRadii;
									Other->SoftRegionCenter = Setting->SoftRegionCenter;
									Other->SoftRegionCenter[Axis] *= -1;
									Other->bSoftCapsuleRegion = Setting->bSoftCapsuleRegion;
									Other->SoftCapsuleRadius = Setting->SoftCapsuleRadius;
									Other->SoftCapsuleHalfAxis = Setting->SoftCapsuleHalfAxis;
									Other->SoftCapsuleHalfAxis[Axis] *= -1;
									Deformer->Settings.Add(Other);
									SwingsChanged();
									SelectSwing(Deformer->Settings.Num()-1);
								})));
						}
						return Menu.MakeWidget();
					})]
				]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SCheckBox)
					.Visibility_Lambda([this]() { return Setting && Setting->Mode == EChiffonCardMode::SoftBody ? EVisibility::Visible : EVisibility::Collapsed; })
					.IsChecked_Lambda([this]() { return bShowSoftVolume ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
					.OnCheckStateChanged_Lambda([this](ECheckBoxState S) { bShowSoftVolume = S == ECheckBoxState::Checked; RedrawPreview(); })
					[SNew(STextBlock).Text(LOCTEXT("SoftVolumeOverlay", "Show cooked volume in selection view"))]
				]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SHorizontalBox)
					.Visibility_Lambda([this]() { return Setting && Setting->IsFollower() ? EVisibility::Visible : EVisibility::Collapsed; })
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
					[SNew(STextBlock).Text(LOCTEXT("FollowTarget", "Follow target"))]
					+ SHorizontalBox::Slot().AutoWidth()
					[
						SNew(SComboButton).OnGetMenuContent_Raw(this, &FChiffonSettingEditor::BuildFollowTargetMenu)
						.ButtonContent()[SNew(STextBlock).Text_Lambda([this]()
						{
							if (Setting && Deformer && Deformer->Settings.IsValidIndex(Setting->FollowTarget))
								return GetSwingName(Setting->FollowTarget);
							return LOCTEXT("NoFollowTarget", "None");
						})]
					]
				]
				+ SVerticalBox::Slot().AutoHeight()[BuildSelectionBonesPanel()]
			]
			+ SWidgetSwitcher::Slot()
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()[BuildPinPanel()]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 8, 0, 0)[TabDetails[1].ToSharedRef()]
			]
			+ SWidgetSwitcher::Slot()
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SCheckBox)
					.Visibility_Lambda([this]() { return Setting && Setting->Mode == EChiffonCardMode::SoftBody ? EVisibility::Visible : EVisibility::Collapsed; })
					.IsChecked_Lambda([this]() { return bPressSoftBodies ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
					.OnCheckStateChanged_Lambda([this](ECheckBoxState S) { EndClothGrab(); bPressSoftBodies = S == ECheckBoxState::Checked; })
					[SNew(STextBlock).Text(LOCTEXT("SoftBodyPress", "Press with sphere in model view (drag to move, wheel to resize)"))]
				]
				+ SVerticalBox::Slot().AutoHeight()[TabDetails[2].ToSharedRef()]
			]
			+ SWidgetSwitcher::Slot()
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 8)
				[
					SAssignNew(CollisionGroupsBox, SVerticalBox)
					.IsEnabled_Lambda([this]() { return Deformer != nullptr; })
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)
				[
					SNew(SCheckBox)
					.IsChecked_Lambda([this]() { return bShowPhysicsAsset ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
					.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bShowPhysicsAsset = State == ECheckBoxState::Checked; RedrawPreview(); })
					.ToolTipText(LOCTEXT("ShowPhysicsAssetTip", "Show the Physics Asset spheres and capsules in this preview. Visibility does not enable or disable collision."))
					[SNew(STextBlock).Text(LOCTEXT("ShowPhysicsAsset", "Show Physics Asset"))]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)
				[
					SNew(SButton).Text(LOCTEXT("SetPhysicsAssetBones", "Set Bones From Physics Asset"))
					.ToolTipText(LOCTEXT("SetPhysicsAssetBonesTip", "Replace Physics Bodies with the bones in the current Physics Asset that have a sphere or capsule supported by Chiffon and exist in this mesh. Empty Physics Bodies already means all bodies. Undo restores the previous list."))
					.IsEnabled_Lambda([this]() { return Setting && !GetPhysicsAssetBones().IsEmpty(); })
					.OnClicked_Raw(this, &FChiffonSettingEditor::SetBonesFromPhysicsAsset)
				]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground())
					.Text_Lambda([this]()
					{
						if (Deformer && Deformer->bLightweightMode)
						{
							TArray<FText> Sources;
							const bool bMesh = Setting && Deformer->MeshPushOutIterations > 0;
							if (bMesh && Setting->UsesSelfCollision(true))
								Sources.Add(LOCTEXT("LightweightSourceSelf", "self collision"));
							if (bMesh && Deformer->bAllowUnsimulatedMeshCollision && (Setting->bCollideWithBodySections || Deformer->BodyMesh))
								Sources.Add(LOCTEXT("LightweightSourceUnsimulated", "unsimulated parts"));
							if (bMesh && !Setting->CollisionGroups.IsEmpty())
								Sources.Add(LOCTEXT("LightweightSourceSwings", "Collide With Groups"));
							if (Setting && Setting->bPhysicsAssetCollision && Deformer->CapsulePushOutIterations != 0 && GetEffectivePhysicsAsset())
								Sources.Add(LOCTEXT("LightweightSourcePhysics", "Physics Asset spheres and capsules"));
							if (Sources.IsEmpty())
								return LOCTEXT("LightweightNoCollision", "Lightweight Mode: this card has no active collision source.");
							return FText::Format(LOCTEXT("LightweightSources", "Lightweight Mode: {0}."), FText::Join(LOCTEXT("LightweightSourceSeparator", ", "), Sources));
						}
						return LOCTEXT("ClothTargetsHint", "Cloth CCD and Edge Contacts require Self Collision or another swing in Collide With Groups.");
					})
				]
				+ SVerticalBox::Slot().AutoHeight()[TabDetails[3].ToSharedRef()]
			]
		]);
}

namespace
{
/** Small label and spin box for the playback bar; edits an editor-only value. */
TSharedRef<SWidget> MakeBarSpin(const FText& Label, const FText& ToolTip, float Min, float Max, float* Value)
{
	return SNew(SHorizontalBox).ToolTipText(ToolTip)
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 4, 0)[SNew(STextBlock).Text(Label)]
		+ SHorizontalBox::Slot().AutoWidth()
		[
			SNew(SBox).WidthOverride(48.0f)
			[
				SNew(SSpinBox<float>).MinValue(Min).MaxValue(Max).Delta(0.01f)
				.Value_Lambda([Value]() { return *Value; })
				.OnValueChanged_Lambda([Value](float NewValue) { *Value = NewValue; })
			]
		];
}

}

TSharedRef<SWidget> FChiffonSettingEditor::BuildPostProcessNotification()
{
	auto GetBlueprint = [this]() -> UClass*
	{
		return Mesh && !Mesh->IsCompiling() ? Mesh->GetPostProcessAnimBlueprint() : nullptr;
	};
	auto IsDisabled = [this]() { return PreviewComponent && PreviewComponent->GetDisablePostProcessBlueprint(); };
	auto GetText = [this, GetBlueprint, IsDisabled]()
	{
		UClass* Blueprint = GetBlueprint();
		const FText Name = FText::FromString(Blueprint && Blueprint->ClassGeneratedBy ? Blueprint->ClassGeneratedBy->GetName() : GetNameSafe(Blueprint));
		if (IsDisabled()) return FText::Format(LOCTEXT("PostProcessDisabled", "Post process Animation Blueprint '{0}' is disabled."), Name);
		return FText::Format(LOCTEXT("PostProcessRunning", "Post process Animation Blueprint '{0}' is running. {1}"), Name,
			PreviewComponent && PreviewComponent->GetPostProcessInstance() && PreviewComponent->GetPostProcessInstance()->HasActiveCurves()
				? LOCTEXT("PostProcessCurves", "Post process modifies curves.") : FText::GetEmpty());
	};
	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("AnimViewport.Notification.Warning"))
		.Visibility_Lambda([this, GetBlueprint]() { return !bPostProcessNotificationDismissed && GetBlueprint() ? EVisibility::Visible : EVisibility::Collapsed; })
		.Padding(4.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Top).Padding(0, 0, 4, 0)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), "AnimViewport.Notification.CloseButton")
				.ToolTipText(LOCTEXT("DismissPostProcessNotification", "Dismiss this notification."))
				.OnClicked_Lambda([this]()
				{
					bPostProcessNotificationDismissed = true;
					return FReply::Handled();
				})
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 4, 0)
			[
				SNew(STextBlock).TextStyle(FAppStyle::Get(), "AnimViewport.MessageText")
				.Font(FAppStyle::Get().GetFontStyle("FontAwesome.9")).Text(FEditorFontGlyphs::Exclamation_Triangle)
			]
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(0, 0, 4, 0)
			[
				SNew(STextBlock).TextStyle(FAppStyle::Get(), "AnimViewport.MessageText").AutoWrapText(true)
				.Text_Lambda(GetText).ToolTipText_Lambda(GetText)
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2, 0)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), "FlatButton.Success").ForegroundColor(FSlateColor::UseForeground())
				.ToolTipText_Lambda([IsDisabled]() { return IsDisabled() ? LOCTEXT("EnablePostProcessTip", "Enable post process animation blueprint.") : LOCTEXT("DisablePostProcessTip", "Disable post process animation blueprint."); })
				.OnClicked_Lambda([this, IsDisabled]()
				{
					SetPostProcessEnabled(IsDisabled());
					return FReply::Handled();
				})
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 4, 0)
					[SNew(STextBlock).TextStyle(FAppStyle::Get(), "AnimViewport.MessageText").Font(FAppStyle::Get().GetFontStyle("FontAwesome.9"))
					.Text_Lambda([IsDisabled]() { return IsDisabled() ? FEditorFontGlyphs::Check : FEditorFontGlyphs::Times; })]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
					[SNew(STextBlock).TextStyle(FAppStyle::Get(), "AnimViewport.MessageText")
					.Text_Lambda([IsDisabled]() { return IsDisabled() ? LOCTEXT("EnablePostProcess", "Enable") : LOCTEXT("DisablePostProcess", "Disable"); })]
				]
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2, 0)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), "FlatButton").ForegroundColor(FSlateColor::UseForeground())
				.ToolTipText(LOCTEXT("EditPostProcessTip", "Edit the post process Animation Blueprint."))
				.IsEnabled_Lambda([GetBlueprint]() { return GetBlueprint() && GetBlueprint()->ClassGeneratedBy; })
				.OnClicked_Lambda([GetBlueprint]()
				{
					if (UClass* Blueprint = GetBlueprint(); Blueprint && Blueprint->ClassGeneratedBy && GEditor)
					{
						GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAssets(TArray<UObject*>({Blueprint->ClassGeneratedBy}));
					}
					return FReply::Handled();
				})
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 4, 0)
					[SNew(STextBlock).TextStyle(FAppStyle::Get(), "AnimViewport.MessageText").Font(FAppStyle::Get().GetFontStyle("FontAwesome.9")).Text(FEditorFontGlyphs::Pencil)]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
					[SNew(STextBlock).TextStyle(FAppStyle::Get(), "AnimViewport.MessageText").Text(LOCTEXT("EditPostProcess", "Edit"))]
				]
			]
		];
}

void FChiffonSettingEditor::SetSideBySide(bool bEnabled)
{
	ClothPreview = bEnabled ? EChiffonClothPreview::SideBySide : (bClothInNormalView ? EChiffonClothPreview::Simulated : EChiffonClothPreview::Off);
	UpdateMotionPreview();
	ResetCloth();
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildPlaybackBar()
{
	return SNew(SBorder).BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder"))).Padding(FMargin(8, 4))
		.IsEnabled_Lambda([this]() { return View == EChiffonMaskView::Model; })
		.ToolTipText(LOCTEXT("MaskPausesMotion", "Mask views pause animation and cloth for editing. Select Model to resume the preview."))
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 8, 0).VAlign(VAlign_Center)
			[
				SNew(SButton)
				.IsEnabled_Lambda([this]() { return (!bReferencePose && PreviewAnimation != nullptr) || SwayAmplitude > 0.0f; })
				.ToolTipText_Lambda([this]() { return bAnimationPlaying ? LOCTEXT("PausePreview", "Pause preview playback") : LOCTEXT("PlayPreview", "Play preview"); })
				.OnClicked_Raw(this, &FChiffonSettingEditor::TogglePlay)
				[
					SNew(SImage).Image_Lambda([this]() { return FAppStyle::GetBrush(bAnimationPlaying ? TEXT("Animation.Pause") : TEXT("Animation.Forward")); })
				]
			]
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
			[
				SNew(SSlider)
				.IsEnabled_Lambda([this]() { return !bReferencePose && GetAnimationLength() > 0.0f; })
				.ToolTipText(LOCTEXT("AnimationSeekTip", "Scrub the animation without resetting the cloth. Playback pauses while dragging and resumes its previous state afterwards."))
				.Value_Lambda([this]() { const float Length = GetAnimationLength(); return Length > 0.0f ? GetAnimationPosition() / Length : 0.0f; })
				.OnMouseCaptureBegin_Raw(this, &FChiffonSettingEditor::BeginAnimationScrub)
				.OnMouseCaptureEnd_Raw(this, &FChiffonSettingEditor::EndAnimationScrub)
				.OnControllerCaptureBegin_Raw(this, &FChiffonSettingEditor::BeginAnimationScrub)
				.OnControllerCaptureEnd_Raw(this, &FChiffonSettingEditor::EndAnimationScrub)
				.OnValueChanged_Raw(this, &FChiffonSettingEditor::SeekAnimation)
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(12, 0, 0, 0)
			[
				SNew(STextBlock)
				.Text_Lambda([this]() { return FText::FromString(FString::Printf(TEXT("%.2f / %.2f s"), GetAnimationPosition(), GetAnimationLength())); })
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 0)
		[
			SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(8, 4))
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.IsEnabled_Lambda([this]() { return Mesh != nullptr && Mesh->GetSkeleton() != nullptr; })
				.IsChecked_Lambda([this]() { return bReferencePose ? ECheckBoxState::Unchecked : ECheckBoxState::Checked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { SetReferencePose(State != ECheckBoxState::Checked); })
				.ToolTipText(LOCTEXT("EnableAnimationTip", "Enable the selected animation. Off shows the reference pose and retains the animation selection and playback position."))
				[SNew(STextBlock).Text(LOCTEXT("EnableAnimation", "Animation"))]
			]
			+ SWrapBox::Slot().VAlign(VAlign_Center).FillEmptySpace(true)
			[
				SNew(SBox).WidthOverride(150.0f)
				.ToolTipText(LOCTEXT("AnimationTip", "Animation played in the preview. Only animations of the target mesh's skeleton are listed."))
				[
					SNew(SObjectPropertyEntryBox)
					.IsEnabled_Lambda([this]() { return !bReferencePose && Mesh != nullptr && Mesh->GetSkeleton() != nullptr; })
					.AllowedClass(UAnimationAsset::StaticClass())
					.AllowClear(true)
					.DisplayThumbnail(false)
					.ObjectPath_Lambda([this]() { return PreviewAnimation ? PreviewAnimation->GetPathName() : FString(); })
					.OnShouldFilterAsset_Lambda([this](const FAssetData& Asset)
					{
						const USkeleton* Skeleton = Mesh ? Mesh->GetSkeleton() : nullptr;
						return !Skeleton || !Skeleton->IsCompatibleForEditor(Asset);
					})
					.OnObjectChanged_Lambda([this](const FAssetData& Asset)
					{
						UAnimationAsset* NewAnimation = Cast<UAnimationAsset>(Asset.GetAsset());
						if (PreviewAnimation == NewAnimation) return;
						PreviewAnimation = NewAnimation;
						bAnimationPlaying = true;
						UpdateMotionPreview();
						RestartPreviewAnimation();
					})
				]
			]
			+ SWrapBox::Slot().VAlign(VAlign_Center)[MakeBarSpin(LOCTEXT("AnimationSpeedShort", "Speed"),
				LOCTEXT("AnimationSpeedTip", "Play rate of the preview animation. 1 = normal, 0.5 = half speed. The cloth still simulates in real time, so slower playback means gentler motion."),
				0.05f, MaxAnimationSpeed, &AnimationSpeed)]
			+ SWrapBox::Slot().VAlign(VAlign_Center)[MakeBarSpin(LOCTEXT("SwayAmplitude", "Sway (cm)"),
				LOCTEXT("SwayAmplitudeTip", "Moves the preview from side to side so the cloth swings without an animation. 0 = off."), 0.0f, 100.0f, &SwayAmplitude)]
			+ SWrapBox::Slot().VAlign(VAlign_Center)[MakeBarSpin(LOCTEXT("SwayPeriodShort", "Period (s)"),
				LOCTEXT("SwayPeriodTip", "Time of one sway back and forth."), 0.2f, 5.0f, &SwayPeriod)]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 0)
		[
			SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(8, 4))
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.ToolTipText(LOCTEXT("WithClothTip", "Runs the cloth simulation with the settings of the cook cache. Off: plain skinning, as without the deformer. Side By Side always simulates the right model."))
				.IsEnabled_Lambda([this]() { return Mesh != nullptr && ClothPreview != EChiffonClothPreview::SideBySide; })
				.IsChecked_Lambda([this]()
				{
					return ClothPreview == EChiffonClothPreview::SideBySide || ClothPreview == EChiffonClothPreview::Simulated ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
				})
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State)
				{
					bClothInNormalView = State == ECheckBoxState::Checked;
					ClothPreview = bClothInNormalView ? EChiffonClothPreview::Simulated : EChiffonClothPreview::Off;
					UpdateMotionPreview();
					ResetCloth();
				})
				[SNew(STextBlock).Text(LOCTEXT("ClothOn", "With Cloth"))]
			]
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(SButton).Text(LOCTEXT("ResetCloth", "Reset"))
				.ToolTipText(LOCTEXT("ResetClothTip", "Reset the cloth to the current pose without changing animation time or playback state."))
				.IsEnabled_Lambda([this]() { return PreviewComponent != nullptr && DeformerState == 1; })
				.OnClicked_Lambda([this]() { ResetCloth(); return FReply::Handled(); })
			]
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.IsEnabled_Lambda([this]() { return Mesh != nullptr; })
				.IsChecked_Lambda([this]() { return ClothPreview == EChiffonClothPreview::SideBySide ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { SetSideBySide(State == ECheckBoxState::Checked); })
				.ToolTipText(LOCTEXT("ClothCompareTip", "Normal skinning on the left, simulated on the right, in the same pose."))
				[SNew(STextBlock).Text(LOCTEXT("ClothCompare", "Side By Side"))]
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 0)
		[
			SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(8, 4))
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.ToolTipText(LOCTEXT("GrabClothTip", "Left-drag the cloth to pull it. While holding, scroll up to widen the grab or down to narrow it. Release to let go. Alt-drag or right-drag to move the camera."))
				.IsEnabled_Lambda([this]() { return View == EChiffonMaskView::Model && GetPreviewDeformerInstance() && !Comparison.Active(); })
				.IsChecked_Lambda([this]() { return IsGrabToolActive() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State)
				{
					bGrabToolEnabled = State == ECheckBoxState::Checked;
					UpdateGrabSource();
				})
				[SNew(STextBlock).Text(LOCTEXT("GrabCloth", "Grab Cloth"))]
			]
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				MakeBarSpin(LOCTEXT("GrabRadiusLabel", "Radius (cm)"), LOCTEXT("GrabRadiusTip", "Surface radius of the grab. Zero grabs a single point."),
					0.f, MaxGrabRadius, &GrabRadius)
			]
			+ SWrapBox::Slot().VAlign(VAlign_Center)
			[
				SNew(SHorizontalBox)
				.IsEnabled_Lambda([this]() { return GetPreviewDeformerInstance() != nullptr && !Comparison.Active(); })
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SCheckBox)
					.IsChecked_Lambda([this]() { return bPreviewWind ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
					.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bPreviewWind = State == ECheckBoxState::Checked; GustRemaining = 0.f; SetWindEditing(false); })
					[SNew(STextBlock).Text(LOCTEXT("PreviewWind", "Wind"))]
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SCheckBox).ToolTipText(LOCTEXT("WindEditAccessible", "Adjust preview wind")).Style(FAppStyle::Get(), "ToggleButtonCheckbox")
					.AccessibleText(LOCTEXT("WindEditAccessible", "Adjust preview wind"))
					.IsChecked_Lambda([this]() { return IsWindArrowVisible() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
					.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { SetWindEditing(State == ECheckBoxState::Checked); })
					[SNew(SImage).Image(FAppStyle::GetBrush("EditorViewport.RotateMode"))]
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(6, 0)
				[MakeBarSpin(LOCTEXT("WindSpeed", "Wind speed (m/s)"), LOCTEXT("WindSpeedTip", "Base wind speed. The breeze gently rises and falls around this speed."), 0.f, MaxWindSpeed, &WindSpeed)]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SButton).Text(LOCTEXT("WindGust", "One gust"))
					.IsEnabled_Lambda([this]() { return WindSpeed > 0.f; })
					.OnClicked_Lambda([this]() { GustRemaining = 1.f; return FReply::Handled(); })
				]
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 0)
		[BuildPerformancePanel()]
	];
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildPerformancePanel()
{
	return SNew(SExpandableArea)
		.AreaTitle(LOCTEXT("PreviewPerformance", "Performance"))
		.InitiallyCollapsed(true)
		.Padding(FMargin(6, 4))
		.BodyContent()
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
			[
				SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(8, 4))
				+ SWrapBox::Slot().VAlign(VAlign_Center)
				[
					SNew(SCheckBox)
					.ToolTipText(LOCTEXT("ShowFrameTimingTip", "Show five seconds of per-frame viewport, whole GPU and cloth timings."))
					.IsChecked_Lambda([this]() { return bShowPerformance ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
					.OnCheckStateChanged_Lambda([this](ECheckBoxState State)
					{
						bShowPerformance = State == ECheckBoxState::Checked;
						if (!bShowPerformance) PerformanceHistory.Reset();
						if (UChiffonDeformerInstance* Instance = GetPreviewDeformerInstance())
						{
							Instance->SetCollectPreviewPerformance((bShowPerformance || bAutoDisableHeavyCloth) && ClothPreview != EChiffonClothPreview::Off);
						}
						RedrawPreview();
					})
					[SNew(STextBlock).Text(LOCTEXT("ShowClothTiming", "Show Cloth Timing"))]
				]
				+ SWrapBox::Slot().VAlign(VAlign_Center)
				[
					SNew(SCheckBox).IsEnabled_Lambda([this]{ return bShowPerformance; })
					.IsChecked_Lambda([this]{ return bShowWaits ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
					.OnCheckStateChanged_Lambda([this](ECheckBoxState State){ bShowWaits = State == ECheckBoxState::Checked; })
					[SNew(STextBlock).Text(LOCTEXT("SyncDetails", "Sync details"))]
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
			[
				SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(8, 4))
				+ SWrapBox::Slot().VAlign(VAlign_Center)
				[
					SNew(SHorizontalBox).IsEnabled_Lambda([this] { return bShowPerformance; })
					.ToolTipText(LOCTEXT("GraphRangeTip", "Fixed time range. Marks at the top show frames above the range."))
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 6, 0)
					[SNew(STextBlock).Text(LOCTEXT("GraphScaleLabel", "Scale (ms)"))]
					+ SHorizontalBox::Slot().AutoWidth()
					[
						SNew(SSegmentedControl<int32>)
						.Value_Lambda([this] { return GraphRangeMs; })
						.OnValueChanged_Lambda([this](int32 Range) { GraphRangeMs = Range; RedrawPreview(); })
						+ SSegmentedControl<int32>::Slot(20).Text(FText::AsNumber(20))
						+ SSegmentedControl<int32>::Slot(40).Text(FText::AsNumber(40))
						+ SSegmentedControl<int32>::Slot(80).Text(FText::AsNumber(80))
						+ SSegmentedControl<int32>::Slot(160).Text(FText::AsNumber(160))
					]
				]
				+ SWrapBox::Slot().VAlign(VAlign_Center)
				[
					// Resizing the viewport invalidates a running comparison. Reserve space for both labels.
					SNew(SBox).MinDesiredWidth(160.f)
					[
						SNew(SButton).HAlign(HAlign_Center).Text_Lambda([this]{ return Comparison.Active() ? LOCTEXT("CancelSolverComparison","Cancel comparison") : LOCTEXT("SolverOnOffComparison","Solver ON/OFF 比較"); })
						.ToolTipText(LOCTEXT("SolverComparisonTip","Compare live cloth with two replays of the same geometry. Keep the preview camera and settings fixed."))
						.IsEnabled_Lambda([this]{ return Comparison.Active() || (bShowPerformance && GetPreviewDeformerInstance() && ClothPreview != EChiffonClothPreview::Off); })
						.OnClicked_Raw(this, &FChiffonSettingEditor::ToggleSolverComparison)
					]
				]
				+ SWrapBox::Slot().VAlign(VAlign_Center)
				[
					SNew(SButton).Text(LOCTEXT("ClearSolverComparison", "Clear result"))
					.Visibility_Lambda([this] { return !Comparison.Active() && !Comparison.Status.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
					.OnClicked_Lambda([this]
					{
						Comparison = {};
						RedrawPreview();
						return FReply::Handled();
					})
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
			[
				SNew(SCheckBox)
				.ToolTipText(LOCTEXT("AutoDisableHeavyClothTip", "Warns and turns off cloth when its average GPU time stays at or above 1 second for 5 seconds. Enabled each time this editor opens. Requires GPU timing support."))
				.IsChecked_Lambda([this]() { return bAutoDisableHeavyCloth ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State)
				{
					bAutoDisableHeavyCloth = State == ECheckBoxState::Checked;
					PreviewGuard.Reset();
					GuardSource.Reset();
				})
				[SNew(STextBlock).Text(LOCTEXT("AutoDisableHeavyCloth", "Auto Disable Heavy Cloth"))]
			]
		];
}

bool FChiffonSettingEditor::ShowTab(const FString& Name)
{
	const int32 Tab = Name == TEXT("Range") ? 0 : Name == TEXT("Pin") ? 1 : Name == TEXT("Motion") ? 2 : Name == TEXT("Collision") ? 3 : INDEX_NONE;
	if (Tab == INDEX_NONE)
	{
		return false;
	}
	SetActiveTab(Tab);
	return true;
}

#undef LOCTEXT_NAMESPACE
