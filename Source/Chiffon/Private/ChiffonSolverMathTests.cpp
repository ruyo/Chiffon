#include "ChiffonSolverMath.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "ChiffonShaderPlatform.h"
#include "GlobalShader.h"
#include "Misc/AutomationTest.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIGPUReadback.h"
#include "ShaderParameterStruct.h"

class FChiffonMathTestCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FChiffonMathTestCS);
	SHADER_USE_PARAMETER_STRUCT(FChiffonMathTestCS, FGlobalShader);
	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, CaseCount)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, Cases)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, Results)
	END_SHADER_PARAMETER_STRUCT()
	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
	{
		return SupportsChiffonShaders(P.Platform);
	}
};
IMPLEMENT_GLOBAL_SHADER(FChiffonMathTestCS, "/Plugin/Chiffon/Private/ChiffonMathTest.usf", "MainCS", SF_Compute);

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonMathParity, "Chiffon.Solver.MathParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FChiffonMathParity::RunTest(const FString& Parameters)
{
	if (!SupportsChiffonShaders(GMaxRHIShaderPlatform)) { AddWarning(TEXT("Requires Chiffon GPU shaders")); return true; }
	// Stiffness/friction, signed height, sphere radius (0 = plane), tangential travel.
	const TArray<FVector4f> Cases = {
		FVector4f(0.f,-1.f,0.f,1.f), FVector4f(.01f,-.25f,0.f,0.f), FVector4f(.1f,-2.25f,2.f,-1.f),
		FVector4f(.5f,-.25f,2.f,.1f), FVector4f(.9f,-.6f,2.f,1.f), FVector4f(.99f,-5.f,2.f,-1.f), FVector4f(1.f,0.f,0.f,1.f)
	};
	TArray<FVector4f> Results;
	ENQUEUE_RENDER_COMMAND(ChiffonMathParity)([&](FRHICommandListImmediate& Cmd)
	{
		FRDGBuilder Graph(Cmd);
		auto* P = Graph.AllocParameters<FChiffonMathTestCS::FParameters>();
		P->CaseCount = Cases.Num();
		P->Cases = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("Chiffon.MathCases"), Cases));
		const uint32 Count = 2 * Cases.Num();
		const uint32 Bytes = Count * sizeof(FVector4f);
		auto* Out = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), Count), TEXT("Chiffon.MathResults"));
		P->Results = Graph.CreateUAV(Out);
		TShaderMapRef<FChiffonMathTestCS> Shader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
		FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("Chiffon.MathParity"), Shader, P,
			FComputeShaderUtils::GetGroupCountWrapped(Cases.Num(), 64));
		FRHIGPUBufferReadback Readback(TEXT("Chiffon.MathParity"));
		AddEnqueueCopyPass(Graph, &Readback, Out, Bytes);
		Graph.Execute();
		Cmd.SubmitAndBlockUntilGPUIdle();
		if (!Readback.IsReady()) return;
		Results.Append(static_cast<const FVector4f*>(Readback.Lock(Bytes)), Count);
		Readback.Unlock();
	});
	FlushRenderingCommands();
	if (!TestEqual(TEXT("Readback size"), Results.Num(), 2 * Cases.Num())) return false;
	using namespace ChiffonSolverMath;
	for (int32 I = 0; I < Cases.Num(); ++I)
	{
		const FVector4f& V = Cases[I];
		const FVector3f N(0, 1, 0), Zero(0, 0, 0);
		const FVector3f B = BackstopPosition(FVector3f(0,V.Y,0), Zero, N, .25f, V.Z);
		const FVector3f F = ApplyFriction(FVector3f(V.W,0,0), Zero, N, .5f, V.X);
		const FVector4f Expected[] = {
			FVector4f(ShapeCompliance(V.X), PoseCompliance(V.X), TipVariationWave(FVector3f(V), FVector2f(V.Z,V.W)), B.Y),
			FVector4f(F, ShapeStiffnessScale(V.X))
		};
		for (int32 K = 0; K < 8; ++K)
		{
			const float A = Expected[K / 4][K % 4], BValue = Results[2 * I + K / 4][K % 4];
			const float Floor = K < 2 ? 1.e-10f : 1.e-5f;
			TestTrue(FString::Printf(TEXT("Case %d channel %d CPU %g GPU %g"), I, K, A, BValue),
				FMath::Abs(A - BValue) <= Floor + 2.e-5f * FMath::Abs(A));
		}
	}
	return true;
}
#endif
