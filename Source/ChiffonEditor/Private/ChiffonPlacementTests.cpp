#if WITH_DEV_AUTOMATION_TESTS

#include "ActorFactories/ActorFactory.h"
#include "Animation/SkeletalMeshActor.h"
#include "AssetRegistry/AssetData.h"
#include "AssetSelection.h"
#include "ChiffonDeformer.h"
#include "Components/SkeletalMeshComponent.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "LevelEditorViewport.h"
#include "Misc/AutomationTest.h"
#include "PreviewScene.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonPlacementTest, "Chiffon.Editor.ClothPlacement",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FChiffonPlacementTest::RunTest(const FString& Parameters)
{
	USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestNotNull(TEXT("Fixture mesh"), Mesh)) return false;
	TStrongObjectPtr<UChiffonDeformer> ClothOwner(NewObject<UChiffonDeformer>(GetTransientPackage(), NAME_None, RF_Public));
	UChiffonDeformer* Cloth = ClothOwner.Get();
	const FAssetData Asset(Cloth);
	TestNull(TEXT("Cloth without a character mesh cannot be placed"), FActorFactoryAssetProxy::GetFactoryForAsset(Asset));
	Cloth->Mesh = Mesh;
	UActorFactory* Factory = FActorFactoryAssetProxy::GetFactoryForAsset(Asset);
	if (!TestNotNull(TEXT("Viewport discovers a placement factory"), Factory)) return false;

	for (FLevelEditorViewportClient* Client : GEditor->GetLevelViewportClients())
	{
		if (!Client->IsPerspective() || !Client->Viewport) continue;
		const FIntPoint Size = Client->Viewport->GetSizeXY();
		if (Size.X < 2 || Size.Y < 2) continue;
		const FIntPoint Point = Size / 2;
		TestTrue(TEXT("Viewport accepts the cloth drop"), Client->CanDropObjectsAtCoordinates(Point.X, Point.Y, Asset).bCanDrop);
		TArray<AActor*> PreviewActors;
		Client->DropObjectsAtCoordinates(Point.X, Point.Y, {Cloth}, PreviewActors, false, true, false);
		ASkeletalMeshActor* Preview = PreviewActors.Num() == 1 ? Cast<ASkeletalMeshActor>(PreviewActors[0]) : nullptr;
		if (TestNotNull(TEXT("Drag preview creates one skeletal mesh actor"), Preview))
		{
			TestTrue(TEXT("Drag preview has the cloth override"), Preview->GetSkeletalMeshComponent()->GetComponentMeshDeformer() == Cloth);
		}
		Client->DestroyDropPreviewElements();
		AddInfo(TEXT("Exercised the level viewport drop path"));
		break;
	}

	FPreviewScene Scene(FPreviewScene::ConstructionValues().SetTransactional(false));
	FTransform Transform(FVector(150, 20, 90));
	ULevel* Level = Scene.GetWorld()->PersistentLevel;
	ASkeletalMeshActor* Placed = Cast<ASkeletalMeshActor>(Factory->CreateActor(Cloth, Level, Transform));
	if (!TestNotNull(TEXT("Placed skeletal mesh actor"), Placed)) return false;
	TestTrue(TEXT("Placed at the requested position"), Placed->GetActorLocation().Equals(Transform.GetLocation()));
	TestEqual(TEXT("Character mesh"), Placed->GetSkeletalMeshComponent()->GetSkeletalMeshAsset(), Mesh);
	TestTrue(TEXT("Cloth is the component override"), Placed->GetSkeletalMeshComponent()->GetComponentMeshDeformer() == Cloth);

	ASkeletalMeshActor* Plain = Cast<ASkeletalMeshActor>(Factory->CreateActor(Mesh, Level, FTransform::Identity));
	if (!TestNotNull(TEXT("Subsequent plain mesh placement"), Plain)) return false;
	TestNull(TEXT("Plain mesh does not inherit the last cloth"), Plain->GetSkeletalMeshComponent()->GetComponentMeshDeformer().Get());
	return true;
}

#endif
