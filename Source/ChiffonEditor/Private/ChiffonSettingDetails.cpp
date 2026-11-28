#include "ChiffonSettingDetails.h"
#include "ChiffonSetting.h"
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
			auto Add = [&Menu, Setting](const FText& Label, const FChiffonTuningPreset& Preset)
			{
				const FText Distance = Preset.MaxDistance >= 0
					? FText::Format(LOCTEXT("PresetEntryDistance", ", max swing {0} cm"), FText::AsNumber(Preset.MaxDistance)) : FText::GetEmpty();
				const FText Tip = FText::Format(LOCTEXT("PresetEntryTooltip", "Stretch {0}, bend {1}, shape {2}, damping {3}, substeps {4}, gravity {6}{5}"),
					FText::AsNumber(Preset.Stiffness), FText::AsNumber(Preset.BendStiffness), FText::AsNumber(Preset.ShapeStiffness),
					FText::AsNumber(Preset.Damping), FText::AsNumber(Preset.Substeps), Distance, FText::FromString(Preset.Gravity.ToString()));
				Menu.AddMenuEntry(Label, Tip, FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([Setting, Preset]()
				{
					if (Setting.IsValid()) UChiffonCookLibrary::ApplyTuningPreset(*Setting, Preset);
				})));
			};
			Menu.BeginSection(NAME_None, LOCTEXT("PresetBuiltIn", "Built-In"));
			for (const auto& Pair : UChiffonCookLibrary::GetBuiltInTuningPresets()) Add(Pair.Key, Pair.Value);
			Menu.EndSection();
			// Preset assets of the whole project.
			TArray<FAssetData> Assets;
			FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get().GetAssetsByClass(UChiffonMotionPreset::StaticClass()->GetClassPathName(), Assets);
			if (!Assets.IsEmpty())
			{
				Menu.BeginSection(NAME_None, LOCTEXT("PresetAssets", "Preset Assets"));
				for (const FAssetData& Asset : Assets)
				{
					if (const UChiffonMotionPreset* Preset = Cast<UChiffonMotionPreset>(Asset.GetAsset()))
					{
						Add(FText::FromString(Preset->Values.Name.IsEmpty() ? Preset->GetName() : Preset->Values.Name), Preset->Values);
					}
				}
				Menu.EndSection();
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
	auto Add = [&Basic](FName Name, EPropertyLocation::Type Location = EPropertyLocation::Default) { Basic.AddProperty(Name, UChiffonSetting::StaticClass(), NAME_None, Location); };
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, MaxDistance));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, Stiffness));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, BendStiffness));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, ShapeStiffness));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, SkinPositionStiffness));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, SkinPositionTipMultiplier));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, Damping));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, Substeps));
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, Gravity));
	// Reduction: one group whose header is the on/off switch, so the full and reduced mesh can be compared at a click.
	// Off greys out the values below and keeps them.
	{
		IDetailGroup& Reduction = Basic.AddGroup(TEXT("Reduction"), LOCTEXT("ReductionGroup", "Reduction"), false, true);
		Reduction.HeaderProperty(Layout.GetProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bEnableReduction)));
		const TAttribute<bool> ReductionOn = TAttribute<bool>::CreateLambda([Setting]() { return Setting.IsValid() && Setting->bEnableReduction; });
		const FName Shared[] = {
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, ReductionMethod),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, SimulationReductionPercent),
		};
		for (const FName Row : Shared) Reduction.AddPropertyRow(Layout.GetProperty(Row)).IsEnabled(ReductionOn);
		const FName CollapseRows[] = {
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, SimulationMaskTolerancePercent),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, bReduceStitchedVertices),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, bReducePinnedVertices),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, bReduceOpenEdges),
			GET_MEMBER_NAME_CHECKED(UChiffonSetting, OpenEdgeMaxTurnAngle),
		};
		// Remesh also collapses first, and keeps that result for the pieces it cannot rebuild, so these apply to both.
		for (const FName Row : CollapseRows) Reduction.AddPropertyRow(Layout.GetProperty(Row)).IsEnabled(ReductionOn);
	}
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bUseTethers), EPropertyLocation::Advanced);
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, MaxStretch), EPropertyLocation::Advanced);
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, TetherAnchorMask), EPropertyLocation::Advanced);

	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, Inertia), EPropertyLocation::Advanced);
	Add(GET_MEMBER_NAME_CHECKED(UChiffonSetting, MaxSpeed), EPropertyLocation::Advanced);

	// Then in working order: what to simulate, how it is pinned, what it hits.
	Layout.EditCategory("Swing", LOCTEXT("SwingCategory", "Swing"));
	Layout.EditCategory("Selection", LOCTEXT("SelectionCategory", "Simulated Vertices"));
	Layout.EditCategory("Mask", LOCTEXT("MaskCategory", "Pin Mask"));
	auto& Collision = Layout.EditCategory("Collision", LOCTEXT("CollisionCategory", "Collision")).InitiallyCollapsed(true);
	const TAttribute<bool> HasClothTargets = TAttribute<bool>::CreateLambda([Setting]()
	{
		return Setting.IsValid() && (Setting->bSelfCollision || !Setting->CollisionGroups.IsEmpty());
	});
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bPhysicsAssetCollision));
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, PhysicsAssetOverride));
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, CollisionThickness));
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bCollideWithBodySections));
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bSelfCollision));
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bContinuousCollisionDetection)).IsEnabled(HasClothTargets);
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bEdgeCollision)).IsEnabled(HasClothTargets);
	Collision.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, bEdgeContactsBordersOnly)).IsEnabled(TAttribute<bool>::CreateLambda([Setting]()
	{
		return Setting.IsValid() && Setting->bEdgeCollision && (Setting->bSelfCollision || !Setting->CollisionGroups.IsEmpty());
	}));
}

#undef LOCTEXT_NAMESPACE
