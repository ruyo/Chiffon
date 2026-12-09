#include "ChiffonCooker.h"
#include "ChiffonDeformer.h"
#include "ChiffonMotionPreset.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Misc/PackageName.h"
#include "ObjectTools.h"
#include "UObject/UnrealType.h"
#include "ScopedTransaction.h"
#include "UObject/UObjectIterator.h"

#define LOCTEXT_NAMESPACE "ChiffonTuningPresets"

const TArray<TPair<FText, FChiffonTuningPreset>>& UChiffonCookLibrary::GetBuiltInTuningPresets()
{
	static const TArray<TPair<FText, FChiffonTuningPreset>> Presets = []()
	{
		auto Make = [](const TCHAR* Name, float Stretch, float Bend, float Shape, float Damping, int32 Substeps, FVector Gravity = FVector(0, 0, -980))
		{
			FChiffonTuningPreset Preset;
			Preset.Name = Name; Preset.MaxDistance = -1; Preset.Stiffness = Stretch; Preset.BendStiffness = Bend;
			Preset.ShapeStiffness = Shape; Preset.Damping = Damping; Preset.Substeps = Substeps; Preset.Gravity = Gravity;
			return Preset;
		};
		TArray<TPair<FText, FChiffonTuningPreset>> Out;
		Out.Emplace(LOCTEXT("PresetKeepShape1", "KeepShape1"), Make(TEXT("KeepShape1"), 1.f, 1.f, 0.6f, 0.2f, 0, FVector::ZeroVector));
		Out.Emplace(LOCTEXT("PresetKeepShape2", "KeepShape2"), Make(TEXT("KeepShape2"), 1.f, 1.f, 0.8f, 0.2f, 4, FVector::ZeroVector));
		Out.Emplace(LOCTEXT("PresetDefault", "Default"), Make(TEXT("Default"), 0.9f, 0.35f, 0.0f, 0.02f, 4));
		Out.Emplace(LOCTEXT("PresetLight", "Light And Airy"), Make(TEXT("Light And Airy"), 0.85f, 0.1f, 0.0f, 0.01f, 4));
		Out.Emplace(LOCTEXT("PresetHeavy", "Heavy Cloth"), Make(TEXT("Heavy Cloth"), 0.95f, 0.4f, 0.0f, 0.08f, 6));
		Out.Emplace(LOCTEXT("PresetFirm", "Firm"), Make(TEXT("Firm"), 1.0f, 0.8f, 0.03f, 0.05f, 6));
		Out.Emplace(LOCTEXT("PresetKeepShape", "Keep Shape"), Make(TEXT("Keep Shape"), 0.95f, 0.6f, 0.1f, 0.05f, 4));
		return Out;
	}();
	return Presets;
}

