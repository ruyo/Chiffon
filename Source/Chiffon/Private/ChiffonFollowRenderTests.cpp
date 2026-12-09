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
	FVector3f Flipped(0), Animated(0), Collapsed(0), Cloth(0);
	int16 FlippedNormalZ = 0;
	ENQUEUE_RENDER_COMMAND(ChiffonTestFollowers)([&](FRHICommandListImmediate& Cmd)
	{
		FRDGBuilder Graph(Cmd);
		// Stretch AB, rotate the reference XY triangle onto XZ, then translate it by +10 along X.
		const FVector4f Skin[] = {
			FVector4f(0,0,0,1), FVector4f(4,0,0,1), FVector4f(0,4,0,1), FVector4f(1,1,-1,1), FVector4f(6,0,-2,1),
			FVector4f(0,0,0,1), FVector4f(4,0,0,1), FVector4f(0,4,0,1), FVector4f(0,4,0,1),
			FVector4f(1,1,.2f,1), FVector4f(1,1,.1f,1), FVector4f(1,1,.1f,1), FVector4f(1,1,.2f,1)
		};
		// Vertices 5,6,7 reverse their winding; 5,6,8 become collinear.
		const float Solved[] = {
			10,0,0, 18,0,0, 10,0,4, 1,1,-1, 6,0,-1,
			0,0,-2, 4,0,-2, 0,-4,-2, 2,0,-2,
			0,0,0, 0,0,0, 0,0,0, 0,0,0
		};
		constexpr int32 VertexCount = UE_ARRAY_COUNT(Skin);
		static_assert(UE_ARRAY_COUNT(Solved) == VertexCount * 3);
		int16 Basis[8 * VertexCount] = {};
		Basis[24] = Basis[30] = Basis[31] = 32767;
		Basis[9 * 8 + 6] = 32767;
		FChiffonFollowBinding Records[6];
		auto& Binding = Records[0];
		Binding.Vertices = FIntVector4(3, 0, 1, 2);
		Binding.Coordinates = FVector4f(.25f, .25f, 0, 0);
		Binding.NormalOffset = -1;
		Records[1].Vertices = FIntVector4(4, 0, 1, 2);
		Records[1].Coordinates = FVector4f(1, 0, 2, 0);
		Records[1].NormalOffset = -1;
		Records[1].AnimatedOutwardSign = -1;
		for (int32 I = 2; I < 6; ++I)
		{
			Records[I].Vertices = FIntVector4(7 + I, 5, 6, I == 4 ? 8 : 7);
			Records[I].Coordinates = FVector4f(.25f, .25f, 0, 0);
			Records[I].NormalOffset = .2f;
			Records[I].bSoftBodyTarget = I != 5;
		}
		Records[3].AnimatedOutwardSign = -1;
		Records[3].AnimatedClearance = .3f;
		Records[4].AnimatedOutwardSign = 1;
		Records[4].AnimatedClearance = .3f;
		auto* Bindings = CreateStructuredBuffer(Graph, TEXT("FollowTest.Binding"), sizeof(Binding), UE_ARRAY_COUNT(Records), Records, sizeof(Records));
		auto* Targets = CreateStructuredBuffer(Graph, TEXT("FollowTest.Skin"), sizeof(FVector4f), VertexCount, Skin, sizeof(Skin));
		auto* Positions = Graph.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(4, 3 * VertexCount), TEXT("FollowTest.Positions"));
		auto* Tangents = Graph.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(8, 2 * VertexCount), TEXT("FollowTest.Tangents"));
		Graph.QueueBufferUpload(Positions, Solved, sizeof(Solved));
		Graph.QueueBufferUpload(Tangents, Basis, sizeof(Basis));
		AddChiffonFollowPass(Graph, ERHIFeatureLevel::SM6, ERDGPassFlags::Compute, UE_ARRAY_COUNT(Records), Bindings, Targets, Positions, Tangents);
		FRHIGPUBufferReadback PositionRead(TEXT("FollowTest.PositionRead")), TangentRead(TEXT("FollowTest.TangentRead"));
		AddEnqueueCopyPass(Graph, &PositionRead, Positions, sizeof(Solved));
		AddEnqueueCopyPass(Graph, &TangentRead, Tangents, sizeof(Basis));
		Graph.Execute();
		Cmd.SubmitAndBlockUntilGPUIdle();
		if (!PositionRead.IsReady() || !TangentRead.IsReady()) return;
		const float* Values = static_cast<const float*>(PositionRead.Lock(sizeof(Solved)));
		Result = FVector3f(Values[9], Values[10], Values[11]);
		EdgeResult = FVector3f(Values[12], Values[13], Values[14]);
		Flipped = FVector3f(Values[27], Values[28], Values[29]);
		Animated = FVector3f(Values[30], Values[31], Values[32]);
		Collapsed = FVector3f(Values[33], Values[34], Values[35]);
		Cloth = FVector3f(Values[36], Values[37], Values[38]);
		PositionRead.Unlock();
		const int16* TangentValues = static_cast<const int16*>(TangentRead.Lock(sizeof(Basis)));
		NormalY = TangentValues[29];
		FlippedNormalZ = TangentValues[9 * 8 + 6];
		TangentRead.Unlock();
	});
	FlushRenderingCommands();
	TestTrue(TEXT("One centimetre gap rotates with the translated face"), Result.Equals(FVector3f(12, 1, 1), .0001f));
	TestTrue(TEXT("Animated garment offset rotates and preserves its skin depth as the face stretches"), EdgeResult.Equals(FVector3f(20, 2, 0), .0001f));
	TestTrue(TEXT("Lining shading follows the rotation"), NormalY < -32760);
	TestTrue(TEXT("Soft inversion preserves the cooked gap"), Flipped.Equals(FVector3f(1,-1,-1.8f), .0001f));
	TestTrue(TEXT("The follower normal stays on the corrected side"), FlippedNormalZ > 32760);
	TestTrue(TEXT("Animated clearance respects reversed exterior winding"), Animated.Equals(FVector3f(1,-1,-2.3f), .0001f));
	TestTrue(TEXT("Collapsed driver keeps the solved anchor and minimum gap"), Collapsed.Equals(FVector3f(1.5f,0,-1.7f), .0001f));
	TestTrue(TEXT("A cloth driver can still fold over"), Cloth.Equals(FVector3f(1,-1,-2.2f), .0001f));
	return true;
}
#endif
