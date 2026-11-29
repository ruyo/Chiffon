#include "ChiffonSimulation.h"
#include "ChiffonDeformer.h"
#include "ChiffonSetting.h"
#include "ChiffonCookCache.h"
#include "AssetCompilingManager.h"
#include "Components/SkeletalMeshComponent.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

namespace
{
// Four sheets, two belonging to the self-colliding group and two to another
// group. The latter are intentionally unrelated: typical one-mesh characters
// also contain surfaces/particles that do not participate in this contact.
/** Edge contact mode RunCollisionSheets gives the first group when Mode == 2 (1 every edge, 2 borders and folds). */
uint32 GTestEdgeContactMode = 1;

struct FCollisionTestMesh : FChiffonSimulationData
{
	FCollisionTestMesh() = default;
	explicit FCollisionTestMesh(const FChiffonSimulationData& Source) : FChiffonSimulationData(Source) {}
	TArray<FVector4f> Groups;
};

TSharedPtr<FCollisionTestMesh, ESPMode::ThreadSafe> MakeCollisionSheets(int32 Side)
{
	auto Data = MakeShared<FCollisionTestMesh, ESPMode::ThreadSafe>();
	Data->Name = TEXT("CollisionSheets");
	Data->Groups = { FVector4f(0, 0, -10, 0.05f), FVector4f(0.9f, 0, 10, 4),
		FVector4f(0, 0, -10, 0.05f), FVector4f(0.9f, 0, 10, 2) };
	Data->NumGroups = Data->Groups.Num() / 2;
	TArray<FIntPoint> Edges;
	TSet<uint64> Seen;
	for (int32 Sheet = 0; Sheet < 4; ++Sheet)
	{
		const uint32 Base = Data->Particles.Num();
		const uint32 Group = Sheet < 2 ? 0u : 1u;
		for (int32 Y = 0; Y < Side; ++Y) for (int32 X = 0; X < Side; ++X)
		{
			const uint32 P = Data->Particles.Num();
			Data->RestPositions.Emplace(X * 1.5f + Group * 150.f, Y * 1.5f, Sheet * 2.f);
			const float Mask = Y < Side / 4 ? 0.f : 1.f;
			uint32 Bits; FMemory::Memcpy(&Bits, &Mask, sizeof(Bits));
			Data->Particles.Add({ P, Group, Bits, Bits });
			Data->RenderToParticle.Add(P);
			Data->Tethers.Emplace(-1, 0);
		}
		auto Face = [&](uint32 A, uint32 B, uint32 C)
		{
			Data->Faces.Add({ A, B, C, Group + 1 });
			const uint32 Corners[] = { A, B, C };
			uint32 Owned = 0;
			for (int32 K = 0; K < 3; ++K)
			{
				const uint32 V0 = Corners[K], V1 = Corners[(K + 1) % 3];
				const uint64 Key = (uint64(FMath::Min(V0, V1)) << 32) | FMath::Max(V0, V1);
				if (!Seen.Contains(Key)) { Seen.Add(Key); Owned |= 1u << K; Edges.Emplace(V0, V1); }
			}
			Data->FaceEdges.Add(Owned);
		};
		for (int32 Y = 0; Y + 1 < Side; ++Y) for (int32 X = 0; X + 1 < Side; ++X)
		{
			const uint32 A = Base + Y * Side + X;
			Face(A, A + 1, A + Side); Face(A + 1, A + Side + 1, A + Side);
		}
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
			const float Length = FVector3f::Distance(Data->RestPositions[Pair.X], Data->RestPositions[Pair.Y]);
			Data->Constraints.Add({ { uint32(Pair.X), uint32(Pair.Y), 0, 0 }, FVector4f(Length, 0, 0, 0) });
			Edges.RemoveAt(E);
		}
		Data->ColorRanges.Emplace(Start, Data->Constraints.Num() - Start);
	}
	Data->NumDistanceColors = Data->ColorRanges.Num();
	TArray<TArray<uint32>> Adj;
	Adj.SetNum(Data->Particles.Num());
	for (int32 C = 0; C < Data->Constraints.Num(); ++C)
	{
		Adj[Data->Constraints[C].Indices.X].Add(C * 4);
		Adj[Data->Constraints[C].Indices.Y].Add(C * 4 + 1);
	}
	for (const auto& List : Adj)
	{
		Data->AdjacencyRanges.Add({ uint32(Data->Adjacency.Num()), uint32(List.Num()), 0, 0 });
		Data->Adjacency.Append(List);
	}
	return Data;
}

FChiffonFrame MakeCollisionFrame(const FCollisionTestMesh& Data, int32 Mode)
{
	FChiffonFrame Frame;
	Frame.Iterations = 4; Frame.bColored = true;
	Frame.SolverGroups = Data.Groups;
	Frame.MotionGroups = { FVector4f(1, 0, 0, 0), FVector4f(1, 0, 0, 0) };
	Frame.ShapeStiffness = { 0.4f, 1.f }; Frame.TetherSlack = { -1.f, -1.f };
	Frame.SkinPositionRanges = { FVector2f(0.4f, 0.4f), FVector2f(1.f, 1.f) };
	Frame.Thickness = { 0.5f, 0.5f };
	Frame.EdgeContacts = { Mode == 2 ? GTestEdgeContactMode : 0u, 0 };
	Frame.CollisionRules = { 0, Mode > 0 ? 1u : 0u, 0, 0, 0, 0, 0, 0 };
	Frame.bTriangleCollision = Mode > 0;
	return Frame;
}

struct FCollisionRun
{
	TArray<TArray<FVector4f>> Positions;
	TArray<double> Milliseconds;
	TArray<TArray<double>> PassMilliseconds;
	TArray<uint64> Counters;
	FChiffonCollisionWork Work;
	bool bOK = true;
};

