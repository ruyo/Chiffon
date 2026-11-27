#include "ChiffonCooker.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "ChiffonAutomationLibrary.h"
#include "ChiffonDeformer.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonFollowCookTest, "Chiffon.Follow.Cook", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonFollowCookTest::RunTest(const FString& Parameters)
{
	FChiffonCookMesh Mesh;
	auto AddVertex = [&](FName Slot, FVector3f Position)
	{
		auto& Vertex = Mesh.Vertices.AddDefaulted_GetRef();
		Vertex.MaterialSlot = Slot;
		Vertex.Position = Position;
	};
	AddVertex(TEXT("Outer"), {0, 0, 0});
	AddVertex(TEXT("Outer"), {4, 0, 0});
	AddVertex(TEXT("Outer"), {0, 4, 0});
	AddVertex(TEXT("Lining"), {1, 1, -1});
	AddVertex(TEXT("Lining"), {2, 1, -1});
	AddVertex(TEXT("Lining"), {1, 2, -3});
	Mesh.Triangles = {FIntVector(0, 1, 2), FIntVector(3, 4, 5)};
	UChiffonDeformer* Asset = NewObject<UChiffonDeformer>();
	auto* Outer = NewObject<UChiffonSetting>(Asset);
	auto* Lining = NewObject<UChiffonSetting>(Asset);
	Outer->MaterialSlots.Add(TEXT("Outer"));
	Lining->MaterialSlots.Add(TEXT("Lining"));
	Lining->Mode = EChiffonCardMode::Follow;
	Lining->FollowTarget = 1;
	Lining->MaxFollowDistance = 1;
	Asset->Settings = {Lining, Outer};
	FString Error;
	FChiffonCookedData Data;
	if (!TestTrue(TEXT("Follower before driver cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Lining, Outer}, 0, Data, Error)))
	{ AddError(Error); return false; }
	TestEqual(TEXT("Only the driver has particles"), Data.Particles.Num(), 3);
	if (!TestEqual(TEXT("All selected lining vertices accounted for"), Data.Followers.Num(), 3)) return false;
	TestTrue(TEXT("Signed gap and barycentric location"), Data.Followers[0].Coordinates.Equals(FVector4f(.25f, .25f, 0, 0)) && FMath::IsNearlyEqual(Data.Followers[0].NormalOffset, -1.f));
	TestEqual(TEXT("Too distant stays skinned"), Data.Followers[2].Vertices.Y, INDEX_NONE);
	FChiffonCookTopology Topology;
	TestTrue(TEXT("Build collision surfaces"), Data.BuildTopology(2, Topology));
	TestEqual(TEXT("Lining creates no collision triangles"), Topology.Faces.Num(), 1);
	FChiffonMaskPreview Preview;
	TestTrue(TEXT("Follower preview"), FChiffonCooker::ComputePreview(Mesh, nullptr, Lining, 0, Preview, Error, INDEX_NONE, Asset->Settings));
	TestEqual(TEXT("Preview includes unbound vertices"), Preview.FollowBindings.Num(), 3);
	UChiffonAutomationLibrary::ApplySwingOrder(Asset, {Outer, Lining});
	TestEqual(TEXT("Reordering retains driver"), Lining->FollowTarget, 0);
	UChiffonAutomationLibrary::ApplySwingOrder(Asset, {Lining});
	TestEqual(TEXT("Deleting driver clears link"), Lining->FollowTarget, INDEX_NONE);
	TestTrue(TEXT("Missing target previews"), FChiffonCooker::ComputePreview(Mesh, nullptr, Lining, 0, Preview, Error, INDEX_NONE, Asset->Settings));
	for (const auto& Binding : Preview.FollowBindings)
		TestEqual(TEXT("No silent rebind"), Binding.Vertices.Y, INDEX_NONE);
	return true;
}
#endif
