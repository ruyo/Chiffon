#include "ChiffonSimulation.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "ChiffonDeformer.h"
#include "ChiffonSetting.h"
#include "ChiffonCookCache.h"
#include "ChiffonCpuSolver.h"
#include "ChiffonFrameBindings.h"
#include "ChiffonQueue.h"
#include "ChiffonSimulationPasses.h"
#include "Components/SkeletalMeshComponent.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include <cmath>

namespace
{
// Two triangulated strips with real dihedral constraints, partial pins and different groups.
TSharedPtr<FChiffonSimulationData, ESPMode::ThreadSafe> MakeOptimizationMesh(int32 Side)
{
	auto Data = MakeShared<FChiffonSimulationData, ESPMode::ThreadSafe>();
	Data->Name = TEXT("OptimizationMesh");
	Data->NumGroups = 2;
	struct FEdge { uint32 A, B; TArray<uint32> Opposite; };
	TMap<uint64, FEdge> Edges;
	for (uint32 Group = 0; Group < 2; ++Group)
	{
		const uint32 Base = Data->Particles.Num();
		for (int32 Y = 0; Y < Side; ++Y) for (int32 X = 0; X < Side; ++X)
		{
			const uint32 P = Data->Particles.Num();
			Data->RestPositions.Emplace(Group * 100.f + X * 0.5f, 0, -Y * 0.5f);
			const float Mask = Y == 0 ? 0.f : Y == 1 ? 0.5f : 1.f;
			uint32 Bits; FMemory::Memcpy(&Bits, &Mask, sizeof(Bits));
			Data->Particles.Add({ P, Group, Bits, Bits });
			Data->RenderToParticle.Add(P);
			Data->Tethers.Emplace(-1, 0);
		}
		auto Face = [&](uint32 A, uint32 B, uint32 C)
		{
			Data->Faces.Add({ A, B, C, Group + 1 });
			Data->FaceEdges.Add(0);
			const uint32 V[] = { A, B, C };
			for (int32 K = 0; K < 3; ++K)
			{
				const uint32 Low = FMath::Min(V[K], V[(K + 1) % 3]), High = FMath::Max(V[K], V[(K + 1) % 3]);
				FEdge& E = Edges.FindOrAdd((uint64(Low) << 32) | High);
				E.A = Low; E.B = High; E.Opposite.Add(V[(K + 2) % 3]);
			}
		};
		for (int32 Y = 0; Y + 1 < Side; ++Y) for (int32 X = 0; X + 1 < Side; ++X)
		{
			const uint32 A = Base + Y * Side + X;
			Face(A, A + 1, A + Side); Face(A + 1, A + Side + 1, A + Side);
		}
	}
	TArray<uint64> Keys; Edges.GetKeys(Keys); Keys.Sort();
	TArray<FChiffonGPUConstraint> Distances, Bends;
	for (uint64 Key : Keys)
	{
		const FEdge& E = Edges[Key];
		Distances.Add({ { E.A, E.B, 0, 0 }, FVector4f(FVector3f::Distance(Data->RestPositions[E.A], Data->RestPositions[E.B]), 0, 0, 0) });
		if (E.Opposite.Num() == 2) Bends.Add({ { E.A, E.B, E.Opposite[0], E.Opposite[1] }, FVector4f(0, 1, 0, 0) });
	}
	auto Color = [&](const TArray<FChiffonGPUConstraint>& Constraints, int32 Corners)
	{
		TArray<TSet<int32>> Used; Used.SetNum(Data->Particles.Num());
		TArray<TArray<FChiffonGPUConstraint>> Colors;
		for (const auto& C : Constraints)
		{
			const uint32 V[] = { C.Indices.X, C.Indices.Y, C.Indices.Z, C.Indices.W };
			int32 ColorIndex = 0;
			for (;; ++ColorIndex)
			{
				bool bConflict = false;
				for (int32 K = 0; K < Corners; ++K) bConflict |= Used[V[K]].Contains(ColorIndex);
				if (!bConflict) break;
			}
			if (Colors.Num() <= ColorIndex) Colors.SetNum(ColorIndex + 1);
			Colors[ColorIndex].Add(C);
			for (int32 K = 0; K < Corners; ++K) Used[V[K]].Add(ColorIndex);
		}
		for (const auto& List : Colors)
		{
			Data->ColorRanges.Emplace(Data->Constraints.Num(), List.Num());
			Data->Constraints.Append(List);
		}
	};
	Color(Distances, 2); Data->NumDistanceColors = Data->ColorRanges.Num(); Color(Bends, 4);
	TArray<TArray<uint32>> Adjacency; Adjacency.SetNum(Data->Particles.Num());
	for (int32 C = 0; C < Data->Constraints.Num(); ++C)
	{
		const auto& Constraint = Data->Constraints[C];
		const uint32 V[] = { Constraint.Indices.X, Constraint.Indices.Y, Constraint.Indices.Z, Constraint.Indices.W };
		for (int32 K = 0; K < (Constraint.Rest.Y > 0 ? 4 : 2); ++K) Adjacency[V[K]].Add(C * 4 + K);
	}
	for (const auto& List : Adjacency)
	{
		Data->AdjacencyRanges.Add({ uint32(Data->Adjacency.Num()), uint32(List.Num()), 0, 0 });
		Data->Adjacency.Append(List);
	}
	// A UV seam duplicate checks that render scatter remains unchanged.
	Data->RenderToParticle.Add(Side + 1);
	return Data;
}

struct FOptimizationRun
{
	TArray<TArray<FVector4f>> Particles;
	TArray<TArray<FVector3f>> Render;
	TArray<double> Times;
	bool bOK = true;
};

enum class ELightweightTest { Standard, Lightweight, SwitchMode, SwitchReference };

FOptimizationRun RunOptimizationMesh(TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe> Data,
	int32 Mode, bool bColored, int32 Scenario, int32 Frames, bool bReadback, int32 Fuse = 0, bool bTethers = false, bool bPerturb = false,
	const TArray<FIntPoint>& SpringIterations = {}, ELightweightTest Lightweight = ELightweightTest::Standard,
	TFunction<void(int32, FChiffonFrame&, float&)> ConfigureFrame = {}, bool bOutputTangents = true) // Fuse: chiffon.FuseMask, 0 reference passes; bPerturb moves gravity and shape stiffness by one ulp
{
	TGuardConsoleVariable<int32> FusePasses(TEXT("chiffon.FusePasses"), Fuse != 0 ? 1 : 0, ECVF_SetByConsole);
	TGuardConsoleVariable<int32> FuseMask(TEXT("chiffon.FuseMask"), Fuse != 0 ? Fuse : 15, ECVF_SetByConsole);
	TGuardConsoleVariable<int32> Early(TEXT("chiffon.EarlyStiffness"), Mode == 4 ? -1 : (Mode >> 1) & 1, ECVF_SetByConsole);
	TGuardConsoleVariable<int32> Solver(TEXT("chiffon.SolverMode"), bColored ? 1 : 0, ECVF_SetByConsole);
	TGuardConsoleVariable<int32> Tethers(TEXT("chiffon.Tethers"), -1, ECVF_SetByConsole);
	TGuardConsoleVariable<int32> Simulate(TEXT("chiffon.Simulate"), 1, ECVF_SetByConsole);
	TGuardConsoleVariable<int32> Collision(TEXT("chiffon.Collision"), -1, ECVF_SetByConsole);
	FOptimizationRun Result;
	ENQUEUE_RENDER_COMMAND(ChiffonOptimizationTest)([&](FRHICommandListImmediate& RHICmdList)
	{
		FChiffonFrame Frame;
		Frame.SpringIterations = SpringIterations;
		Frame.Iterations = 4; Frame.bColored = bColored; Frame.SolverGroups = { FVector4f(0, 0, -980, 0.05f), FVector4f(0.9f, 0.2f, 30, 4),
		FVector4f(0, 0, -980, 0.05f), FVector4f(0.7f, 0, 30, 2) };
		Frame.MotionGroups = { FVector4f(1, 0, 0, 1), FVector4f(1, 0, 1, 1) };
		Frame.ShapeStiffness = { 0.6f, 0.35f }; Frame.TetherSlack = { 0.05f, -1.f };
		Frame.Thickness = { 0.2f, 0.2f }; Frame.EdgeContacts = { 0, 0 };
		Frame.CollisionRules.Init(0, 8);
		Frame.Capsules = { FVector4f(2, 0, -3, 1), FVector4f(2, 0, -3, 0), FVector4f(102, 0, -3, 1), FVector4f(102, 0, -3, 0) };
		if (bPerturb) Frame.SolverGroups[0].Z = std::nextafter(Frame.SolverGroups[0].Z, 0.f);
		FChiffonSimulationState State;
		const uint32 Count = Data->Particles.Num(), RenderCount = Data->RenderToParticle.Num();
		TSharedPtr<FChiffonSimulationData, ESPMode::ThreadSafe> Tethered;
		if (bTethers)
		{
			// Group 0 hangs from the half-pinned second row: anchors move, so the read order of the anchor matters.
			Tethered = MakeShared<FChiffonSimulationData, ESPMode::ThreadSafe>(*Data);
			const int32 Side = FMath::RoundToInt(FMath::Sqrt(float(Count / 2)));
			for (int32 P = 2 * Side; P < Side * Side; ++P)
			{
				const int32 Anchor = Side + P % Side;
				const float Length = FVector3f::Distance(Data->RestPositions[P], Data->RestPositions[Anchor]);
				uint32 Bits; FMemory::Memcpy(&Bits, &Length, sizeof(Bits));
				Tethered->Tethers[P] = FIntPoint(Anchor, int32(Bits));
			}
			Data = Tethered;
		}
		auto Pool = RHICreateRenderQueryPool(RQT_AbsoluteTime, Frames * 2);
		TArray<FRHIPooledRenderQuery> Queries;
		TArray<TUniquePtr<FRHIGPUBufferReadback>> Readbacks, RenderReadbacks;
		for (int32 Tick = 0; Tick < Frames; ++Tick)
		{
			// Log one warmed-up dispatch count per benchmark run.
			if (!bReadback && Tick == 15)
				State.DispatchLogRequest = INDEX_NONE;
			const bool bSwitchInterval = Tick >= Frames / 3 && Tick < 2 * Frames / 3;
			// Lightweight Mode reaches the solver as its overrides: here, bend constraints off.
			Frame.bBendConstraints = !(Lightweight == ELightweightTest::Lightweight ||
				(Lightweight == ELightweightTest::SwitchMode && bSwitchInterval));
			if (Lightweight == ELightweightTest::SwitchMode || Lightweight == ELightweightTest::SwitchReference)
			{
				// The explicit reference disables exactly the constraints skipped by the profile.
				Frame.SolverGroups[1].Y = Lightweight == ELightweightTest::SwitchReference && bSwitchInterval ? 0.f : 0.2f;
				Frame.bTriangleCollision = bSwitchInterval;
				Frame.CollisionRules[1] = Frame.bTriangleCollision;
			}
			if (Scenario == 1) { Frame.SolverGroups[1].Y = 0; Frame.SolverGroups[3].Y = 0; }
			if (Scenario == 2)
			{
				// Live settings toggle both zero stiffness and kinematic endpoints without a reset.
				Frame.SolverGroups[1].X = Tick % 24 < 12 ? 0 : 0.9f;
				Frame.SolverGroups[1].Y = Tick % 20 < 10 ? 0 : 0.2f;
				Frame.SolverGroups[3].Y = Tick % 18 < 9 ? 0.3f : 0;
				Frame.ShapeStiffness[0] = Tick < 12 ? 0 : Tick < 24 ? 1 : 0.6f;
				Frame.ShapeStiffness[1] = Tick >= 36 && Tick < 48 ? 1 : 0.35f;
				Frame.SolverGroups[1].W = Tick < 30 ? 1 : 4;
			}
			TArray<FVector4f> Skin;
			for (int32 V = 0; V < int32(RenderCount); ++V)
			{
				const uint32 P = Data->RenderToParticle[V];
				FVector3f X = Data->RestPositions[P];
				X.Y = 2.f * FMath::Sin(Tick * 0.11f) + 0.4f * FMath::Sin(X.Z * 0.3f + Tick * 0.17f);
				X.X += FMath::Sin(Tick * 0.13f);
				Skin.Emplace(X, 1);
			}
			FRDGBuilder GraphBuilder(RHICmdList);
			auto* Targets = CreateStructuredBuffer(GraphBuilder, TEXT("Optimization.Skin"), sizeof(FVector4f), Skin.Num(), Skin.GetData(), Skin.Num() * sizeof(FVector4f));
			auto* Output = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(4, RenderCount * 3), TEXT("Optimization.Output"));
			GraphBuilder.ConvertToExternalBuffer(Output);
			auto* Tangents = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(8, RenderCount * 2), TEXT("Optimization.Tangents"));
			Queries.Add(Pool->AllocateQuery()); Queries.Add(Pool->AllocateQuery());
			FRHIRenderQuery* Begin = Queries[2 * Tick].GetQuery(); FRHIRenderQuery* End = Queries[2 * Tick + 1].GetQuery();
			GraphBuilder.AddPass(RDG_EVENT_NAME("Optimization.Begin"), ERDGPassFlags::None, [Begin](FRHICommandList& Cmd) { Cmd.EndRenderQuery(Begin); });
			State.LastFrame = MAX_uint64;
			float Dt = Scenario == 2 && Tick % 8 < 2 ? 1.f / 120.f : Scenario == 2 && Tick % 8 == 2 ? 1.f / 30.f : 1.f / 60.f;
			Frame.SkinPositionRanges.Reset();
			for (float Shape : Frame.ShapeStiffness) Frame.SkinPositionRanges.Emplace(Shape, Shape);
			const TArray<float> Shapes = Frame.ShapeStiffness;
			if (bPerturb) for (float& Shape : Frame.ShapeStiffness) if (Shape > 0 && Shape < 1) Shape = std::nextafter(Shape, 1.f);
			if (ConfigureFrame) ConfigureFrame(Tick, Frame, Dt);
			AddChiffonSimulationPasses(GraphBuilder, ERHIFeatureLevel::SM6, State, Data, Targets, Output, bOutputTangents ? Tangents : nullptr, nullptr, Dt, Tick == 0, Frame);
			Frame.ShapeStiffness = Shapes;
			GraphBuilder.AddPass(RDG_EVENT_NAME("Optimization.End"), ERDGPassFlags::None, [End](FRHICommandList& Cmd) { Cmd.EndRenderQuery(End); });
			if (bReadback)
			{
				auto Readback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Optimization.Particles"));
				AddEnqueueCopyPass(GraphBuilder, Readback.Get(), GraphBuilder.RegisterExternalBuffer(State.Positions), Count * sizeof(FVector4f));
				Readbacks.Add(MoveTemp(Readback));
				auto RenderReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Optimization.Render"));
				AddEnqueueCopyPass(GraphBuilder, RenderReadback.Get(), Output, RenderCount * 3 * sizeof(float));
				RenderReadbacks.Add(MoveTemp(RenderReadback));
			}
			GraphBuilder.Execute();
		}
		RHICmdList.SubmitAndBlockUntilGPUIdle();
		for (int32 Tick = 0; Tick < Frames; ++Tick)
		{
			uint64 Begin = 0, End = 0;
			Result.bOK &= RHIGetRenderQueryResult(Queries[2 * Tick].GetQuery(), Begin, true) && RHIGetRenderQueryResult(Queries[2 * Tick + 1].GetQuery(), End, true) && End >= Begin;
			if (!Result.bOK) break;
			Result.Times.Add(double(End - Begin) / 1000.0);
			if (bReadback)
			{
				if (!Readbacks[Tick]->IsReady() || !RenderReadbacks[Tick]->IsReady()) { Result.bOK = false; break; }
				const auto* P = static_cast<const FVector4f*>(Readbacks[Tick]->Lock(Count * sizeof(FVector4f)));
				Result.Particles.AddDefaulted_GetRef().Append(P, Count); Readbacks[Tick]->Unlock();
				const auto* R = static_cast<const float*>(RenderReadbacks[Tick]->Lock(RenderCount * 3 * sizeof(float)));
				auto& Render = Result.Render.AddDefaulted_GetRef();
				for (uint32 V = 0; V < RenderCount; ++V) Render.Emplace(R[3 * V], R[3 * V + 1], R[3 * V + 2]);
				RenderReadbacks[Tick]->Unlock();
			}
		}
	});
	FlushRenderingCommands();
	return Result;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonStepClockTest, "Chiffon.Solver.AdaptiveStepClock", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonStepClockTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("Default update limit"), GetDefault<UChiffonDeformer>()->MaxUpdatesPerFrame, 1);
	FChiffonFrameUpdateBudget LegacyBudget;
	FChiffonStepClock LegacyClock;
	TestEqual(TEXT("Old limit of eight grants four updates"), LegacyBudget.Advance(LegacyClock, .25f, 8).Count, 4);
	TestEqual(TEXT("Old limit cannot grant more work in the same frame"), LegacyBudget.Advance(LegacyClock, .25f, 8).Count, 0);
	for (int32 Rate : {30, 55, 60, 90, 120})
	{
		FChiffonStepClock Clock;
		int32 Updates = 0;
		double Simulated = 0;
		for (int32 Frame = 0; Frame < Rate * 4; ++Frame)
		{
			const auto Plan = Clock.Advance(1.f / Rate, Rate == 30 ? 2 : 1);
			Updates += Plan.Count;
			Simulated += Plan.Step * Plan.Count;
			TestTrue(TEXT("Update budget"), Plan.Count <= (Rate == 30 ? 2 : 1));
			TestTrue(TEXT("Safe dt"), Plan.Step > 0 && Plan.Step <= .020001f);
		}
		TestEqual(TEXT("Updates over four seconds"), Updates, (Rate == 55 ? 55 : 60) * 4);
		TestTrue(TEXT("Elapsed time conserved"), FMath::Abs(Simulated + Clock.Remainder - 4.) < 1.e-5);
	}

	FChiffonStepClock Clock;
	for (int32 I = 0; I < 32; ++I)
	{
		const auto Plan = Clock.Advance(I % 2 ? .01683f : .01650f, 1);
		TestEqual(TEXT("Jitter uses the nominal tick"), Plan.Step, 1.f / 60);
	}
	FChiffonStepClock Transition;
	Transition.Advance(1.f / 120, 2);
	const auto Slower = Transition.Advance(1.f / 55, 2);
	TestEqual(TEXT("Partial fast frame does not force a second tick at 55 FPS"), Slower.Count, 1);
	TestTrue(TEXT("Transition retains unconsumed time"), Slower.Remainder > 0.0);
	FChiffonFrameUpdateBudget SharedBudget;
	FChiffonStepClock EarlyClock, ReplacementClock;
	TestEqual(TEXT("Early pose spends one update"), SharedBudget.Advance(EarlyClock, 1.f / 60, 2).Count, 1);
	TestEqual(TEXT("Replacement pose gets the remaining update"), SharedBudget.Advance(ReplacementClock, 1.f / 30, 2).Count, 1);
	TestEqual(TEXT("Repeated work cannot exceed the same frame budget"), SharedBudget.Advance(ReplacementClock, 1.f / 60, 2).Count, 0);
	const auto Hitch = Clock.Advance(.25f, 1);
	TestEqual(TEXT("Hitch respects one update"), Hitch.Count, 1);
	TestEqual(TEXT("Hitch clamps dt"), Hitch.Step, .020f);
	TestEqual(TEXT("Current pose reached"), Hitch.PoseFraction(1), 1.f);
	TestEqual(TEXT("No extra update without elapsed time"), Clock.Advance(0, 1).Count, 0);
	const auto Next = Clock.Advance(1.f / 60, 1);
	TestEqual(TEXT("No backlog after the hitch"), Next.Step, 1.f / 60);
	TestTrue(TEXT("Verlet velocity adapts to the new dt"), FMath::IsNearlyEqual(Next.FirstVelocityScale, Next.Step / Hitch.Step));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSpringIterationsTest, "Chiffon.Solver.SpringIterations", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonSpringIterationsTest::RunTest(const FString& Parameters)
{
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6)) { AddError(TEXT("Requires an SM6 GPU.")); return false; }
	const auto Data = MakeOptimizationMesh(5);
	constexpr int32 Frames = 12;
	for (bool bColored : { false, true })
	{
		for (int32 Fuse : { 0, 1 })
		{
			auto Run = [&](FIntPoint FirstCard)
			{
				return RunOptimizationMesh(Data, 0, bColored, 0, Frames, true, Fuse, false, false, { FirstCard, FIntPoint(1, 1) });
			};
			const auto Reference = Run(FIntPoint(1, 1));
			if (!TestTrue(TEXT("Reference budget readback"), Reference.bOK && Reference.Particles.Num() == Frames)) return false;
			for (FIntPoint Counts : { FIntPoint(8, 1), FIntPoint(1, 8) })
			{
				const auto Changed = Run(Counts);
				if (!TestTrue(TEXT("Separate budget readback"), Changed.bOK && Changed.Particles.Num() == Frames)) return false;
				float MaxChange[2] = {};
				for (int32 Tick = 0; Tick < Frames; ++Tick)
					for (int32 P = 0; P < Data->Particles.Num(); ++P)
					{
						const uint32 Group = Data->Particles[P].Y;
						const float Delta = FVector3f(Changed.Particles[Tick][P] - Reference.Particles[Tick][P]).Size();
						MaxChange[Group] = FMath::Max(MaxChange[Group], Delta);
					}
				TestTrue(TEXT("Increasing either spring budget changes the selected card"), MaxChange[0] > 1.e-5f);
				TestTrue(TEXT("The other card keeps its own budget"), MaxChange[1] < 1.e-5f);
			}
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSolverOptimizationTest, "Chiffon.Solver.OptimizationEquivalence", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonSolverOptimizationTest::RunTest(const FString& Parameters)
{
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6)) { AddError(TEXT("Requires an SM6 GPU.")); return false; }
	const auto Data = MakeOptimizationMesh(9);
	for (bool bColored : { false, true }) for (int32 Scenario : { 0, 1, 2 })
	{
		const auto Reference = RunOptimizationMesh(Data, 0, bColored, Scenario, 72, true);
		if (!TestTrue(TEXT("Reference readback completes"), Reference.bOK && Reference.Particles.Num() == 72)) return false;
		for (int32 Mode : { 2, 4 })
		{
			const auto Optimized = RunOptimizationMesh(Data, Mode, bColored, Scenario, 72, true);
			if (!TestTrue(TEXT("Optimized readback completes"), Optimized.bOK && Optimized.Particles.Num() == 72)) return false;
			float MaxParticle = 0, MaxRender = 0, MaxSeam = 0;
			for (int32 T = 0; T < 72; ++T)
			{
				for (int32 P = 0; P < Data->Particles.Num(); ++P)
				{
					const auto& A = Reference.Particles[T][P]; const auto& B = Optimized.Particles[T][P];
					if (!TestTrue(TEXT("Finite particles"), !A.ContainsNaN() && !B.ContainsNaN())) return false;
					MaxParticle = FMath::Max(MaxParticle, FVector3f(A - B).Size());
				}
				for (int32 V = 0; V < Data->RenderToParticle.Num(); ++V)
				{
					const auto& A = Reference.Render[T][V]; const auto& B = Optimized.Render[T][V];
					if (!TestTrue(TEXT("Finite render output"), !A.ContainsNaN() && !B.ContainsNaN())) return false;
					MaxRender = FMath::Max(MaxRender, FVector3f(A - B).Size());
				}
				MaxSeam = FMath::Max(MaxSeam, FVector3f::Distance(Optimized.Render[T].Last(), Optimized.Render[T][10]));
			}
			AddInfo(FString::Printf(TEXT("Optimization colored=%d scenario=%d mode=%d particleCm=%.9f renderCm=%.9f seamCm=%.9f"), bColored, Scenario, Mode, MaxParticle, MaxRender, MaxSeam));
			TestTrue(TEXT("Particle and render motion agree within 0.01 mm"), MaxParticle < 0.001f && MaxRender < 0.001f);
			TestTrue(TEXT("Welded seam remains exact"), MaxSeam == 0);
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonColoredJacobiAuxTest, "Chiffon.Solver.ColoredJacobiAux", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonColoredJacobiAuxTest::RunTest(const FString& Parameters)
{
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6)) { AddError(TEXT("Requires an SM6 GPU.")); return false; }
	const auto Data = MakeOptimizationMesh(9);
	constexpr int32 Frames = 72;
	const int32 Distances = Data->NumDistanceConstraints();
	struct FStretch { float Mean = 0, Max = 0; };
	// Edge stretch over the last third: the colored stretch limit against the Jacobi gather passes.
	auto Run = [&](bool bColored, int32 Aux, FOptimizationRun& Out)
	{
		TGuardConsoleVariable<int32> JacobiAux(TEXT("chiffon.ColoredJacobiAux"), Aux, ECVF_SetByConsole);
		Out = RunOptimizationMesh(Data, 0, bColored, 0, Frames, true);
		FStretch Result;
		int32 Samples = 0;
		for (int32 T = 2 * Frames / 3; T < Out.Particles.Num(); ++T)
			for (int32 C = 0; C < Distances; ++C)
			{
				const auto& Constraint = Data->Constraints[C];
				const float Length = FVector3f::Distance(FVector3f(Out.Particles[T][Constraint.Indices.X]), FVector3f(Out.Particles[T][Constraint.Indices.Y]));
				const float Stretch = FMath::Max(0.f, Length / Constraint.Rest.X - 1.f);
				Result.Mean += Stretch; Result.Max = FMath::Max(Result.Max, Stretch); ++Samples;
			}
		Result.Mean /= FMath::Max(1, Samples);
		return Result;
	};
	// 1: the stretch limit as Jacobi does (the default); 3: also the shape springs.
	FOptimizationRun Jacobi, Colored, Aux, Both;
	const FStretch JacobiStretch = Run(false, 0, Jacobi), ColoredStretch = Run(true, 0, Colored), AuxStretch = Run(true, 1, Aux), BothStretch = Run(true, 3, Both);
	if (!TestTrue(TEXT("Readbacks complete"), Jacobi.bOK && Colored.bOK && Aux.bOK && Both.bOK && Aux.Particles.Num() == Frames && Colored.Particles.Num() == Frames)) return false;
	float Change = 0;
	for (int32 T = 0; T < Frames; ++T)
		for (int32 P = 0; P < Data->Particles.Num(); ++P)
		{
			if (!TestTrue(TEXT("Finite particles"), !Aux.Particles[T][P].ContainsNaN())) return false;
			Change = FMath::Max(Change, FVector3f(Aux.Particles[T][P] - Colored.Particles[T][P]).Size());
		}
	AddInfo(FString::Printf(TEXT("Stretch mean/max %%: jacobi=%.4f/%.4f colored=%.4f/%.4f jacobiStretch=%.4f/%.4f jacobiStretchAndShape=%.4f/%.4f change=%.6f cm"),
		JacobiStretch.Mean * 100, JacobiStretch.Max * 100, ColoredStretch.Mean * 100, ColoredStretch.Max * 100, AuxStretch.Mean * 100, AuxStretch.Max * 100,
		BothStretch.Mean * 100, BothStretch.Max * 100, Change));
	TestTrue(TEXT("The switch takes the other passes"), Change > 1.e-5f);
	TestTrue(TEXT("Stretch stays within the Jacobi solver's"), AuxStretch.Max <= JacobiStretch.Max * 1.1f + 1.e-4f);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonLightweightSelfCollisionTest, "Chiffon.Solver.LightweightSelfCollision", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonLightweightSelfCollisionTest::RunTest(const FString& Parameters)
{
	auto* Mesh = NewObject<USkeletalMeshComponent>();
	auto* Owner = NewObject<UChiffonDeformer>();
	auto* Hair = NewObject<UChiffonSetting>(Owner);
	auto* Jacket = NewObject<UChiffonSetting>(Owner);
	Owner->Settings = { Hair, Jacket };
	Owner->bAllowUnsimulatedMeshCollision = true;
	for (UChiffonSetting* Card : Owner->Settings)
	{
		Card->bSelfCollision = Card->bCollideWithBodySections = true;
		Card->bContinuousCollisionDetection = Card->bEdgeCollision = true;
		Card->bEdgeContactsBordersOnly = false;
	}
	Hair->CollisionGroups.Add(1);
	Jacket->CollisionGroups.Add(0);
	Owner->bLightweightMode = true;
	FChiffonFrameBindings Bindings;
	const FChiffonFrame Targets = Bindings.Capture(*Mesh, *Owner);
	TestTrue(TEXT("Lightweight Mode keeps unsimulated parts and Collide With Groups, but no self collision without the opt-in"),
		Targets.CollisionRules == TArray<uint32>({1,0,1,0, 1,1,0,0}));
	TestTrue(TEXT("Lightweight targets use discrete contacts"), Targets.EdgeContacts == TArray<uint32>({0,0}) && Targets.ContinuousContacts == Targets.EdgeContacts);
	// Self collision alone, without the other targets.
	Owner->bAllowUnsimulatedMeshCollision = false;
	Hair->CollisionGroups.Empty();
	Jacket->CollisionGroups.Empty();
	TestFalse(TEXT("No mesh passes without an opt-in"), Bindings.Capture(*Mesh, *Owner).bTriangleCollision);
	Jacket->bSelfCollisionInLightweightMode = true;
	const FChiffonFrame Light = Bindings.Capture(*Mesh, *Owner);
	TestTrue(TEXT("One opt-in enables shared mesh passes"), Light.bTriangleCollision);
	TestTrue(TEXT("Only jacket sees itself"), Light.CollisionRules == TArray<uint32>({0,0,0,0, 0,0,1,0}));
	TestTrue(TEXT("No lightweight card runs edge contacts or CCD, including the opted-in jacket"), Light.EdgeContacts == TArray<uint32>({0,0}) && Light.ContinuousContacts == Light.EdgeContacts);
	TestFalse(TEXT("Lightweight Mode turns bend constraints off even when the deformer keeps them"), Light.bBendConstraints);
	Jacket->bSelfCollision = false;
	TestFalse(TEXT("Self Collision must also be enabled"), Bindings.Capture(*Mesh, *Owner).bTriangleCollision);
	Jacket->bSelfCollision = true;
	Jacket->Mode = EChiffonCardMode::Follow;
	TestFalse(TEXT("Follower cannot request mesh passes"), Bindings.Capture(*Mesh, *Owner).bTriangleCollision);
	Jacket->Mode = EChiffonCardMode::Simulate;
	Owner->bAllowUnsimulatedMeshCollision = true;
	Hair->CollisionGroups.Add(1);
	Jacket->CollisionGroups.Add(0);
	Owner->bLightweightMode = false;
	const FChiffonFrame Standard = Bindings.Capture(*Mesh, *Owner);
	TestTrue(TEXT("Standard mode restores per-card edge contacts and CCD"), Standard.EdgeContacts == TArray<uint32>({1,1}) && Standard.ContinuousContacts == Standard.EdgeContacts);
	TestTrue(TEXT("Standard mode restores body and other-card rules"), Standard.CollisionRules == TArray<uint32>({1,1,1,0, 1,1,1,0}));
	TestTrue(TEXT("Standard mode solves bend constraints by default"), Standard.bBendConstraints);
	Owner->bUseBendConstraints = false;
	TestFalse(TEXT("The deformer switch turns bend constraints off in standard mode"), Bindings.Capture(*Mesh, *Owner).bBendConstraints);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCpuParallelTest, "Chiffon.Solver.CpuLightweightParallel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FChiffonCpuParallelTest::RunTest(const FString& Parameters)
{
	const bool bBenchmark = FParse::Param(FCommandLine::Get(), TEXT("ChiffonCpuBenchmark"));
	for (int32 Side : {16, 70})
	{
		const auto Data = MakeOptimizationMesh(Side);
		FChiffonCpuSkinData Skin;
		Skin.Positions = Data->RestPositions;
		Skin.Positions.Add(Data->RestPositions[Side + 1]); // The render seam duplicate.
		for (int32 V = 0; V < Skin.Positions.Num(); ++V)
		{
			Skin.Ranges.Emplace(V, 1);
			Skin.Influences.Add(65535);
		}

		FChiffonFrame Pose;
		Pose.bBendConstraints = false;
		Pose.Iterations = 3;
		Pose.MaxStretchIterations = 1;
		Pose.BoneRows = {FVector4f(1,0,0,0), FVector4f(0,1,0,0), FVector4f(0,0,1,0)};
		Pose.SolverGroups = {FVector4f(0,0,-980,.05f), FVector4f(.9f,0,30,2),
			FVector4f(0,0,-980,.05f), FVector4f(.7f,0,30,1)};
		Pose.MotionGroups = {FVector4f(1,0,0,1), FVector4f(1,0,1,1)};
		Pose.Capsules = {FVector4f(2,0,-3,1), FVector4f(2,0,-4,0), FVector4f(102,0,-3,1), FVector4f(102,0,-4,0)};
		Pose.ShapeStiffness = {.6f, .35f};
		Pose.SkinPositionRanges = {FVector2f(.5f,.1f), FVector2f(.3f,.05f)};
		Pose.TetherSlack = {.05f, -1.f};
		// Check both immovable anchors and the serial dependency on a partially pinned anchor.
		for (int32 I = 2 * Side; I < Side * Side; ++I)
			Data->Tethers[I] = FIntPoint(I % Side, FMath::AsUInt(.5f * (I / Side)));

		auto Step = [&](int32 Index, const FChiffonCpuResult* Previous, bool bParallel)
		{
			Pose.BoneRows[1].W = 2.f * FMath::Sin(Index * .12f);
			return SolveChiffonCpu(*Data, Skin, {}, Pose, 1.f / 60.f, Previous, true, true, bParallel);
		};
		TSharedPtr<const FChiffonCpuResult> Serial, Parallel;
		for (int32 I = 0; I < 12; ++I)
		{
			if (I == 6) Data->Tethers[2 * Side].X = Side;
			Serial = Step(I, Serial.Get(), false);
			Parallel = Step(I, Parallel.Get(), true);
			if (!TestTrue(TEXT("Finite results from both solvers"), Serial && Parallel)) return false;
			if (!TestTrue(TEXT("Identical particle state and render offsets after every pose"),
				Serial->Positions == Parallel->Positions && Serial->Previous == Parallel->Previous &&
				Serial->ParticleOffsets == Parallel->ParticleOffsets && Serial->Targets == Parallel->Targets)) return false;
		}
		TestTrue(TEXT("The cloth moved relative to its targets"), Serial->Positions != Serial->FrameTargets);
		if (!bBenchmark) continue;
		Data->Tethers[2 * Side].X = 0;
		const int32 Samples = Side == 16 ? 240 : 64;
		TArray<double> Times[2];
		double ProcessMs[2] = {};
		// Alternate block order. Every block starts at the same pose and history.
		for (int32 Mode : {0, 1, 1, 0, 0, 1, 1, 0})
		{
			TSharedPtr<const FChiffonCpuResult> History;
			for (int32 I = 0; I < 12; ++I) History = Step(I, History.Get(), Mode != 0);
#if PLATFORM_WINDOWS
			FPlatformTime::UpdateCPUTime(0);
#endif
			auto Job = UE::Tasks::Launch(UE_SOURCE_LOCATION, [&]()
			{
				for (int32 I = 0; I < Samples; ++I)
				{
					const uint64 Start = FPlatformTime::Cycles64();
					History = Step(I + 12, History.Get(), Mode != 0);
					Times[Mode].Add(FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - Start));
				}
			});
			Job.Wait();
#if PLATFORM_WINDOWS
			FPlatformTime::UpdateCPUTime(0);
			ProcessMs[Mode] += 1000. * FPlatformTime::GetLastIntervalCPUTimeInSeconds();
#endif
			if (!TestTrue(TEXT("Benchmark produced cloth output"), History.IsValid())) return false;
		}
		for (int32 Mode : {0, 1})
		{
			auto& T = Times[Mode];
			T.Sort();
			AddInfo(FString::Printf(TEXT("CPU lightweight particles=%d parallel=%d frames=%d median=%.4f ms p95=%.4f ms processCPU=%.4f ms/frame"),
				Data->Particles.Num(), Mode, T.Num(), T[T.Num()/2], T[FMath::CeilToInt(.95 * T.Num()) - 1], ProcessMs[Mode] / T.Num()));
		}
	}
	return !HasAnyErrors();
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCpuPreviewGrabTest, "Chiffon.Preview.CpuGrab",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonCpuPreviewGrabTest::RunTest(const FString& Parameters)
{
	const auto Data = MakeOptimizationMesh(3);
	FChiffonCpuSkinData Skin;
	Skin.Positions = Data->RestPositions;
	Skin.Positions.Add(Data->RestPositions[4]); // Render seam duplicate.
	for (int32 V = 0; V < Skin.Positions.Num(); ++V)
	{
		Skin.Ranges.Emplace(V, 1);
		Skin.Influences.Add(65535);
	}
	FChiffonFrame Frame;
	Frame.bBendConstraints = false;
	Frame.BoneRows = {FVector4f(1,0,0,0), FVector4f(0,1,0,0), FVector4f(0,0,1,0)};
	Frame.SolverGroups = {FVector4f(0,0,0,0), FVector4f(1,0,4,2),
		FVector4f(0,0,0,0), FVector4f(0,0,0,1)};
	Frame.MotionGroups.Init(FVector4f(0,0,0,0), 2);
	Frame.ShapeStiffness.Init(0.f, 2);
	Frame.TetherSlack.Init(-1.f, 2);
	TSharedPtr<const FChiffonCpuResult> History;
	auto Step = [&](float Dt)
	{
		History = SolveChiffonCpu(*Data, Skin, {}, Frame, Dt, History.Get(), true, false, false);
		return TestTrue(TEXT("Valid CPU result"), History.IsValid());
	};
	constexpr float Dt = 1.f / 60.f;
	constexpr int32 Tip = 7;
	if (!Step(Dt)) return false;
	Frame.PreviewGrabParticle = Tip;
	Frame.PreviewGrabTarget = Skin.Positions[Tip] + FVector3f(0,3,0);
	const auto BeforeGrab = History;
	// Isolate the radial pull from the distance solver for this measurement.
	const int32 OriginalIterations = Frame.Iterations;
	Frame.Iterations = 0;
	auto Neighbors = MakeShared<TArray<FChiffonPreviewGrabPoint>>();
	Neighbors->Add({Skin.Positions[Tip-1] - Skin.Positions[Tip], Tip-1, 0.8f});
	Neighbors->Add({Skin.Positions[1] - Skin.Positions[Tip], 1, 1.f});
	Frame.PreviewGrabNeighbors = Neighbors;
	if (!Step(Dt)) return false;
	// Two substeps, each closing 80% of the remaining 3 cm gap.
	TestTrue(TEXT("A free neighbor follows the weighted grip"),
		FMath::IsNearlyEqual(History->Positions[Tip-1].Y, 3.f * (1.f - .2f * .2f), .001f));
	TestTrue(TEXT("Wide grab respects pinned neighbors"), History->Positions[1].Equals(Skin.Positions[1]));
	Frame.PreviewGrabNeighbors.Reset();
	History = BeforeGrab;
	Frame.Iterations = OriginalIterations;
	if (!Step(Dt)) return false;
	TestTrue(TEXT("The point stays under the cursor"), History->Positions[Tip].Equals(Frame.PreviewGrabTarget));
	TestTrue(TEXT("The connected free neighbor responds while held"), History->Positions[Tip-1].Y > 0.f);
	TestTrue(TEXT("A pinned vertex stays in place"), History->Positions[1].Equals(Skin.Positions[1]));
	const FVector3f Neighbor = History->Positions[Tip-1];
	if (!Step(Dt)) return false;
	TestFalse(TEXT("Simulation continues while the cursor is still"), History->Positions[Tip-1].Equals(Neighbor));
	Frame.PreviewGrabTarget.Y = 20.f;
	if (!Step(Dt * .25f)) return false;
	TestEqual(TEXT("Zero-tick frames publish the new grab within the pin radius"), History->ParticleOffsets[Tip].Y, 4.f);
	TestTrue(TEXT("A held point has no artificial release velocity"), History->Previous[Tip] == History->Positions[Tip]);
	Frame.PreviewGrabParticle = INDEX_NONE;
	if (!Step(Dt)) return false;
	TestTrue(TEXT("After release the constraints move the tip again"), History->Positions[Tip].Y < 4.f);
	for (const int32 Immovable : {1, Tip + 9})
	{
		Frame.PreviewGrabParticle = Immovable; // Pinned in the first group, disabled in the second.
		if (!Step(Dt)) return false;
		TestTrue(TEXT("A fixed particle cannot be grabbed"), History->Positions[Immovable].Equals(Skin.Positions[Immovable]));
	}
	return !HasAnyErrors();
}
#endif

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonLightweightModeTest, "Chiffon.Solver.LightweightMode", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonLightweightModeTest::RunTest(const FString& Parameters)
{
	const auto* Defaults = GetDefault<UChiffonDeformer>();
	TestTrue(TEXT("Lightweight mode by default"), Defaults->bLightweightMode);
	TestFalse(TEXT("Self collision in lightweight mode requires a card opt-in"), GetDefault<UChiffonSetting>()->bSelfCollisionInLightweightMode);
	TestTrue(TEXT("New cards limit stretch"), GetDefault<UChiffonSetting>()->bUseTethers);
	TestEqual(TEXT("Default stretch allowance"), GetDefault<UChiffonSetting>()->MaxStretch, 0.f);
	TestTrue(TEXT("Default stretch correction is active"), Defaults->bCoarseToFineStretch && Defaults->MaxStretchIterations > 0);
	const auto Data = MakeOptimizationMesh(9);
	for (bool bColored : {false, true}) for (int32 Fuse : {0, 15})
	{
		const auto Reference = RunOptimizationMesh(Data, 4, bColored, 0, 36, true, Fuse, true, false, {}, ELightweightTest::SwitchReference);
		const auto Actual = RunOptimizationMesh(Data, 4, bColored, 0, 36, true, Fuse, true, false, {}, ELightweightTest::SwitchMode);
		if (!TestTrue(TEXT("GPU readbacks complete"), Reference.bOK && Actual.bOK && Actual.Render.Num() == 36 && Reference.Render.Num() == 36)) return false;
		for (int32 Tick = 0; Tick < 36; ++Tick)
		{
			for (int32 V = 0; V < Data->RenderToParticle.Num(); ++V)
				if (!TestTrue(TEXT("Switching preserves motion and active constraints"), Actual.Render[Tick][V].Equals(Reference.Render[Tick][V], 0.001f))) return false;
		}
	}
	if (FParse::Param(FCommandLine::Get(), TEXT("ChiffonLightweightBenchmark")))
	{
		const auto Large = MakeOptimizationMesh(71);
		TArray<double> Times[2];
		for (int32 Mode : {0, 1, 1, 0})
		{
			const auto Run = RunOptimizationMesh(Large, 4, false, 0, 48, false, 15, true, false, {},
				Mode ? ELightweightTest::Lightweight : ELightweightTest::Standard);
			if (!TestTrue(TEXT("Benchmark completed"), Run.bOK && Run.Times.Num() == 48)) return false;
			Times[Mode].Append(Run.Times.GetData() + 16, 32);
		}
		for (int32 Mode = 0; Mode < 2; ++Mode)
		{
			Times[Mode].Sort();
			AddInfo(FString::Printf(TEXT("Lightweight=%d particles=%d GPU median=%.4f ms p95=%.4f ms samples=%d"), Mode,
				Large->Particles.Num(), Times[Mode][32], Times[Mode][60], Times[Mode].Num()));
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSolverOptimizationBenchmark, "Chiffon.Solver.OptimizationBenchmark", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonSolverOptimizationBenchmark::RunTest(const FString& Parameters)
{
	FString Path;
	if (!FParse::Value(FCommandLine::Get(), TEXT("ChiffonOptimizationCSV="), Path)) { AddInfo(TEXT("No benchmark output requested; skipped.")); return true; }
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6)) { AddError(TEXT("Requires an SM6 GPU.")); return false; }
	FString CSV(TEXT("side,particles,scenario,round,mode,frame,gpu_ms\n"));
	for (int32 Side : { 18, 71 })
	{
		const auto Data = MakeOptimizationMesh(Side);
		for (int32 Scenario : { 0, 1 })
		{
			TArray<double> Times[5];
			for (int32 Round = 0; Round < 4; ++Round) for (int32 Slot = 0; Slot < 3; ++Slot)
			{
				const int32 Mode = 2 * (Round % 2 ? 2 - Slot : Slot);
				const auto Run = RunOptimizationMesh(Data, Mode, false, Scenario, 48, false);
				if (!TestTrue(TEXT("Benchmark queries complete"), Run.bOK && Run.Times.Num() == 48)) return false;
				for (int32 T = 16; T < 48; ++T)
				{
					Times[Mode].Add(Run.Times[T]);
					CSV += FString::Printf(TEXT("%d,%d,%d,%d,%d,%d,%.6f\n"), Side, Data->Particles.Num(), Scenario, Round, Mode, T, Run.Times[T]);
				}
			}
			for (int32 Mode : { 0, 2, 4 })
			{
				Times[Mode].Sort();
				AddInfo(FString::Printf(TEXT("Optimization benchmark particles=%d scenario=%d mode=%d n=%d medianMs=%.6f p95Ms=%.6f"),
					Data->Particles.Num(), Scenario, Mode, Times[Mode].Num(), Times[Mode][Times[Mode].Num() / 2], Times[Mode][FMath::FloorToInt(Times[Mode].Num() * 0.95f)]));
			}
		}
	}
	return TestTrue(TEXT("Benchmark CSV saved"), FFileHelper::SaveStringToFile(CSV, *Path));
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonFusedPassesTest, "Chiffon.Solver.FusedPasses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonFusedPassesTest::RunTest(const FString& Parameters)
{
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6)) { AddError(TEXT("Requires an SM6 GPU.")); return false; }
	const auto Data = MakeOptimizationMesh(9);
	for (int32 Mask : { 1, 2, 18, 15 })
	{
		const auto Reference = RunOptimizationMesh(Data, 4, false, 0, 4, true, 0);
		const auto Partial = RunOptimizationMesh(Data, 4, false, 0, 4, true, Mask);
		float Diff[4] = { 0, 0, 0, 0 };
		int32 Worst = INDEX_NONE, Differing = 0;
		for (int32 T = 0; T < 4 && Reference.bOK && Partial.bOK; ++T) for (int32 P = 0; P < Data->Particles.Num(); ++P)
		{
			const float D = FVector3f(Reference.Particles[T][P] - Partial.Particles[T][P]).Size();
			if (T == 0 && D > 0) ++Differing;
			if (T == 0 && D > Diff[0]) Worst = P;
			Diff[T] = FMath::Max(Diff[T], D);
		}
		AddInfo(FString::Printf(TEXT("Fuse mask=%d frame0Cm=%.9f frame1Cm=%.9f frame2Cm=%.9f frame3Cm=%.9f frame0Differing=%d worst=%d"), Mask, Diff[0], Diff[1], Diff[2], Diff[3], Differing, Worst));
		if (Worst != INDEX_NONE)
		{
			const FVector4f& A = Reference.Particles[0][Worst]; const FVector4f& B = Partial.Particles[0][Worst];
			AddInfo(FString::Printf(TEXT("Fuse mask=%d worst reference=(%.7f %.7f %.7f %.3f) fused=(%.7f %.7f %.7f %.3f)"), Mask, A.X, A.Y, A.Z, A.W, B.X, B.Y, B.Z, B.W));
		}
	}
	for (bool bTethers : { false, true }) for (bool bColored : { false, true }) for (int32 Scenario : { 0, 1, 2 })
	{
		const auto Reference = RunOptimizationMesh(Data, 4, bColored, Scenario, 72, true, 0, bTethers);
		const auto Fused = RunOptimizationMesh(Data, 4, bColored, Scenario, 72, true, 15, bTethers);
		const auto Repeat = RunOptimizationMesh(Data, 4, bColored, Scenario, 72, true, 0, bTethers);
		const auto Perturbed = RunOptimizationMesh(Data, 4, bColored, Scenario, 72, true, 0, bTethers, true);
		if (!TestTrue(TEXT("Readbacks complete"), Reference.bOK && Fused.bOK && Repeat.bOK && Reference.Particles.Num() == 72 && Fused.Particles.Num() == 72 && Repeat.Particles.Num() == 72)) return false;
		float MaxParticle = 0, MaxRender = 0, MaxSeam = 0, MaxRepeat = 0, MaxPerturbed = 0;
		int32 FirstFused = INDEX_NONE, FirstRepeat = INDEX_NONE;
		float FrameDiff[3] = { 0, 0, 0 };
		for (int32 T = 0; T < 72; ++T)
		{
			for (int32 P = 0; P < Data->Particles.Num(); ++P)
			{
				const float Repeated = FVector3f(Reference.Particles[T][P] - Repeat.Particles[T][P]).Size();
				const float Merged = FVector3f(Reference.Particles[T][P] - Fused.Particles[T][P]).Size();
				MaxRepeat = FMath::Max(MaxRepeat, Repeated);
				MaxPerturbed = FMath::Max(MaxPerturbed, FVector3f(Reference.Particles[T][P] - Perturbed.Particles[T][P]).Size());
				if (Repeated > 0 && FirstRepeat == INDEX_NONE) FirstRepeat = T;
				if (Merged > 1.e-5f && FirstFused == INDEX_NONE) FirstFused = T;
				if (T < 3) FrameDiff[T] = FMath::Max(FrameDiff[T], Merged);
			}
			for (int32 P = 0; P < Data->Particles.Num(); ++P)
			{
				const auto& A = Reference.Particles[T][P]; const auto& B = Fused.Particles[T][P];
				if (!TestTrue(TEXT("Finite particles"), !A.ContainsNaN() && !B.ContainsNaN())) return false;
				MaxParticle = FMath::Max(MaxParticle, FVector3f(A - B).Size());
			}
			for (int32 V = 0; V < Data->RenderToParticle.Num(); ++V)
				MaxRender = FMath::Max(MaxRender, FVector3f(Reference.Render[T][V] - Fused.Render[T][V]).Size());
			MaxSeam = FMath::Max(MaxSeam, FVector3f::Distance(Fused.Render[T].Last(), Fused.Render[T][10]));
		}
		AddInfo(FString::Printf(TEXT("Fused passes tethers=%d colored=%d scenario=%d particleCm=%.9f renderCm=%.9f seamCm=%.9f firstFusedFrame=%d referenceRepeatCm=%.9f firstRepeatFrame=%d frame0Cm=%.9f frame1Cm=%.9f frame2Cm=%.9f oneUlpInputCm=%.9f"),
			bTethers, bColored, Scenario, MaxParticle, MaxRender, MaxSeam, FirstFused, MaxRepeat, FirstRepeat, FrameDiff[0], FrameDiff[1], FrameDiff[2], MaxPerturbed));
		// Bitwise equality is not expected: the pose spring is ill-conditioned (large Alpha), so a different
		// instruction choice for the same source grows like any one-ulp input change. The reference pin pass
		// also reads tether anchors while other threads write them; the fused pass reads a fixed copy.
		TestTrue(TEXT("Reference repeats exactly"), MaxRepeat == 0);
		const float Tolerance = FMath::Max(0.001f, 2.f * MaxPerturbed) + (bTethers ? 0.05f : 0.f);
		TestTrue(TEXT("Fused passes stay within the solver's one-ulp sensitivity"), MaxParticle < Tolerance && MaxRender < Tolerance);
		TestTrue(TEXT("Welded seam remains exact"), MaxSeam == 0);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonFusedPassesBenchmark, "Chiffon.Solver.FusedPassesBenchmark", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonFusedPassesBenchmark::RunTest(const FString& Parameters)
{
	FString Path;
	if (!FParse::Value(FCommandLine::Get(), TEXT("ChiffonFusedCSV="), Path)) { AddInfo(TEXT("No benchmark output requested; skipped.")); return true; }
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6)) { AddError(TEXT("Requires an SM6 GPU.")); return false; }
	FString CSV(TEXT("side,particles,colored,round,fuse,frame,gpu_ms\n"));
	for (int32 Side : { 18, 30, 71 }) for (bool bColored : { false, true })
	{
		const auto Data = MakeOptimizationMesh(Side);
		TArray<double> Times[2];
		for (int32 Round = 0; Round < 6; ++Round) for (int32 Slot = 0; Slot < 2; ++Slot)
		{
			const int32 Fuse = Round % 2 ? 1 - Slot : Slot;
			const auto Run = RunOptimizationMesh(Data, 4, bColored, 0, 48, false, Fuse ? 15 : 0);
			if (!TestTrue(TEXT("Benchmark queries complete"), Run.bOK && Run.Times.Num() == 48)) return false;
			for (int32 T = 16; T < 48; ++T)
			{
				Times[Fuse].Add(Run.Times[T]);
				CSV += FString::Printf(TEXT("%d,%d,%d,%d,%d,%d,%.6f\n"), Side, Data->Particles.Num(), bColored, Round, Fuse, T, Run.Times[T]);
			}
		}
		for (int32 Fuse = 0; Fuse < 2; ++Fuse)
		{
			Times[Fuse].Sort();
			AddInfo(FString::Printf(TEXT("Fused benchmark particles=%d colored=%d fuse=%d n=%d medianMs=%.6f p95Ms=%.6f"),
				Data->Particles.Num(), bColored, Fuse, Times[Fuse].Num(), Times[Fuse][Times[Fuse].Num() / 2], Times[Fuse][FMath::FloorToInt(Times[Fuse].Num() * 0.95f)]));
		}
	}
	return TestTrue(TEXT("Benchmark CSV saved"), FFileHelper::SaveStringToFile(CSV, *Path));
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonGpuPreviewGrabTest, "Chiffon.Solver.GpuPreviewGrab",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonGpuPreviewGrabTest::RunTest(const FString& Parameters)
{
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6)) { AddError(TEXT("Requires an SM6 GPU.")); return false; }
	const auto Data = MakeOptimizationMesh(5);
	const int32 Particle = 21, Neighbor = 22, Frames = 12;
	auto Target = [](int32 Tick) { return FVector3f(1, -3 - Tick * 0.3f, -2); };
	auto Run = [&](bool bHold, bool bWide = false)
	{
		return RunOptimizationMesh(Data, 0, false, 0, Frames, true, 0, false, false, {}, ELightweightTest::Lightweight,
			[&](int32 Tick, FChiffonFrame& Frame, float& Dt)
			{
				Dt = 1.f / 120; // Alternates frames with and without a solver tick.
				Frame.PreviewGrabParticle = !bHold || Tick >= 8 ? INDEX_NONE : Tick < 2 ? 0 : Particle;
				Frame.PreviewGrabTarget = Target(Tick);
				if (bWide && Tick >= 2 && Tick < 8)
				{
					auto Points = MakeShared<TArray<FChiffonPreviewGrabPoint>>();
					Points->Add({Data->RestPositions[Neighbor] - Data->RestPositions[Particle], Neighbor, .8f});
					Frame.PreviewGrabNeighbors = MoveTemp(Points);
				}
			});
	};
	const FOptimizationRun Idle = Run(false);
	const FOptimizationRun Drag = Run(true);
	const FOptimizationRun Wide = Run(true, true);
	if (!TestTrue(TEXT("Wide grab GPU readback completed"), Wide.bOK && Wide.Render.Num() == Frames)) return false;
	if (!TestTrue(TEXT("GPU readbacks completed"), Drag.bOK && Idle.bOK && Drag.Render.Num() == Frames && Idle.Render.Num() == Frames)) return false;
	TestTrue(TEXT("Fixed particle ignores the handle"), Drag.Render[1][0].Equals(Idle.Render[1][0], 1.e-4f));
	for (int32 Tick = 2; Tick < 8; ++Tick)
		TestTrue(TEXT("Held particle tracks the target even between solver ticks"), Drag.Render[Tick][Particle].Equals(Target(Tick), 1.e-3f));
	TestFalse(TEXT("Changing radius affects the neighboring particle"), Wide.Render[7][Neighbor].Equals(Drag.Render[7][Neighbor], 1.e-3f));
	TestFalse(TEXT("A free neighbor responds to the handle"), Drag.Render[7][Neighbor].Equals(Idle.Render[7][Neighbor], 1.e-3f));
	TestTrue(TEXT("Released particle returns to simulation"), !Drag.Render.Last()[Particle].ContainsNaN() && !Drag.Render.Last()[Particle].Equals(Target(7), 1.e-3f));
	return !HasAnyErrors();
}
#endif

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonWindTest, "Chiffon.Solver.Wind", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonWindTest::RunTest(const FString& Parameters)
{
	auto* Mesh = NewObject<USkeletalMeshComponent>();
	auto* Owner = NewObject<UChiffonDeformer>();
	auto* Skirt = NewObject<UChiffonSetting>(Owner);
	auto* Hair = NewObject<UChiffonSetting>(Owner);
	Owner->Settings = { Skirt, Hair };
	Skirt->Gravity = Hair->Gravity = FVector(0, 0, -100);
	Hair->WindResponse = 0.5f;
	FChiffonFrameBindings Bindings;
	const auto Calm = Bindings.Capture(*Mesh, *Owner).SolverGroups;
	const FVector Wind(2, 0, 0);
	Owner->WindMultiplier = 2.f;
	const auto Groups = Bindings.Capture(*Mesh, *Owner, Wind).SolverGroups;
	TestEqual(TEXT("Global and card responses multiply"), Groups[0].X, 400.f);
	TestEqual(TEXT("Second card gets half the force"), Groups[2].X, 200.f);
	TestEqual(TEXT("Gravity stays intact"), Groups[0].Z, Calm[0].Z);
	TestEqual(TEXT("Damping stays intact"), Groups[0].W, Calm[0].W);
	Owner->WindMultiplier = 0;
	TestTrue(TEXT("Global zero restores still air for all cards"), Bindings.Capture(*Mesh, *Owner, Wind).SolverGroups == Calm);
	Owner->WindMultiplier = 1;
	Skirt->WindResponse = 0;
	Mesh->SetWorldRotation(FRotator(0, 90, 0));
	const auto Rotated = Bindings.Capture(*Mesh, *Owner, Wind).SolverGroups;
	TestTrue(TEXT("Zero response ignores wind"), Rotated[0] == Calm[0]);
	TestTrue(TEXT("World wind follows component axes"), FMath::IsNearlyEqual(Rotated[2].Y, -100.f, 0.001f));
	Hair->bEnabled = false;
	TestEqual(TEXT("Disabled cards receive no wind"), Bindings.Capture(*Mesh, *Owner, Wind).SolverGroups[2].Y, 0.f);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonInactiveCardsTest, "Chiffon.Solver.InactiveCards", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonInactiveCardsTest::RunTest(const FString& Parameters)
{
	auto* Mesh = NewObject<USkeletalMeshComponent>();
	auto* Owner = NewObject<UChiffonDeformer>();
	auto* Skirt = NewObject<UChiffonSetting>(Owner);
	auto* Ribbon = NewObject<UChiffonSetting>(Owner);
	Owner->Settings = { Skirt, Ribbon };
	Owner->bLightweightMode = false;
	Skirt->bSelfCollision = false;
	Skirt->Substeps = 1;
	Skirt->CollisionGroups.Add(1);
	Ribbon->Substeps = 16;
	Ribbon->bSelfCollision = Ribbon->bEdgeCollision = true;
	FChiffonFrameBindings Bindings;
	const FChiffonFrame On = Bindings.Capture(*Mesh, *Owner);
	TestEqual(TEXT("An enabled card uses its substeps"), On.SolverGroups[3].W, 16.f);
	TestTrue(TEXT("An enabled card collides"), On.bTriangleCollision);
	Ribbon->bEnabled = false;
	const FChiffonFrame Off = Bindings.Capture(*Mesh, *Owner);
	TestEqual(TEXT("Groups keep their indices"), Off.MotionGroups.Num(), 2);
	TestEqual(TEXT("A card that is off does not raise the substeps"), Off.SolverGroups[3].W, 1.f);
	TestFalse(TEXT("A card that is off needs no contact passes, as receiver or as target"), Off.bTriangleCollision);
	TestFalse(TEXT("A card that is off needs no edge contacts"), Off.EdgeContacts.Contains(1u) || Off.EdgeContacts.Contains(2u));
	TestEqual(TEXT("Vertices of a card that is off follow the skin until the next cook"), Off.SkinStrength(1, 1.f), 1.f);
	Ribbon->bEnabled = true;
	TestTrue(TEXT("Turning it back on restores its contacts"), Bindings.Capture(*Mesh, *Owner).CollisionRules == On.CollisionRules);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonRejectedFrameTest, "Chiffon.Solver.RejectedFrame", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonRejectedFrameTest::RunTest(const FString& Parameters)
{
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6)) { AddError(TEXT("Requires an SM6 GPU.")); return false; }
	const TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe> Data = MakeOptimizationMesh(3);
	bool bHistory = true;
	ENQUEUE_RENDER_COMMAND(ChiffonRejectedFrame)([&](FRHICommandListImmediate& Cmd)
	{
		FRDGBuilder Graph(Cmd);
		FChiffonSimulationState State;
		// The groups of the frame do not match the cooked groups: nothing may be allocated, or the next frame would
		// treat a history that no pass has written as valid.
		AddChiffonSimulationPasses(Graph, GMaxRHIFeatureLevel, State, Data, nullptr, nullptr, nullptr, nullptr, 1.f / 60, false, FChiffonFrame());
		bHistory = State.Positions.IsValid() || State.Data.IsValid();
		Graph.Execute();
	});
	FlushRenderingCommands();
	TestFalse(TEXT("A rejected frame leaves no history"), bHistory);
	return !HasAnyErrors();
}
// CPU cost of recording one simulated frame (AddChiffonSimulationPasses only), on the RDG path and on the
// dedicated D3D12 queue the runtime uses. Timings are info only (they depend on the machine); the final
// particles of both paths must agree.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonRecordBenchmark, "Chiffon.Solver.RecordBenchmark", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonRecordBenchmark::RunTest(const FString& Parameters)
{
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6)) { AddError(TEXT("Requires an SM6 GPU.")); return false; }
	const auto Data = MakeOptimizationMesh(71);
	TGuardConsoleVariable<int32> Solver(TEXT("chiffon.SolverMode"), -1, ECVF_SetByConsole);
	TArray<FVector4f> Final[2][2][2];
	const bool bPassBreakdown = FParse::Param(FCommandLine::Get(), TEXT("ChiffonPassBreakdown"));
	// Cloth CCD defaults to on here (an empty list); -ChiffonBenchmarkCCD=0 measures the discrete contacts of the asset default.
	uint32 CCD = 1;
	FParse::Value(FCommandLine::Get(), TEXT("ChiffonBenchmarkCCD="), CCD);
	static const TCHAR* PassNames[ChiffonPassCount] = {
#define CHIFFON_PASS_NAME(Index, Name) TEXT(#Name),
		CHIFFON_PASS_STATS(CHIFFON_PASS_NAME)
#undef CHIFFON_PASS_NAME
	};
	// Configuration -1 repeats the first one only to bring the GPU clocks up; it is not reported.
	for (int32 Config = -1; Config < 8; ++Config)
	{
		const bool bWarmUp = Config < 0;
		const bool bQueue = (FMath::Max(Config, 0) & 4) != 0, bColored = (FMath::Max(Config, 0) & 2) != 0, bContacts = (FMath::Max(Config, 0) & 1) != 0;
		TArray<double> PassMicros; PassMicros.Init(0., ChiffonPassCount);
		TArray<int32> PassCounts; PassCounts.Init(0, ChiffonPassCount);
		TArray<double> Micros, GpuMicros;
		TArray<FVector4f>& Particles = Final[bQueue][bColored][bContacts];
		Particles.Reset();
		bool bOK = true;
		ENQUEUE_RENDER_COMMAND(ChiffonRecordBenchmark)([&](FRHICommandListImmediate& Cmd)
		{
			FChiffonFrame Frame;
			Frame.Iterations = 4; Frame.bColored = bColored;
			Frame.SolverGroups = { FVector4f(0, 0, -980, 0.05f), FVector4f(0.9f, 0.2f, 30, 2), FVector4f(0, 0, -980, 0.05f), FVector4f(0.7f, 0, 30, 2) };
			Frame.MotionGroups = { FVector4f(1, 0, 0, 1), FVector4f(1, 0, 1, 1) };
			Frame.ShapeStiffness = { 0.6f, 0.35f }; Frame.TetherSlack = { 0.05f, -1.f };
			Frame.SkinPositionRanges = { FVector2f(0.6f, 0.6f), FVector2f(0.35f, 0.35f) };
			Frame.Thickness = { 0.2f, 0.2f }; Frame.EdgeContacts = { 0, 0 };
			if (CCD == 0) Frame.ContinuousContacts = { 0, 0 };
			Frame.CollisionRules.Init(0, 8);
			Frame.CollisionRules[1] = bContacts; Frame.CollisionRules[6] = bContacts;
			Frame.bTriangleCollision = bContacts;
			Frame.Capsules = { FVector4f(2, 0, -3, 1), FVector4f(2, 0, -3, 0), FVector4f(102, 0, -3, 1), FVector4f(102, 0, -3, 0) };
			Frame.PassFlags = bQueue ? ERDGPassFlags::AsyncCompute : ERDGPassFlags::Compute;
			FChiffonSimulationState State;
			TArray<FVector4f> Skin;
			for (uint32 P : Data->RenderToParticle) Skin.Emplace(Data->RestPositions[P], 1);
			const uint32 RenderCount = Data->RenderToParticle.Num();
			// GPU time is measured on the RDG path only: the dedicated queue runs outside these timestamps.
			auto Pool = bQueue ? nullptr : RHICreateRenderQueryPool(RQT_AbsoluteTime, 2);
			for (int32 Tick = 0; Tick < 48 && bOK; ++Tick)
			{
				FRDGBuilder Graph(Cmd);
				FRHIPooledRenderQuery Begin, End;
				if (Pool)
				{
					Begin = Pool->AllocateQuery(); End = Pool->AllocateQuery();
					FRHIRenderQuery* Query = Begin.GetQuery();
					Graph.AddPass(RDG_EVENT_NAME("Record.Begin"), ERDGPassFlags::None, [Query](FRHICommandList& List) { List.EndRenderQuery(Query); });
				}
				if (bQueue && !ChiffonQueue::Begin(Graph, State.DedicatedQueue, nullptr)) { bOK = false; Graph.Execute(); break; }
				auto* Targets = ChiffonQueue::Upload(Graph, TEXT("Record.Skin"), sizeof(FVector4f), Skin.Num(), Skin.GetData(), Skin.Num() * sizeof(FVector4f));
				auto* Output = Graph.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(4, RenderCount * 3), TEXT("Record.Output"));
				State.LastFrame = MAX_uint64;
				if (Tick == 16) State.DispatchLogRequest = INDEX_NONE;
				// Per-pass timestamps serialize the passes, so they only run on request and only on the RDG path.
				TUniquePtr<FChiffonPassTiming> Timing;
				if (bPassBreakdown && !bQueue && Tick >= 16)
				{
					Timing = MakeUnique<FChiffonPassTiming>();
					Timing->Pool = RHICreateRenderQueryPool(RQT_AbsoluteTime);
				}
				Frame.PassTiming = Timing.Get();
				const uint64 Start = FPlatformTime::Cycles64();
				AddChiffonSimulationPasses(Graph, ERHIFeatureLevel::SM6, State, Data, Targets, Output, nullptr, nullptr, 1.f / 60.f, Tick == 0, Frame);
				const double Elapsed = FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - Start) * 1000.0;
				if (Tick >= 16) Micros.Add(Elapsed);
				if (Pool)
				{
					FRHIRenderQuery* Query = End.GetQuery();
					Graph.AddPass(RDG_EVENT_NAME("Record.End"), ERDGPassFlags::None, [Query](FRHICommandList& List) { List.EndRenderQuery(Query); });
				}
				if (bQueue)
				{
					auto Batch = ChiffonQueue::Close(Graph);
					Graph.Execute();
					ChiffonQueue::Execute(Cmd, Batch);
				}
				else Graph.Execute();
				Cmd.SubmitAndBlockUntilGPUIdle();
				uint64 BeginTime = 0, EndTime = 0;
				if (Pool && Tick >= 16 && RHIGetRenderQueryResult(Begin.GetQuery(), BeginTime, true) && RHIGetRenderQueryResult(End.GetQuery(), EndTime, true))
					GpuMicros.Add(double(EndTime - BeginTime));
				for (int32 Q = 0; Timing && Q < Timing->Types.Num(); ++Q)
				{
					uint64 A = 0, B = 0;
					if (RHIGetRenderQueryResult(Timing->Queries[Q * 2].GetQuery(), A, true) && RHIGetRenderQueryResult(Timing->Queries[Q * 2 + 1].GetQuery(), B, true) && B >= A)
					{
						PassMicros[Timing->Types[Q]] += double(B - A) / 32.;
						++PassCounts[Timing->Types[Q]];
					}
				}
				Frame.PassTiming = nullptr;
			}
			if (!bOK) return;
			// Restore copies the queue's particles back into the persistent RDG buffers.
			FRDGBuilder Read(Cmd);
			if (bQueue) ChiffonQueue::Restore(Read, State.DedicatedQueue);
			FRHIGPUBufferReadback Readback(TEXT("Record.Particles"));
			const uint32 Bytes = Data->Particles.Num() * sizeof(FVector4f);
			AddEnqueueCopyPass(Read, &Readback, Read.RegisterExternalBuffer(State.Positions), Bytes);
			Read.Execute();
			Cmd.SubmitAndBlockUntilGPUIdle();
			if (!Readback.IsReady()) { bOK = false; return; }
			Particles.Append(static_cast<const FVector4f*>(Readback.Lock(Bytes)), Data->Particles.Num());
			Readback.Unlock();
		});
		FlushRenderingCommands();
		if (!TestTrue(TEXT("Recording completes"), bOK && Micros.Num() == 32)) return false;
		if (bWarmUp) continue;
		Micros.Sort();
		AddInfo(FString::Printf(TEXT("Record benchmark particles=%d queue=%d colored=%d contacts=%d medianUs=%.1f p95Us=%.1f"),
			Data->Particles.Num(), bQueue, bColored, bContacts, Micros[16], Micros[30]));
		if (GpuMicros.Num() == 32)
		{
			GpuMicros.Sort();
			AddInfo(FString::Printf(TEXT("GPU benchmark particles=%d colored=%d contacts=%d medianUs=%.1f p95Us=%.1f"),
				Data->Particles.Num(), bColored, bContacts, GpuMicros[16], GpuMicros[30]));
		}
		if (bPassBreakdown && !bQueue)
		{
			TArray<int32> Order;
			for (int32 Type = 0; Type < ChiffonPassCount; ++Type) if (PassCounts[Type]) Order.Add(Type);
			Order.Sort([&PassMicros](int32 A, int32 B) { return PassMicros[A] > PassMicros[B]; });
			FString Line;
			for (int32 Type : Order) Line += FString::Printf(TEXT(" %s=%.1fus/%d"), PassNames[Type], PassMicros[Type], PassCounts[Type] / 32);
			AddInfo(FString::Printf(TEXT("Pass breakdown colored=%d contacts=%d ccd=%u:%s"), bColored, bContacts, CCD, *Line));
		}
		if (!bQueue) continue;
		const TArray<FVector4f>& Reference = Final[0][bColored][bContacts];
		if (!TestEqual(TEXT("Both paths read back every particle"), Particles.Num(), Reference.Num())) return false;
		float Error = 0;
		for (int32 P = 0; P < Particles.Num(); ++P) Error = FMath::Max(Error, FVector3f(Particles[P] - Reference[P]).Size());
		AddInfo(FString::Printf(TEXT("Queue against RDG colored=%d contacts=%d maxCm=%.8f"), bColored, bContacts, Error));
		// Contacts gather their pushes in atomic order, so two RDG runs already differ by about 0.01 cm and
		// grow apart; without them the dedicated queue must reproduce the RDG solver.
		if (!bContacts) TestTrue(TEXT("Queue and RDG particles agree without contacts"), Error < 1.e-5f);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonResetWarmupTest, "Chiffon.Solver.ResetWarmup", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonResetWarmupTest::RunTest(const FString& Parameters)
{
	// A requested reset restarts at the skin; with warmup the free rows have already swung out under gravity
	// when that frame is displayed. Pinned rows stay on the skin, and the request is taken only once.
	// The strips hang along -Z at rest, so gravity pulls across them (-Y), and no skin spring holds them.
	const auto Data = MakeOptimizationMesh(5);
	constexpr int32 Frames = 10, ResetFrame = 6, Tip = 22, Pinned = 2;
	auto Run = [&](int32 WarmupTicks)
	{
		return RunOptimizationMesh(Data, 0, false, 0, Frames, true, 0, false, false, {}, ELightweightTest::Standard,
			[WarmupTicks](int32 Tick, FChiffonFrame& Frame, float&)
			{
				Frame.WarmupTicks = WarmupTicks; // Ignored until the serial changes.
				Frame.ResetSerial = Tick >= ResetFrame ? 1u : 0u;
				for (int32 G = 0; G < 2; ++G) Frame.SolverGroups[2 * G] = FVector4f(0, -980, 0, 0.05f);
				Frame.SkinPositionRanges.Init(FVector2f::ZeroVector, 2);
			});
	};
	const FOptimizationRun Plain = Run(0), Warm = Run(16);
	if (!TestTrue(TEXT("Readbacks complete"), Plain.bOK && Warm.bOK && Plain.Particles.Num() == Frames && Warm.Particles.Num() == Frames)) return false;
	for (int32 Frame = 0; Frame < ResetFrame; ++Frame)
	{
		TestTrue(FString::Printf(TEXT("Frame %d: warmup ticks without a reset request change nothing"), Frame), Plain.Particles[Frame] == Warm.Particles[Frame]);
	}
	// The skin of the tip on a frame, as RunOptimizationMesh moves it.
	auto SkinAt = [&](int32 Tick)
	{
		FVector3f X = Data->RestPositions[Tip];
		X.Y = 2.f * FMath::Sin(Tick * 0.11f) + 0.4f * FMath::Sin(X.Z * 0.3f + Tick * 0.17f);
		X.X += FMath::Sin(Tick * 0.13f);
		return X;
	};
	auto Away = [&](const FOptimizationRun& Run, int32 Tick) { return FVector3f::Distance(FVector3f(Run.Particles[Tick][Tip]), SkinAt(Tick)); };
	const float PlainAway = Away(Plain, ResetFrame), WarmAway = Away(Warm, ResetFrame);
	AddInfo(FString::Printf(TEXT("Tip away from the skin on the reset frame: %.3f cm without warmup, %.3f cm with 16 ticks"), PlainAway, WarmAway));
	TestTrue(TEXT("Without warmup the reset frame starts near the skin (one tick of fall)"), PlainAway < 0.3f);
	TestTrue(TEXT("Warmup lets the free tip swing out before the frame is shown"), WarmAway > PlainAway + 1.f);
	TestTrue(TEXT("The displayed tip includes the warmup"),
		FVector3f::Distance(Warm.Render[ResetFrame][Tip], SkinAt(ResetFrame)) > PlainAway + 1.f);
	TestTrue(TEXT("Pinned particles stay on the skin"),
		(Plain.Particles[ResetFrame][Pinned] - Warm.Particles[ResetFrame][Pinned]).Size3() < 1.e-3f);
	TestTrue(TEXT("The reset is taken once: the next frame continues from the warmed state"),
		Away(Warm, ResetFrame + 1) > Away(Plain, ResetFrame + 1) + 1.f);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCpuResetWarmupTest, "Chiffon.Solver.CpuResetWarmup", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonCpuResetWarmupTest::RunTest(const FString& Parameters)
{
	const auto Data = MakeOptimizationMesh(3);
	FChiffonCpuSkinData Skin;
	Skin.Positions = Data->RestPositions;
	Skin.Positions.Add(Data->RestPositions[4]); // Render seam duplicate.
	for (int32 V = 0; V < Skin.Positions.Num(); ++V)
	{
		Skin.Ranges.Emplace(V, 1);
		Skin.Influences.Add(65535);
	}
	FChiffonFrame Frame;
	Frame.bBendConstraints = false;
	Frame.BoneRows = {FVector4f(1,0,0,0), FVector4f(0,1,0,0), FVector4f(0,0,1,0)};
	// Gravity across the hanging strips (-Y); along them (-Z) they could not move.
	Frame.SolverGroups = {FVector4f(0,-980,0,0.05f), FVector4f(1,0,4,2), FVector4f(0,-980,0,0.05f), FVector4f(1,0,4,2)};
	Frame.MotionGroups.Init(FVector4f(1,0,0,0), 2);
	Frame.ShapeStiffness.Init(0.f, 2);
	Frame.TetherSlack.Init(-1.f, 2);
	constexpr float Dt = 1.f / 60.f;
	constexpr int32 Tip = 7, Pinned = 1;
	TSharedPtr<const FChiffonCpuResult> History;
	auto Step = [&]()
	{
		History = SolveChiffonCpu(*Data, Skin, {}, Frame, Dt, History.Get(), true, false, false);
		return TestTrue(TEXT("Valid CPU result"), History.IsValid());
	};
	Frame.WarmupTicks = 16;
	for (int32 I = 0; I < 4; ++I) if (!Step()) return false;
	TestFalse(TEXT("Warmup ticks without a reset request do not reset"), History->bReset);
	Frame.ResetSerial = 1;
	Frame.WarmupTicks = 0;
	if (!Step()) return false;
	TestTrue(TEXT("A new serial resets"), History->bReset);
	TestTrue(TEXT("Without warmup the reset frame shows the skin"), History->ParticleOffsets[Tip].IsNearlyZero3(1.e-4f));
	Frame.ResetSerial = 2;
	Frame.WarmupTicks = 16;
	if (!Step()) return false;
	TestTrue(TEXT("A second request resets again"), History->bReset);
	const float Away = FVector3f(History->ParticleOffsets[Tip]).Size();
	AddInfo(FString::Printf(TEXT("CPU tip away from the skin after 16 warmup ticks: %.3f cm"), Away));
	TestTrue(TEXT("Warmup lets the free tip swing out before the frame is shown"), Away > 1.f);
	TestTrue(TEXT("Pinned particles stay on the skin"), History->ParticleOffsets[Pinned].IsNearlyZero3(1.e-4f));
	if (!Step()) return false;
	TestFalse(TEXT("The request is taken once"), History->bReset);
	TestTrue(TEXT("The next frame continues from the warmed state"), FVector3f(History->ParticleOffsets[Tip]).Size() > 1.f);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSimulationBlendTest, "Chiffon.Solver.SimulationBlend", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonSimulationBlendTest::RunTest(const FString& Parameters)
{
	// A partial blend shows the point between the skin and the simulated cloth and leaves the solver alone;
	// a blend of 0 shows the skin and holds the history there, so the cloth restarts at the pose when raised.
	const auto Data = MakeOptimizationMesh(5);
	constexpr int32 Frames = 10, BlendFrame = 6, PauseFrom = 3, Tip = 22;
	auto Run = [&](TFunction<float(int32)> Blend)
	{
		return RunOptimizationMesh(Data, 0, false, 0, Frames, true, 0, false, false, {}, ELightweightTest::Standard,
			[Blend](int32 Tick, FChiffonFrame& Frame, float&)
			{
				Frame.SimulationBlend = Blend(Tick);
				for (int32 G = 0; G < 2; ++G) Frame.SolverGroups[2 * G] = FVector4f(0, -980, 0, 0.05f);
				Frame.SkinPositionRanges.Init(FVector2f::ZeroVector, 2);
			});
	};
	const FOptimizationRun Full = Run([](int32) { return 1.f; });
	const FOptimizationRun Half = Run([](int32 Tick) { return Tick >= BlendFrame ? 0.5f : 1.f; });
	const FOptimizationRun Paused = Run([](int32 Tick) { return Tick >= PauseFrom && Tick < BlendFrame ? 0.f : 1.f; });
	if (!TestTrue(TEXT("Readbacks complete"), Full.bOK && Half.bOK && Paused.bOK && Full.Render.Num() == Frames && Half.Render.Num() == Frames && Paused.Render.Num() == Frames)) return false;
	auto SkinAt = [&](int32 Tick)
	{
		FVector3f X = Data->RestPositions[Tip];
		X.Y = 2.f * FMath::Sin(Tick * 0.11f) + 0.4f * FMath::Sin(X.Z * 0.3f + Tick * 0.17f);
		X.X += FMath::Sin(Tick * 0.13f);
		return X;
	};
	const FVector3f Skin = SkinAt(BlendFrame);
	const float FullAway = FVector3f::Distance(Full.Render[BlendFrame][Tip], Skin);
	const float HalfError = FVector3f::Distance(Half.Render[BlendFrame][Tip], FMath::Lerp(Skin, Full.Render[BlendFrame][Tip], 0.5f));
	AddInfo(FString::Printf(TEXT("Tip away from the skin %.3f cm at blend 1; blend 0.5 off the midpoint by %.5f cm"), FullAway, HalfError));
	TestTrue(TEXT("The simulated tip is away from the skin"), FullAway > 1.f);
	TestTrue(TEXT("Blend 0.5 shows the midpoint of skin and simulation"), HalfError < 1.e-3f);
	float HistoryError = 0;
	for (int32 P = 0; P < Full.Particles[Frames - 1].Num(); ++P)
		HistoryError = FMath::Max(HistoryError, (Full.Particles[Frames - 1][P] - Half.Particles[Frames - 1][P]).Size3());
	TestTrue(TEXT("A partial blend does not change the solver state"), HistoryError < 1.e-5f);
	for (int32 Tick = PauseFrom; Tick < BlendFrame; ++Tick)
	{
		TestTrue(FString::Printf(TEXT("Frame %d: blend 0 shows the skin"), Tick), FVector3f::Distance(Paused.Render[Tick][Tip], SkinAt(Tick)) < 1.e-3f);
		TestTrue(FString::Printf(TEXT("Frame %d: blend 0 holds the particles at the skin"), Tick), FVector3f::Distance(FVector3f(Paused.Particles[Tick][Tip]), SkinAt(Tick)) < 1.e-3f);
	}
	const float ResumeAway = FVector3f::Distance(Paused.Render[BlendFrame][Tip], Skin);
	AddInfo(FString::Printf(TEXT("Tip away from the skin on the first frame after the pause: %.3f cm"), ResumeAway));
	TestTrue(TEXT("Raising the blend restarts at the current pose"), ResumeAway < 0.3f);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCpuSimulationBlendTest, "Chiffon.Solver.CpuSimulationBlend", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonCpuSimulationBlendTest::RunTest(const FString& Parameters)
{
	const auto Data = MakeOptimizationMesh(3);
	FChiffonCpuSkinData Skin;
	Skin.Positions = Data->RestPositions;
	Skin.Positions.Add(Data->RestPositions[4]); // Render seam duplicate.
	for (int32 V = 0; V < Skin.Positions.Num(); ++V)
	{
		Skin.Ranges.Emplace(V, 1);
		Skin.Influences.Add(65535);
	}
	FChiffonFrame Frame;
	Frame.bBendConstraints = false;
	Frame.BoneRows = {FVector4f(1,0,0,0), FVector4f(0,1,0,0), FVector4f(0,0,1,0)};
	Frame.SolverGroups = {FVector4f(0,-980,0,0.05f), FVector4f(1,0,4,2), FVector4f(0,-980,0,0.05f), FVector4f(1,0,4,2)};
	Frame.MotionGroups.Init(FVector4f(1,0,0,0), 2);
	Frame.ShapeStiffness.Init(0.f, 2);
	Frame.TetherSlack.Init(-1.f, 2);
	constexpr float Dt = 1.f / 60.f;
	constexpr int32 Tip = 7;
	TSharedPtr<const FChiffonCpuResult> History;
	auto Solve = [&](float Blend) { Frame.SimulationBlend = Blend; return SolveChiffonCpu(*Data, Skin, {}, Frame, Dt, History.Get(), true, false, false); };
	for (int32 I = 0; I < 12; ++I) { History = Solve(1.f); if (!TestTrue(TEXT("Valid CPU result"), History.IsValid())) return false; }
	const auto Full = Solve(1.f), Half = Solve(0.5f);
	if (!TestTrue(TEXT("Valid CPU results"), Full.IsValid() && Half.IsValid())) return false;
	const FVector3f FullOffset(Full->ParticleOffsets[Tip]), HalfOffset(Half->ParticleOffsets[Tip]);
	AddInfo(FString::Printf(TEXT("CPU tip offset %.3f cm at blend 1, %.3f cm at 0.5"), FullOffset.Size(), HalfOffset.Size()));
	TestTrue(TEXT("The simulated tip is away from the skin"), FullOffset.Size() > 1.f);
	TestTrue(TEXT("Blend 0.5 halves the displayed offset"), (HalfOffset - 0.5f * FullOffset).IsNearlyZero(1.e-4f));
	TestTrue(TEXT("A partial blend does not change the solver state"), Full->Previous == Half->Previous && Full->PreviousOffsets == Half->PreviousOffsets);
	History = Half;
	History = Solve(0.f);
	if (!TestTrue(TEXT("Valid CPU result"), History.IsValid())) return false;
	TestTrue(TEXT("Blend 0 pauses and holds the history at the skin"), History->bReset);
	TestTrue(TEXT("Blend 0 shows the skin"), History->ParticleOffsets[Tip].IsNearlyZero3(1.e-4f));
	History = Solve(1.f);
	if (!TestTrue(TEXT("Valid CPU result"), History.IsValid())) return false;
	const float ResumeAway = FVector3f(History->ParticleOffsets[Tip]).Size();
	AddInfo(FString::Printf(TEXT("CPU tip offset on the first frame after the pause: %.3f cm"), ResumeAway));
	TestTrue(TEXT("Raising the blend restarts at the current pose"), ResumeAway < 0.3f);
	return !HasAnyErrors();
}

namespace
{
// Corners and normal signs for the test strips, as the cook builds them: the strips' triangles all wind toward +Y.
TSharedPtr<FChiffonSimulationData, ESPMode::ThreadSafe> WithSkinNormals(const TSharedPtr<FChiffonSimulationData, ESPMode::ThreadSafe>& Source)
{
	auto Data = MakeShared<FChiffonSimulationData, ESPMode::ThreadSafe>(*Source);
	const int32 Vertices = Data->RenderToParticle.Num();
	TArray<TArray<FIntPoint>> PerVertex;
	PerVertex.SetNum(Vertices);
	for (const auto& F : Data->Faces)
	{
		const int32 V[3] = { int32(F.X), int32(F.Y), int32(F.Z) };
		for (int32 K = 0; K < 3; ++K) PerVertex[V[K]].Emplace(V[(K + 1) % 3], V[(K + 2) % 3]);
	}
	Data->Corners.Reset();
	Data->CornerRanges.Reset();
	for (const auto& List : PerVertex)
	{
		Data->CornerRanges.Emplace(Data->Corners.Num(), List.Num());
		Data->Corners.Append(List);
	}
	Data->NormalSigns.Init(1.f, Vertices);
	return Data;
}

FChiffonFrame MakeCpuTestFrame()
{
	FChiffonFrame Frame;
	Frame.bBendConstraints = false;
	Frame.BoneRows = {FVector4f(1,0,0,0), FVector4f(0,1,0,0), FVector4f(0,0,1,0)};
	Frame.SolverGroups = {FVector4f(0,-980,0,0.05f), FVector4f(1,0,4,2), FVector4f(0,-980,0,0.05f), FVector4f(1,0,4,2)};
	Frame.MotionGroups.Init(FVector4f(1,0,0,0), 2);
	Frame.ShapeStiffness.Init(0.f, 2);
	Frame.TetherSlack.Init(-1.f, 2);
	return Frame;
}

FChiffonCpuSkinData MakeCpuTestSkin(const FChiffonSimulationData& Data)
{
	FChiffonCpuSkinData Skin;
	Skin.Positions = Data.RestPositions;
	Skin.Positions.Add(Data.RestPositions[4]); // Render seam duplicate.
	for (int32 V = 0; V < Skin.Positions.Num(); ++V)
	{
		Skin.Ranges.Emplace(V, 1);
		Skin.Influences.Add(65535);
	}
	return Skin;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonRotationInertiaTest, "Chiffon.Solver.RotationInertia", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonRotationInertiaTest::RunTest(const FString& Parameters)
{
	// The component turns about Z from frame 3. Without Rotation Inertia the turn changes nothing in component
	// space; with it the far strip (x ~ 100) lags behind the turn (toward -Y for a positive turn), less so when
	// Max Rotation Speed caps it, and a turn beyond Teleport Angle resets to the skin.
	const auto Data = MakeOptimizationMesh(5);
	constexpr int32 Frames = 10, TurnFrom = 3, Tip = 47;
	constexpr float Step = 0.02f;
	auto Run = [&](float Inertia, float MaxSpeed, float TeleportAngle, bool bTurn)
	{
		return RunOptimizationMesh(Data, 0, false, 0, Frames, true, 0, false, false, {}, ELightweightTest::Standard,
			[=](int32 Tick, FChiffonFrame& Frame, float&)
			{
				const float Angle = bTurn ? Step * FMath::Max(0, Tick - TurnFrom + 1) : 0.f;
				Frame.Transform = FTransform(FQuat(FVector::UpVector, Angle));
				Frame.TeleportAngle = TeleportAngle;
				Frame.GroupMotionLimits.Init(FChiffonGroupMotionLimits{.AngularInertia = Inertia, .MaxAngularSpeedRadPerSec = MaxSpeed}, 2);
			});
	};
	const FOptimizationRun Still = Run(1.f, 0.f, 0.f, false), Follow = Run(0.f, 0.f, 0.f, true), Lag = Run(1.f, 0.f, 0.f, true);
	const FOptimizationRun Capped = Run(1.f, 0.1f, 0.f, true), Teleport = Run(1.f, 0.f, 0.01f, true);
	for (const FOptimizationRun* R : { &Still, &Follow, &Lag, &Capped, &Teleport })
		if (!TestTrue(TEXT("Readbacks complete"), R->bOK && R->Particles.Num() == Frames)) return false;
	bool bSame = true;
	for (int32 Frame = 0; Frame < Frames; ++Frame) bSame &= Still.Particles[Frame] == Follow.Particles[Frame];
	TestTrue(TEXT("Without Rotation Inertia a turn changes nothing in component space"), bSame);
	const int32 Check = TurnFrom + 1;
	const float LagY = Lag.Particles[Check][Tip].Y - Follow.Particles[Check][Tip].Y;
	const float CappedY = Capped.Particles[Check][Tip].Y - Follow.Particles[Check][Tip].Y;
	AddInfo(FString::Printf(TEXT("Far tip lag along Y one frame into the turn: %.3f cm, capped at 0.1 rad/s: %.3f cm"), LagY, CappedY));
	TestTrue(TEXT("Rotation Inertia makes the far strip lag behind the turn"), LagY < -0.5f);
	TestTrue(TEXT("Max Rotation Speed limits the lag"), CappedY > LagY * 0.3f && CappedY <= 0.f);
	const FVector4f Skin(Data->RestPositions[Tip].X + FMath::Sin(Check * 0.13f),
		2.f * FMath::Sin(Check * 0.11f) + 0.4f * FMath::Sin(Data->RestPositions[Tip].Z * 0.3f + Check * 0.17f), Data->RestPositions[Tip].Z, 0);
	TestTrue(TEXT("A turn beyond Teleport Angle resets to the skin"), (Teleport.Particles[Check][Tip] - Skin).Size3() < 1.e-3f);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonBackstopTest, "Chiffon.Solver.Backstop", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonBackstopTest::RunTest(const FString& Parameters)
{
	// Gravity pulls the strips through their own surface (-Y, the outside is +Y). The backstop keeps every free
	// particle above the skin surface; without it the tips sink well below.
	const auto Data = WithSkinNormals(MakeOptimizationMesh(5));
	constexpr int32 Frames = 12;
	auto Run = [&](float Clearance0, float Clearance1)
	{
		return RunOptimizationMesh(Data, 0, false, 0, Frames, true, 0, false, false, {}, ELightweightTest::Standard,
			[=](int32, FChiffonFrame& Frame, float&)
			{
				for (int32 G = 0; G < 2; ++G) Frame.SolverGroups[2 * G] = FVector4f(0, -980, 0, 0.05f);
				Frame.SkinPositionRanges.Init(FVector2f::ZeroVector, 2);
				Frame.GroupMotionLimits = { FChiffonGroupMotionLimits{.BackstopClearanceCm = Clearance0},
					FChiffonGroupMotionLimits{.BackstopClearanceCm = Clearance1} };
			}, false); // The harness tangent buffer is not a real vertex buffer; the corners would turn the tangent pass on.
	};
	const FOptimizationRun Free = Run(-1.f, -1.f), Limited = Run(0.f, 0.f), Mixed = Run(-1.f, 0.f);
	if (!TestTrue(TEXT("Readbacks complete"), Free.bOK && Limited.bOK && Mixed.bOK &&
		Free.Particles.Num() == Frames && Limited.Particles.Num() == Frames && Mixed.Particles.Num() == Frames)) return false;
	// The two disconnected strips have different group IDs. Check the GPU reads each group's own pair of float4s.
	bool bGroupsMatch = true;
	for (int32 P = 0; P < Data->Particles.Num(); ++P)
	{
		const auto& Reference = Data->Particles[P].Y == 0 ? Free : Limited;
		bGroupsMatch &= Mixed.Particles.Last()[P].Equals(Reference.Particles.Last()[P], 1.e-4f);
	}
	TestTrue(TEXT("Each group matches its independently configured backstop"), bGroupsMatch);
	auto Deepest = [&](const FOptimizationRun& Run)
	{
		// Depth below the skin along +Y; the skin bends slowly, so its normal stays near +Y.
		float Depth = 0;
		for (int32 P = 0; P < Data->Particles.Num(); ++P)
		{
			const FVector3f Rest = Data->RestPositions[P];
			const float SkinY = 2.f * FMath::Sin((Frames - 1) * 0.11f) + 0.4f * FMath::Sin(Rest.Z * 0.3f + (Frames - 1) * 0.17f);
			Depth = FMath::Min(Depth, Run.Particles[Frames - 1][P].Y - SkinY);
		}
		return Depth;
	};
	const float FreeDepth = Deepest(Free), LimitedDepth = Deepest(Limited);
	AddInfo(FString::Printf(TEXT("Deepest particle below the skin: %.3f cm free, %.3f cm with the backstop"), FreeDepth, LimitedDepth));
	TestTrue(TEXT("Without the backstop the tips sink below the skin"), FreeDepth < -0.5f);
	TestTrue(TEXT("The backstop keeps the particles at the skin surface"), LimitedDepth > -0.1f);
	// Sub-tick render frames (Ticks == 0) and SimulationBlend == 0 frames skip solver-only transient buffers while keeping backstop and collision intact.
	const FOptimizationRun SubTick = RunOptimizationMesh(Data, 1, false, 0, 16, true, 0, false, false, {}, ELightweightTest::Standard,
		[](int32 Tick, FChiffonFrame& Frame, float& Dt)
		{
			Dt = 1.f / 120.f;
			Frame.SimulationBlend = Tick < 4 ? 0.f : 1.f;
			for (int32 G = 0; G < 2; ++G) Frame.SolverGroups[2 * G] = FVector4f(0, -980, 0, 0.05f);
			Frame.SkinPositionRanges.Init(FVector2f::ZeroVector, 2);
			Frame.GroupMotionLimits.Init(FChiffonGroupMotionLimits{.BackstopClearanceCm = 0.f}, 2);
		}, false);
	TestTrue(TEXT("Paused and sub-tick frames complete cleanly with backstop and collision"), SubTick.bOK && SubTick.Particles.Num() == 16);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCapsuleFrictionTest, "Chiffon.Solver.CapsuleFriction", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonCapsuleFrictionTest::RunTest(const FString& Parameters)
{
	// The strips lie on a large sphere under gravity that pulls them into it and to the side. Friction must
	// shorten how far the free particles travel; friction 0 must keep the frictionless result exactly.
	const auto Data = MakeOptimizationMesh(5);
	constexpr int32 Frames = 24;
	auto Run = [&](float Friction, bool bExtras)
	{
		return RunOptimizationMesh(Data, 0, false, 0, Frames, true, 0, false, false, {}, ELightweightTest::Standard,
			[=](int32, FChiffonFrame& Frame, float&)
			{
				for (int32 G = 0; G < 2; ++G) Frame.SolverGroups[2 * G] = FVector4f(-400, -980, 0, 0.02f);
				Frame.SkinPositionRanges.Init(FVector2f::ZeroVector, 2);
				Frame.Capsules = { FVector4f(1, -30, -1, 30), FVector4f(1, -30, -1, 0), FVector4f(101, -30, -1, 30), FVector4f(101, -30, -1, 0) };
				Frame.GroupMotionLimits.Reset();
				if (bExtras) Frame.GroupMotionLimits.Init(FChiffonGroupMotionLimits{.CollisionFriction = Friction}, 2);
			});
	};
	const FOptimizationRun Plain = Run(0.f, false), Zero = Run(0.f, true), Sticky = Run(1.f, true);
	if (!TestTrue(TEXT("Readbacks complete"), Plain.bOK && Zero.bOK && Sticky.bOK && Plain.Particles.Num() == Frames && Sticky.Particles.Num() == Frames)) return false;
	TestTrue(TEXT("Friction 0 keeps the frictionless result"), Plain.Particles.Last() == Zero.Particles.Last());
	auto Travel = [&](const FOptimizationRun& Run)
	{
		double Sum = 0;
		for (int32 Frame = 1; Frame < Frames; ++Frame)
			for (int32 P = 0; P < Data->Particles.Num(); ++P) Sum += (Run.Particles[Frame][P] - Run.Particles[Frame - 1][P]).Size3();
		return Sum;
	};
	const double PlainTravel = Travel(Plain), StickyTravel = Travel(Sticky);
	AddInfo(FString::Printf(TEXT("Particle travel on the sphere: %.2f cm without friction, %.2f cm with friction 1"), PlainTravel, StickyTravel));
	TestTrue(TEXT("Friction holds the cloth on the sphere"), StickyTravel < PlainTravel * 0.9);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCpuPhaseATest, "Chiffon.Solver.CpuRotationFrictionBackstop", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonCpuPhaseATest::RunTest(const FString& Parameters)
{
	const auto Data = WithSkinNormals(MakeOptimizationMesh(3));
	const FChiffonCpuSkinData Skin = MakeCpuTestSkin(*Data);
	constexpr float Dt = 1.f / 60.f;
	constexpr int32 Tip = 7, FarTip = 16;
	auto Solve = [&](const FChiffonFrame& Frame, const FChiffonCpuResult* Last)
	{
		return SolveChiffonCpu(*Data, Skin, {}, Frame, Dt, Last, true, true, false);
	};
	auto Settle = [&](FChiffonFrame& Frame, int32 Steps, TFunction<void(int32)> Before = {})
	{
		TSharedPtr<const FChiffonCpuResult> History;
		for (int32 I = 0; I < Steps; ++I)
		{
			if (Before) Before(I);
			History = Solve(Frame, History.Get());
			if (!History) return History;
		}
		return History;
	};
	auto Extras = [](float Inertia, float MaxSpeed, float Friction, float Clearance, float Radius)
	{
		TArray<FChiffonGroupMotionLimits> Out;
		Out.Init(FChiffonGroupMotionLimits{.AngularInertia = Inertia, .MaxAngularSpeedRadPerSec = MaxSpeed,
			.CollisionFriction = Friction, .BackstopClearanceCm = Clearance, .BackstopRadiusCm = Radius}, 2);
		return Out;
	};

	// Backstop: gravity into the surface (-Y). Plane keeps the tip above the skin; a sphere of radius 2 keeps it outside that sphere.
	{
		FChiffonFrame Frame = MakeCpuTestFrame();
		const auto Free = Settle(Frame, 10);
		Frame.GroupMotionLimits = Extras(0, 0, 0, 0, 0);
		const auto Plane = Settle(Frame, 10);
		Frame.GroupMotionLimits = Extras(0, 0, 0, 0, 2);
		const auto Sphere = Settle(Frame, 10);
		if (!TestTrue(TEXT("Valid CPU backstop results"), Free && Plane && Sphere)) return false;
		const FVector3f Target = Data->RestPositions[Tip];
		const float FreeDepth = Free->Positions[Tip].Y - Target.Y, PlaneDepth = Plane->Positions[Tip].Y - Target.Y;
		const float SphereGap = (Sphere->Positions[Tip] - (Target - FVector3f(0, 2, 0))).Size() - 2.f;
		AddInfo(FString::Printf(TEXT("CPU tip below the skin: %.3f cm free, %.5f cm plane; outside the sphere by %.5f cm"), FreeDepth, PlaneDepth, SphereGap));
		TestTrue(TEXT("CPU: without the backstop the tip sinks"), FreeDepth < -0.5f);
		TestTrue(TEXT("CPU: the plane backstop holds the tip at the surface"), PlaneDepth > -1.e-3f);
		TestTrue(TEXT("CPU: the sphere backstop holds the tip outside the sphere"), SphereGap > -1.e-3f);

		// Unsimulated body vertices outside the cloth 1-ring must not be skinned on CPU Async when only the backstop is enabled.
		auto PartialData = MakeShared<FChiffonSimulationData, ESPMode::ThreadSafe>(*Data);
		PartialData->RenderToParticle.Add(INDEX_NONE);
		PartialData->CornerRanges.Emplace(PartialData->Corners.Num(), 0);
		PartialData->NormalSigns.Add(1.f);
		FChiffonCpuSkinData PartialSkin = Skin;
		PartialSkin.Positions.Add(FVector3f::ZeroVector);
		PartialSkin.Ranges.Emplace(PartialSkin.Influences.Num(), 1);
		PartialSkin.Influences.Add((99u << 16) | 65535u); // Invalid bone index if touched.
		FChiffonCpuScratch ReusedScratch;
		TSharedPtr<const FChiffonCpuResult> Reused;
		for (int32 I = 0; I < 10; ++I)
		{
			Reused = SolveChiffonCpu(*PartialData, PartialSkin, {}, Frame, Dt, Reused.Get(), true, true, false, &ReusedScratch);
			if (!Reused) break;
		}
		TestTrue(TEXT("CPU: backstop skips unsimulated vertices outside the 1-ring and matches full skinning"),
			Reused && Reused->Positions == Sphere->Positions);
	}
	// Friction: a big sphere under the strips, gravity into it and to the side (-X).
	{
		FChiffonFrame Frame = MakeCpuTestFrame();
		Frame.SolverGroups[0] = Frame.SolverGroups[2] = FVector4f(-400, -980, 0, 0.02f);
		Frame.Capsules = { FVector4f(0.5f, -100, -1, 100), FVector4f(0.5f, -100, -1, 0), FVector4f(100.5f, -100, -1, 100), FVector4f(100.5f, -100, -1, 0) };
		Frame.MotionGroups = { FVector4f(1, 0, 0, 1), FVector4f(1, 0, 1, 1) };
		Frame.CapsulePushOutIterations = 2;
		const auto Slide = Settle(Frame, 20);
		Frame.GroupMotionLimits = Extras(0, 0, 1, -1, 0);
		const auto Stick = Settle(Frame, 20);
		if (!TestTrue(TEXT("Valid CPU friction results"), Slide && Stick)) return false;
		const float SlideX = Data->RestPositions[Tip].X - Slide->Positions[Tip].X, StickX = Data->RestPositions[Tip].X - Stick->Positions[Tip].X;
		AddInfo(FString::Printf(TEXT("CPU tip slid %.3f cm without friction, %.3f cm with friction 1"), SlideX, StickX));
		TestTrue(TEXT("CPU: without friction the tip slides"), SlideX > 0.5f);
		TestTrue(TEXT("CPU: friction holds the tip"), StickX < SlideX * 0.5f);
	}
	// Rotation: one turn of 0.02 rad about Z. Without inertia nothing changes; with it the far strip lags (-Y);
	// beyond Teleport Angle the solver resets.
	{
		FChiffonFrame Frame = MakeCpuTestFrame();
		Frame.SolverGroups[0] = Frame.SolverGroups[2] = FVector4f(0, 0, 0, 0.05f);
		auto Turned = [&](float Inertia, float TeleportAngle)
		{
			Frame.GroupMotionLimits = Extras(Inertia, 0, 0, -1, 0);
			Frame.TeleportAngle = TeleportAngle;
			return Settle(Frame, 4, [&](int32 I) { Frame.Transform = FTransform(FQuat(FVector::UpVector, I == 3 ? 0.02 : 0.0)); });
		};
		const auto Follow = Turned(0, 0), Lag = Turned(1, 0), Teleport = Turned(1, 0.01f);
		if (!TestTrue(TEXT("Valid CPU rotation results"), Follow && Lag && Teleport)) return false;
		const float LagY = Lag->Positions[FarTip].Y - Follow->Positions[FarTip].Y;
		AddInfo(FString::Printf(TEXT("CPU far tip lag along Y: %.3f cm"), LagY));
		TestFalse(TEXT("CPU: a turn without inertia does not reset"), Follow->bReset);
		TestTrue(TEXT("CPU: Rotation Inertia makes the far strip lag"), LagY < -0.5f);
		TestTrue(TEXT("CPU: a turn beyond Teleport Angle resets"), Teleport->bReset);
	}
	return !HasAnyErrors();
}

#endif
