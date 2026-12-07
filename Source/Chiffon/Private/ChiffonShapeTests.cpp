#include "ChiffonSimulation.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

namespace
{
constexpr int32 ShapeRows = 7;
constexpr int32 ShapeVertices = ShapeRows * 2;
constexpr int32 ShapeFrames = 90;

struct FShapeResult
{
	TArray<TArray<FVector4f>> Frames;
	TArray<TArray<FVector3f>> RenderFrames, ExpectedSkin;
	TArray<float> Shapes;
	/** bRemesh: the detail vertex, its triangle, weights and offset, and the two skin source vertices of particle 0. */
	int32 DetailVertex = INDEX_NONE, SourceA = INDEX_NONE, SourceB = INDEX_NONE;
	FIntVector DetailTriangle = FIntVector::ZeroValue;
	FVector3f DetailWeights = FVector3f::ZeroVector, DetailOffset = FVector3f::ZeroVector;
	bool bReadbackOK = true;
};

struct FShapeStripOptions
{
	float MaxDistance = 10000;
	int32 FrameCount = ShapeFrames;
	bool bCaptureMotion = false;
	FVector3f Gravity = FVector3f::ZeroVector;
	float DeltaSeconds = 1.f / 60.f;
	bool bStressSkinning = false;
	bool bEndpointTransition = false;
	TOptional<FVector2f> SkinRange;
	float TipVariationAmplitude = 0.f;
	FIntPoint SpringIterations = FIntPoint(-1, -1);
	bool bProxy = false;
	/** Remesh data: particle 0 takes its skin from two extra render vertices, and one render vertex carries detail. */
	bool bRemesh = false;
	float TetherSlack = -1.f;
	bool bStrainCapsule = false;
	bool bSlackCoarseFixture = false;
bool bTautCoarseFixture = false;
bool bTransferCoarseFixture = false;
	int32 MaxStretchIterations = -1;
	int32 CapsulePushOutIterations = -1;
};

// A narrow strip with two pinned root vertices. Test the production GPU pipeline,
// with gravity, bend stiffness, tethers and contacts disabled to isolate local shape.
FShapeResult RunShapeStrip(float Shape, int32 Substeps, bool bColored, bool bPinned = true, float Damping = 0.02f, const FShapeStripOptions& Options = {})
{
	FShapeResult Result;
	ENQUEUE_RENDER_COMMAND(ChiffonShapeStrip)([&](FRHICommandListImmediate& RHICmdList)
	{
		auto Data = MakeShared<FChiffonSimulationData, ESPMode::ThreadSafe>();
		Data->Name = TEXT("ShapeStrip");
		Data->NumGroups = 1;
		TArray<FVector4f> Skin;
		for (int32 Row = 0; Row < ShapeRows; ++Row)
		{
			for (int32 Side = 0; Side < 2; ++Side)
			{
				const uint32 V = Skin.Num();
				const FVector3f Position(0, Side * 2.f, -Row * 5.f);
				Skin.Emplace(Position, 1);
				Data->RestPositions.Add(Position);
				Data->RenderToParticle.Add(V);
				const float Mask = bPinned && Row == 0 ? 0.f : 1.f;
				uint32 Bits; FMemory::Memcpy(&Bits, &Mask, sizeof(Bits));
				Data->Particles.Add({ V, 0, Bits, Bits });
				Data->Tethers.Emplace(-1, 0);
			}
		}
		if (Options.bStressSkinning)
		{
			// A welded render duplicate whose skin target differs from its representative.
			Skin.Add(FVector4f(Skin[0]));
			Data->RenderToParticle.Add(0);
		}
		if (Options.bProxy)
		{
			for (int32 P=0; P<ShapeVertices; ++P)
			{
				Data->BindingParticles.Add({uint32(P),uint32(P),uint32(P),0});
				Data->BindingWeights.Emplace(1,0,0,P<2?0.f:1.f);
			}
			for (int32 V=0; V<3; ++V)
			{
				const int32 A=V==2?0:ShapeVertices-3, B=V==2?1:ShapeVertices-2;
				Skin.Add((Skin[A]+Skin[B])*0.5f+FVector4f(0,0.1f,0.2f,0));
				Data->RenderToParticle.Add(A);
				Data->BindingParticles.Add({uint32(A),uint32(B),uint32(B),0});
				Data->BindingWeights.Emplace(0.5f,0.5f,0,V==2?0.f:1.f);
			}
		}
		if (Options.bRemesh)
		{
			for (int32 P=0; P<ShapeVertices; ++P)
			{
				Data->BindingParticles.Add({uint32(P),uint32(P),uint32(P),0});
				Data->BindingWeights.Emplace(1,0,0,P<2?0.f:1.f);
				Data->BindingOffsets.Emplace(0,0,0,0);
				Data->ParticleSkinVertices.Add({uint32(P),uint32(P),uint32(P),0});
				Data->ParticleSkinWeights.Emplace(1,0,0,0);
			}
			// Particle 0 (pinned) blends two render vertices on either side of it.
			Result.SourceA = Skin.Num(); Skin.Add(Skin[0] + FVector4f(-1, 0, 0, 0));
			Result.SourceB = Skin.Num(); Skin.Add(Skin[0] + FVector4f(1, 0, 0, 0));
			for (int32 K=0; K<2; ++K)
			{
				Data->RenderToParticle.Add(INDEX_NONE);
				Data->BindingParticles.Add({0,0,0,0}); Data->BindingWeights.Emplace(0,0,0,0); Data->BindingOffsets.Emplace(0,0,0,0);
			}
			Data->ParticleSkinVertices[0] = {uint32(Result.SourceA), uint32(Result.SourceB), uint32(Result.SourceA), 0};
			Data->ParticleSkinWeights[0] = FVector4f(0.5f, 0.5f, 0, 0);
			// A render vertex 1 cm off the triangle of the last rows, bound with its offset in the triangle's frame.
			const FIntVector T(ShapeVertices-4, ShapeVertices-3, ShapeVertices-2);
			const FVector3f A(Skin[T.X]), B(Skin[T.Y]), C(Skin[T.Z]);
			const FVector3f W(1.f/3, 1.f/3, 1.f/3);
			const FVector3f E=(B-A).GetSafeNormal(), N=FVector3f::CrossProduct(B-A,C-A).GetSafeNormal(), Across=FVector3f::CrossProduct(N,E);
			const FVector3f Detail(1, 0, 0);
			Result.DetailVertex = Skin.Num(); Result.DetailTriangle = T; Result.DetailWeights = W;
			Result.DetailOffset = FVector3f(FVector3f::DotProduct(Detail,E), FVector3f::DotProduct(Detail,Across), FVector3f::DotProduct(Detail,N));
			Skin.Add(FVector4f(A*W.X+B*W.Y+C*W.Z+Detail, 1));
			Data->RenderToParticle.Add(T.X);
			Data->BindingParticles.Add({uint32(T.X),uint32(T.Y),uint32(T.Z),0});
			Data->BindingWeights.Emplace(W, 1);
			Data->BindingOffsets.Emplace(Result.DetailOffset, 0);
		}
		const int32 RenderVertices = Skin.Num();
		TArray<FIntPoint> Edges;
		for (int32 Row = 0; Row < ShapeRows; ++Row)
		{
			const int32 A = Row * 2;
			Edges.Emplace(A, A + 1);
			if (Row + 1 < ShapeRows) { Edges.Emplace(A, A + 2); Edges.Emplace(A + 1, A + 3); Edges.Emplace(A + 1, A + 2); }
		}
		while (!Edges.IsEmpty())
		{
			TSet<int32> Used;
			const int32 Start = Data->Constraints.Num();
			for (int32 E = 0; E < Edges.Num();)
			{
				const FIntPoint Pair = Edges[E];
				if (Used.Contains(Pair.X) || Used.Contains(Pair.Y)) { ++E; continue; }
				Used.Add(Pair.X); Used.Add(Pair.Y);
				const float Length = FVector3f(Skin[Pair.X] - Skin[Pair.Y]).Size();
				Data->Constraints.Add({ { uint32(Pair.X), uint32(Pair.Y), 0, 0 }, FVector4f(Length, 0, 0, 0) });
				Edges.RemoveAt(E);
			}
			Data->ColorRanges.Emplace(Start, Data->Constraints.Num() - Start);
		}
		Data->NumDistanceColors = Data->ColorRanges.Num();
		for (int32 V = 0; V < ShapeVertices; ++V)
		{
			const uint32 Start = Data->Adjacency.Num();
			for (int32 C = 0; C < Data->Constraints.Num(); ++C)
			{
				if (Data->Constraints[C].Indices.X == uint32(V)) Data->Adjacency.Add(C * 4);
				if (Data->Constraints[C].Indices.Y == uint32(V)) Data->Adjacency.Add(C * 4 + 1);
			}
			Data->AdjacencyRanges.Add({ Start, uint32(Data->Adjacency.Num()) - Start, 0, 0 });
		}
		FChiffonFrame Frame;
		Frame.Iterations = 4; Frame.bColored = bColored;
		Frame.SpringIterations = { Options.SpringIterations };
		Frame.MaxStretchIterations = Options.MaxStretchIterations;
		Frame.bCoarseToFineStretch = Options.bSlackCoarseFixture;
		if (Options.bSlackCoarseFixture)
		{
			// An intentionally slack coarse pair: the following fine sweep must still shorten stretched neighbors.
			Data->CoarseRanges.Init(FUintVector4(0,0,0,0), ShapeVertices);
			Data->CoarseRanges[0] = FUintVector4(0,0,0,1);
			Data->CoarseRanges.Last() = FUintVector4(0,0,2,1);
			const float LongLimit = Options.bTautCoarseFixture ? 0.5f : 10000.f;
			uint32 Bits;
			FMemory::Memcpy(&Bits, &LongLimit, sizeof(Bits));
			Data->CoarseAdjacency = {ShapeVertices-1, Bits, 0u, Bits, ShapeVertices-1, 0x3f800000u};
			Data->CoarseRanges.Last().X = 4;
			Data->CoarseRanges.Last().Y = 1;
			if (Options.bTransferCoarseFixture)
			{
				Data->CoarseRanges[ShapeVertices-2].X = 4;
				Data->CoarseRanges[ShapeVertices-2].Y = 1;
			}
		}
		Frame.CapsulePushOutIterations = Options.CapsulePushOutIterations;
		Frame.SolverGroups = { FVector4f(Options.Gravity, Damping), FVector4f(1, 0, Options.MaxDistance, float(Substeps)) };
		Frame.MotionGroups = { FVector4f(1, 0, 0, 0) };
		Frame.ShapeStiffness = { Shape }; Frame.TetherSlack = { Options.TetherSlack };
		Frame.CollisionRules = { 0, 0, 0 };
		if (Options.bStressSkinning)
		{
			Frame.SolverGroups[0].Z = -980;
			Frame.MotionGroups[0].W = 1;
			Frame.Capsules = { FVector4f(0, 0, -15, 50), FVector4f(0, 0, -15, 0) };
		}
		if (Options.bStrainCapsule)
		{
			Frame.MotionGroups[0].W = 1;
			Frame.Capsules = { FVector4f(0, 1, -14, 3), FVector4f(0, 1, -14, 0) };
		}
		FChiffonSimulationState State;
		TArray<TUniquePtr<FRHIGPUBufferReadback>> Readbacks, RenderReadbacks;
		for (int32 Tick = 0; Tick <= Options.FrameCount; ++Tick)
		{
			// Translate the animated pose; the root moves 5 cm and then holds.
			float Translation = Tick == 0 ? 0.f : 5.f;
			if (Options.bCaptureMotion)
			{
				const float Time = Tick * Options.DeltaSeconds;
				auto Ease = [](float Value) { Value = FMath::Clamp(Value, 0.f, 1.f); return Value * Value * (3 - 2 * Value); };
				Translation = 5 * Ease((Time - 0.5f) / 0.1f) - 10 * Ease((Time - 2.f) / 0.2f) + 5 * Ease((Time - 3.6f) / 0.1f);
			}
			for (FVector4f& V : Skin) V.X = Translation;
			if (Options.bRemesh)
			{
				// The two skin sources of particle 0 move apart unevenly: its target is their average.
				Skin[Result.SourceA].X = Translation - 1;
				Skin[Result.SourceB].X = Translation + 1 + 2 * FMath::Sin(Tick * 0.3f);
				Skin[Result.DetailVertex].X = Translation + 1;
			}
			if (Options.bStressSkinning)
			{
				for (int32 V = 0; V < ShapeVertices; ++V)
				{
					Skin[V].X += FMath::Sin(Tick * 0.2f + V * 0.1f);
					Skin[V].Z = Data->RestPositions[V].Z * (1 + 0.2f * FMath::Sin(Tick * 0.1f));
				}
				Skin.Last() = Skin[0] + FVector4f(0.3f, 0.2f, 0.1f, 0);
			}
			if (Options.bEndpointTransition) Frame.ShapeStiffness[0] = Tick >= 13 && Tick < 31 ? 1.f : 0.5f;
			const float Local = Frame.ShapeStiffness[0];
			Frame.SkinPositionRanges = { Options.SkinRange.Get(FVector2f(Local, Local)) };
			if (Options.TipVariationAmplitude > 0.f)
			{
				const float Time = Tick * Options.DeltaSeconds;
				Frame.TipVariation = {FVector4f(Options.TipVariationAmplitude, .1f, Time, .713f * Time)};
			}
			Result.Shapes.Add(Frame.SkinPositionRanges[0].Y);
			auto& Expected = Result.ExpectedSkin.AddDefaulted_GetRef();
			for (const FVector4f& V : Skin) Expected.Add(FVector3f(V));
			FRDGBuilder GraphBuilder(RHICmdList);
			auto* Targets = CreateStructuredBuffer(GraphBuilder, TEXT("ShapeTest.Skin"), sizeof(FVector4f), Skin.Num(), Skin.GetData(), Skin.Num() * sizeof(FVector4f));
			auto* Output = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(float), RenderVertices * 3), TEXT("ShapeTest.Output"));
			auto* Tangents = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(8, RenderVertices * 2), TEXT("ShapeTest.Tangents"));
			// Each graph is an independent simulated frame within this automation tick.
			State.LastFrame = MAX_uint64;
			AddChiffonSimulationPasses(GraphBuilder, ERHIFeatureLevel::SM6, State, Data, Targets, Output, Tangents, nullptr, Options.DeltaSeconds, Tick == 0, Frame);
			auto Readback = MakeUnique<FRHIGPUBufferReadback>(TEXT("ShapeTest.Readback"));
			AddEnqueueCopyPass(GraphBuilder, Readback.Get(), GraphBuilder.RegisterExternalBuffer(State.Positions), ShapeVertices * sizeof(FVector4f));
			auto RenderReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("ShapeTest.RenderReadback"));
			AddEnqueueCopyPass(GraphBuilder, RenderReadback.Get(), Output, RenderVertices * 3 * sizeof(float));
			GraphBuilder.Execute();
			RenderReadbacks.Add(MoveTemp(RenderReadback));
			Readbacks.Add(MoveTemp(Readback));
		}
		RHICmdList.SubmitAndBlockUntilGPUIdle();
		for (const auto& Readback : Readbacks)
		{
			if (!Readback->IsReady()) { Result.bReadbackOK = false; break; }
			const auto* Positions = static_cast<const FVector4f*>(Readback->Lock(ShapeVertices * sizeof(FVector4f)));
			Result.Frames.AddDefaulted_GetRef().Append(Positions, ShapeVertices);
			Readback->Unlock();
		}
		for (const auto& Readback : RenderReadbacks)
		{
			if (!Readback->IsReady()) { Result.bReadbackOK = false; break; }
			const auto* Positions = static_cast<const float*>(Readback->Lock(RenderVertices * 3 * sizeof(float)));
			auto& RenderFrame = Result.RenderFrames.AddDefaulted_GetRef();
			for (int32 V = 0; V < RenderVertices; ++V) RenderFrame.Emplace(Positions[3 * V], Positions[3 * V + 1], Positions[3 * V + 2]);
			Readback->Unlock();
		}
	});
	FlushRenderingCommands();
	return Result;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonTipVariationTest, "Chiffon.Solver.TipVariation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonTipVariationTest::RunTest(const FString& Parameters)
{
	FChiffonFrame Frame;
	Frame.SkinPositionRanges = {FVector2f(1.f, .5f)};
	const FVector3f Left(-6.f, 0.f, 0.f), Right(6.f, 0.f, 0.f);
	TestEqual(TEXT("Off uses the authored multiplier"), Frame.ParticleSkinStrength(0, 1.f, Left), .5f);
	Frame.TipVariation = {FVector4f(.2f, .05f, 0.f, 0.f)};
	const float First = Frame.ParticleSkinStrength(0, 1.f, Left);
	TestTrue(TEXT("Opposite sides of one card can differ"), FMath::Abs(First - Frame.ParticleSkinStrength(0, 1.f, Right)) > .01f);
	Frame.TipVariation[0].Z += .25f;
	TestTrue(TEXT("Response at a fixed position changes with time"), FMath::Abs(First - Frame.ParticleSkinStrength(0, 1.f, Left)) > .01f);
	TestEqual(TEXT("Root strength is preserved"), Frame.ParticleSkinStrength(0, 0.f, Left), 1.f);

	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6)) return false;
	FShapeStripOptions Options;
	Options.SkinRange = FVector2f(1.f, 1.f);
	Options.FrameCount = 12;
	Options.Gravity = FVector3f(0, 0, -980);
	const auto Baseline = RunShapeStrip(0.f, 2, true, true, .02f, Options);
	Options.TipVariationAmplitude = .8f;
	const auto Varied = RunShapeStrip(0.f, 2, true, true, .02f, Options);
	if (!TestTrue(TEXT("Both GPU runs returned all frames"), Baseline.bReadbackOK && Varied.bReadbackOK &&
		Baseline.Frames.Num() == Options.FrameCount + 1 && Varied.Frames.Num() == Baseline.Frames.Num())) return false;
	float MaxDifference = 0.f;
	for (int32 Tick = 1; Tick < Varied.Frames.Num(); ++Tick)
	{
		TestTrue(TEXT("GPU root follows the reference"), Varied.Frames[Tick][0].Equals(Baseline.Frames[Tick][0], .001f));
		for (int32 P = 2; P < ShapeVertices; ++P)
			MaxDifference = FMath::Max(MaxDifference, FVector3f(Varied.Frames[Tick][P] - Baseline.Frames[Tick][P]).Size());
	}
	TestTrue(TEXT("Variation frees a tip even when its base multiplier is one"), MaxDifference > .01f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonLocalShapeTest, "Chiffon.Solver.LocalShape", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonLocalShapeTest::RunTest(const FString& Parameters)
{
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6))
	{
		AddError(TEXT("Local shape requires an SM6 GPU; run with D3D12, not NullRHI."));
		return false;
	}
	auto Check = [&](const FShapeResult& Result, const FString& Name)
	{
		if (!TestTrue(Name + TEXT(" readback"), Result.bReadbackOK && Result.Frames.Num() == ShapeFrames + 1 && Result.RenderFrames.Num() == ShapeFrames + 1)) return false;
		for (const auto& Frame : Result.Frames)
			for (const FVector4f& P : Frame)
				if (!FMath::IsFinite(P.X) || !FMath::IsFinite(P.Y) || !FMath::IsFinite(P.Z)) { AddError(Name + TEXT(" non-finite position")); return false; }
		return true;
	};
	const auto Free = RunShapeStrip(0, 4, true, false);
	if (Check(Free, TEXT("Unpinned")))
		for (const auto& Frame : Free.Frames)
			for (const auto& P : Frame) TestTrue(TEXT("Unpinned shape never attracts the strip to skin position"), FMath::Abs(P.X) < 0.001f);
	FShapeStripOptions Independent;
	Independent.SkinRange = FVector2f::ZeroVector;
	const auto LocalOnly = RunShapeStrip(1, 4, true, false, 0.02f, Independent);
	if (Check(LocalOnly, TEXT("Local only")))
		TestTrue(TEXT("Full local stiffness does not translate an unpinned strip"), FMath::Abs(LocalOnly.Frames.Last().Last().X) < 0.001f);
	Independent.SkinRange = FVector2f(1.f, 1.f);
	const auto PoseOnly = RunShapeStrip(0, 4, true, false, 0.02f, Independent);
	if (Check(PoseOnly, TEXT("Skin only")))
		TestTrue(TEXT("The skin spring works with local stiffness zero"), FMath::Abs(PoseOnly.Frames.Last().Last().X - 5.f) < 0.001f);
	FShapeStripOptions Budgets;
	Budgets.FrameCount = 2;
	Budgets.SkinRange = FVector2f(1.f, 1.f);
	Budgets.SpringIterations = FIntPoint(0, 0);
	const auto Disabled = RunShapeStrip(1.f, 1, false, false, 0.02f, Budgets);
	if (!TestTrue(TEXT("Disabled springs readback"), Disabled.bReadbackOK && Disabled.Frames.Num() == 3)) return false;
	TestTrue(TEXT("Zero skin iterations release even a full-strength skin spring"), FMath::Abs(Disabled.Frames.Last().Last().X) < 0.001f);
	Budgets.SpringIterations = FIntPoint(1, 0);
	const auto Once = RunShapeStrip(1.f, 1, true, true, 0.02f, Budgets);
	Budgets.SpringIterations = FIntPoint(8, 0);
	const auto Extra = RunShapeStrip(1.f, 1, true, true, 0.02f, Budgets);
	if (!TestTrue(TEXT("Independent shape budgets readback"), Once.bReadbackOK && Extra.bReadbackOK && Once.Frames.Num() == 3 && Extra.Frames.Num() == 3)) return false;
	TestTrue(TEXT("Extra shape sweeps propagate root motion farther down the strip"), Extra.Frames[1].Last().X > Once.Frames[1].Last().X + 0.001f);
	const auto Off = RunShapeStrip(0, 4, true);
	if (Check(Off, TEXT("Off"))) TestTrue(TEXT("Shape zero does not inject transverse motion into the tip immediately"), FMath::Abs(Off.Frames[1].Last().X) < 0.01f);
	TArray<FShapeResult> Results;
	for (int32 Steps : { 2, 4, 8 })
	{
		auto Result = RunShapeStrip(0.5f, Steps, true);
		if (!Check(Result, FString::Printf(TEXT("Substeps %d"), Steps))) return false;
		TestTrue(TEXT("Roots follow the pose"), FMath::Abs(Result.Frames[1][0].X - 5) < 0.001f);
		TestTrue(TEXT("Tip lags behind the root"), Result.Frames[1].Last().X < 1);
		TestTrue(TEXT("Motion first reaches the vertices near the root"), Result.Frames[1][2].X > Result.Frames[1].Last().X + 0.01f);
		float MaxTip = 0;
		for (const auto& Frame : Result.Frames) MaxTip = FMath::Max(MaxTip, Frame.Last().X);
		TestTrue(TEXT("Zero-gravity shape transmits root motion to the tip"), MaxTip > 3);
		TestTrue(TEXT("Shape retains an inertial swing past the resting position"), MaxTip > 5.1f);
		AddInfo(FString::Printf(TEXT("Shape=0.5 steps=%d firstNear=%.4f firstTip=%.4f tipAt0.25s=%.4f peakTip=%.4f"), Steps, Result.Frames[1][2].X, Result.Frames[1].Last().X, Result.Frames[15].Last().X, MaxTip));
		Results.Add(MoveTemp(Result));
	}
	// XPBD is not exactly step-count independent; a change in substeps must not lock the tip.
	TestTrue(TEXT("Substep changes preserve the same broad response"), FMath::Abs(Results[0].Frames[15].Last().X - Results[2].Frames[15].Last().X) < 2);
	auto CheckSkinning = [&](const FShapeResult& Result, const FString& Name)
	{
		if (!Check(Result, Name)) return;
		float WorstError = 0;
		for (int32 Tick = 0; Tick < Result.RenderFrames.Num(); ++Tick)
			if (Result.Shapes[Tick] == 1)
				for (int32 V = 0; V < Result.RenderFrames[Tick].Num(); ++V)
					WorstError = FMath::Max(WorstError, (Result.RenderFrames[Tick][V] - Result.ExpectedSkin[Tick][V]).Size());
		TestTrue(Name + TEXT(" renders exact skinning, including welded duplicates"), WorstError < 1.e-5f);
		AddInfo(FString::Printf(TEXT("%s skinning error=%.8f cm"), *Name, WorstError));
	};
	FShapeStripOptions Endpoint;
	Endpoint.bStressSkinning = true;
	CheckSkinning(RunShapeStrip(1, 4, true, false, 0.02f, Endpoint), TEXT("Shape=1 with gravity, contacts and animated stretch"));
	Endpoint.MaxDistance = 10;
	const auto NearEndpoint = RunShapeStrip(0.999f, 4, true, false, 0.02f, Endpoint);
	if (Check(NearEndpoint, TEXT("Near endpoint with split skin targets")))
	{
		float WorstError = 0;
		for (int32 Tick = 0; Tick < NearEndpoint.RenderFrames.Num(); ++Tick)
			for (int32 V = 0; V < NearEndpoint.RenderFrames[Tick].Num(); ++V)
				WorstError = FMath::Max(WorstError, (NearEndpoint.RenderFrames[Tick][V] - NearEndpoint.ExpectedSkin[Tick][V]).Size());
		TestTrue(TEXT("Split skin targets also approach skin continuously"), WorstError < 0.011f);
		AddInfo(FString::Printf(TEXT("Shape=0.999 split-target error=%.8f cm"), WorstError));
	}
	Endpoint.bEndpointTransition = true;
	Endpoint.DeltaSeconds = 1.f / 240.f;
	CheckSkinning(RunShapeStrip(0.5f, 4, false, true, 0.02f, Endpoint), TEXT("Switch to 1 on a frame without a solver tick"));
	FShapeStripOptions Loaded;
	Loaded.Gravity = FVector3f(500, 0, 0);
	float PreviousError = MAX_flt;
	for (float Shape : { 0.f, 0.3f, 0.6f, 0.8f, 0.9f, 0.99f, 1.f })
	{
		// Same generous motion limit for every value: only spring stiffness changes.
		const auto Result = RunShapeStrip(Shape, 4, true, true, 0.3f, Loaded);
		if (!Check(Result, TEXT("Increasing stiffness under constant load"))) return false;
		float MaxOffset = 0;
		for (int32 V = 0; V < ShapeVertices; ++V)
			MaxOffset = FMath::Max(MaxOffset, (Result.RenderFrames.Last()[V] - Result.ExpectedSkin.Last()[V]).Size());
		TestTrue(TEXT("Increasing stiffness reduces deformation without reducing the motion limit"), MaxOffset < PreviousError);
		if (Shape == 0.6f) TestTrue(TEXT("Middle of the range still flexes under load"), MaxOffset > 1.f);
		if (Shape == 0.8f) TestTrue(TEXT("Upper middle has not become rigid yet"), MaxOffset > 0.15f);
		PreviousError = MaxOffset;
		AddInfo(FString::Printf(TEXT("Shape=%.2f settled deformation under 500 cm/s^2=%.6f cm"), Shape, MaxOffset));
	}
	const auto Damped = RunShapeStrip(0.5f, 4, true, true, 0.3f);
	if (Check(Damped, TEXT("Damping")))
	{
		float LowDampingPeak = 0, HighDampingPeak = 0;
		for (const auto& Frame : Results[1].Frames) LowDampingPeak = FMath::Max(LowDampingPeak, Frame.Last().X);
		for (const auto& Frame : Damped.Frames) HighDampingPeak = FMath::Max(HighDampingPeak, Frame.Last().X);
		TestTrue(TEXT("Existing damping independently reduces rebound"), HighDampingPeak < LowDampingPeak - 0.5f);
		AddInfo(FString::Printf(TEXT("Damping=0.02 peak=%.4f; damping=0.3 peak=%.4f"), LowDampingPeak, HighDampingPeak));
	}
	const auto Jacobi = RunShapeStrip(0.5f, 4, false);
	if (Check(Jacobi, TEXT("Jacobi")))
	{
		TestTrue(TEXT("Jacobi preserves root-to-tip lag"), Jacobi.Frames[1][2].X > Jacobi.Frames[1].Last().X + 0.01f);
		float MaxTip = 0;
		for (const auto& Frame : Jacobi.Frames) MaxTip = FMath::Max(MaxTip, Frame.Last().X);
		TestTrue(TEXT("Jacobi transmits motion without gravity"), MaxTip > 3);
	}
	return !HasAnyErrors();
}
// Optional export of production GPU output for a comparison movie. No assets are changed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonShapeMotionCapture, "Chiffon.Solver.ShapeMotionCapture", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonShapeMotionCapture::RunTest(const FString& Parameters)
{
	FString Path;
	if (!FParse::Value(FCommandLine::Get(), TEXT("ChiffonShapeCapture="), Path))
	{
		AddInfo(TEXT("Pass -ChiffonShapeCapture=<absolute CSV path> to export a motion capture."));
		return true;
	}
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6))
	{
		AddError(TEXT("Shape motion capture requires an SM6 GPU."));
		return false;
	}
	FShapeStripOptions Options;
	Options.bCaptureMotion = true;
	Options.FrameCount = 330;
	FString Csv = TEXT("shape,frame,time,vertex,x,y,z,skin_x,skin_y,skin_z\n");
	for (float Shape : { 0.f, 0.2f, 0.5f, 0.8f, 1.f })
	{
		const auto Result = RunShapeStrip(Shape, 4, true, true, 0.02f, Options);
		if (!TestTrue(TEXT("Capture GPU readback"), Result.bReadbackOK && Result.RenderFrames.Num() == Options.FrameCount + 1)) return false;
		for (int32 Frame = 0; Frame < Result.RenderFrames.Num(); ++Frame)
		{
			for (int32 V = 0; V < ShapeVertices; ++V)
			{
				const FVector3f P = Result.RenderFrames[Frame][V], Skin = Result.ExpectedSkin[Frame][V];
				if (P.ContainsNaN()) { AddError(TEXT("Non-finite capture position")); return false; }
				Csv += FString::Printf(TEXT("%.2f,%d,%.6f,%d,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f\n"), Shape, Frame, Frame * Options.DeltaSeconds, V, P.X, P.Y, P.Z, Skin.X, Skin.Y, Skin.Z);
			}
		}
	}
	return TestTrue(TEXT("Save GPU capture CSV"), FFileHelper::SaveStringToFile(Csv, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM));
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonProxyOutputTest, "Chiffon.Solver.ProxyOutput", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonProxyOutputTest::RunTest(const FString& Parameters)
{
	FShapeStripOptions Options; Options.bProxy=true; Options.FrameCount=12;
	for (float Shape : {0.f,0.5f,1.f})
	{
		const auto R=RunShapeStrip(Shape,4,true,true,0.02f,Options);
		if (!TestTrue(TEXT("Proxy output GPU readback"),R.bReadbackOK && R.RenderFrames.Num()==13)) return false;
		for (int32 T=0; T<R.RenderFrames.Num(); ++T)
		{
			const auto& X=R.RenderFrames[T]; const auto& S=R.ExpectedSkin[T];
			const FVector3f Expected=S[ShapeVertices]+((X[ShapeVertices-3]-S[ShapeVertices-3])+(X[ShapeVertices-2]-S[ShapeVertices-2]))*0.5f;
			if (!TestTrue(TEXT("Barycentric displacement preserves render detail"),X[ShapeVertices].Equals(Expected,0.001f))) return false;
			TestTrue(TEXT("Welded render copies stay together"),X[ShapeVertices].Equals(X[ShapeVertices+1],0.001f));
			TestTrue(TEXT("Pinned render binding follows skin"),X.Last().Equals(S.Last(),0.001f));
			if (T==0 || Shape==1.f) for (int32 V=0; V<X.Num(); ++V)
				if (!TestTrue(TEXT("Rest and shape-one endpoints retain original skin"),X[V].Equals(S[V],0.001f))) return false;
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonRemeshOutputTest, "Chiffon.Solver.RemeshOutput", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonRemeshOutputTest::RunTest(const FString& Parameters)
{
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6))
	{
		AddError(TEXT("Remesh output requires an SM6 GPU; run with D3D12, not NullRHI."));
		return false;
	}
	auto Frame = [](const FVector3f& A, const FVector3f& B, const FVector3f& C, const FVector3f& D)
	{
		const FVector3f E=(B-A).GetSafeNormal(), N=FVector3f::CrossProduct(B-A,C-A).GetSafeNormal(), Across=FVector3f::CrossProduct(N,E);
		return E*D.X + Across*D.Y + N*D.Z;
	};
	FShapeStripOptions Options; Options.bRemesh=true; Options.FrameCount=40;
	for (float Shape : {0.f, 0.5f, 1.f})
	{
		const auto R=RunShapeStrip(Shape,4,true,true,0.02f,Options);
		if (!TestTrue(TEXT("Remesh output GPU readback"),R.bReadbackOK && R.RenderFrames.Num()==Options.FrameCount+1)) return false;
		float WorstSource=0, WorstDetail=0, MaxTurn=0;
		for (int32 T=0; T<R.RenderFrames.Num(); ++T)
		{
			const auto& X=R.RenderFrames[T]; const auto& S=R.ExpectedSkin[T]; const auto& P=R.Frames[T];
			// Pinned particle 0 sits exactly on the blend of its two skin source vertices.
			WorstSource=FMath::Max(WorstSource, (FVector3f(P[0]) - (S[R.SourceA]+S[R.SourceB])*0.5f).Size());
			const FIntVector Tri=R.DetailTriangle; const FVector3f W=R.DetailWeights;
			// The rendered corners (the output interpolates between solver ticks, so not the latest particle positions).
			const FVector3f A=X[Tri.X], B=X[Tri.Y], C=X[Tri.Z];
			// The detail vertex: the bound point of the rendered triangle plus its offset turned with that triangle.
			const FVector3f Expected=A*W.X+B*W.Y+C*W.Z + Frame(A,B,C,R.DetailOffset);
			WorstDetail=FMath::Max(WorstDetail, (X[R.DetailVertex]-Expected).Size());
			// How far the turn moved it from where an unturned offset would be.
			const FVector3f SA=S[Tri.X], SB=S[Tri.Y], SC=S[Tri.Z];
			MaxTurn=FMath::Max(MaxTurn, (Frame(A,B,C,R.DetailOffset)-Frame(SA,SB,SC,R.DetailOffset)).Size());
			if (T==0 || Shape==1.f) for (int32 V=0; V<ShapeVertices; ++V)
				if (!TestTrue(TEXT("Rest and shape-one endpoints retain original skin"),X[V].Equals(S[V],0.001f))) return false;
			if (T==0 || Shape==1.f) TestTrue(TEXT("Detail vertex renders its skin at rest and at shape one"), X[R.DetailVertex].Equals(S[R.DetailVertex],0.001f));
		}
		AddInfo(FString::Printf(TEXT("Remesh shape=%.1f source error=%.6f detail error=%.6f turn=%.4f cm"), Shape, WorstSource, WorstDetail, MaxTurn));
		TestTrue(TEXT("Particle skin target blends its source vertices"), WorstSource < 0.001f);
		TestTrue(TEXT("Render detail turns with its simulated triangle"), WorstDetail < 0.002f);
		if (Shape==0.f) TestTrue(TEXT("The swing turns the triangle enough to test the turn"), MaxTurn > 0.05f);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCorrectionBudgetsTest, "Chiffon.Solver.CorrectionBudgets", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonCorrectionBudgetsTest::RunTest(const FString& Parameters)
{
	TGuardConsoleVariable<int32> Solver(TEXT("chiffon.SolverMode"), 0, ECVF_SetByConsole);
	TGuardConsoleVariable<int32> Tethers(TEXT("chiffon.Tethers"), -1, ECVF_SetByConsole);
	TGuardConsoleVariable<int32> Strain(TEXT("chiffon.StrainLimit"), 1, ECVF_SetByConsole);
	FShapeStripOptions Options;
	Options.FrameCount = 12;
	Options.Gravity.Z = -980;
	Options.TetherSlack = 0;
	Options.bStrainCapsule = true;
	auto Simulate = [&](int32 Mode, int32 Sweeps, int32 CapsuleSweeps)
	{
		TGuardConsoleVariable<int32> Method(TEXT("chiffon.ParallelStrain"), Mode, ECVF_SetByConsole);
		Options.MaxStretchIterations = Sweeps;
		Options.CapsulePushOutIterations = CapsuleSweeps;
		return RunShapeStrip(0.f, 1, false, true, 0.02f, Options);
	};
	auto Difference = [&](const FShapeResult& A, const FShapeResult& B)
	{
		if (!TestTrue(TEXT("Both simulations complete"), A.bReadbackOK && B.bReadbackOK &&
			A.Frames.Num() == Options.FrameCount + 1 && A.Frames.Num() == B.Frames.Num())) return -1.f;
		float Error = 0;
		for (int32 T = 0; T < A.Frames.Num(); ++T)
			for (int32 V = 0; V < ShapeVertices; ++V)
			{
				const FVector3f Delta(A.Frames[T][V] - B.Frames[T][V]);
				if (!TestFalse(TEXT("Positions stay finite"), Delta.ContainsNaN())) return -1.f;
				Error = FMath::Max(Error, Delta.Size());
			}
		return Error;
	};
	const FShapeResult Off = Simulate(2, 0, 0);
	for (int32 Sweeps : {1, 3, 4})
	{
		const FShapeResult Fused = Simulate(2, Sweeps, 0);
		const float Error = Difference(Fused, Simulate(1, Sweeps, 0));
		TestTrue(TEXT("Fused and separate adaptive sweeps agree"), Error >= 0 && Error < 0.01f);
		TestTrue(TEXT("Edge correction changes the moving strip"), Difference(Off, Fused) > 1.e-4f);
	}
	const auto OneFine = Simulate(2, 1, 0);
	Options.bSlackCoarseFixture = true;
	TestEqual(TEXT("One sweep always uses the fine edges"), Difference(OneFine, Simulate(2, 1, 0)), 0.f);
	const float SlackError = Difference(OneFine, Simulate(2, 2, 0));
	TestTrue(TEXT("Fine sweep runs after a slack coarse pass"), SlackError >= 0 && SlackError < 1.e-4f);
	Options.bTautCoarseFixture = true;
	const auto Endpoints = Simulate(2, 2, 0);
	Options.bTransferCoarseFixture = true;
	TestTrue(TEXT("A fine child receives a coarse displacement"), Difference(Endpoints, Simulate(2, 2, 0)) > 1.e-4f);
	Options.bSlackCoarseFixture = false;
	TestTrue(TEXT("Capsule budget works independently with stretch disabled"), Difference(Off, Simulate(2, 0, 2)) > 1.e-4f);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonFusedStrainTest, "Chiffon.Solver.FusedStrain", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonFusedStrainTest::RunTest(const FString& Parameters)
{
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6))
	{
		AddError(TEXT("Fused strain comparison requires an SM6 GPU."));
		return false;
	}
	TGuardConsoleVariable<int32> Solver(TEXT("chiffon.SolverMode"), 0, ECVF_SetByConsole);
	TGuardConsoleVariable<int32> Tethers(TEXT("chiffon.Tethers"), -1, ECVF_SetByConsole);
	TGuardConsoleVariable<int32> Strain(TEXT("chiffon.StrainLimit"), 1, ECVF_SetByConsole);
	float MaxDifference = 0;
	for (int32 Steps : {1, 4}) for (float Shape : {0.f, 0.6f, 1.f})
	{
		FShapeStripOptions Options;
		Options.FrameCount = 60;
		Options.Gravity = FVector3f(0, 0, -980);
		Options.TetherSlack = 0.05f;
		Options.bStrainCapsule = true;
		FShapeResult Reference, Fused;
		{
			TGuardConsoleVariable<int32> Mode(TEXT("chiffon.ParallelStrain"), 1, ECVF_SetByConsole);
			Reference = RunShapeStrip(Shape, Steps, false, true, 0.02f, Options);
		}
		{
			TGuardConsoleVariable<int32> Mode(TEXT("chiffon.ParallelStrain"), 2, ECVF_SetByConsole);
			Fused = RunShapeStrip(Shape, Steps, false, true, 0.02f, Options);
		}
		if (!TestTrue(TEXT("Both strain paths complete GPU readback"), Reference.bReadbackOK && Fused.bReadbackOK && Reference.Frames.Num() == 61 && Fused.Frames.Num() == 61)) return false;
		float ScenarioDifference = 0;
		for (int32 T = 0; T < Reference.Frames.Num(); ++T) for (int32 V = 0; V < ShapeVertices; ++V)
		{
			const auto& A = Reference.Frames[T][V]; const auto& B = Fused.Frames[T][V];
			if (!TestTrue(TEXT("Finite particle positions"), !A.ContainsNaN() && !B.ContainsNaN())) return false;
			MaxDifference = FMath::Max(MaxDifference, FVector3f(A - B).Size());
			ScenarioDifference = FMath::Max(ScenarioDifference, FVector3f(A - B).Size());
		}
		AddInfo(FString::Printf(TEXT("Strain comparison steps=%d shape=%.2f maximum=%.8f cm"), Steps, Shape, ScenarioDifference));
		// Separate shaders round intermediate corrections to float; fusion can accumulate small differences.
		TestTrue(TEXT("Motion agrees within 0.1 mm over 60 frames with gravity and contact"), ScenarioDifference < 0.01f);
	}
	AddInfo(FString::Printf(TEXT("Fused/reference maximum position difference: %.8f cm"), MaxDifference));
	return !HasAnyErrors();
}

#endif
