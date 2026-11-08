#include "ChiffonSettingDetails.h"
#include "ChiffonSetting.h"
#include "ChiffonDeformer.h"
#include "ChiffonDeformerInstance.h"
#include "ChiffonCookCache.h"
#include "ChiffonCooker.h"
#include "Components/SkinnedMeshComponent.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "IPropertyUtilities.h"
#include "PropertyHandle.h"
#include "UObject/UObjectIterator.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/SBoxPanel.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingDetails"

namespace
{
FText ApplyMask(UChiffonSetting* Setting)
{
	if (!Setting || !GEditor) return FText::GetEmpty();
	UWorld* World = GEditor->GetEditorWorldContext().World();
	TSet<UChiffonCookCache*> Updated;
	TArray<TWeakObjectPtr<USkinnedMeshComponent>> Preview;
	for (TObjectIterator<USkinnedMeshComponent> It; It; ++It)
	{
		if (!It->IsRegistered() || It->GetWorld() != World) continue;
		for (UMeshDeformerInstance* Active : It->GetMeshDeformerInstances().DeformerInstances)
		{
			const auto* Instance = Cast<UChiffonDeformerInstance>(Active);
			auto* Deformer = Instance ? Instance->GetSourceDeformer() : nullptr;
			if (!Deformer || !Deformer->Settings.Contains(Setting)) continue;
			for (UChiffonCookCache* Cache : Deformer->CookCaches)
			{
				if (!Cache || Cache->Mesh != It->GetSkinnedAsset() || Updated.Contains(Cache)) continue;
				FString Error;
				if (!UChiffonCookLibrary::IsCacheCurrent(Deformer, Cache, Error)
					&& !UChiffonCookLibrary::BuildCache(Deformer, Cache, Error))
					return FText::FromString(Error);
				Updated.Add(Cache);
			}
			Preview.AddUnique(*It);
		}
	}
	if (Updated.IsEmpty()) return LOCTEXT("NoCharacter", "Open a level that contains a character using this setting.");
	for (const auto& Component : Preview)
		if (Component.IsValid()) Component->ReregisterComponent();
	GEditor->RedrawLevelEditingViewports();
	return LOCTEXT("Applied", "Applied. Save the setting and the cook caches to keep the change.");
}

FText LayerLabel(const FChiffonMaskLayer& Layer, int32 Index, bool bMax)
{
	const FText Source = StaticEnum<EChiffonMaskSource>()->GetDisplayNameTextByValue(int64(Layer.Source));
	const FText Format = bMax ? LOCTEXT("LayerFree", "Layer {0} ({1}): free at") : LOCTEXT("LayerPinned", "Layer {0} ({1}): pinned at");
	return FText::Format(Format, Index + 1, Source);
}
}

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

	auto& Basic = Layout.EditCategory("Tuning", LOCTEXT("TuningCategory", "Quick Tuning"), ECategoryPriority::Important);
	auto AddValue = [&Basic](const FText& Label, TSharedPtr<IPropertyHandle> Value)
	{
		if (!Value.IsValid() || !Value->IsValidHandle()) return;
		Basic.AddCustomRow(Label)
		.NameContent()[SNew(STextBlock).Text(Label).ToolTipText(Value->GetToolTipText()).Font(IDetailLayoutBuilder::GetDetailFont())]
		.ValueContent().MinDesiredWidth(180)[Value->CreatePropertyValueWidget()];
	};
	auto Property = [&Layout](FName Name) { return Layout.GetProperty(Name); };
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
				const FText Tip = FText::Format(LOCTEXT("PresetEntryTooltip", "Stretch {0}, bend {1}, shape {2}, damping {3}, substeps {4}{5}"),
					FText::AsNumber(Preset.Stiffness), FText::AsNumber(Preset.BendStiffness), FText::AsNumber(Preset.ShapeStiffness),
					FText::AsNumber(Preset.Damping), FText::AsNumber(Preset.Substeps), Distance);
				Menu.AddMenuEntry(Label, Tip, FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([Setting, Preset]()
				{
					if (Setting.IsValid()) UChiffonCookLibrary::ApplyTuningPreset(*Setting, Preset);
				})));
			};
			Menu.BeginSection(NAME_None, LOCTEXT("PresetBuiltIn", "Built-In"));
			for (const auto& Pair : UChiffonCookLibrary::GetBuiltInTuningPresets()) Add(Pair.Key, Pair.Value);
			Menu.EndSection();
			if (Setting.IsValid() && !Setting->TuningPresets.IsEmpty())
			{
				Menu.BeginSection(NAME_None, LOCTEXT("PresetSaved", "Saved In This Setting"));
				for (const FChiffonTuningPreset& Preset : Setting->TuningPresets) Add(FText::FromString(Preset.Name), Preset);
				Menu.EndSection();
			}
			return Menu.MakeWidget();
		})
	];
	TSharedRef<SEditableTextBox> NameBox = SNew(SEditableTextBox).Font(IDetailLayoutBuilder::GetDetailFont())
		.HintText(LOCTEXT("PresetNameHint", "Preset name"));
	Basic.AddCustomRow(LOCTEXT("SavePresetRow", "Save Current As"))
	.NameContent()[SNew(STextBlock).Text(LOCTEXT("SavePresetRow", "Save Current As")).Font(IDetailLayoutBuilder::GetDetailFont())
		.ToolTipText(LOCTEXT("SavePresetTooltip", "Saves the current motion values (including Max Swing Distance) as a preset in this setting. A preset with the same name is replaced."))]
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
				if (Setting.IsValid() && UChiffonCookLibrary::SaveTuningPreset(Setting.Get(), NameBox->GetText().ToString()))
				{
					NameBox->SetText(FText::GetEmpty());
					Utilities->RequestForceRefresh();
				}
				return FReply::Handled();
			})
		]
	];
	AddValue(LOCTEXT("MaxSwing", "Max Swing Distance (cm)"), Property(GET_MEMBER_NAME_CHECKED(UChiffonSetting, MaxDistance)));
	AddValue(LOCTEXT("Stretch", "Stretch Stiffness"), Property(GET_MEMBER_NAME_CHECKED(UChiffonSetting, Stiffness)));
	AddValue(LOCTEXT("Bend", "Bend Stiffness"), Property(GET_MEMBER_NAME_CHECKED(UChiffonSetting, BendStiffness)));
	AddValue(LOCTEXT("Shape", "Shape Stiffness"), Property(GET_MEMBER_NAME_CHECKED(UChiffonSetting, ShapeStiffness)));
	AddValue(LOCTEXT("Damping", "Damping"), Property(GET_MEMBER_NAME_CHECKED(UChiffonSetting, Damping)));
	AddValue(LOCTEXT("Substeps", "Substeps"), Property(GET_MEMBER_NAME_CHECKED(UChiffonSetting, Substeps)));

	const auto Layers = Layout.GetProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, MaskLayers))->AsArray();
	const auto Refresh = FSimpleDelegate::CreateSP(Layout.GetPropertyUtilities(), &IPropertyUtilities::RequestForceRefresh);
	if (Layers.IsValid()) Layers->SetOnNumElementsChanged(Refresh);
	for (int32 I = 0; Layers.IsValid() && I < Setting->MaskLayers.Num(); ++I)
	{
		const auto Layer = Layers->GetElement(I);
		const auto& Rule = Setting->MaskLayers[I];
		Layer->GetChildHandle("Source")->SetOnPropertyValueChanged(Refresh);
		switch (Rule.Source)
		{
		case EChiffonMaskSource::SkinWeight:
			AddValue(LayerLabel(Rule, I, false), Layer->GetChildHandle("WeightMin"));
			AddValue(LayerLabel(Rule, I, true), Layer->GetChildHandle("WeightMax"));
			break;
		case EChiffonMaskSource::Section:
			break;
		case EChiffonMaskSource::VertexColor:
			AddValue(FText::Format(LOCTEXT("PaintStrength", "Layer {0} (Painted Value): strength"), I + 1), Layer->GetChildHandle("Strength"));
			break;
		default:
			AddValue(LayerLabel(Rule, I, false), Layer->GetChildHandle("RangeMin"));
			AddValue(LayerLabel(Rule, I, true), Layer->GetChildHandle("RangeMax"));
			break;
		}
	}
	auto Status = SNew(STextBlock).AutoWrapText(true);
	Basic.AddCustomRow(LOCTEXT("ApplyRow", "Apply Mask")).WholeRowContent()
	[
		SNew(SButton).Text(LOCTEXT("ApplyButton", "Rebuild Caches For The Open Level"))
		.ToolTipText(LOCTEXT("ApplyTooltip", "Rebuilds the cook caches of characters in the open level that use this setting, so the level shows the new mask."))
		.OnClicked_Lambda([Setting, Status]()
		{
			Status->SetText(ApplyMask(Setting.Get()));
			return FReply::Handled();
		})
	];
	Basic.AddCustomRow(FText::GetEmpty()).WholeRowContent()[Status];
	Layout.EditCategory("Target", LOCTEXT("TargetCategory", "Target"));
	Layout.EditCategory("Selection", LOCTEXT("SelectionCategory", "Simulated Vertices"));
	Layout.EditCategory("Mask", LOCTEXT("MaskCategory", "Pin Mask"));
	Layout.EditCategory("Motion", LOCTEXT("MotionCategory", "Motion")).InitiallyCollapsed(true);
	Layout.EditCategory("Collision", LOCTEXT("CollisionCategory", "Collision")).InitiallyCollapsed(true);
}

#undef LOCTEXT_NAMESPACE
