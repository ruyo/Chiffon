#include "ChiffonSetting.h"
#include "ChiffonDeformer.h"
#include "ChiffonCooker.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonTuningPresetTest, "Chiffon.Editor.TuningPresets",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonTuningPresetTest::RunTest(const FString& Parameters)
{
	const auto& Presets = UChiffonCookLibrary::GetBuiltInTuningPresets();
	if (!TestTrue(TEXT("KeepShape presets lead the menu"), Presets.Num() >= 2)) return false;
	TestEqual(TEXT("First preset"), Presets[0].Value.Name, FString(TEXT("KeepShape1")));
	TestEqual(TEXT("Second preset"), Presets[1].Value.Name, FString(TEXT("KeepShape2")));
	UChiffonSetting* Setting = NewObject<UChiffonSetting>();
	TestEqual(TEXT("New settings match the default preset"), UChiffonCookLibrary::FindMatchingTuningPreset(*Setting).ToString(), Presets[0].Key.ToString());
	TestEqual(TEXT("New cards have no skin position spring"), Setting->SkinPositionStiffness, 0.f);
	TestEqual(TEXT("New setting damping"), Setting->Damping, 0.2f);
	TestEqual(TEXT("New setting substeps"), Setting->Substeps, 2);
	TestEqual(TEXT("New deformer iterations"), GetDefault<UChiffonDeformer>()->SolverIterations, 2);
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
	Custom.Gravity = FVector(4, 5, 6); Custom.Substeps = 32;
	UChiffonCookLibrary::ApplyTuningPreset(*Setting, Custom);
	TestTrue(TEXT("Custom gravity is applied"), Setting->Gravity.Equals(Custom.Gravity));
	TestEqual(TEXT("Old preset substeps are limited to 16"), Setting->Substeps, 16);
	return true;
}
#endif