namespace ChiffonPresetFields
{
/** One preset field and the swing property it sets. Built from the metadata of FChiffonTuningPreset (see its comment). */
struct FPresetField
{
	const FProperty* Preset = nullptr;
	const FProperty* Card = nullptr;
	double KeepBelow = -UE_BIG_NUMBER;
	bool bSoftBodyOnly = false, bClothOnly = false;
};

const TArray<FPresetField>& Get()
{
	static const TArray<FPresetField> Fields = []()
	{
		TArray<FPresetField> Out;
		for (TFieldIterator<FProperty> It(FChiffonTuningPreset::StaticStruct()); It; ++It)
		{
			if (It->GetFName() == GET_MEMBER_NAME_CHECKED(FChiffonTuningPreset, Name)) continue;
			FPresetField Field;
			Field.Preset = *It;
			const FString Target = It->GetMetaData(TEXT("PresetTarget"));
			Field.Card = FindFProperty<FProperty>(UChiffonSetting::StaticClass(), Target.IsEmpty() ? It->GetFName() : FName(*Target));
			if (!ensureMsgf(Field.Card, TEXT("Preset field %s has no swing property"), *It->GetName())) continue;
			if (It->HasMetaData(TEXT("PresetKeepBelow"))) Field.KeepBelow = FCString::Atod(*It->GetMetaData(TEXT("PresetKeepBelow")));
			const FString& Mode = It->GetMetaData(TEXT("PresetMode"));
			Field.bSoftBodyOnly = Mode == TEXT("SoftBody");
			Field.bClothOnly = Mode == TEXT("Cloth");
			Out.Add(Field);
		}
		return Out;
	}();
	return Fields;
}

bool AppliesTo(const FPresetField& Field, const UChiffonSetting& Setting)
{
	const bool bSoftBody = Setting.Mode == EChiffonCardMode::SoftBody;
	return !(Field.bSoftBodyOnly && !bSoftBody) && !(Field.bClothOnly && bSoftBody);
}

const FEnumProperty* AsSwitch(const FProperty* Property)
{
	const FEnumProperty* Enum = CastField<FEnumProperty>(Property);
	return Enum && Enum->GetEnum() == StaticEnum<EChiffonPresetSwitch>() ? Enum : nullptr;
}

/** True when the preset leaves the swing's own value. */
bool Keeps(const FPresetField& Field, const FChiffonTuningPreset& Preset)
{
	const void* Value = Field.Preset->ContainerPtrToValuePtr<void>(&Preset);
	if (const FEnumProperty* Switch = AsSwitch(Field.Preset))
		return Switch->GetUnderlyingProperty()->GetSignedIntPropertyValue(Value) == int64(EChiffonPresetSwitch::Keep);
	if (const FNumericProperty* Number = CastField<FNumericProperty>(Field.Preset))
		return (Number->IsFloatingPoint() ? Number->GetFloatingPointPropertyValue(Value) : double(Number->GetSignedIntPropertyValue(Value))) < Field.KeepBelow;
	return false;
}

/** The preset value clamped to the swing property's range, written into Out (a value of the swing property's type). */
void Convert(const FPresetField& Field, const FChiffonTuningPreset& Preset, void* Out)
{
	const void* Value = Field.Preset->ContainerPtrToValuePtr<void>(&Preset);
	if (const FEnumProperty* Switch = AsSwitch(Field.Preset))
	{
		CastFieldChecked<FBoolProperty>(Field.Card)->SetPropertyValue(Out, Switch->GetUnderlyingProperty()->GetSignedIntPropertyValue(Value) == int64(EChiffonPresetSwitch::On));
		return;
	}
	const FNumericProperty* From = CastField<FNumericProperty>(Field.Preset);
	const FNumericProperty* To = CastField<FNumericProperty>(Field.Card);
	if (!From || !To)
	{
		Field.Card->CopySingleValue(Out, Value);
		return;
	}
	double Number = From->IsFloatingPoint() ? From->GetFloatingPointPropertyValue(Value) : double(From->GetSignedIntPropertyValue(Value));
	if (Field.Card->HasMetaData(TEXT("ClampMin"))) Number = FMath::Max(Number, FCString::Atod(*Field.Card->GetMetaData(TEXT("ClampMin"))));
	if (Field.Card->HasMetaData(TEXT("ClampMax"))) Number = FMath::Min(Number, FCString::Atod(*Field.Card->GetMetaData(TEXT("ClampMax"))));
	if (To->IsFloatingPoint()) To->SetFloatingPointPropertyValue(Out, Number);
	else To->SetIntPropertyValue(Out, int64(FMath::RoundToInt64(Number)));
}

/** Writes the swing's value into the preset field. */
void Read(const FPresetField& Field, const UChiffonSetting& Setting, FChiffonTuningPreset& Preset)
{
	const void* Value = Field.Card->ContainerPtrToValuePtr<void>(&Setting);
	void* Out = Field.Preset->ContainerPtrToValuePtr<void>(&Preset);
	if (const FEnumProperty* Switch = AsSwitch(Field.Preset))
	{
		const bool bOn = CastFieldChecked<FBoolProperty>(Field.Card)->GetPropertyValue(Value);
		Switch->GetUnderlyingProperty()->SetIntPropertyValue(Out, int64(bOn ? EChiffonPresetSwitch::On : EChiffonPresetSwitch::Off));
	}
	else Field.Preset->CopySingleValue(Out, Value);
}

bool NearlyEqual(double A, double B) { return FMath::Abs(A - B) <= 1.e-4 * FMath::Max(1., FMath::Abs(A)); }

/** True when the swing already has the value the preset would set. */
bool Matches(const FPresetField& Field, const FChiffonTuningPreset& Preset, const UChiffonSetting& Setting)
{
	// Aligned for the property type (FVector holds doubles).
	void* const Converted = Field.Card->AllocateAndInitializeValue();
	Convert(Field, Preset, Converted);
	const void* Current = Field.Card->ContainerPtrToValuePtr<void>(&Setting);
	bool bEqual;
	if (const FNumericProperty* Number = CastField<FNumericProperty>(Field.Card); Number && Number->IsFloatingPoint())
		bEqual = NearlyEqual(Number->GetFloatingPointPropertyValue(Converted), Number->GetFloatingPointPropertyValue(Current));
	else if (const FStructProperty* Struct = CastField<FStructProperty>(Field.Card); Struct && Struct->Struct == TBaseStructure<FVector>::Get())
	{
		const FVector& A = *static_cast<const FVector*>(Converted);
		const FVector& B = *static_cast<const FVector*>(Current);
		bEqual = NearlyEqual(A.X, B.X) && NearlyEqual(A.Y, B.Y) && NearlyEqual(A.Z, B.Z);
	}
	else bEqual = Field.Card->Identical(Converted, Current);
	Field.Card->DestroyAndFreeValue(Converted);
	return bEqual;
}
}

