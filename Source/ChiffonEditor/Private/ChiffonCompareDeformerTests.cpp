#if WITH_DEV_AUTOMATION_TESTS

#include "ChiffonSettingEditor.h"
#include "ChiffonCookCache.h"
#include "ChiffonDeformer.h"
#include "ChiffonDeformerInstance.h"
#include "ChiffonPreviewMeshComponent.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "PreviewScene.h"
#include "ProceduralMeshComponent.h"
#include "Subsystems/AssetEditorSubsystem.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCompareDeformerTest, "Chiffon.Editor.CompareDeformer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

// The plain (screen-left) side of Side By Side must not run the mesh asset's Default Mesh Deformer,
// even when that default is the Chiffon asset being edited.
bool FChiffonCompareDeformerTest::RunTest(const FString& Parameters)
{
	USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestNotNull(TEXT("Skeletal cube fixture"), Mesh)) return false;
	const auto Scene = MakeShared<FPreviewScene>(FPreviewScene::ConstructionValues().SetTransactional(false));
	const auto Editor = MakeShared<FChiffonSettingEditor>();
	Editor->Deformer = NewObject<UChiffonDeformer>();
	GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->NotifyAssetOpened(Editor->Deformer, &Editor.Get());

	// The engine fixture is shared: restore its default deformer whatever happens.
	UMeshDeformer* const OldDefault = Mesh->GetDefaultMeshDeformer();
	Mesh->SetDefaultMeshDeformer(Editor->Deformer);
	ON_SCOPE_EXIT { Mesh->SetDefaultMeshDeformer(OldDefault); };

	Editor->Deformer->Mesh = Mesh;
	Editor->Setting = NewObject<UChiffonSetting>(Editor->Deformer);
	Editor->Setting->bEnableReduction = false;
	Editor->Setting->bPhysicsAssetCollision = false;
	Editor->Deformer->Settings.Add(Editor->Setting);
	Editor->PreviewComponent = NewObject<UChiffonPreviewMeshComponent>();
	Editor->CompareComponent = NewObject<USkeletalMeshComponent>();
	Editor->OverlayComponent = NewObject<UProceduralMeshComponent>();
	Scene->AddComponent(Editor->PreviewComponent, FTransform::Identity);
	Scene->AddComponent(Editor->CompareComponent, FTransform::Identity);
	Editor->bShowPerformance = Editor->bAutoDisableHeavyCloth = false;
	Editor->ResolveTarget();
	Editor->LoadMesh();
	Editor->RebuildPreviewCache();
	if (!TestTrue(TEXT("Cooked fixture"), Editor->Cache && !Editor->Cache->Data.Particles.IsEmpty())) return false;

	// The fixture reproduces the problem: a component left unset runs the mesh's default Chiffon.
	USkeletalMeshComponent* Unset = NewObject<USkeletalMeshComponent>();
	Scene->AddComponent(Unset, FTransform::Identity);
	Unset->SetSkeletalMeshAsset(Mesh);
	TestTrue(TEXT("An unset component runs the mesh's default Chiffon"), Cast<UChiffonDeformerInstance>(Unset->GetMeshDeformerInstance()) != nullptr);

	for (EChiffonClothPreview Mode : {EChiffonClothPreview::SideBySide, EChiffonClothPreview::Off, EChiffonClothPreview::Simulated, EChiffonClothPreview::SideBySide})
	{
		Editor->ClothPreview = Mode;
		Editor->View = EChiffonMaskView::Model;
		Editor->UpdateMotionPreview(false);
		const FString Name = Mode == EChiffonClothPreview::SideBySide ? TEXT("SideBySide") : Mode == EChiffonClothPreview::Off ? TEXT("Off") : TEXT("Simulated");
		TestNull(*FString::Printf(TEXT("%s: the plain side has no deformer"), *Name), Editor->CompareComponent->GetMeshDeformerInstance());
		TestEqual(*FString::Printf(TEXT("%s: the simulated side runs Chiffon only when cloth is on"), *Name),
			Cast<UChiffonDeformerInstance>(Editor->PreviewComponent->GetMeshDeformerInstance()) != nullptr, Mode != EChiffonClothPreview::Off);
	}
	TestTrue(TEXT("Side By Side shows the plain copy"), Editor->CompareComponent->IsVisible());
	for (bool bWithCloth : {false, true})
	{
		Editor->bClothInNormalView = bWithCloth;
		Editor->SetSideBySide(true);
		TestTrue(TEXT("Comparison always simulates"), Editor->ClothPreview == EChiffonClothPreview::SideBySide);
		Editor->SetSideBySide(false);
		TestTrue(TEXT("Leaving comparison restores With Cloth"), Editor->ClothPreview ==
			(bWithCloth ? EChiffonClothPreview::Simulated : EChiffonClothPreview::Off));
		TestFalse(TEXT("Leaving comparison hides the plain copy"), Editor->CompareComponent->IsVisible());
	}
	return true;
}
#endif
