#include "ChiffonSettingDetails.h"
#include "ChiffonSetting.h"
#include "ChiffonDeformer.h"
#include "PropertyHandle.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "ChiffonCooker.h"
#include "ChiffonMotionPreset.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "DetailCategoryBuilder.h"
#include "IDetailPropertyRow.h"
#include "IDetailGroup.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "IPropertyUtilities.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/SBoxPanel.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingDetails"

TSharedRef<IDetailCustomization> FChiffonSettingDetails::MakeInstance()
{
	return MakeShared<FChiffonSettingDetails>();
}

void FChiffonSettingDetails::CustomizeDetails(IDetailLayoutBuilder& Layout)
{
	TArray<TWeakObjectPtr<UObject>> Objects;
	Layout.GetObjectsBeingCustomized(Objects);
	if (Objects.Num() != 1) return;
	TWeakObjectPtr<UChiffonSetting> Setting = Cast<UChiffonSetting>(Objects[0].Get());
	if (!Setting.IsValid()) return;

	// Motion first: it is what is tuned most. The main values sit at the top, the rest under the category's advanced section.
	auto& Basic = Layout.EditCategory("Motion", LOCTEXT("MotionCategory", "Motion"), ECategoryPriority::Important);
	const TSharedRef<IPropertyUtilities> Utilities = Layout.GetPropertyUtilities();
	Basic.AddCustomRow(LOCTEXT("PresetRow", "Preset"))
	.NameContent()[SNew(STextBlock).Text(LOCTEXT("PresetRow", "Preset")).Font(IDetailLayoutBuilder::GetDetailFont())
		.ToolTipText(LOCTEXT("PresetRowTooltip", "Sets the motion values below at once. Built-in presets keep Max Swing Distance, because it depends on the garment size."))]
	.ValueContent().MinDesiredWidth(180)
	[
		SNew(SComboButton)
		.ButtonContent()
		[
			SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFont()).Text_Lambda([Setting]()
			{
				const FText Match = Setting.IsValid() ? UChiffonCookLibrary::FindMatchingTuningPreset(*Setting) : FText::GetEmpty();
				return Match.IsEmpty() ? LOCTEXT("PresetCustom", "Custom") : Match;
			})
		]
		.OnGetMenuContent_Lambda([Setting]()
		{
			FMenuBuilder Menu(true, nullptr);
			auto Add = [&Menu, Setting](const FText& Label, const FChiffonTuningPreset& Preset, bool bAsset = false)
			{
				const FText Distance = Preset.MaxDistance >= 0
					? FText::Format(LOCTEXT("PresetEntryDistance", ", max swing {0} cm"), FText::AsNumber(Preset.MaxDistance)) : FText::GetEmpty();
				const FText Substeps = Preset.Substeps > 0 ? FText::AsNumber(Preset.Substeps) : LOCTEXT("InheritSubsteps", "from Solver");
				const FText Tip = Setting.IsValid() && Setting->Mode == EChiffonCardMode::SoftBody
					? FText::Format(LOCTEXT("SoftPresetEntryTooltip", "Damping {0}, substeps {1}, gravity {2}{3}"),
						FText::AsNumber(Preset.Damping), Substeps, FText::FromString(Preset.Gravity.ToString()), Distance)
					: FText::Format(LOCTEXT("PresetEntryTooltip", "Stretch {0}, bend {1}, shape {2}, damping {3}, substeps {4}, gravity {6}{5}"),
					FText::AsNumber(Preset.Stiffness), FText::AsNumber(Preset.BendStiffness), FText::AsNumber(Preset.ShapeStiffness),
					FText::AsNumber(Preset.Damping), Substeps, Distance, FText::FromString(Preset.Gravity.ToString()));
				Menu.AddMenuEntry(Label, Tip, FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([Setting, Preset, bAsset]()
				{
					if (Setting.IsValid() && (!bAsset || UChiffonCookLibrary::CanUsePresetAsset(*Setting, Preset)))
						UChiffonCookLibrary::ApplyTuningPreset(*Setting, Preset);
				})));
			};
			Menu.BeginSection(NAME_None, LOCTEXT("PresetBuiltIn", "Built-In"));
			for (const auto& Pair : UChiffonCookLibrary::GetBuiltInTuningPresets()) Add(Pair.Key, Pair.Value);
			Menu.EndSection();
			// Preset assets of the whole project.
			TArray<FAssetData> Assets;
			FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get().GetAssetsByClass(UChiffonMotionPreset::StaticClass()->GetClassPathName(), Assets);
			if (Setting.IsValid())
			{
				bool bHasAssets = false;
				for (const FAssetData& Asset : Assets)
				{
					if (const UChiffonMotionPreset* Preset = Cast<UChiffonMotionPreset>(Asset.GetAsset()))
					{
						if (!UChiffonCookLibrary::CanUsePresetAsset(*Setting, Preset->Values)) continue;
						if (!bHasAssets) Menu.BeginSection(NAME_None, LOCTEXT("PresetAssets", "Preset Assets"));
						bHasAssets = true;
						Add(FText::FromString(Preset->Values.Name.IsEmpty() ? Preset->GetName() : Preset->Values.Name), Preset->Values, true);
					}
				}
				if (bHasAssets) Menu.EndSection();
			}
			return Menu.MakeWidget();
		})
	];
	TSharedRef<SEditableTextBox> NameBox = SNew(SEditableTextBox).Font(IDetailLayoutBuilder::GetDetailFont())
		.HintText(LOCTEXT("PresetNameHint", "Preset name"));
	Basic.AddCustomRow(LOCTEXT("SavePresetRow", "Save Current As"))
	.NameContent()[SNew(STextBlock).Text(LOCTEXT("SavePresetRow", "Save Current As")).Font(IDetailLayoutBuilder::GetDetailFont())
		.ToolTipText(LOCTEXT("SavePresetAssetTooltip", "Saves the current motion values (including gravity and Max Swing Distance) as a motion preset asset next to this character's asset, so other characters can use it. A preset with the same name is replaced."))]
	.ValueContent().MinDesiredWidth(180)
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1)[NameBox]
		+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0, 0, 0)
		[
			SNew(SButton).Text(LOCTEXT("SavePresetButton", "Save"))
			.IsEnabled_Lambda([NameBox]() { return !NameBox->GetText().ToString().TrimStartAndEnd().IsEmpty(); })
			.OnClicked_Lambda([Setting, NameBox, Utilities]()
			{
				if (Setting.IsValid() && UChiffonCookLibrary::SaveTuningPreset(Setting.Get(), NameBox->GetText().ToString()) != nullptr)
				{
					NameBox->SetText(FText::GetEmpty());
					Utilities->RequestForceRefresh();
				}
				return FReply::Handled();
			})
		]
	];
	const TWeakObjectPtr<UChiffonDeformer> Owner = Setting->GetTypedOuter<UChiffonDeformer>();
	const TAttribute<bool> StandardMode = TAttribute<bool>::CreateLambda([Owner]() { return !Owner.IsValid() || !Owner->bLightweightMode; });
	// The value below the editable range selects inheritance.
	auto AddSolverOverride = [&](FName Field, int32 FChiffonCardSolverCounts::* CountField, int32 Min, int32 Max, EPropertyLocation::Type Location) -> IDetailPropertyRow&
	{
		const TSharedRef<IPropertyHandle> Handle = Layout.GetProperty(Field);
		auto IsOverridden = [Handle, Min]()
		{
			int32 Value = -1;
			return Handle->GetValue(Value) == FPropertyAccess::Success && Value >= Min;
		};
		auto EffectiveValue = [Setting, CountField, Min]()
		{
			if (!Setting.IsValid()) return Min;
			const UChiffonDeformer* Owner = Setting->GetTypedOuter<UChiffonDeformer>();
			const FChiffonCardSolverCounts Counts = (Owner ? Owner : GetDefault<UChiffonDeformer>())->ResolveSolverCounts(*Setting.Get());
			return Counts.*CountField;
		};
		IDetailPropertyRow& Row = Basic.AddProperty(Handle, Location);
		Row.CustomWidget()
		.NameContent()[Handle->CreatePropertyNameWidget()]
		.ValueContent().MinDesiredWidth(170)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 6, 0)
			[
				SNew(SCheckBox)
				.IsChecked_Lambda([IsOverridden]() { return IsOverridden() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([Handle, EffectiveValue, Min](ECheckBoxState State)
				{
					Handle->SetValue(State == ECheckBoxState::Checked ? EffectiveValue() : Min - 1);
				})
				[SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFont()).Text(LOCTEXT("OverrideIteration", "Override"))]
			]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SNumericEntryBox<int32>)
				.Font(IDetailLayoutBuilder::GetDetailFont())
				.IsEnabled_Lambda(IsOverridden)
				.MinValue(Min).MaxValue(Max)
				.Value_Lambda([EffectiveValue]() -> TOptional<int32> { return EffectiveValue(); })
				.OnValueCommitted_Lambda([Handle, IsOverridden, Min, Max](int32 Value, ETextCommit::Type)
				{
					if (IsOverridden()) Handle->SetValue(FMath::Clamp(Value, Min, Max));
				})
			]
		];
		return Row;
	};
	auto Add = [&Basic](FName Name, EPropertyLocation::Type Location = EPropertyLocation::Default) -> IDetailPropertyRow&
	{
		return Basic.AddProperty(Name, UChiffonSetting::StaticClass(), NAME_None, Location);
	};
	// A group whose header is an on/off property; off greys out the rows and keeps their values.
	// Rows of the other card modes hide through their EditConditionHides.
	auto AddToggleGroup = [&Layout, &Basic, Setting](FName GroupName, const FText& Label, FName Toggle, TArrayView<const FName> Rows, bool UChiffonSetting::* Flag)
	{
		IDetailGroup& Group = Basic.AddGroup(GroupName, Label, false, false);
		Group.HeaderProperty(Layout.GetProperty(Toggle));
		const TAttribute<bool> On = TAttribute<bool>::CreateLambda([Setting, Flag]() { return Setting.IsValid() && (*Setting.Get()).*Flag; });
		for (const FName Row : Rows) Group.AddPropertyRow(Layout.GetProperty(Row)).IsEnabled(On);
	};
	// How far it swings (outward, then inward), how stiff (cloth or soft body), how it returns to the skin,
	// the surroundings, and how it lags behind the character.
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, MaxDistance));
	{
		const FName Rows[] = {
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, BackstopDistance),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, BackstopRadius),
		};
		AddToggleGroup(TEXT("Backstop"), LOCTEXT("BackstopGroup", "Backstop"), GET_MEMBER_NAME_CHECKED(UChiffonSetting, bUseBackstop),
			Rows, &UChiffonSetting::bUseBackstop);
	}
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, Stiffness));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, BendStiffness));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, ShapeStiffness));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, SoftBodySoftness));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, VolumePreservation));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, SoftBodyViscosity));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, SkinPositionStiffness));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, SkinPositionTipMultiplier));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, Damping));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, Gravity));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, WindResponse));
	{
		// Movement and turning of the character, each with its limit. Collapsed: the defaults suit most swings.
		IDetailGroup& Inertia = Basic.AddGroup(TEXT("Inertia"), LOCTEXT("InertiaGroup", "Inertia"), false, false);
		Inertia.HeaderRow()
		.NameContent()[SNew(STextBlock).Text(LOCTEXT("InertiaGroup", "Inertia")).Font(IDetailLayoutBuilder::GetDetailFont())
			.ToolTipText(LOCTEXT("InertiaGroupTooltip", "How much the swing lags behind when the character moves and turns."))]
		.ValueContent()[SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFont()).Text_Lambda([Setting]()
		{
			return Setting.IsValid()
				? FText::Format(LOCTEXT("InertiaSummary", "Move {0}, Turn {1}"), FText::AsNumber(Setting->Inertia), FText::AsNumber(Setting->AngularInertia))
				: FText::GetEmpty();
		})];
		const FName Rows[] = {
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, Inertia),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, MaxSpeed),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, AngularInertia),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, MaxAngularSpeed),
		};
		for (const FName Row : Rows) Inertia.AddPropertyRow(Layout.GetProperty(Row));
	}
	AddSolverOverride(GET_MEMBER_NAME_CHECKED(UChiffonSetting, Substeps), &FChiffonCardSolverCounts::Substeps, 1, 16, EPropertyLocation::Default);
	{
		const FName Rows[] = {
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, TipVariationAmplitude),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, TipVariationTimeScale),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, TipVariationSpatialScale),
		};
		AddToggleGroup(TEXT("TipVariation"), LOCTEXT("TipVariationGroup", "Tip Variation"), GET_MEMBER_NAME_CHECKED(UChiffonSetting, bEnableTipVariation),
			Rows, &UChiffonSetting::bEnableTipVariation);
	}
	// The lump rows appear only while Lump is on (EditConditionHides).
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bSoftBodyLump));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, SoftLumpStrength));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, SoftLumpFrequency));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, SoftLumpDamping));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, SoftLumpMaxDistance));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, SoftLumpFeedback));

	// Keep the reduction settings visible but disabled when simulating the full mesh.
	{
		IDetailGroup& Reduction = Basic.AddGroup(TEXT("Reduction"), LOCTEXT("ReductionGroup", "Reduction"), false, true);
		const TAttribute<EVisibility> NotFollower = TAttribute<EVisibility>::CreateLambda([Setting]() { return Setting.IsValid() && Setting->IsFollower() ? EVisibility::Collapsed : EVisibility::Visible; });
		Reduction.HeaderProperty(Layout.GetProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bEnableReduction))).Visibility(NotFollower);
		const TAttribute<bool> ReductionOn = TAttribute<bool>::CreateLambda([Setting]() { return Setting.IsValid() && Setting->bEnableReduction; });
		// Simulate + Collapse Edges protects every pin fade regardless of mask tolerance.
		const FName MaskTolerance = GET_MEMBER_NAME_CHECKED(UChiffonSetting, SimulationMaskTolerancePercent);
		const auto ShowTolerance = TAttribute<EVisibility>::CreateLambda([Setting]()
		{
			return Setting.IsValid() && !Setting->IsFollower() &&
				(Setting->Mode != EChiffonCardMode::Simulate || Setting->ReductionMethod != EChiffonReductionMethod::Collapse)
				? EVisibility::Visible : EVisibility::Collapsed;
		});
		const FName Rows[] = {
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, ReductionMethod),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, SimulationReductionPercent),
			MaskTolerance,
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, bReduceStitchedVertices),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, bReducePinnedVertices),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, bReduceOpenEdges),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, OpenEdgeMaxTurnAngle),
		};
		for (const FName Row : Rows)
			Reduction.AddPropertyRow(Layout.GetProperty(Row)).IsEnabled(ReductionOn).Visibility(Row == MaskTolerance ? ShowTolerance : NotFollower);
	}

	// Advanced: stretch limits and the per-swing iteration counts (the Solver's Quality sets the defaults).
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bUseTethers), EPropertyLocation::Advanced);
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, MaxStretch), EPropertyLocation::Advanced);
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, TetherAnchorMask), EPropertyLocation::Advanced);
	AddSolverOverride(GET_MEMBER_NAME_CHECKED(UChiffonSetting, ShapeIterations), &FChiffonCardSolverCounts::ShapeIterations, 0, 32, EPropertyLocation::Advanced);
	AddSolverOverride(GET_MEMBER_NAME_CHECKED(UChiffonSetting, SkinPositionIterations), &FChiffonCardSolverCounts::SkinPositionIterations, 0, 32, EPropertyLocation::Advanced);
	AddSolverOverride(GET_MEMBER_NAME_CHECKED(UChiffonSetting, LocalVolumeIterations), &FChiffonCardSolverCounts::LocalVolumeIterations, 0, 32, EPropertyLocation::Advanced);

	// Then in working order: what to simulate, how it is pinned, what it hits.
	Layout.EditCategory("Swing", LOCTEXT("SwingCategory", "Swing"));
	Layout.EditCategory("Selection", LOCTEXT("SelectionCategory", "Simulated Vertices"));
	Layout.EditCategory("Mask", LOCTEXT("MaskCategory", "Pin Mask"));
	auto& Collision = Layout.EditCategory("Collision", LOCTEXT("CollisionCategory", "Collision")).InitiallyCollapsed(true);
	const TAttribute<bool> HasClothTargets = TAttribute<bool>::CreateLambda([Setting, StandardMode]()
	{
		return StandardMode.Get() && Setting.IsValid() && (Setting->bSelfCollision || !Setting->CollisionGroups.IsEmpty());
	});
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bPhysicsAssetCollision));
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, PhysicsAssetOverride));
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, CollisionThickness));
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, CollisionFriction));
	// Unsimulated parts, the Body Mesh and Collide With Groups are targets in both modes.
	// Cloth CCD and Edge Contacts are costly refinements of cloth contacts, so they sit under Advanced.
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bCollideWithBodySections));
	const FSimpleDelegate Navigate = OpenSolver;
	Collision.AddCustomRow(LOCTEXT("BlockedCollisionFilter", "Unsimulated mesh collision"))
	.Visibility(TAttribute<EVisibility>::CreateLambda([Setting, Owner]()
	{
		return Owner.IsValid() && Owner->HasBlockedSkinCollision(Setting.Get()) ? EVisibility::Visible : EVisibility::Collapsed;
	}))
	.WholeRowContent()
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 3)
		[
			SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FLinearColor(1.f, 0.75f, 0.3f))
			.Text_Lambda([Owner]()
			{
				return Owner.IsValid() && Owner->GetSkinCollisionState() == EChiffonSkinCollisionState::NoMeshPasses
					? LOCTEXT("BlockedMeshIterations", "Mesh Contact Push-Out Iterations is zero. This collision is inactive.")
					: LOCTEXT("BlockedUnsimulated", "Allow Unsimulated Mesh Collision is off in Solver. This collision is inactive.");
			})
		]
		+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Left).Padding(0, 0, 0, 4)
		[
			SNew(SButton).Text(LOCTEXT("OpenCollisionSolver", "Open Solver Settings"))
			.Visibility(Navigate.IsBound() ? EVisibility::Visible : EVisibility::Collapsed)
			.OnClicked_Lambda([Navigate]() { Navigate.ExecuteIfBound(); return FReply::Handled(); })
		]
	];
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bSelfCollision));
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bSelfCollisionInLightweightMode));
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bContinuousCollisionDetection), UChiffonSetting::StaticClass(), NAME_None, EPropertyLocation::Advanced).IsEnabled(HasClothTargets);
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bEdgeCollision), UChiffonSetting::StaticClass(), NAME_None, EPropertyLocation::Advanced).IsEnabled(HasClothTargets);
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bEdgeContactsBordersOnly), UChiffonSetting::StaticClass(), NAME_None, EPropertyLocation::Advanced).IsEnabled(TAttribute<bool>::CreateLambda([Setting, HasClothTargets]()
	{
		return HasClothTargets.Get() && Setting->bEdgeCollision;
	}));
}

#undef LOCTEXT_NAMESPACE
