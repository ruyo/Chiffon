#include "ChiffonSettingEditor.h"
#include "ChiffonPhysicsAssetEditor.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "AssetRegistry/AssetRegistryModule.h"
#include "ChiffonDeformer.h"
#include "ChiffonSetting.h"
#include "Components/SkeletalMeshComponent.h"
#include "Containers/Ticker.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/PackageName.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Linker.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonPhysicsAssetTest, "Chiffon.Editor.PhysicsAssetCreation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonPhysicsAssetTest::RunTest(const FString& Parameters)
{
	FChiffonSettingEditor Editor;
	Editor.Deformer = NewObject<UChiffonDeformer>(GetTransientPackage(), NAME_None, RF_Transactional);
	GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->NotifyAssetOpened(Editor.Deformer, &Editor);
	FText Error;
	TestFalse(TEXT("Missing mesh fails without creating an asset"), Editor.CreateAndAssignPhysicsAsset(TEXT("/Chiffon/Missing.Missing"), false, 20, Error));
	TestFalse(TEXT("Failure explains the problem"), Error.IsEmpty());
	USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/NewFolder/NewFolder/SK_Sienna_vrm.SK_Sienna_vrm"));
	if (!TestNotNull(TEXT("VRM integration fixture"), Mesh))
	{
		return false;
	}
	Editor.Deformer->Mesh = Mesh;
	UPhysicsAsset* OriginalMeshPhysics = Mesh->GetPhysicsAsset();
	const bool bMeshWasDirty = Mesh->GetOutermost()->IsDirty();
	UPhysicsAsset* Previous = NewObject<UPhysicsAsset>();
	Editor.Deformer->PhysicsAsset = Previous;
	const FString Name = TEXT("PhysicsAssetTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString PackageName = TEXT("/Chiffon/") + Name;
	const FString ObjectPath = PackageName + TEXT(".") + Name;
	TestFalse(TEXT("Folder path is not an object path"), Editor.CreateAndAssignPhysicsAsset(TEXT("/Chiffon/"), false, 20, Error));
	TestFalse(TEXT("Missing folder is rejected"), Editor.CreateAndAssignPhysicsAsset(TEXT("/Chiffon/") + Name + TEXT("/Missing.Missing"), false, 20, Error));
	TestFalse(TEXT("Invalid settings are rejected"), Editor.CreateAndAssignPhysicsAsset(ObjectPath, false, -1, Error));
	TestTrue(TEXT("Failures retain previous assignment"), Editor.Deformer->PhysicsAsset == Previous);
	TestNull(TEXT("Failures leave no destination package"), FindPackage(nullptr, *PackageName));
	if (!TestTrue(TEXT("Generate and assign capsules"), Editor.CreateAndAssignPhysicsAsset(ObjectPath, false, 20, Error)))
	{
		AddError(Error.ToString());
		return false;
	}
	UPhysicsAsset* Capsules = Editor.Deformer->PhysicsAsset;
	TestEqual(TEXT("Exact destination object path"), Capsules->GetPathName(), ObjectPath);
	TestTrue(TEXT("Asset is publishable and dirty"), Capsules->HasAllFlags(RF_Public | RF_Standalone) && Capsules->GetOutermost()->IsDirty());
	TestTrue(TEXT("Mesh physics assignment unchanged"), Mesh->GetPhysicsAsset() == OriginalMeshPhysics);
	TestEqual(TEXT("Mesh dirty state unchanged"), Mesh->GetOutermost()->IsDirty(), bMeshWasDirty);
	TestTrue(TEXT("Generated asset has bodies"), !Capsules->SkeletalBodySetups.IsEmpty());
	TestTrue(TEXT("Cloth asset has no ragdoll constraints"), Capsules->ConstraintSetup.IsEmpty());
	for (const USkeletalBodySetup* Body : Capsules->SkeletalBodySetups)
	{
		TestTrue(TEXT("Capsule shape only"), !Body->AggGeom.SphylElems.IsEmpty() && Body->AggGeom.SphereElems.IsEmpty() && Body->AggGeom.BoxElems.IsEmpty() && Body->AggGeom.ConvexElems.IsEmpty());
		TestTrue(TEXT("Body has a mesh bone"), Mesh->GetRefSkeleton().FindBoneIndex(Body->BoneName) != INDEX_NONE);
	}
	TestFalse(TEXT("Loaded destination cannot be overwritten"), Editor.CreateAndAssignPhysicsAsset(ObjectPath, true, 20, Error));
	TestTrue(TEXT("Name collision keeps current asset"), Editor.Deformer->PhysicsAsset == Capsules);
	TestTrue(TEXT("Undo assignment"), GEditor->UndoTransaction());
	TestTrue(TEXT("Undo restores previous asset"), Editor.Deformer->PhysicsAsset == Previous);
	TestTrue(TEXT("Redo assignment"), GEditor->RedoTransaction());
	TestTrue(TEXT("Redo restores generated asset"), Editor.Deformer->PhysicsAsset == Capsules);
	const FString SphereName = Name + TEXT("_Sphere");
	if (!TestTrue(TEXT("Generate and assign spheres"), Editor.CreateAndAssignPhysicsAsset(TEXT("/Chiffon/") + SphereName + TEXT(".") + SphereName, true, 20, Error)))
	{
		AddError(Error.ToString());
		return false;
	}
	UPhysicsAsset* Spheres = Editor.Deformer->PhysicsAsset;
	for (const USkeletalBodySetup* Body : Spheres->SkeletalBodySetups)
	{
		TestTrue(TEXT("Sphere shape only"), !Body->AggGeom.SphereElems.IsEmpty() && Body->AggGeom.SphylElems.IsEmpty() && Body->AggGeom.BoxElems.IsEmpty() && Body->AggGeom.ConvexElems.IsEmpty());
	}
	TestTrue(TEXT("Preview uses deformer override"), Editor.GetEffectivePhysicsAsset() == Spheres);
	Editor.Setting = NewObject<UChiffonSetting>(Editor.Deformer);
	Editor.Setting->PhysicsAssetOverride = Capsules;
	TestTrue(TEXT("Card preview uses its own asset"), Editor.GetEffectivePhysicsAsset() == Capsules);
	TestTrue(TEXT("Character actions still use the character asset"), Editor.GetEffectivePhysicsAsset(false) == Spheres);
	Editor.Setting->PhysicsAssetOverride = nullptr;
	Editor.Deformer->PhysicsAsset = nullptr;
	TestTrue(TEXT("Preview falls back to mesh asset"), Editor.GetEffectivePhysicsAsset() == OriginalMeshPhysics);
	Editor.Deformer->PhysicsAsset = Spheres;

	// Exercise package serialization and a fresh load, without writing any user asset.
	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
	SaveArgs.SaveFlags = SAVE_NoError;
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	const int32 BodyCount = Capsules->SkeletalBodySetups.Num();
	TestTrue(TEXT("Save generated Physics Asset"), UPackage::SavePackage(Capsules->GetOutermost(), Capsules, *Filename, SaveArgs));
	FAssetRegistryModule::AssetDeleted(Capsules);
	Capsules->ClearFlags(RF_Public | RF_Standalone);
	UPackage* OldPackage = Capsules->GetOutermost();
	OldPackage->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
	UPhysicsAsset* Reloaded = LoadObject<UPhysicsAsset>(nullptr, *ObjectPath);
	if (TestNotNull(TEXT("Reload saved Physics Asset"), Reloaded))
	{
		TestTrue(TEXT("Fresh load is a different object"), Reloaded != Capsules);
		TestEqual(TEXT("Reload retains all bodies"), Reloaded->SkeletalBodySetups.Num(), BodyCount);
		TestTrue(TEXT("Reload retains preview mesh"), Reloaded->PreviewSkeletalMesh.LoadSynchronous() == Mesh);
		FAssetRegistryModule::AssetDeleted(Reloaded);
		Reloaded->ClearFlags(RF_Public | RF_Standalone);
		Reloaded->GetOutermost()->SetDirtyFlag(false);
		ResetLoaders(Reloaded->GetOutermost());
	}
	TestTrue(TEXT("Remove test package"), IFileManager::Get().Delete(*Filename));
	FAssetRegistryModule::AssetDeleted(Spheres);
	Spheres->ClearFlags(RF_Public | RF_Standalone);
	Spheres->GetOutermost()->SetDirtyFlag(false);
	if (FParse::Param(FCommandLine::Get(), TEXT("ChiffonTestPhysicsAssetExit")))
	{
		// Isolated process regression. Do not use -TestExit (it force-terminates the
		// process and skips shutdown). Leave the second editor open for QUIT_EDITOR.
		UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		Editor.EditPhysicsAsset();
		TestNotNull(TEXT("Edit opens the standard physics editor"), Editors->FindEditorForAsset(Spheres, false));
		ChiffonPhysicsAssetEditor::CloseEditors();
		TestNull(TEXT("Early close destroys the physics editor"), Editors->FindEditorForAsset(Spheres, false));
		ChiffonPhysicsAssetEditor::CloseEditors();
		Editor.EditPhysicsAsset();
		TestNotNull(TEXT("Physics editor remains open for process exit regression"), Editors->FindEditorForAsset(Spheres, false));
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float)
		{
			GEngine->HandleDeferCommand(TEXT("QUIT_EDITOR"), *GLog);
			return false;
		}), 2.0f);
	}
	return true;
}
#endif