void UChiffonCookLibrary::ApplyTuningPreset(UChiffonSetting& Setting, const FChiffonTuningPreset& Preset)
{
	using namespace ChiffonPresetFields;
	const FScopedTransaction Transaction(FText::Format(LOCTEXT("ApplyPresetTransaction", "Apply Tuning Preset {0}"), FText::FromString(Preset.Name)));
	Setting.Modify();
	// One change event per property: listeners see Motion values only and do not rebuild the cook cache.
	for (const FPresetField& Field : Get())
	{
		if (!AppliesTo(Field, Setting) || Keeps(Field, Preset)) continue;
		FProperty* Property = const_cast<FProperty*>(Field.Card);
		Setting.PreEditChange(Property);
		Convert(Field, Preset, Property->ContainerPtrToValuePtr<void>(&Setting));
		FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
		Setting.PostEditChangeProperty(Event);
	}
}

bool UChiffonCookLibrary::CanUsePresetAsset(const UChiffonSetting& Setting, const FChiffonTuningPreset& Preset)
{
	using namespace ChiffonPresetFields;
	if (Setting.IsFollower()) return false;
	// Older soft-body saves also populated cloth properties, so check their soft-body values first.
	// Built-ins and legacy cloth presets had no explicit stretch limit and remain shared.
	const bool bSoft = Setting.Mode == EChiffonCardMode::SoftBody;
	for (const FPresetField& Field : Get())
	{
		if (Field.bSoftBodyOnly && !Keeps(Field, Preset)) return bSoft;
	}
	return !bSoft || (Preset.UseTethers == EChiffonPresetSwitch::Keep && Preset.MaxStretch < 0.f);
}

bool UChiffonCookLibrary::ApplyTuningPreset(UChiffonSetting* Setting, const FString& Name)
{
	if (!Setting) return false;
	for (TObjectIterator<UChiffonMotionPreset> It; It; ++It)
	{
		if (!It->HasAnyFlags(RF_ClassDefaultObject) && (It->GetName() == Name || It->Values.Name == Name) &&
			CanUsePresetAsset(*Setting, It->Values))
		{
			ApplyTuningPreset(*Setting, It->Values);
			return true;
		}
	}
	for (const auto& Pair : GetBuiltInTuningPresets())
	{
		if (Pair.Value.Name == Name) { ApplyTuningPreset(*Setting, Pair.Value); return true; }
	}
	return false;
}