FCollisionRun RunCollisionSheets(TSharedPtr<const FCollisionTestMesh, ESPMode::ThreadSafe> Data,
	int32 Side, int32 Mode, bool bCompact, bool bAnimateRules, int32 Frames, bool bCache = false, int32 Capacity = 64, bool bCounters = false, bool bFastMotion = false, float Margin = 1.f, int32 Iterations = 4, bool bStable = false, bool bFreeContact = false, float Thickness = 0.5f, float GravityZ = 0.f, bool bCapsuleFixture = false, float StretchSlack = -1.f, bool bJacobi = false, int32 EdgeFixture = 0, bool bCCD = true, int32 EdgeSolver = 2, int32 EdgeCapacity = 64, const FChiffonFrame* AssetFrame = nullptr, bool bPassTiming = false)
{
	IConsoleVariable* ContactSolver = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.ContactSolver"));
	const FName TestTag(TEXT("ChiffonCollisionTest"));
	ContactSolver->Set(bStable ? 1 : 0, ECVF_SetByConsole, TestTag);
	FCollisionRun Result;
	Result.Counters.Init(0, 18);
	IConsoleVariable* EdgeMode=IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.EdgeContactSolver"));
	IConsoleVariable* EdgeLimit=IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.EdgeCandidateCapacity"));
	EdgeMode->Set(EdgeSolver,ECVF_SetByConsole,TestTag); EdgeLimit->Set(EdgeCapacity,ECVF_SetByConsole,TestTag);
	IConsoleVariable* CacheMargin = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.CandidateMargin"));
	CacheMargin->Set(Margin, ECVF_SetByConsole, TestTag);
	IConsoleVariable* CacheSwitch = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.CandidateCache"));
	IConsoleVariable* CacheCapacity = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.CandidateCapacity"));
	CacheSwitch->Set(bCache ? 1 : 0, ECVF_SetByConsole, TestTag);
	CacheCapacity->Set(Capacity, ECVF_SetByConsole, TestTag);
	IConsoleVariable* Switch = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.CompactCollision"));
	Switch->Set(bCompact ? 1 : 0, ECVF_SetByConsole, TestTag);
	ENQUEUE_RENDER_COMMAND(ChiffonCollisionTest)([&](FRHICommandListImmediate& RHICmdList)
	{
		FChiffonFrame Frame = MakeCollisionFrame(*Data, Mode);
		Frame.Iterations = Iterations;
		Frame.ContinuousContacts = { bCCD ? 1u : 0u, 0u };
		Frame.bColored = !bJacobi; Frame.TetherSlack={StretchSlack,StretchSlack};
		Frame.Thickness = { Thickness, Thickness };
		if (bFreeContact)
		{
			Frame.ShapeStiffness = { 0.f, 1.f };
			Frame.SolverGroups[0] = FVector4f(0, 0, 0, 0);
			Frame.SolverGroups[1].Z = 1000;
		}
		if (GravityZ!=0) Frame.SolverGroups[0].Z=GravityZ;
		if (bCapsuleFixture) { Frame.Capsules={FVector4f(0,0,0,2.5f),FVector4f(0,0,0,0)}; Frame.MotionGroups[0].W=1; }
		if (AssetFrame) Frame = *AssetFrame;
		TArray<TUniquePtr<FChiffonPassTiming>> PassTimings;
		FChiffonSimulationState State;
		const uint32 Count = Data->Particles.Num();
		auto Pool = RHICreateRenderQueryPool(RQT_AbsoluteTime, Frames * 2);
		TArray<FRHIPooledRenderQuery> Queries;
		TArray<TUniquePtr<FRHIGPUBufferReadback>> Readbacks, CounterReadbacks;
		for (int32 Tick = 0; Tick < Frames; ++Tick)
		{
			if (bAnimateRules)
			{
				// Exercise invalidation without rebuilding topology or resetting particles.
				Frame.CollisionRules[1] = Tick >= 8 && Tick < 12 ? 0u : 1u;
				Frame.ShapeStiffness[0] = Tick >= 16 && Tick < 20 ? 1.f : 0.4f;
				Frame.SolverGroups[1].Z = Tick >= 24 && Tick < 28 ? 0.f : 10.f;
				Frame.EdgeContacts[0] = Mode == 2 && Tick % 8 < 4 ? GTestEdgeContactMode : 0u;
				Frame.CollisionRules[2] = Tick >= 4 && Tick < 8 ? 1u : 0u; // Contact with a fully pinned target group.
				Frame.CollisionRules[6] = Tick >= 12 && Tick < 16 ? 1u : 0u;
				Frame.ShapeStiffness[1] = Tick >= 12 && Tick < 16 ? 0.4f : 1.f;
			}
			if (!AssetFrame)
				for (int32 G=0; G<Frame.ShapeStiffness.Num(); ++G) Frame.SkinPositionRanges[G] = FVector2f(Frame.ShapeStiffness[G], Frame.ShapeStiffness[G]);
			if (bFastMotion) Frame.SolverGroups[0].X = 3000.f * FMath::Sin(Tick * 0.3f);
			if (Side == 0)
			{
				if (!AssetFrame) Frame.ShapeStiffness[0] = 0.633065f;
				Frame.Transform.SetLocation(FVector(21.f * FMath::Sin(Tick / 60.f * UE_TWO_PI / 1.2f),0,0));
			}
			TArray<FVector4f> Skin;
			for (uint32 P = 0; P < Count; ++P)
			{
				FVector3f X = Data->RestPositions[P];
				if (EdgeFixture==3 && P>=2) X.Z+=Tick*6.f;
				if (EdgeFixture==4 && P<2) X.Z=0.25f;
				// Sheet 1 approaches sheet 0 and folds under the animated pose.
				if (Side > 0 && P / (Side * Side) == 1) X.Z = 0.25f + 0.1f * FMath::Sin(X.X * 0.1f + Tick * 0.1f);
				X.X += 0.1f * FMath::Sin(Tick * 0.1f);
				Skin.Emplace(X, 1);
			}
			FRDGBuilder GraphBuilder(RHICmdList);
			auto* Targets = CreateStructuredBuffer(GraphBuilder, TEXT("CollisionTest.Skin"), sizeof(FVector4f), Skin.Num(), Skin.GetData(), Skin.Num() * sizeof(FVector4f));
			auto* Output = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(4, Count * 3), TEXT("CollisionTest.Output"));
			GraphBuilder.ConvertToExternalBuffer(Output); // Keep the production output pass in the measured graph.
			auto* Tangents = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(8, Count * 2), TEXT("CollisionTest.Tangents"));
			Queries.Add(Pool->AllocateQuery()); Queries.Add(Pool->AllocateQuery());
			FRHIRenderQuery* Begin = Queries[2 * Tick].GetQuery();
			FRHIRenderQuery* End = Queries[2 * Tick + 1].GetQuery();
			GraphBuilder.AddPass(RDG_EVENT_NAME("CollisionTest.Begin"), ERDGPassFlags::None,
				[Begin](FRHICommandList& Cmd) { Cmd.EndRenderQuery(Begin); });
			State.LastFrame = MAX_uint64;
			if (bPassTiming)
			{
				auto Timing = MakeUnique<FChiffonPassTiming>();
				Timing->Pool = RHICreateRenderQueryPool(RQT_AbsoluteTime);
				Frame.PassTiming = Timing.Get();
				PassTimings.Add(MoveTemp(Timing));
			}
			FRDGBufferRef Counters = nullptr;
			AddChiffonSimulationPasses(GraphBuilder, ERHIFeatureLevel::SM6, State, Data, Targets, Output, Tangents, nullptr, 1.f / 60.f, Tick == 0, Frame, bCounters ? &Counters : nullptr);
			GraphBuilder.AddPass(RDG_EVENT_NAME("CollisionTest.End"), ERDGPassFlags::None,
				[End](FRHICommandList& Cmd) { Cmd.EndRenderQuery(End); });
			auto Readback = MakeUnique<FRHIGPUBufferReadback>(TEXT("CollisionTest.Readback"));
			AddEnqueueCopyPass(GraphBuilder, Readback.Get(), GraphBuilder.RegisterExternalBuffer(State.Positions), Count * sizeof(FVector4f));
			if (bCounters)
			{
				auto CounterReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("CollisionTest.Counters"));
				AddEnqueueCopyPass(GraphBuilder, CounterReadback.Get(), Counters, 18 * sizeof(uint32));
				CounterReadbacks.Add(MoveTemp(CounterReadback));
			}
			GraphBuilder.Execute();
			Readbacks.Add(MoveTemp(Readback));
		}
		RHICmdList.SubmitAndBlockUntilGPUIdle();
		for (int32 Tick = 0; Tick < Frames; ++Tick)
		{
			uint64 Begin = 0, End = 0;
			const bool bTime = RHIGetRenderQueryResult(Queries[2 * Tick].GetQuery(), Begin, true) &&
				RHIGetRenderQueryResult(Queries[2 * Tick + 1].GetQuery(), End, true) && End >= Begin;
			Result.bOK &= bTime && Readbacks[Tick]->IsReady();
			if (!Result.bOK) break;
			Result.Milliseconds.Add(double(End - Begin) / 1000.0);
			auto& PassTimes = Result.PassMilliseconds.AddDefaulted_GetRef();
			PassTimes.Init(0., ChiffonPassCount);
			if (bPassTiming)
			{
				const auto& Timing = *PassTimings[Tick];
				for (int32 Q = 0; Q < Timing.Types.Num(); ++Q)
				{
					uint64 A = 0, B = 0;
					const bool bReady = RHIGetRenderQueryResult(Timing.Queries[Q * 2].GetQuery(), A, true) &&
						RHIGetRenderQueryResult(Timing.Queries[Q * 2 + 1].GetQuery(), B, true) && B >= A;
					Result.bOK &= bReady;
					if (bReady) PassTimes[Timing.Types[Q]] += double(B - A) / 1000.;
				}
			}
			const auto* P = static_cast<const FVector4f*>(Readbacks[Tick]->Lock(Count * sizeof(FVector4f)));
			Result.Positions.AddDefaulted_GetRef().Append(P, Count);
			Readbacks[Tick]->Unlock();
			if (bCounters)
			{
				if (!CounterReadbacks[Tick]->IsReady()) { Result.bOK = false; break; }
				const auto* Values = static_cast<const uint32*>(CounterReadbacks[Tick]->Lock(18 * sizeof(uint32)));
				for (int32 C = 0; C < 18; ++C) Result.Counters[C] += Values[C];
				CounterReadbacks[Tick]->Unlock();
			}
		}
		Result.Work = State.CollisionWork;
		Result.Work.Buffer.SafeRelease();
	});
	FlushRenderingCommands();
	ContactSolver->Unset(ECVF_SetByConsole, TestTag);
	Switch->Unset(ECVF_SetByConsole, TestTag);
	CacheSwitch->Unset(ECVF_SetByConsole, TestTag);
	CacheCapacity->Unset(ECVF_SetByConsole, TestTag);
	CacheMargin->Unset(ECVF_SetByConsole, TestTag);
	EdgeMode->Unset(ECVF_SetByConsole,TestTag); EdgeLimit->Unset(ECVF_SetByConsole,TestTag);
	FlushRenderingCommands();
	return Result;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCollisionWorkTest, "Chiffon.Solver.CollisionWork", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonCollisionWorkTest::RunTest(const FString& Parameters)
{
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6) || !GSupportsTimestampRenderQueries)
	{
		AddError(TEXT("Collision work validation requires an SM6 GPU with timestamp queries."));
		return false;
	}
	const auto Data = MakeCollisionSheets(8);
	FChiffonFrame Frame = MakeCollisionFrame(*Data, 2);
	FChiffonCollisionWork Work;
	TestTrue(TEXT("Initial work built"), UpdateChiffonCollisionWork(*Data, Frame, Work));
	TestEqual(TEXT("Unrelated faces excluded, including pinned faces retained as targets"), Work.HashFaces.Y, Data->Faces.Num() / 2);
	TestEqual(TEXT("Pinned receivers excluded"), Work.Particles.Y, 96);
	TestFalse(TEXT("Stable settings reuse cache"), UpdateChiffonCollisionWork(*Data, Frame, Work));
	Frame.Thickness[0] = 1.f; Frame.ShapeStiffness[0] = 0.6f; Frame.SolverGroups[1].W = 8;
	TestFalse(TEXT("Continuous parameters reuse cache"), UpdateChiffonCollisionWork(*Data, Frame, Work));
	Frame.SkinPositionRanges[0] = FVector2f(1.f, 1.f);
	TestTrue(TEXT("Exact skinning invalidates receivers"), UpdateChiffonCollisionWork(*Data, Frame, Work));
	TestEqual(TEXT("Kinematic receivers excluded"), Work.Particles.Y, 0);
	const auto NoContact = RunCollisionSheets(Data, 8, 0, false, false, 32);
	if (!TestTrue(TEXT("No-contact reference"), NoContact.bOK && NoContact.Positions.Num() == 32)) return false;
	for (int32 Mode : { 1, 2 })
	{
		const auto Baseline = RunCollisionSheets(Data, 8, Mode, false, true, 32);
		const auto Compact = RunCollisionSheets(Data, 8, Mode, true, true, 32);
		if (!TestTrue(TEXT("GPU readbacks and timers"), Baseline.bOK && Compact.bOK && Baseline.Positions.Num() == 32 && Compact.Positions.Num() == 32)) return false;
		float Error = 0, ContactEffect = 0;
		for (int32 T = 0; T < 32; ++T) for (int32 P = 0; P < Data->Particles.Num(); ++P)
		{
			const FVector3f A(Baseline.Positions[T][P]), B(Compact.Positions[T][P]);
			if (!TestFalse(TEXT("Finite positions"), A.ContainsNaN() || B.ContainsNaN())) return false;
			Error = FMath::Max(Error, FVector3f::Distance(A, B));
			if (T < 8) ContactEffect = FMath::Max(ContactEffect, FVector3f::Distance(B, FVector3f(NoContact.Positions[T][P])));
		}
		AddInfo(FString::Printf(TEXT("Collision work mode=%d maxPositionDifferenceCm=%.8f cacheRebuilds=%u"), Mode, Error, Compact.Work.Rebuilds));
		TestTrue(TEXT("Compaction preserves contacts and dynamic settings within 0.01 cm"), Error < 0.01f);
		TestTrue(TEXT("Fixture actually exercises contact"), ContactEffect > 0.01f);
		TestTrue(TEXT("Live changes rebuilt dispatch lists"), Compact.Work.Rebuilds > 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCoarseStretchTest, "Chiffon.Solver.CoarseStretchTopology", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonCoarseStretchTest::RunTest(const FString& Parameters)
{
	FChiffonCookedData Cook;
	// Two nearly coincident but disconnected panels. The first four edges bend slightly in the rest pose.
	for (int32 Panel = 0; Panel < 2; ++Panel)
	{
		const int32 Base = Cook.Particles.Num();
		for (int32 Row = 0; Row < 7; ++Row)
		{
			for (int32 Side = 0; Side < 2; ++Side)
			{
				FChiffonParticle& P = Cook.Particles.AddDefaulted_GetRef();
				P.Group = 0; P.RenderVertex = Cook.RenderToParticle.Num();
				P.Position = FVector3f(Row, Side, 0.1f*Panel + (Row % 2) * 0.1f);
				Cook.RenderToParticle.Add(P.RenderVertex);
			}
			if (Row > 0)
			{
				const int32 A = Base + 2*(Row-1);
				Cook.Triangles.Emplace(A, A+2, A+1);
				Cook.Triangles.Emplace(A+2, A+3, A+1);
			}
		}
	}
	FChiffonCookTopology Topology;
	if (!TestTrue(TEXT("Build two surface panels"), Cook.BuildTopology(1, Topology))) return false;
	const int32 N = Cook.Particles.Num();
	const int32 Levels = Topology.CoarseRanges.Num() / N;
	TestTrue(TEXT("At least two levels on the strip"), Levels >= 2);
	TestEqual(TEXT("One sweep is local"), Topology.StretchLevelsForBudget(1,N), 0);
	TestEqual(TEXT("Four sweeps start with two coarse levels"), Topology.StretchLevelsForBudget(4,N), 2);
	TestEqual(TEXT("Eight sweeps use available levels"), Topology.StretchLevelsForBudget(8,N), Levels);
	bool bBlendedChild = false, bSurfaceLength = false;
	for (int32 Row = 0; Row < Topology.CoarseRanges.Num(); ++Row)
	{
		const int32 P = Row % N;
		const auto& Range = Topology.CoarseRanges[Row];
		float Sum = 0;
		for (uint32 K = 0; K < Range.Y; ++K)
		{
			const uint32 Entry = Range.X + 2*K;
			const int32 Parent = Topology.CoarseAdjacency[Entry];
			TestEqual(TEXT("Parents stay on their own panel"), P/14, Parent/14);
			float Weight;
			FMemory::Memcpy(&Weight, &Topology.CoarseAdjacency[Entry+1], sizeof(Weight));
			TestTrue(TEXT("Positive interpolation weight"), Weight > 0);
			Sum += Weight;
		}
		if (Range.Y) TestTrue(TEXT("Normalized prolongation"), FMath::IsNearlyEqual(Sum, 1.f, 1.e-5f));
		bBlendedChild |= Range.Y > 1;
		for (uint32 K = 0; K < Range.W; ++K)
		{
			const uint32 Entry = Range.Z + 2*K;
			const int32 Other = Topology.CoarseAdjacency[Entry];
			float Length;
			FMemory::Memcpy(&Length, &Topology.CoarseAdjacency[Entry+1], sizeof(Length));
			TestEqual(TEXT("No shortcut between panels"), P/14, Other/14);
			const float Chord = FVector3f::Distance(Cook.Particles[P].Position, Cook.Particles[Other].Position);
			TestTrue(TEXT("Rest pose satisfies coarse limit"), Length + 1.e-5f >= Chord);
			bSurfaceLength |= Length > Chord + 1.e-4f;
		}
	}
	TestTrue(TEXT("Coarse surface paths preserve slack in folds"), bSurfaceLength);
	TestTrue(TEXT("Children interpolate more than one parent"), bBlendedChild);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonMeshPushOutBudgetTest, "Chiffon.Solver.MeshPushOutBudget", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonMeshPushOutBudgetTest::RunTest(const FString& Parameters)
{
	const auto Data = MakeCollisionSheets(8);
	auto Frame = MakeCollisionFrame(*Data, 1);
	Frame.Iterations = 1;
	auto Simulate = [&](int32 Sweeps)
	{
		Frame.MeshPushOutIterations = Sweeps;
		return RunCollisionSheets(Data, 8, 1, false, false, 8, false, 64, true, false, 1.f, 1, true,
			false, 0.5f, 0.f, false, -1.f, false, 0, true, 2, 64, &Frame);
	};
	const auto Off = Simulate(0);
	if (!TestTrue(TEXT("Disabled contacts read back"), Off.bOK && Off.Positions.Num() == 8)) return false;
	TestEqual(TEXT("Zero budget generates no contacts"), Off.Counters[8], uint64(0));
	for (int32 Sweeps : {1, 3})
	{
		const auto On = Simulate(Sweeps);
		if (!TestTrue(TEXT("Enabled contacts read back"), On.bOK && On.Positions.Num() == 8)) return false;
		TestTrue(TEXT("Enabled contacts found"), On.Counters[8] > 0);
		float MaxChange = 0;
		for (int32 T = 0; T < On.Positions.Num(); ++T)
			for (int32 P = 0; P < Data->Particles.Num(); ++P)
			{
				const FVector3f Change(On.Positions[T][P] - Off.Positions[T][P]);
				if (!TestFalse(TEXT("Finite contact position"), Change.ContainsNaN())) return false;
				MaxChange = FMath::Max(MaxChange, Change.Size());
			}
		TestTrue(TEXT("Contact sweeps separate the sheets"), MaxChange > 0.01f);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCollisionBenchmark, "Chiffon.Solver.CollisionBenchmark", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonCollisionBenchmark::RunTest(const FString& Parameters)
{
	FString Path;
	if (!FParse::Value(FCommandLine::Get(), TEXT("ChiffonCollisionBenchmark="), Path))
	{
		AddInfo(TEXT("Pass -ChiffonCollisionBenchmark=<absolute csv path> to measure the 10,000-particle synthetic workload."));
		return true;
	}
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6) || !GSupportsTimestampRenderQueries) return false;
	const auto Data = MakeCollisionSheets(50);
	FString CSV = TEXT("round,mode,compact,frame,gpu_ms\n");
	AddInfo(FString::Printf(TEXT("Collision benchmark GPU=%s particles=%d faces=%d constraints=%d; excludes character skinning and normals; warmup=16 frames per mode/path plus first 8 frames of each sample"), *GRHIAdapterName, Data->Particles.Num(), Data->Faces.Num(), Data->Constraints.Num()));
	// Warm every mode and permutation before collecting any samples. The first
	// frames after loading can include driver pipeline creation and clock ramp-up.
	for (int32 Mode = 0; Mode < 3; ++Mode) for (bool Compact : { false, true })
		if (!RunCollisionSheets(Data, 50, Mode, Compact, false, 16).bOK) return false;
	// Alternate order to reduce bias from shader warmup, clocks and thermal drift.
	for (int32 Round = 0; Round < 3; ++Round) for (int32 Mode = 0; Mode < 3; ++Mode) for (int32 Order = 0; Order < 2; ++Order)
	{
		const bool bCompact = (Order ^ (Round & 1)) != 0;
		const auto Run = RunCollisionSheets(Data, 50, Mode, bCompact, false, 32);
		if (!TestTrue(TEXT("Benchmark GPU readback"), Run.bOK && Run.Milliseconds.Num() == 32)) return false;
		uint32 Edges = 0;
		for (const auto& Range : Run.Work.EdgeRanges) Edges += Range.Y;
		if (Round == 0 && bCompact && Mode > 0)
			AddInfo(FString::Printf(TEXT("Collision work counts hashFaces=%d/%d movingFaces=%d/%d particles=%d/%d edges=%u/%d rebuilds=%u"),
				Run.Work.HashFaces.Y, Data->Faces.Num(), Run.Work.MovingFaces.Y, Data->Faces.Num(), Run.Work.Particles.Y, Data->Particles.Num(), Edges, Data->Constraints.Num(), Run.Work.Rebuilds));
		TArray<double> Times;
		for (int32 T = 8; T < Run.Milliseconds.Num(); ++T)
		{
			Times.Add(Run.Milliseconds[T]);
			CSV += FString::Printf(TEXT("%d,%d,%d,%d,%.6f\n"), Round, Mode, bCompact, T, Run.Milliseconds[T]);
		}
		Times.Sort();
		AddInfo(FString::Printf(TEXT("Collision benchmark round=%d mode=%d compact=%d medianMs=%.4f p95Ms=%.4f"), Round, Mode, bCompact, Times[Times.Num() / 2], Times[FMath::FloorToInt((Times.Num() - 1) * 0.95)]));
	}
	return TestTrue(TEXT("Benchmark CSV saved"), FFileHelper::SaveStringToFile(CSV, *Path));
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCandidateCacheTest, "Chiffon.Solver.CandidateCache", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonCandidateCacheTest::RunTest(const FString& Parameters)
{
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6) || !GSupportsTimestampRenderQueries) return false;
	const auto Data = MakeCollisionSheets(8);
	const auto SingleIteration = RunCollisionSheets(Data, 8, 1, false, false, 4, true, 64, true, false, 1.f, 1);
	TestTrue(TEXT("Single-iteration path skips cache overhead"), SingleIteration.bOK && SingleIteration.Counters[4] == 0 && SingleIteration.Counters[5] == 0);
	for (int32 Mode : { 1, 2 }) for (bool Fast : { false, true })
	{
		const auto Baseline = RunCollisionSheets(Data, 8, Mode, false, true, 32, false, 64, true, Fast);
		if (!TestTrue(TEXT("Baseline readback"), Baseline.bOK && Baseline.Positions.Num() == 32)) return false;
		for (int32 Capacity : { 1, 64, 128, 256 })
		{
			const auto Cached = RunCollisionSheets(Data, 8, Mode, Capacity == 128, true, 32, true, Capacity, true, Fast, Capacity == 256 ? 0.001f : 1.f);
			if (!TestTrue(TEXT("Cached readback"), Cached.bOK && Cached.Positions.Num() == 32)) return false;
			float Error = 0;
			for (int32 T = 0; T < 32; ++T) for (int32 P = 0; P < Data->Particles.Num(); ++P)
			{
				const FVector3f A(Baseline.Positions[T][P]), B(Cached.Positions[T][P]);
				if (!TestFalse(TEXT("Finite cached positions"), A.ContainsNaN() || B.ContainsNaN())) return false;
				Error = FMath::Max(Error, FVector3f::Distance(A, B));
			}
			AddInfo(FString::Printf(TEXT("Candidate cache mode=%d fast=%d capacity=%d errorCm=%.8f reused=%llu rebuilt=%llu fallback=%llu nodes=%llu contacts=%llu surfaceMotion=%llu queryMoved=%llu"),
				Mode, Fast, Capacity, Error, Cached.Counters[4], Cached.Counters[5], Cached.Counters[6], Cached.Counters[7], Cached.Counters[2], Cached.Counters[8], Cached.Counters[9]));
			TestTrue(TEXT("Cache and overflow preserve contact output within 0.01 cm"), Error < 0.01f);
			TestTrue(TEXT("Fixture exercises self contact"), Cached.Counters[2] > 0);
			TestTrue(TEXT("Cache has rebuilt"), Cached.Counters[5] > 0);
			if (Capacity == 1) TestTrue(TEXT("Overflow performs full search"), Cached.Counters[10] > 0);
			else if (Capacity == 64 || Capacity == 128) TestTrue(TEXT("Candidates reused on GPU"), Cached.Counters[4] > 0);
			else TestTrue(TEXT("Target leaving the envelope uses full search"), Cached.Counters[8] > 0);
			if (Fast) TestTrue(TEXT("Moving queries rebuild their neighborhoods"), Cached.Counters[9] > 0);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCandidateBenchmark, "Chiffon.Solver.CandidateBenchmark", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonCandidateBenchmark::RunTest(const FString& Parameters)
{
	FString Path;
	if (!FParse::Value(FCommandLine::Get(), TEXT("ChiffonCandidateBenchmark="), Path))
	{
		AddInfo(TEXT("Pass -ChiffonCandidateBenchmark=<absolute csv path> for 10,000-particle cache A/B timings."));
		return true;
	}
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6) || !GSupportsTimestampRenderQueries) return false;
	const auto Data = MakeCollisionSheets(50);
	FString CSV = TEXT("round,mode,cache,frame,gpu_ms\n");
	AddInfo(FString::Printf(TEXT("Candidate benchmark GPU=%s particles=10000; compact dispatch OFF; no skinning/normals; capacity=64; counters OFF for timings"), *GRHIAdapterName));
	for (int32 Mode = 0; Mode < 3; ++Mode) for (bool Cache : { false, true })
		if (!RunCollisionSheets(Data, 50, Mode, false, false, 16, Cache).bOK) return false;
	for (int32 Round = 0; Round < 3; ++Round) for (int32 Mode = 0; Mode < 3; ++Mode) for (int32 Order = 0; Order < 2; ++Order)
	{
		const bool Cache = (Order ^ (Round & 1)) != 0;
		const auto Run = RunCollisionSheets(Data, 50, Mode, false, false, 32, Cache);
		if (!TestTrue(TEXT("Candidate benchmark readback"), Run.bOK && Run.Milliseconds.Num() == 32)) return false;
		TArray<double> Times;
		for (int32 T = 8; T < 32; ++T)
		{
			Times.Add(Run.Milliseconds[T]);
			CSV += FString::Printf(TEXT("%d,%d,%d,%d,%.6f\n"), Round, Mode, Cache, T, Run.Milliseconds[T]);
		}
		Times.Sort();
		AddInfo(FString::Printf(TEXT("Candidate benchmark round=%d mode=%d cache=%d medianMs=%.4f p95Ms=%.4f"), Round, Mode, Cache, Times[12], Times[22]));
	}
	// Separate instrumented run; atomic diagnostic counters are absent above.
	const auto Stats = RunCollisionSheets(Data, 50, 2, false, false, 32, true, 64, true);
	if (!Stats.bOK) return false;
	AddInfo(FString::Printf(TEXT("Candidate benchmark cache stats reused=%llu rebuilt=%llu fallback=%llu bucketNodes=%llu surfaceMotion=%llu queryMoved=%llu overflow=%llu"), Stats.Counters[4], Stats.Counters[5], Stats.Counters[6], Stats.Counters[7], Stats.Counters[8], Stats.Counters[9], Stats.Counters[10]));
	return TestTrue(TEXT("Candidate benchmark CSV saved"), FFileHelper::SaveStringToFile(CSV, *Path));
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonContactTest, "Chiffon.Solver.Contacts", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonContactTest::RunTest(const FString& Parameters)
{
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6)) return false;
	for (bool bPinnedFace : { false, true })
	{
		auto Data = MakeShared<FCollisionTestMesh, ESPMode::ThreadSafe>();
		Data->Name = TEXT("PointFaceContact");
		Data->Groups = { FVector4f(0,0,0,0), FVector4f(0,0,1000,4), FVector4f(0,0,0,0), FVector4f(0,0,1000,4) };
		Data->NumGroups = Data->Groups.Num() / 2;
		Data->RestPositions = { FVector3f(0,0,0), FVector3f(0.3f,0.3f,2), FVector3f(2,0,0), FVector3f(0,2,0) };
		for (uint32 I=0; I<4; ++I)
		{
			const float Mask = bPinnedFace && I!=1 ? 0.f : 1.f;
			uint32 Bits; FMemory::Memcpy(&Bits,&Mask,sizeof(Bits));
			Data->Particles.Add({I,0,Bits,Bits}); Data->RenderToParticle.Add(I);
			Data->AdjacencyRanges.Add({0,0,0,0}); Data->Tethers.Emplace(-1,0);
		}
		Data->Faces.Add({0,2,3,1}); Data->FaceEdges.Add(7);
		const auto Run = RunCollisionSheets(Data,1,1,false,false,12,false,64,true,false,1,4,true,true);
		if (!TestTrue(TEXT("Contact GPU readback"), Run.bOK && Run.Positions.Num()==12)) return false;
		TestTrue(TEXT("Active contacts generated"), Run.Counters[8]>0);
		const auto& First=Run.Positions[0]; const auto& Last=Run.Positions.Last();
		float SumFirst=0, SumLast=0;
		for (int32 I=0; I<4; ++I)
		{
			SumFirst+=First[I].Z; SumLast+=Last[I].Z;
			TestFalse(TEXT("Finite contact output"),Last[I].ContainsNaN());
			if (bPinnedFace && I!=1) TestTrue(TEXT("Kinematic face stays fixed"),FMath::Abs(Last[I].Z)<1.e-5f);
		}
		if (!bPinnedFace) TestTrue(TEXT("Bilateral contact conserves center of mass"),FMath::Abs(SumFirst-SumLast)<0.01f);
		else TestTrue(TEXT("Point separated from fixed face"),Last[1].Z>0.48f);
	}
	for (float Thickness : { 0.5f, 2.f }) for (int32 Mode : {1,2})
	{
		const auto Data=MakeCollisionSheets(12);
		const auto Run=RunCollisionSheets(Data,12,Mode,false,true,40,false,64,true,true,1,4,true,false,Thickness);
		if (!TestTrue(TEXT("Dense/moving contact readback"),Run.bOK)) return false;
		for (const auto& Frame : Run.Positions) for (int32 I=0; I<Frame.Num(); ++I)
		{
			if (!TestFalse(TEXT("No NaN under dense moving contact"),Frame[I].ContainsNaN())) return false;
			if (!TestTrue(TEXT("No runaway positions"),FVector3f(Frame[I]).Size()<1000.f)) return false;
		}
		AddInfo(FString::Printf(TEXT("Contact manifold thickness=%.2f built=%llu solved=%llu reduced=%llu nodes=%llu"),Thickness,Run.Counters[8],Run.Counters[4],Run.Counters[6],Run.Counters[7]));
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonContinuousContactTest, "Chiffon.Solver.ContinuousContacts", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonContinuousContactTest::RunTest(const FString& Parameters)
{
	for (int32 Layers : {1,3})
	{
		auto Data=MakeShared<FCollisionTestMesh,ESPMode::ThreadSafe>();
		Data->Name=TEXT("FastLayerContact");
		Data->Groups={FVector4f(0,0,0,0),FVector4f(0,0,1000,4),FVector4f(0,0,0,0),FVector4f(0,0,1000,4)};
		Data->NumGroups = Data->Groups.Num() / 2;
		Data->RestPositions.Add(FVector3f(0.3f,0.3f,2));
		for (int32 Layer=0; Layer<Layers; ++Layer)
		{
			const uint32 A=Data->RestPositions.Num(); const float Z=-Layer;
			Data->RestPositions.Append({FVector3f(-2,-2,Z),FVector3f(4,-2,Z),FVector3f(-2,4,Z)});
			Data->Faces.Add({A,A+1,A+2,1}); Data->FaceEdges.Add(7);
		}
		for (uint32 P=0; P<uint32(Data->RestPositions.Num()); ++P)
		{
			const float Mask=P==0?1.f:0.f; uint32 Bits; FMemory::Memcpy(&Bits,&Mask,4);
			Data->Particles.Add({P,0,Bits,Bits}); Data->RenderToParticle.Add(P); Data->AdjacencyRanges.Add({0,0,0,0}); Data->Tethers.Emplace(-1,0);
		}
		const auto Run=RunCollisionSheets(Data,-1,1,false,false,5,false,64,true,false,1,4,true,true,0.5f,-1000000.f);
		if (!TestTrue(TEXT("Continuous contact readback"),Run.bOK)) return false;
		float MinZ=FLT_MAX;
		for (const auto& Frame:Run.Positions) MinZ=FMath::Min(MinZ,Frame[0].Z);
		AddInfo(FString::Printf(TEXT("Fast point crosses %d layers per substep: minZ=%.6f"),Layers,MinZ));
		TestTrue(TEXT("Fast point stays on the original side of the first layer"),MinZ>=0.48f);
		const auto Discrete=RunCollisionSheets(Data,-1,1,false,false,5,false,64,false,false,1,4,true,true,0.5f,-1000000.f,false,-1.f,false,0,false);
		if (!TestTrue(TEXT("Discrete point readback"),Discrete.bOK)) return false;
		TestTrue(TEXT("CCD off skips the swept point interception"),Discrete.Positions.Last()[0].Z < -1.f);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonPinMarginTest,"Chiffon.Solver.PinMargin",EAutomationTestFlags::EditorContext|EAutomationTestFlags::EngineFilter)
bool FChiffonPinMarginTest::RunTest(const FString& Parameters)
{
	auto Data=MakeShared<FCollisionTestMesh,ESPMode::ThreadSafe>();
	Data->Name=TEXT("PinnedCapsuleMargin"); Data->Groups={FVector4f(0,0,0,0),FVector4f(0,0,1000,4),FVector4f(0,0,0,0),FVector4f(0,0,1000,4)};
	Data->NumGroups = Data->Groups.Num() / 2;
	Data->RestPositions={FVector3f(0.5f,0,0),FVector3f(0.6f,0,0)}; Data->PinDistances={0.f,0.1f};
	for (uint32 P=0; P<2; ++P) { float Mask=P?1.f:0.f; uint32 Bits; FMemory::Memcpy(&Bits,&Mask,4); Data->Particles.Add({P,0,Bits,Bits}); Data->RenderToParticle.Add(P); Data->AdjacencyRanges.Add({0,0,0,0}); Data->Tethers.Emplace(-1,0); }
	const auto R=RunCollisionSheets(Data,-1,0,false,false,8,false,64,false,false,1,4,true,true,2.f,0.f,true);
	if (!TestTrue(TEXT("Pin margin readback"),R.bOK)) return false;
	for (const auto& F:R.Positions) { TestTrue(TEXT("Taper avoids forcing two centimeters of stretch beside pin"),F[1].X<0.75f); TestTrue(TEXT("Solid capsule is still respected"),F[1].X>=0.5f); }
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonEdgeContinuousTest,"Chiffon.Solver.EdgeContinuous",EAutomationTestFlags::EditorContext|EAutomationTestFlags::EngineFilter)
bool FChiffonEdgeContinuousTest::RunTest(const FString& Parameters)
{
	for (int32 Fixture=1; Fixture<=4; ++Fixture)
	{
		auto Data=MakeShared<FCollisionTestMesh,ESPMode::ThreadSafe>();
		Data->Name=TEXT("EdgeContinuous");
		Data->Groups={FVector4f(0,0,0,0),FVector4f(0,0,1000,4),FVector4f(0,0,0,0),FVector4f(0,0,1000,4)};
		Data->NumGroups = Data->Groups.Num() / 2;
		Data->RestPositions={FVector3f(-2,0,2),FVector3f(2,0,2),FVector3f(0,-2,0),FVector3f(0,2,0),FVector3f(0.05f,-2,0)};
		if (Fixture==2) { Data->RestPositions[2]=FVector3f(-1,0,0); Data->RestPositions[3]=FVector3f(1,0,0); Data->RestPositions[4]=FVector3f(0.99f,0,0.05f); }
		if (Fixture==3) for (auto& P:Data->RestPositions) P.Z-=2;
		for (uint32 P=0; P<5; ++P)
		{
			float Mask=P<2 || Fixture==4 ? 1.f:0.f; uint32 Bits; FMemory::Memcpy(&Bits,&Mask,4);
			Data->Particles.Add({P,0,Bits,Bits}); Data->RenderToParticle.Add(P); Data->Tethers.Emplace(-1,0);
			if (P<4) { Data->AdjacencyRanges.Add({uint32(Data->Adjacency.Num()),1,0,0}); Data->Adjacency.Add((P/2)*4+P%2); }
			else Data->AdjacencyRanges.Add({0,0,0,0});
		}
		Data->Faces.Add({2,3,4,1}); Data->FaceEdges.Add(1);
		Data->Constraints.Add({{0,1,0,0},FVector4f(4,0,0,0)});
		Data->Constraints.Add({{2,3,0,0},FVector4f(FVector3f::Distance(Data->RestPositions[2],Data->RestPositions[3]),0,0,0)});
		Data->ColorRanges.Add(FIntPoint(0,2)); Data->NumDistanceColors=1;
		const auto Run=RunCollisionSheets(Data,-1,2,false,false,6,false,64,true,false,1,4,true,true,0.5f,Fixture<=2?-1000000.f:0.f,false,-1.f,true,Fixture);
		if (!TestTrue(TEXT("Edge CCD readback"),Run.bOK)) return false;
		float MinGap=FLT_MAX;
		for (int32 F=1; F<Run.Positions.Num(); ++F)
		{
			const auto& X=Run.Positions[F];
			float Gap=(X[0].Z+X[1].Z-X[2].Z-X[3].Z)*0.5f;
			MinGap=FMath::Min(MinGap,Gap);
			for (const auto& P:X) TestFalse(TEXT("Finite edge CCD output"),P.ContainsNaN());
			if (Fixture==4)
			{
				float Sum=0; for (const auto& P:X) Sum+=P.Z;
				TestTrue(TEXT("Bilateral edge contact conserves center of mass"),FMath::Abs(Sum-0.5f)<0.01f);
			}
		}
		AddInfo(FString::Printf(TEXT("Edge CCD fixture=%d minimum signed gap=%.6f"),Fixture,MinGap));
		TestTrue(TEXT("Edges remain on their original side with clearance"),MinGap>0.45f);
		if (Fixture==1)
		{
			const auto Discrete=RunCollisionSheets(Data,-1,2,false,false,6,false,64,false,false,1,4,true,true,0.5f,-1000000.f,false,-1.f,true,Fixture,false);
			if (!TestTrue(TEXT("Discrete edge readback"),Discrete.bOK)) return false;
			TestTrue(TEXT("CCD off skips the swept edge interception"),Discrete.Positions.Last()[0].Z < -1.f);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonEdgeParallelTest,"Chiffon.Solver.EdgeParallel",EAutomationTestFlags::EditorContext|EAutomationTestFlags::EngineFilter)
bool FChiffonEdgeParallelTest::RunTest(const FString& Parameters)
{
	const auto Data=MakeCollisionSheets(6);
	const auto Serial=RunCollisionSheets(Data,6,2,false,false,20,false,64,true,false,1,4,true,false,0.5f,0.f,false,-1.f,true,0,true,1);
	if (!TestTrue(TEXT("Serial edge baseline readback"),Serial.bOK)) return false;
	IConsoleVariable* PoolSwitch=IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.EdgeCandidatePool"));
	uint64 UnpooledOverflow=0;
	for (int32 Pool:{0,1}) for (int32 Capacity:{1,64})
	{
		PoolSwitch->Set(Pool,ECVF_SetByConsole);
		const auto Parallel=RunCollisionSheets(Data,6,2,false,false,20,false,64,true,false,1,4,true,false,0.5f,0.f,false,-1.f,true,0,true,2,Capacity);
		PoolSwitch->Set(-1,ECVF_SetByConsole);
		if (!TestTrue(TEXT("Parallel edge readback"),Parallel.bOK)) return false;
		float MaxError=0;
		for (int32 F=0; F<Parallel.Positions.Num(); ++F) for (int32 P=0; P<Parallel.Positions[F].Num(); ++P)
		{
			TestFalse(TEXT("Parallel contact output finite"),Parallel.Positions[F][P].ContainsNaN());
			MaxError=FMath::Max(MaxError,FVector3f(Parallel.Positions[F][P]-Serial.Positions[F][P]).Size());
		}
		AddInfo(FString::Printf(TEXT("Parallel edges pool=%d capacity=%d maxErrorCm=%.6f overflowEdges=%llu built=%llu"),Pool,Capacity,MaxError,Parallel.Counters[12],Parallel.Counters[10]));
		TestTrue(TEXT("Parallel contacts preserve serial results"),MaxError<0.02f);
		TestTrue(TEXT("Fixture exercises edge contacts"),Parallel.Counters[10]>0);
		if (Capacity==1 && Pool==0) { TestTrue(TEXT("Overflow actually falls back"),Parallel.Counters[12]>0); UnpooledOverflow=Parallel.Counters[12]; }
		if (Capacity==1 && Pool==1) TestTrue(TEXT("The shared pool takes most overflowing lists"),Parallel.Counters[12]*4<UnpooledOverflow);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonRegionContactsTest, "Chiffon.Solver.ContactRegions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonRegionContactsTest::RunTest(const FString& Parameters)
{
	const FName Tag(TEXT("ChiffonRegionTest"));
	auto* Regions = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.ContactRegions"));
	Regions->Set(2, ECVF_SetByConsole, Tag);
	const auto Run = RunCollisionSheets(MakeCollisionSheets(8), 8, 2, false, true, 32, false, 64, true, true,
		1, 4, true, false, 0.5f, 0, false, -1, true, 0, true, 2, 1, nullptr, true);
	Regions->Unset(ECVF_SetByConsole, Tag);
	if (!TestTrue(TEXT("Read back shared region search"), Run.bOK)) return false;
	bool bGenerated = false, bEdges = false, bOracle = false;
	for (const auto& Times : Run.PassMilliseconds)
	{
		bGenerated |= Times[43] > 0;
		bEdges |= Times[33] > 0;
		bOracle |= Times[44] > 0;
	}
	TestTrue(TEXT("Shared pairs, edge candidates and exhaustive oracle executed"), bGenerated && bEdges && bOracle);
	TestEqual(TEXT("Every overlapping swept point/edge and face has a region pair"), Run.Counters[17], uint64(0));
	TestTrue(TEXT("Fixture generated point and edge contacts"), Run.Counters[8] > 0 && Run.Counters[10] > 0);
	for (const auto& Frame : Run.Positions)
		for (const auto& P : Frame)
			if (!TestFalse(TEXT("Finite region solver output"), P.ContainsNaN())) return false;
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonEdgeQueryDomainTest, "Chiffon.Solver.EdgeQueryDomain", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonEdgeQueryDomainTest::RunTest(const FString& Parameters)
{
	const FName Tag(TEXT("ChiffonEdgeDomainTest"));
	auto* Compact = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.CompactEdgeQueries"));
	auto Data = MakeCollisionSheets(6);
	// A bend after the distance colors exercises the old slot stride and dispatch padding.
	Data->ColorRanges.Emplace(Data->Constraints.Num(), 1);
	Data->Constraints.Add({{0, 1, 6, 7}, FVector4f(0, 1, 0, 0)});
	for (uint32 EdgeMode : {1u, 2u})
	{
		GTestEdgeContactMode = EdgeMode;
		auto RunDomain = [&](int32 Mode)
		{
			Compact->Set(Mode, ECVF_SetByConsole, Tag);
			return RunCollisionSheets(Data, 6, 2, false, false, 8, false, 64, true, false,
				1, 4, true, false, 0.5f, 0, false, -1, true);
		};
		const auto Reference = RunDomain(0);
		const auto Reduced = RunDomain(1);
		Compact->Unset(ECVF_SetByConsole, Tag);
		GTestEdgeContactMode = 1;
		if (!TestTrue(TEXT("Both edge domains completed"), Reference.bOK && Reduced.bOK)) return false;
		TestTrue(TEXT("Both domains built edge contacts"), Reduced.Counters[10] > 0 && Reference.Counters[10] > 0);
		for (int32 F = 0; F < Reduced.Positions.Num(); ++F)
			for (int32 P = 0; P < Data->Particles.Num(); ++P)
				if (!TestTrue(TEXT("Reduced edge slots agree within 0.02 cm"),
					FVector3f::Distance(FVector3f(Reference.Positions[F][P]), FVector3f(Reduced.Positions[F][P])) < 0.02f)) return false;
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonEdgeBordersOnlyTest,"Chiffon.Solver.EdgeBordersOnly",EAutomationTestFlags::EditorContext|EAutomationTestFlags::EngineFilter)
bool FChiffonEdgeBordersOnlyTest::RunTest(const FString& Parameters)
{
	const auto Data=MakeCollisionSheets(6);
	uint64 Built[2]={0,0};
	for (uint32 EdgeMode:{1u,2u})
	{
		GTestEdgeContactMode=EdgeMode;
		const auto Run=RunCollisionSheets(Data,6,2,false,false,20,false,64,true,false,1,4,true,false,0.5f,0.f,false,-1.f,true,0,true,2);
		GTestEdgeContactMode=1;
		if (!TestTrue(TEXT("Edge contact readback"),Run.bOK)) return false;
		for (const auto& Frame:Run.Positions) for (const auto& P:Frame) if (!TestFalse(TEXT("Finite output"),P.ContainsNaN())) return false;
		Built[EdgeMode-1]=Run.Counters[10];
	}
	AddInfo(FString::Printf(TEXT("Edge borders only: every edge built=%llu, borders and folds built=%llu"),Built[0],Built[1]));
	TestTrue(TEXT("Every edge mode exercises edge contacts"),Built[0]>0);
	TestTrue(TEXT("Borders and folds only builds fewer edge contacts"),Built[1]<Built[0]);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonParallelStrainTest,"Chiffon.Solver.ParallelStrain",EAutomationTestFlags::EditorContext|EAutomationTestFlags::EngineFilter)
bool FChiffonParallelStrainTest::RunTest(const FString& Parameters)
{
	const auto Data=MakeCollisionSheets(8);
	float Peaks[2]={0,0};
	for (int32 Limited=0; Limited<2; ++Limited)
	{
		const auto Run=RunCollisionSheets(Data,-1,0,false,false,40,false,64,false,false,1,4,true,true,0.5f,-980.f,false,Limited?0.05f:-1.f,true);
		if (!TestTrue(TEXT("Parallel strain readback"),Run.bOK)) return false;
		for (const auto& F:Run.Positions) for (const auto& C:Data->Constraints)
		{
			if (!TestFalse(TEXT("Finite strain output"),F[C.Indices.X].ContainsNaN())) return false;
			const float Strain=FVector3f(F[C.Indices.X]-F[C.Indices.Y]).Size()/C.Rest.X-1;
			Peaks[Limited]=FMath::Max(Peaks[Limited],Strain);
		}
	}
	AddInfo(FString::Printf(TEXT("Free falling pinned sheets strain: off=%.4f parallel=%.4f"),Peaks[0],Peaks[1]));
	TestTrue(TEXT("Parallel strain substantially limits stretching under gravity"),Peaks[1]<0.5f && Peaks[1]<Peaks[0]*0.25f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonDensityBenchmark,"Chiffon.Solver.DensityBenchmark",EAutomationTestFlags::EditorContext|EAutomationTestFlags::EngineFilter)
bool FChiffonDensityBenchmark::RunTest(const FString& Parameters)
{
	FString Path;
	if (!FParse::Value(FCommandLine::Get(),TEXT("ChiffonDensityCSV="),Path)) return true;
	const auto Data=MakeCollisionSheets(71);
	FString CSV=TEXT("edge,frame,gpu_ms\n");
	for (int32 Mode : {1,2})
	{
		const auto Run=RunCollisionSheets(Data,71,Mode,true,false,64,false,64,false,true,1,4,true,false,0.5f,0.f,false,0.05f,true);
		if (!TestTrue(TEXT("10k active cloth benchmark readback"),Run.bOK)) return false;
		TArray<double> Times;
		for (int32 T=24; T<Run.Positions.Num(); ++T)
		{
			for (const auto& X:Run.Positions[T]) if (!TestFalse(TEXT("10k output finite"),X.ContainsNaN())) return false;
			Times.Add(Run.Milliseconds[T]);
			CSV+=FString::Printf(TEXT("%d,%d,%.6f\n"),Mode==2,T,Run.Milliseconds[T]);
		}
		Times.Sort();
		AddInfo(FString::Printf(TEXT("10k cloth benchmark edge=%d simulatedGroupParticles=10082 totalParticles=%d medianMs=%.4f p95Ms=%.4f"),Mode==2,Data->Particles.Num(),Times[Times.Num()/2],Times[FMath::FloorToInt(Times.Num()*0.95f)]));
	}
	return TestTrue(TEXT("10k benchmark CSV saved"),FFileHelper::SaveStringToFile(CSV,*Path));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonContactCacheTest, "Chiffon.Solver.ContactCache", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonContactCacheTest::RunTest(const FString& Parameters)
{
	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM6)) return false;
	const FName Tag(TEXT("ChiffonContactCacheTest"));
	auto* Cache = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.ContactCache"));
	auto* Capacity = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.ContactCacheCapacity"));
	auto* Margin = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.ContactCacheMargin"));
	const auto Data = MakeCollisionSheets(8);
	for (int32 Case = 0; Case < 5; ++Case)
	{
		const int32 Limit = Case == 1 ? 1 : 128;
		const bool bFast = Case == 2;
		const bool bRules = Case == 3;
		const bool bCCD = Case != 4;
		Capacity->Set(Limit, ECVF_SetByConsole, Tag);
		Margin->Set(Case == 2 ? 0.001f : 1.f, ECVF_SetByConsole, Tag);
		Cache->Set(0, ECVF_SetByConsole, Tag);
		const auto Reference = RunCollisionSheets(Data,8,1,false,bRules,32,false,64,true,bFast,1,4,true,false,0.5f,0,false,-1,false,0,bCCD);
		Cache->Set(1, ECVF_SetByConsole, Tag);
		const auto Cached = RunCollisionSheets(Data,8,1,false,bRules,32,false,64,true,bFast,1,4,true,false,0.5f,0,false,-1,false,0,bCCD);
		if (TestTrue(TEXT("Reference/cache readbacks"), Reference.bOK && Cached.bOK && Cached.Positions.Num() == Reference.Positions.Num()))
		{
			float Maximum = 0;
			for (int32 T = 0; T < Cached.Positions.Num(); ++T) for (int32 P = 0; P < Data->Particles.Num(); ++P)
			{
				const FVector3f A(Cached.Positions[T][P]), B(Reference.Positions[T][P]);
				TestTrue(TEXT("Cached positions finite"), !A.ContainsNaN());
				Maximum = FMath::Max(Maximum, FVector3f::Distance(A, B));
			}
			// Hash traversal order can change the bounded contact manifold; compare
			// pinned vertices exactly and test candidate completeness separately.
			for (int32 T = 0; T < Cached.Positions.Num(); ++T) for (int32 P = 0; P < Data->Particles.Num(); ++P)
			{
				if (Data->Particles[P].Z == 0) TestTrue(TEXT("Pins agree with reference"), FVector3f::Distance(FVector3f(Cached.Positions[T][P]), FVector3f(Reference.Positions[T][P])) < 1.e-5f);
				TestTrue(TEXT("Cached sheet stays bounded"), FVector3f(Cached.Positions[T][P]).Size() < 500.f);
			}
			TestTrue(TEXT("Candidate lists built"), Cached.Counters[13] > 0);
			if (Case == 0 || Case == 4) TestTrue(TEXT("Candidates reused across substeps"), Cached.Counters[14] > 0);
			if (Case == 1) TestTrue(TEXT("Overflow uses full search"), Cached.Counters[15] > 0 && Cached.Counters[16] > 0);
			Cache->Set(2, ECVF_SetByConsole, Tag);
			const auto Checked = RunCollisionSheets(Data,8,1,false,bRules,32,false,64,true,bFast,1,4,true,false,0.5f,0,false,-1,false,0,bCCD);
			TestTrue(TEXT("Full search oracle readback"), Checked.bOK);
			TestTrue(TEXT("Every full-search contact is in the conservative candidate list"), Checked.Counters[17] == 0);
			if (Case == 2) TestEqual(TEXT("Excessive motion forces rebuilding"), Cached.Counters[14], uint64(0));
			AddInfo(FString::Printf(TEXT("Contact cache case=%d maxErrorCm=%g build=%llu reuse=%llu overflow=%llu fallback=%llu"), Case, Maximum, Cached.Counters[13], Cached.Counters[14], Cached.Counters[15], Cached.Counters[16]));
		}
	}
	Cache->Unset(ECVF_SetByConsole, Tag);
	Capacity->Unset(ECVF_SetByConsole, Tag);
	Margin->Unset(ECVF_SetByConsole, Tag);
	FlushRenderingCommands();
	return !HasAnyErrors();
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCookedTopologyTest, "Chiffon.Solver.CookedTopology",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonCookedTopologyTest::RunTest(const FString& Parameters)
{
	FString Path;
	if (!FParse::Value(FCommandLine::Get(), TEXT("ChiffonContactAsset="), Path))
	{
		AddInfo(TEXT("Use -ChiffonContactAsset=<deformer> for the serialized wardrobe fixture."));
		return true;
	}
	const auto* Asset = LoadObject<UChiffonDeformer>(nullptr, *Path);
	if (!Asset || Asset->CookCaches.IsEmpty()) { AddError(TEXT("Missing cloth test asset")); return false; }
	auto* Deformer = DuplicateObject<UChiffonDeformer>(Asset, GetTransientPackage());
	FAssetCompilingManager::Get().FinishAllCompilation();
	auto* Component = NewObject<USkeletalMeshComponent>();
	Component->SetSkeletalMesh(Deformer->Mesh, false);
	auto* Cache = Deformer->CookCaches[0].Get();
	if (!TestTrue(TEXT("Transient fixture owns its cache"), Cache && Cache->GetOuter() == Deformer)) return false;
	if (!TestTrue(TEXT("Editor cooker bound"), UChiffonDeformer::OnCheckCaches.IsBound())) return false;
	Cache->Fingerprint.Reset();
	const double CookStart = FPlatformTime::Seconds();
	const FString Error = UChiffonDeformer::OnCheckCaches.Execute(Deformer, true);
	const double CookMs = 1000 * (FPlatformTime::Seconds() - CookStart);
	if (!Error.IsEmpty()) { AddError(Error); return false; }
	auto& Cook = Cache->Data;
	if (!TestTrue(TEXT("Asset cooker populated the optional tables"), Cook.HasRuntimeTopology(Deformer->Settings.Num()))) return false;
	auto Original = MoveTemp(Cook.Topology);
	Cook.Topology = {};
	const double BuildStart = FPlatformTime::Seconds();
	FChiffonCookTopology Packed;
	if (!TestTrue(TEXT("Build topology"), Cook.BuildTopology(Deformer->Settings.Num(), Packed))) return false;
	const double BuildMs = (FPlatformTime::Seconds() - BuildStart) * 1000;
	if (!TestTrue(TEXT("Cook and legacy builder agree"),
		FChiffonCookTopology::StaticStruct()->CompareScriptStruct(&Original, &Packed, 0))) return false;
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	FChiffonCookTopology::StaticStruct()->SerializeItem(Writer, &Packed, nullptr);
	FChiffonCookTopology Loaded;
	FMemoryReader Reader(Bytes);
	FChiffonCookTopology::StaticStruct()->SerializeItem(Reader, &Loaded, nullptr);
	if (!TestTrue(TEXT("Serialized tables round trip"), !Reader.IsError() &&
		FChiffonCookTopology::StaticStruct()->CompareScriptStruct(&Packed, &Loaded, 0))) return false;
	Cook.Topology = Loaded;
	if (!Cook.Topology.Adjacency.IsEmpty())
	{
		Cook.Topology.Adjacency[0] ^= 1;
		TestFalse(TEXT("Corrupt derived table is ignored"), Cook.HasRuntimeTopology(Deformer->Settings.Num()));
	}
	TArray<double> LegacyMs, PackedMs;
	for (int32 Trial = 0; Trial < 8; ++Trial)
	{
		for (int32 Sample = 0; Sample < 2; ++Sample)
		{
			const bool bPacked = (Trial + Sample) % 2 != 0;
			Cook.Topology = bPacked ? Loaded : FChiffonCookTopology{};
			TestEqual(TEXT("Select packed or legacy topology"), Cook.HasRuntimeTopology(Deformer->Settings.Num()), bPacked);
			const double Start = FPlatformTime::Seconds();
			auto Instance = BuildChiffonInstanceData(Deformer, Component);
			(bPacked ? PackedMs : LegacyMs).Add((FPlatformTime::Seconds() - Start) * 1000);
			auto Data = Instance->LODs.FindRef(Cache->LOD);
			if (!TestTrue(TEXT("Initialized LOD"), Data.IsValid())) return false;
			if (!TestTrue(TEXT("Legacy and serialized solver inputs match"),
				FChiffonCookTopology::StaticStruct()->CompareScriptStruct(Data.Get(), &Loaded, 0))) return false;
			const int32 SavedIterations = Deformer->SolverIterations;
			Deformer->SolverIterations = SavedIterations == 1 ? 2 : 1;
			TestTrue(TEXT("Live tuning retains shared topology"), Instance == BuildChiffonInstanceData(Deformer, Component));
			Deformer->SolverIterations = SavedIterations;
		}
	}
	LegacyMs.Sort();
	PackedMs.Sort();
	AddInfo(FString::Printf(TEXT("CookedTopology particles=%d constraints=%d cookMs=%.3f topologyBuildMs=%.3f serializedBytes=%d coldLegacyMedianMs=%.3f coldPackedMedianMs=%.3f"),
		Cook.Particles.Num(), Cook.Distances.Num() + Cook.Bends.Num(), CookMs, BuildMs, Bytes.Num(),
		(LegacyMs[3] + LegacyMs[4]) / 2, (PackedMs[3] + PackedMs[4]) / 2));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonContactAssetTest, "Chiffon.Solver.ContactAsset", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonContactAssetTest::RunTest(const FString& Parameters)
{
	FString AssetPath;
	if (!FParse::Value(FCommandLine::Get(),TEXT("ChiffonContactAsset="),AssetPath)) return true;
	UChiffonDeformer* Deformer=LoadObject<UChiffonDeformer>(nullptr,*AssetPath);
	if (!TestNotNull(TEXT("Contact asset"),Deformer)) return false;
	if (!TestTrue(TEXT("Serialized cache is present"),!Deformer->CookCaches.IsEmpty())) return false;
	const auto* Saved=Deformer->CookCaches[0].Get();
	if (!TestEqual(TEXT("Serialized cache format"),Saved->FormatVersion,UChiffonCookCache::CurrentFormatVersion)) return false;
	AddInfo(FString::Printf(TEXT("Loaded cache before rebuilding: particles=%d original=%d bindings=%d fingerprint=%s"),Saved->Data.Particles.Num(),Saved->Data.OriginalParticleCount,Saved->Data.RenderBindingParticles.Num(),*Saved->Fingerprint));
	FAssetCompilingManager::Get().FinishAllCompilation();
	float Reduction=-1;
	if (FParse::Value(FCommandLine::Get(),TEXT("ChiffonContactReduction="),Reduction))
	{
		Deformer=DuplicateObject<UChiffonDeformer>(Deformer,GetTransientPackage());
		// -ChiffonContactRemesh reduces with the Remesh method instead of collapsing edges.
		const bool bRemesh=FParse::Param(FCommandLine::Get(),TEXT("ChiffonContactRemesh"));
		for (auto& Setting:Deformer->Settings)
		{
			Setting->bEnableReduction=Reduction>0; Setting->SimulationReductionPercent=Reduction;
			Setting->ReductionMethod=bRemesh ? EChiffonReductionMethod::Remesh : EChiffonReductionMethod::Collapse;
		}
		if (!TestTrue(TEXT("Cook callback bound"),UChiffonDeformer::OnCheckCaches.IsBound())) return false;
		FString Error=UChiffonDeformer::OnCheckCaches.Execute(Deformer,true);
		if (Error.IsEmpty()) Error=UChiffonDeformer::OnCheckCaches.Execute(Deformer,false);
		if (!TestTrue(TEXT("Requested density cooked"),Error.IsEmpty())) { AddError(Error); return false; }
	}

	USkeletalMeshComponent* Component=NewObject<USkeletalMeshComponent>();
	Component->SetSkeletalMesh(Deformer->Mesh,false);
	auto Instance=BuildChiffonInstanceData(Deformer,Component);
	if (!TestTrue(TEXT("Cooked contact data"),Instance->LODs.Contains(0))) return false;
	auto Data=MakeShared<FCollisionTestMesh,ESPMode::ThreadSafe>(*Instance->LODs[0]);
	AddInfo(FString::Printf(TEXT("Measured topology particles=%d faces=%d constraints=%d"),Data->Particles.Num(),Data->Faces.Num(),Data->Constraints.Num()));
	for (const UChiffonSetting* Setting : Deformer->Settings)
	{
		Setting->AppendSolverParameters(Data->Groups);
	}
	const bool bProfile = FParse::Param(FCommandLine::Get(), TEXT("ChiffonContactProfile"));
	FChiffonFrame AssetFrame;
	if (bProfile)
	{
		if (!TestEqual(TEXT("Contact profile fixture has one swing"), Deformer->Settings.Num(), 1)) return false;
		const UChiffonSetting& Setting = *Deformer->Settings[0];
		AssetFrame.Iterations = Deformer->SolverIterations;
		AssetFrame.SpringIterations = { Deformer->GetSpringIterations(Setting) };
		AssetFrame.MaxStretchIterations = Deformer->MaxStretchIterations;
		AssetFrame.bCoarseToFineStretch = Deformer->bCoarseToFineStretch;
		AssetFrame.CapsulePushOutIterations = Deformer->CapsulePushOutIterations;
		AssetFrame.MeshPushOutIterations = Deformer->MeshPushOutIterations;
		AssetFrame.bColored = Deformer->bUseColoredSolver;
		AssetFrame.SolverGroups = Data->Groups;
		AssetFrame.MotionGroups = { FVector4f(Setting.Inertia, Setting.MaxSpeed, 0, 0) };
		AssetFrame.ShapeStiffness = { Setting.ShapeStiffness };
		AssetFrame.SkinPositionRanges = { FVector2f(Setting.SkinPositionStiffness, Setting.SkinPositionStiffness * Setting.SkinPositionTipMultiplier) };
		AssetFrame.TetherSlack = { Setting.bUseTethers ? Setting.MaxStretch : -1.f };
		AssetFrame.Thickness = { Setting.CollisionThickness };
		uint32 EdgeMode = Setting.bEdgeCollision ? (Setting.bEdgeContactsBordersOnly ? 2u : 1u) : 0u;
		FParse::Value(FCommandLine::Get(), TEXT("ChiffonProfileEdgeMode="), EdgeMode);
		AssetFrame.EdgeContacts = { EdgeMode };
		AssetFrame.ContinuousContacts = { Setting.bContinuousCollisionDetection ? 1u : 0u };
		AssetFrame.CollisionRules = { 0, Setting.bSelfCollision ? 1u : 0u, 0 };
		AssetFrame.bTriangleCollision = Setting.bSelfCollision;
		AddInfo(FString::Printf(TEXT("Contact profile GPU=%s reduction=%g%% steps=%d iterations=%d colored=%d shape=%g self=%d CCD=%d edges=%d thickness=%g; deterministic 21cm/1.2s sway; excludes skinning, normals and external/body collision"),
			*GRHIAdapterName, Setting.bEnableReduction ? Setting.SimulationReductionPercent : 0.f, Setting.GetEffectiveSubsteps(), AssetFrame.Iterations, AssetFrame.bColored, Setting.ShapeStiffness,
			Setting.bSelfCollision, Setting.bContinuousCollisionDetection, EdgeMode, Setting.CollisionThickness));
	}
	// Retain the exact welded solver topology, eliminating only the unrelated render vertices.
	const auto OldMap=Data->RenderToParticle;
	TArray<FChiffonUInt4> Faces; TArray<uint32> FaceEdges;
	for (int32 I=0; I<Data->Faces.Num(); ++I)
	{
		const auto& F=Data->Faces[I]; if (F.W!=1) continue;
		Faces.Add({uint32(OldMap[F.X]),uint32(OldMap[F.Y]),uint32(OldMap[F.Z]),1}); FaceEdges.Add(Data->FaceEdges[I]);
	}
	Data->Faces=MoveTemp(Faces); Data->FaceEdges=MoveTemp(FaceEdges);
	Data->NormalMapping.Reset(); Data->BindingParticles.Reset(); Data->BindingWeights.Reset();
	Data->UV.Reset(); Data->Corners.Reset(); Data->CornerRanges.Reset(); Data->Members.Reset(); Data->MemberRanges.Reset();
	Data->RenderToParticle.Reset();
	if (!bProfile)
	{
		Data->Groups.SetNum(4);
		Data->NumGroups = 2;
		Data->Groups[2]=FVector4f(0,0,0,0); Data->Groups[3]=FVector4f(0,0,1000,4);
	}
	for (int32 P=0; P<Data->Particles.Num(); ++P) { Data->Particles[P].X=P; Data->RenderToParticle.Add(P); }
	FString CSV=TEXT("stable,frame,gpu_ms,mean_abs_strain,max_strain");
	for (int32 P = 0; P < ChiffonPassCount; ++P) CSV += FString::Printf(TEXT(",pass_%d_ms"), P);
	CSV += TEXT("\n");
	for (bool Stable : { false,true })
	{
		if (bProfile && !Stable) continue;
		const auto Run=RunCollisionSheets(Data,0,1,false,false,bProfile ? 160 : 80,true,64,FParse::Param(FCommandLine::Get(),TEXT("ChiffonContactCounters")),false,1,4,Stable,false,2.f,0.f,false,-1.f,false,0,true,2,64,bProfile ? &AssetFrame : nullptr,FParse::Param(FCommandLine::Get(),TEXT("ChiffonContactPassTiming")));
		if (!TestTrue(TEXT("Asset GPU readback"),Run.bOK)) return false;
		if (bProfile && FParse::Param(FCommandLine::Get(), TEXT("ChiffonContactPassTiming")))
		{
			if (FParse::Param(FCommandLine::Get(), TEXT("ChiffonExpectRegionPairs")) &&
				!TestTrue(TEXT("Profile exercised shared region pairs"), Run.PassMilliseconds.Last()[43] > 0)) return false;
			if (!TestTrue(TEXT("Profile executed contact build and solve"), Run.PassMilliseconds.Last()[24] > 0 && Run.PassMilliseconds.Last()[25] > 0)) return false;
		}
		for (int32 T=0; T<Run.Positions.Num(); ++T)
		{
			for (const auto& P:Run.Positions[T]) if (!TestTrue(TEXT("Asset positions finite and bounded"),!P.ContainsNaN() && FVector3f(P).Size()<1000)) return false;
			double Sum=0,Max=0; int32 Count=0;
			for (const auto& C : Data->Constraints) if (C.Rest.Y==0 && C.Rest.X>0)
			{
				const double Strain=FVector3f::Distance(FVector3f(Run.Positions[T][C.Indices.X]),FVector3f(Run.Positions[T][C.Indices.Y]))/C.Rest.X-1;
				Sum+=FMath::Abs(Strain); Max=FMath::Max(Max,Strain); ++Count;
			}
			CSV+=FString::Printf(TEXT("%d,%d,%.6f,%.6f,%.6f"),Stable,T,Run.Milliseconds[T],Sum/FMath::Max(1,Count),Max);
			for (double Time : Run.PassMilliseconds[T]) CSV += FString::Printf(TEXT(",%.6f"), Time);
			CSV += TEXT("\n");
		}
		FString DumpPath;
		if (bProfile && FParse::Value(FCommandLine::Get(), TEXT("ChiffonContactDump="), DumpPath))
		{
			FString Dump;
			for (int32 P = 0; P < Data->Particles.Num(); ++P)
			{
				const auto& R = Data->RestPositions[P];
				Dump += FString::Printf(TEXT("R,%d,%.9g,%.9g,%.9g,%u\n"), P, R.X, R.Y, R.Z, Data->Particles[P].Z);
			}
			for (const auto& F : Data->Faces) Dump += FString::Printf(TEXT("F,%u,%u,%u\n"), F.X, F.Y, F.Z);
			for (int32 T = 0; T < Run.Positions.Num(); ++T) if (T % 16 == 0 || T == Run.Positions.Num() - 1)
				for (int32 P = 0; P < Run.Positions[T].Num(); ++P)
				{
					const auto& X = Run.Positions[T][P];
					Dump += FString::Printf(TEXT("P,%d,%d,%.9g,%.9g,%.9g\n"), T, P, X.X, X.Y, X.Z);
				}
			TestTrue(TEXT("Contact diagnostic snapshot saved"), FFileHelper::SaveStringToFile(Dump, *DumpPath));
		}
		AddInfo(FString::Printf(TEXT("Asset contacts stable=%d solved=%llu built=%llu reduced=%llu nodes=%llu cacheBuild=%llu cacheReuse=%llu overflow=%llu fallback=%llu missed=%llu"),Stable,Run.Counters[4],Run.Counters[8],Run.Counters[6],Run.Counters[7],Run.Counters[13],Run.Counters[14],Run.Counters[15],Run.Counters[16],Run.Counters[17]));
	}
	FString CSVPath;
	if (FParse::Value(FCommandLine::Get(),TEXT("ChiffonContactCSV="),CSVPath)) return FFileHelper::SaveStringToFile(CSV,*CSVPath);
	return true;
}
#endif // WITH_EDITOR

#endif
