#include "ChiffonSetting.h"
#include "ChiffonDeformer.h"
#include "ChiffonMotionPreset.h"
#include "ChiffonCooker.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "IDetailTreeNode.h"
#include "IPropertyRowGenerator.h"
#include "Internationalization/Culture.h"
#include "Internationalization/Internationalization.h"
#include "Widgets/SWidget.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonMotionLabelsTest, "Chiffon.Editor.MotionLabels",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonMotionLabelsTest::RunTest(const FString& Parameters)
{
	const FString Language = FInternationalization::Get().GetCurrentLanguage()->GetTwoLetterISOLanguageName();
	if (Language != TEXT("ja") && Language != TEXT("en")) return true;
	const bool bJapanese = Language == TEXT("ja");
	const FText Heading = NSLOCTEXT("ChiffonSettingDetails", "InertiaGroup", "Inertia");
	TestEqual(TEXT("Motion group label"), Heading.ToString(), FString(bJapanese ? TEXT("慣性") : TEXT("Inertia")));
	auto Check = [&](UStruct* Owner, FName Name, const TCHAR* English, const TCHAR* Japanese)
	{
		const FProperty* Property = Owner->FindPropertyByName(Name);
		if (!TestNotNull(TEXT("Motion property"), Property)) return;
		TestEqual(English, Property->GetDisplayNameText().ToString(), FString(bJapanese ? Japanese : English));
	};
	Check(UChiffonSetting::StaticClass(), GET_MEMBER_NAME_CHECKED(UChiffonSetting, AngularInertia), TEXT("Rotation Inertia"), TEXT("回転の慣性"));
	Check(UChiffonSetting::StaticClass(), GET_MEMBER_NAME_CHECKED(UChiffonSetting, CollisionFriction), TEXT("Friction"), TEXT("摩擦"));
	Check(FChiffonTuningPreset::StaticStruct(), GET_MEMBER_NAME_CHECKED(FChiffonTuningPreset, UseBackstop), TEXT("Backstop"), TEXT("バックストップ"));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonTuningPresetTest, "Chiffon.Editor.TuningPresets",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonTuningPresetTest::RunTest(const FString& Parameters)
{
	const auto& Presets = UChiffonCookLibrary::GetBuiltInTuningPresets();
	if (!TestTrue(TEXT("KeepShape presets lead the menu"), Presets.Num() >= 2)) return false;
	TestEqual(TEXT("First preset"), Presets[0].Value.Name, FString(TEXT("KeepShape1")));
	TestEqual(TEXT("Second preset"), Presets[1].Value.Name, FString(TEXT("KeepShape2")));
	UChiffonDeformer* Deformer = NewObject<UChiffonDeformer>();
	UChiffonSetting* Setting = NewObject<UChiffonSetting>(Deformer);
	TestEqual(TEXT("New settings match the default preset"), UChiffonCookLibrary::FindMatchingTuningPreset(*Setting).ToString(), Presets[0].Key.ToString());
	TestEqual(TEXT("New cards have no skin position spring"), Setting->SkinPositionStiffness, 0.f);
	TestEqual(TEXT("Shape iterations inherit the solver count"), Setting->ShapeIterations, -1);
	TestEqual(TEXT("Skin position iterations inherit the solver count"), Setting->SkinPositionIterations, -1);
	TestEqual(TEXT("New setting damping"), Setting->Damping, 0.2f);
	TestEqual(TEXT("New card inherits substeps"), Setting->Substeps, 0);
	TestEqual(TEXT("New solver substeps"), Deformer->Substeps, 2);
	TestEqual(TEXT("New deformer iterations"), GetDefault<UChiffonDeformer>()->SolverIterations, 2);
	TestEqual(TEXT("New solver shape iterations"), Deformer->ShapeIterations, 2);
	TestEqual(TEXT("New solver skin position iterations"), Deformer->SkinPositionIterations, 2);
	TestEqual(TEXT("New solver stretch iteration limit"), Deformer->MaxStretchIterations, 2);
	TestEqual(TEXT("New solver uses interleaved capsule push-out"), Deformer->CapsulePushOutIterations, -1);
	TestEqual(TEXT("New solver mesh push-out iterations"), Deformer->MeshPushOutIterations, 1);
	UChiffonSetting* Hair = NewObject<UChiffonSetting>(Deformer);
	Hair->Substeps = 4;
	TArray<FVector4f> Groups;
	Setting->AppendSolverParameters(Groups);
	Hair->AppendSolverParameters(Groups);
	TestEqual(TEXT("Shared solver buffer uses inherited substeps for the first card"), Groups[1].W, 2.f);
	TestEqual(TEXT("Shared solver buffer uses overridden substeps for the second card"), Groups[3].W, 4.f);
	Deformer->Substeps = 6;
	TestEqual(TEXT("Inherited card follows edited solver"), Setting->GetEffectiveSubsteps(), 6);
	TestEqual(TEXT("Overridden card keeps its own count"), Hair->GetEffectiveSubsteps(), 4);
	UChiffonCookLibrary::ApplyTuningPreset(*Hair, Presets[0].Value);
	TestEqual(TEXT("Preset restores substep inheritance"), Hair->GetEffectiveSubsteps(), 6);
	Deformer->ShapeIterations = 5;
	Deformer->SkinPositionIterations = 0;
	TestTrue(TEXT("Card inherits independent solver defaults"), Deformer->GetSpringIterations(*Setting) == FIntPoint(5, 0));
	Setting->SkinPositionIterations = 3;
	TestTrue(TEXT("Card overrides only skin"), Deformer->GetSpringIterations(*Setting) == FIntPoint(5, 3));
	Setting->ShapeIterations = 0;
	Setting->SkinPositionIterations = -1;
	Deformer->SkinPositionIterations = 7;
	TestTrue(TEXT("Card can disable shape and resume inheriting skin"), Deformer->GetSpringIterations(*Setting) == FIntPoint(0, 7));
	Setting->ShapeIterations = -1;
	Setting->Gravity = FVector(0, 0, -980);
	Setting->MaxDistance = 123;
	UChiffonCookLibrary::ApplyTuningPreset(*Setting, Presets[1].Value);
	TestTrue(TEXT("KeepShape2 applies zero gravity"), Setting->Gravity.IsZero());
	TestEqual(TEXT("KeepShape2 restores with shape 0.8"), Setting->ShapeStiffness, 0.8f);
	TestEqual(TEXT("KeepShape2 stretch"), Setting->Stiffness, 1.f);
	TestEqual(TEXT("KeepShape2 bend"), Setting->BendStiffness, 1.f);
	TestEqual(TEXT("KeepShape2 damping"), Setting->Damping, 0.2f);
	TestEqual(TEXT("Preset keeps garment-specific max distance"), Setting->MaxDistance, 123.f);
	TestEqual(TEXT("Applied preset matches"), UChiffonCookLibrary::FindMatchingTuningPreset(*Setting).ToString(), Presets[1].Key.ToString());
	Setting->Gravity = FVector(1, 2, 3);
	TestTrue(TEXT("Changing gravity makes the preset custom"), UChiffonCookLibrary::FindMatchingTuningPreset(*Setting).IsEmpty());
	FChiffonTuningPreset Custom = Presets[1].Value;
	Custom.ShapeIterations = 8; Custom.SkinPositionIterations = 0;
	Custom.WindResponse = 1.75f;
	Custom.bEnableTipVariation = true;
	Custom.TipVariationAmplitude = .2f;
	Custom.TipVariationTimeScale = .7f;
	Custom.TipVariationSpatialScale = 17.f;
	Custom.Gravity = FVector(4, 5, 6); Custom.Substeps = 32;
	UChiffonCookLibrary::ApplyTuningPreset(*Setting, Custom);
	TestEqual(TEXT("Custom shape iterations"), Setting->ShapeIterations, 8);
	TestEqual(TEXT("Custom skin iterations"), Setting->SkinPositionIterations, 0);
	TestTrue(TEXT("Preset enables tip variation"), Setting->bEnableTipVariation);
	TestEqual(TEXT("Variation amplitude"), Setting->TipVariationAmplitude, Custom.TipVariationAmplitude);
	TestEqual(TEXT("Variation time scale"), Setting->TipVariationTimeScale, Custom.TipVariationTimeScale);
	TestEqual(TEXT("Variation spatial scale"), Setting->TipVariationSpatialScale, Custom.TipVariationSpatialScale);
	TestEqual(TEXT("Preset restores wind response"), Setting->WindResponse, Custom.WindResponse);
	TestTrue(TEXT("Custom gravity is applied"), Setting->Gravity.Equals(Custom.Gravity));
	TestEqual(TEXT("Old preset substeps are limited to 16"), Setting->Substeps, 16);

	// Values added to presets later: built-in presets leave them alone, explicit values apply and match.
	Setting->Inertia = .3f; Setting->AngularInertia = .2f; Setting->bUseBackstop = true; Setting->BackstopDistance = 1.5f; Setting->bUseTethers = false;
	UChiffonCookLibrary::ApplyTuningPreset(*Setting, Presets[1].Value);
	TestEqual(TEXT("Built-in preset keeps movement inertia"), Setting->Inertia, .3f);
	TestEqual(TEXT("Built-in preset keeps rotation inertia"), Setting->AngularInertia, .2f);
	TestTrue(TEXT("Built-in preset keeps the backstop"), Setting->bUseBackstop);
	TestFalse(TEXT("Built-in preset keeps limit stretch"), Setting->bUseTethers);
	TestEqual(TEXT("Built-in preset still matches"), UChiffonCookLibrary::FindMatchingTuningPreset(*Setting).ToString(), Presets[1].Key.ToString());
	FChiffonTuningPreset Motion = Presets[1].Value;
	Motion.Inertia = .6f; Motion.MaxSpeed = 0.f; Motion.AngularInertia = 2.f; Motion.MaxAngularSpeed = 90.f;
	Motion.UseBackstop = EChiffonPresetSwitch::Off; Motion.UseTethers = EChiffonPresetSwitch::On; Motion.MaxStretch = .05f;
	Motion.SoftLumpStrength = .5f;
	UChiffonCookLibrary::ApplyTuningPreset(*Setting, Motion);
	TestEqual(TEXT("Preset movement inertia"), Setting->Inertia, .6f);
	TestEqual(TEXT("Preset max speed 0 (unlimited) is applied"), Setting->MaxSpeed, 0.f);
	TestEqual(TEXT("Rotation inertia is clamped to the swing's range"), Setting->AngularInertia, 1.f);
	TestEqual(TEXT("Preset max rotation speed"), Setting->MaxAngularSpeed, 90.f);
	TestFalse(TEXT("Preset turns the backstop off"), Setting->bUseBackstop);
	TestEqual(TEXT("Switching the backstop keeps its clearance"), Setting->BackstopDistance, 1.5f);
	TestTrue(TEXT("Preset turns limit stretch on"), Setting->bUseTethers);
	TestEqual(TEXT("Preset allowed stretch"), Setting->MaxStretch, .05f);
	TestEqual(TEXT("Soft body values do not reach cloth swings"), Setting->SoftLumpStrength, 1.f);
	// The built-in preset leaves the new values alone, so the swing still shows it.
	TestEqual(TEXT("Values a preset keeps do not affect its match"), UChiffonCookLibrary::FindMatchingTuningPreset(*Setting).ToString(), Presets[1].Key.ToString());
	UChiffonSetting* Soft = NewObject<UChiffonSetting>(Deformer);
	Soft->Mode = EChiffonCardMode::SoftBody;
	Motion.SoftBodyLump = EChiffonPresetSwitch::On;
	UChiffonCookLibrary::ApplyTuningPreset(*Soft, Motion);
	TestTrue(TEXT("Soft body swing takes whole-body swing"), Soft->bSoftBodyLump);
	TestEqual(TEXT("Soft body swing takes swing strength"), Soft->SoftLumpStrength, .5f);
	TestEqual(TEXT("Cloth-only values do not reach soft bodies"), Soft->ShapeStiffness, GetDefault<UChiffonSetting>()->ShapeStiffness);

	Soft->Stiffness = .13f;
	Soft->MaxStretch = .74f;
	const auto SoftValues = UChiffonCookLibrary::CaptureTuningPreset(*Soft);
	const auto ClothValues = UChiffonCookLibrary::CaptureTuningPreset(*Setting);
	TestEqual(TEXT("Soft capture ignores hidden cloth stiffness"), SoftValues.Stiffness, FChiffonTuningPreset().Stiffness);
	TestTrue(TEXT("Soft capture skips stretch limits"), SoftValues.MaxStretch < 0.f && SoftValues.UseTethers == EChiffonPresetSwitch::Keep);
	TestTrue(TEXT("Cloth capture skips soft fields"), ClothValues.SoftBodySoftness < 0.f && ClothValues.SoftBodyLump == EChiffonPresetSwitch::Keep);
	TestTrue(TEXT("Soft asset for soft swing only"), UChiffonCookLibrary::CanUsePresetAsset(*Soft, SoftValues) && !UChiffonCookLibrary::CanUsePresetAsset(*Setting, SoftValues));
	TestTrue(TEXT("Cloth asset for cloth swing only"), UChiffonCookLibrary::CanUsePresetAsset(*Setting, ClothValues) && !UChiffonCookLibrary::CanUsePresetAsset(*Soft, ClothValues));
	TestTrue(TEXT("Old shared values remain available to both"), UChiffonCookLibrary::CanUsePresetAsset(*Setting, Presets[0].Value) && UChiffonCookLibrary::CanUsePresetAsset(*Soft, Presets[0].Value));
	UChiffonMotionPreset* Saved = NewObject<UChiffonMotionPreset>();
	Saved->Values = SoftValues;
	Saved->Values.Name = Saved->GetName();
	Saved->Values.UseTethers = EChiffonPresetSwitch::On; // Older soft saves also wrote hidden cloth values.
	Saved->Values.Damping = .77f;
	const float ClothDamping = Setting->Damping;
	TestFalse(TEXT("Name lookup rejects an incompatible asset"), UChiffonCookLibrary::ApplyTuningPreset(Setting, Saved->GetName()));
	TestEqual(TEXT("Rejected presets leave common fields unchanged"), Setting->Damping, ClothDamping);
	TestTrue(TEXT("Name lookup accepts the matching mode"), UChiffonCookLibrary::ApplyTuningPreset(Soft, Saved->GetName()));
	TestEqual(TEXT("Soft preset applied"), Soft->Damping, .77f);
	TestEqual(TEXT("Applied asset matches by name"), UChiffonCookLibrary::FindMatchingTuningPreset(*Soft).ToString(), Saved->GetName());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonLightweightCardDetailsTest, "Chiffon.Editor.LightweightCardDetails",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonLightweightCardDetailsTest::RunTest(const FString& Parameters)
{
	auto* Owner = NewObject<UChiffonDeformer>();
	auto* Card = NewObject<UChiffonSetting>(Owner);
	Card->bSelfCollision = Card->bSelfCollisionInLightweightMode = true;
	Card->bEdgeCollision = Card->bContinuousCollisionDetection = true;
	auto& Properties = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	auto Rows = Properties.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	Rows->SetObjects({Card});
	const TArray<FName> StandardOnly = { TEXT("BendStiffness"), TEXT("bContinuousCollisionDetection"), TEXT("bEdgeCollision"), TEXT("bEdgeContactsBordersOnly") };
	const TArray<FName> BothModes = { TEXT("ShapeStiffness"), TEXT("bSelfCollision"), TEXT("bSelfCollisionInLightweightMode"), TEXT("bPhysicsAssetCollision"),
		TEXT("CollisionGroups"), TEXT("BodyComponentTag"), TEXT("bCollideWithBodySections") };
	TMap<FName, TSharedPtr<SWidget>> Widgets;
	TArray<TSharedRef<IDetailTreeNode>> Pending = Rows->GetRootTreeNodes();
	while (!Pending.IsEmpty())
	{
		auto Node = Pending.Pop();
		const FName Name = Node->GetNodeName();
		if (StandardOnly.Contains(Name) || BothModes.Contains(Name))
			Widgets.Add(Name, Node->CreateNodeWidgets().ValueWidget);
		if (Node->GetNodeType() != EDetailNodeType::Item)
		{
			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children, true);
			Pending.Append(Children);
		}
	}
	if (!TestEqual(TEXT("All card controls are present"), Widgets.Num(), StandardOnly.Num() + BothModes.Num())) return false;
	for (bool bLightweight : {false, true, false})
	{
		Owner->bLightweightMode = bLightweight;
		for (const auto& Pair : Widgets)
		{
			if (!TestTrue(*Pair.Key.ToString(), Pair.Value.IsValid())) return false;
			Pair.Value->UpdateAllAttributes();
			TestEqual(*Pair.Key.ToString(), Pair.Value->IsEnabled(), !bLightweight || BothModes.Contains(Pair.Key));
		}
	}
	return !HasAnyErrors();
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSoftBodyCardDetailsTest, "Chiffon.Editor.SoftBodyCardDetails",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonSoftBodyCardDetailsTest::RunTest(const FString& Parameters)
{
	auto* Owner = NewObject<UChiffonDeformer>();
	auto* Card = NewObject<UChiffonSetting>(Owner);
	auto& Properties = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	auto Rows = Properties.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	struct FCardState { EChiffonCardMode Mode; bool bSwing; };
	const FCardState States[] = {{EChiffonCardMode::SoftBody, false}, {EChiffonCardMode::SoftBody, true},
		{EChiffonCardMode::Simulate, true}, {EChiffonCardMode::SoftBody, false}};
	for (const FCardState& State : States)
	{
		const EChiffonCardMode Mode = State.Mode;
		Card->Mode = Mode;
		Card->bSoftBodyLump = State.bSwing;
		Rows->SetObjects({Card});
		TSet<FName> Visible;
		auto Pending = Rows->GetRootTreeNodes();
		int32 ReductionGroups = 0;
		for (const auto& Category : Pending)
		{
			TArray<TSharedRef<IDetailTreeNode>> Children;
			Category->GetChildren(Children);
			for (const auto& Child : Children)
			{
				if (Child->GetNodeName() != TEXT("Reduction")) continue;
				++ReductionGroups;
				TestEqual(TEXT("Reduction belongs to Motion"), Category->GetNodeName(), FName("Motion"));
			}
		}
		TestEqual(TEXT("One visible Reduction group"), ReductionGroups, 1);
		while (!Pending.IsEmpty())
		{
			auto Node = Pending.Pop();
			if (Node->GetNodeType() == EDetailNodeType::Item)
			{
				Visible.Add(Node->GetNodeName());
			}
			else
			{
				TArray<TSharedRef<IDetailTreeNode>> Children;
				Node->GetChildren(Children);
				Pending.Append(Children);
			}
		}
		for (FName Field : {FName("Stiffness"), FName("BendStiffness"), FName("ShapeStiffness"), FName("ShapeIterations"),
			FName("bUseTethers"), FName("MaxStretch"), FName("TetherAnchorMask")})
			TestEqual(*Field.ToString(), Visible.Contains(Field), Mode == EChiffonCardMode::Simulate);
		for (FName Field : {FName("SoftBodySoftness"), FName("VolumePreservation"), FName("LocalVolumeIterations"), FName("SoftBodyViscosity"), FName("bSoftBodyLump")})
			TestEqual(*Field.ToString(), Visible.Contains(Field), Mode == EChiffonCardMode::SoftBody);
		for (FName Field : {FName("SoftLumpStrength"), FName("SoftLumpFrequency"), FName("SoftLumpDamping"),
			FName("SoftLumpMaxDistance"), FName("SoftLumpFeedback")})
			TestEqual(*Field.ToString(), Visible.Contains(Field), Mode == EChiffonCardMode::SoftBody && State.bSwing);
		for (FName Field : {FName("Damping"), FName("MaxDistance"), FName("SkinPositionStiffness"), FName("Substeps"), FName("bPhysicsAssetCollision")})
			TestTrue(*Field.ToString(), Visible.Contains(Field));
	}
	Card->Mode = EChiffonCardMode::SoftBody;
	Card->ShapeIterations = 19;
	TestEqual(TEXT("Existing soft cards inherit two local volume sweeps"), Owner->ResolveSolverCounts(*Card).LocalVolumeIterations, 2);
	Owner->LocalVolumeIterations = 8;
	TestEqual(TEXT("Inherited local sweeps follow the solver"), Owner->ResolveSolverCounts(*Card).LocalVolumeIterations, 8);
	Card->LocalVolumeIterations = 0;
	TestEqual(TEXT("A card can disable only its local sweeps"), Owner->ResolveSolverCounts(*Card).LocalVolumeIterations, 0);
	Card->BendStiffness = 0.19f;
	const auto& Preset = UChiffonCookLibrary::GetBuiltInTuningPresets()[0];
	UChiffonCookLibrary::ApplyTuningPreset(*Card, Preset.Value);
	TestEqual(TEXT("Soft body preset preserves hidden iterations"), Card->ShapeIterations, 19);
	TestEqual(TEXT("Existing presets preserve local volume overrides"), Card->LocalVolumeIterations, 0);
	TestEqual(TEXT("Soft body preset preserves hidden bend"), Card->BendStiffness, 0.19f);
	TestFalse(TEXT("Hidden cloth values do not make the soft body preset custom"),
		UChiffonCookLibrary::FindMatchingTuningPreset(*Card).IsEmpty());
	return !HasAnyErrors();
}
#endif