FChiffonTuningPreset UChiffonCookLibrary::CaptureTuningPreset(const UChiffonSetting& Setting)
{
	FChiffonTuningPreset Values;
	for (const ChiffonPresetFields::FPresetField& Field : ChiffonPresetFields::Get())
	{
		if (ChiffonPresetFields::AppliesTo(Field, Setting)) ChiffonPresetFields::Read(Field, Setting, Values);
	}
	return Values;
}

UChiffonMotionPreset* UChiffonCookLibrary::SaveTuningPreset(UChiffonSetting* Setting, const FString& Name)
{
	const FString Trimmed = Name.TrimStartAndEnd();
	const UChiffonDeformer* Deformer = Setting ? Setting->GetTypedOuter<UChiffonDeformer>() : nullptr;
	if (!Deformer || Trimmed.IsEmpty()) return nullptr;
	// Next to the character's asset, so presets of one project end up together.
	const FString Folder = FPackageName::GetLongPackagePath(Deformer->GetOutermost()->GetName());
	const FString PackageName = Folder / (TEXT("MP_") + ObjectTools::SanitizeInvalidChars(Trimmed, INVALID_LONGPACKAGE_CHARACTERS));
	if (!FPackageName::IsValidLongPackageName(PackageName)) return nullptr;
	const FString ObjectPath = PackageName + TEXT(".") + FPackageName::GetLongPackageAssetName(PackageName);
	// A preset of this name may exist unsaved in memory, or on disk. (Loading a missing package would leave an empty one behind.)
	UChiffonMotionPreset* Preset = FindObject<UChiffonMotionPreset>(nullptr, *ObjectPath);
	if (!Preset && FPackageName::DoesPackageExist(PackageName))
	{
		Preset = LoadObject<UChiffonMotionPreset>(nullptr, *ObjectPath);
		if (!Preset) return nullptr;
	}
	if (!Preset)
	{
		Preset = NewObject<UChiffonMotionPreset>(CreatePackage(*PackageName), *FPackageName::GetLongPackageAssetName(PackageName), RF_Public | RF_Standalone | RF_Transactional);
		FAssetRegistryModule::AssetCreated(Preset);
	}
	Preset->Modify();
	Preset->Values = CaptureTuningPreset(*Setting);
	Preset->Values.Name = Trimmed;
	Preset->Values.Substeps = FMath::Clamp(Preset->Values.Substeps, 0, 16);
	Preset->MarkPackageDirty();
	return Preset;
}

FText UChiffonCookLibrary::FindMatchingTuningPreset(const UChiffonSetting& Setting)
{
	using namespace ChiffonPresetFields;
	auto Matches = [&Setting](const FChiffonTuningPreset& Preset)
	{
		for (const FPresetField& Field : Get())
		{
			if (!AppliesTo(Field, Setting) || Keeps(Field, Preset)) continue;
			if (!ChiffonPresetFields::Matches(Field, Preset, Setting)) return false;
		}
		return true;
	};
	// Preset assets that are loaded (the Preset menu loads them all).
	for (TObjectIterator<UChiffonMotionPreset> It; It; ++It)
	{
		if (!It->HasAnyFlags(RF_ClassDefaultObject) && CanUsePresetAsset(Setting, It->Values) && Matches(It->Values)) return FText::FromString(It->Values.Name.IsEmpty() ? It->GetName() : It->Values.Name);
	}
	for (const auto& Pair : GetBuiltInTuningPresets())
	{
		if (Matches(Pair.Value)) return Pair.Key;
	}
	return FText::GetEmpty();
}

#undef LOCTEXT_NAMESPACE
