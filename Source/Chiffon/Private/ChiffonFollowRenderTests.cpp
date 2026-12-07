#include "ChiffonRender.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonFollowRenderTest, "Chiffon.Follow.Render", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonFollowRenderTest::RunTest(const FString& Parameters)
{
	FVector3f Result(0), EdgeResult(0);
	int16 NormalY = 0;
	ENQUEUE_RENDER_COMMAND(ChiffonTestFollowers)([&](FRHICommandListImmediate& Cmd)
	{
		FRDGBuilder Graph(Cmd);
		// Stretch AB, rotate the reference XY triangle onto XZ, then translate it by +10 along X.
		const FVector4f Skin[] = {FVector4f(0,0,0,1), FVector4f(4,0,0,1), FVector4f(0,4,0,1), FVector4f(1,1,-1,1), FVector4f(6,0,-2,1)};
		const float Solved[] = {10,0,0, 18,0,0, 10,0,4, 1,1,-1, 6,0,-1};
		int16 Basis[40] = {};
		Basis[24] = Basis[30] = Basis[31] = 32767;
		FChiffonFollowBinding Records[2];
		auto& Binding = Records[0];
		Binding.Vertices = FIntVector4(3, 0, 1, 2);
		Binding.Coordinates = FVector4f(.25f, .25f, 0, 0);
		Binding.NormalOffset = -1;
		Records[1].Vertices = FIntVector4(4, 0, 1, 2);
		Records[1].Coordinates = FVector4f(1, 0, 2, 0);
		Records[1].NormalOffset = -1;
		Records[1].AnimatedOutwardSign = -1;
		auto* Bindings = CreateStructuredBuffer(Graph, TEXT("FollowTest.Binding"), sizeof(Binding), 2, Records, sizeof(Records));
		auto* Targets = CreateStructuredBuffer(Graph, TEXT("FollowTest.Skin"), sizeof(FVector4f), 5, Skin, sizeof(Skin));
		auto* Positions = Graph.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(4, 15), TEXT("FollowTest.Positions"));
		auto* Tangents = Graph.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(8, 10), TEXT("FollowTest.Tangents"));
		Graph.QueueBufferUpload(Positions, Solved, sizeof(Solved));
		Graph.QueueBufferUpload(Tangents, Basis, sizeof(Basis));
		AddChiffonFollowPass(Graph, ERHIFeatureLevel::SM6, ERDGPassFlags::Compute, 2, Bindings, Targets, Positions, Tangents);
		FRHIGPUBufferReadback PositionRead(TEXT("FollowTest.PositionRead")), TangentRead(TEXT("FollowTest.TangentRead"));
		AddEnqueueCopyPass(Graph, &PositionRead, Positions, sizeof(Solved));
		AddEnqueueCopyPass(Graph, &TangentRead, Tangents, sizeof(Basis));
		Graph.Execute();
		Cmd.SubmitAndBlockUntilGPUIdle();
		if (!PositionRead.IsReady() || !TangentRead.IsReady()) return;
		const float* Values = static_cast<const float*>(PositionRead.Lock(sizeof(Solved)));
		Result = FVector3f(Values[9], Values[10], Values[11]);
		EdgeResult = FVector3f(Values[12], Values[13], Values[14]);
		PositionRead.Unlock();
		NormalY = static_cast<const int16*>(TangentRead.Lock(sizeof(Basis)))[29];
		TangentRead.Unlock();
	});
	FlushRenderingCommands();
	TestTrue(TEXT("One centimetre gap rotates with the translated face"), Result.Equals(FVector3f(12, 1, 1), .0001f));
	TestTrue(TEXT("Animated garment offset rotates and preserves its skin depth as the face stretches"), EdgeResult.Equals(FVector3f(20, 2, 0), .0001f));
	TestTrue(TEXT("Lining shading follows the rotation"), NormalY < -32760);
	return true;
}
#endif
