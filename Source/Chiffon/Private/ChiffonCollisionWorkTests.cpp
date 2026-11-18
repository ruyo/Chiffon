#include "ChiffonSimulation.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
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
TSharedPtr<FChiffonSimulationData, ESPMode::ThreadSafe> MakeCollisionSheets(int32 Side)
{
	auto Data = MakeShared<FChiffonSimulationData, ESPMode::ThreadSafe>();
	Data->Name = TEXT("CollisionSheets");
	Data->Groups = { FVector4f(0, 0, -10, 0.05f), FVector4f(0.9f, 0, 10, 4),
		FVector4f(0, 0, -10, 0.05f), FVector4f(0.9f, 0, 10, 2) };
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

FChiffonFrame MakeCollisionFrame(const FChiffonSimulationData& Data, int32 Mode)
{
	FChiffonFrame Frame;
	Frame.Iterations = 4; Frame.bColored = true;
	Frame.SolverGroups = Data.Groups;
	Frame.MotionGroups = { FVector4f(1, 0, 0, 0), FVector4f(1, 0, 0, 0) };
	Frame.ShapeStiffness = { 0.4f, 1.f }; Frame.TetherSlack = { -1.f, -1.f };
	Frame.Thickness = { 0.5f, 0.5f };
	Frame.EdgeContacts = { Mode == 2 ? 1u : 0u, 0 };
	Frame.CollisionRules = { 0, Mode > 0 ? 1u : 0u, 0, 0, 0, 0, 0, 0 };
	Frame.bTriangleCollision = Mode > 0;
	return Frame;
}

struct FCollisionRun
{
	TArray<TArray<FVector4f>> Positions;
	TArray<double> Milliseconds;
	TArray<uint64> Counters;
	FChiffonCollisionWork Work;
	bool bOK = true;
};

FCollisionRun RunCollisionSheets(TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe> Data,
	int32 Side, int32 Mode, bool bCompact, bool bAnimateRules, int32 Frames, bool bCache = false, int32 Capacity = 64, bool bCounters = false, bool bFastMotion = false, float Margin = 1.f, int32 Iterations = 4)
{
	FCollisionRun Result;
	Result.Counters.Init(0, 12);
	IConsoleVariable* CacheMargin = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.CandidateMargin"));
	const float PreviousMargin = CacheMargin->GetFloat();
	CacheMargin->SetWithCurrentPriority(Margin);
	IConsoleVariable* CacheSwitch = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.CandidateCache"));
	IConsoleVariable* CacheCapacity = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.CandidateCapacity"));
	const int32 PreviousCache = CacheSwitch->GetInt(), PreviousCapacity = CacheCapacity->GetInt();
	CacheSwitch->SetWithCurrentPriority(bCache ? 1 : 0);
	CacheCapacity->SetWithCurrentPriority(Capacity);
	IConsoleVariable* Switch = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.CompactCollision"));
	const int32 Previous = Switch->GetInt();
	Switch->SetWithCurrentPriority(bCompact ? 1 : 0);
	ENQUEUE_RENDER_COMMAND(ChiffonCollisionTest)([&](FRHICommandListImmediate& RHICmdList)
	{
		FChiffonFrame Frame = MakeCollisionFrame(*Data, Mode);
		Frame.Iterations = Iterations;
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
				Frame.EdgeContacts[0] = Mode == 2 && Tick % 8 < 4 ? 1u : 0u;
				Frame.CollisionRules[2] = Tick >= 4 && Tick < 8 ? 1u : 0u; // Contact with a fully pinned target group.
				Frame.CollisionRules[6] = Tick >= 12 && Tick < 16 ? 1u : 0u;
				Frame.ShapeStiffness[1] = Tick >= 12 && Tick < 16 ? 0.4f : 1.f;
			}
			if (bFastMotion) Frame.SolverGroups[0].X = 3000.f * FMath::Sin(Tick * 0.3f);
			TArray<FVector4f> Skin;
			for (uint32 P = 0; P < Count; ++P)
			{
				FVector3f X = Data->RestPositions[P];
				// Sheet 1 approaches sheet 0 and folds under the animated pose.
				if (P / (Side * Side) == 1) X.Z = 0.25f + 0.1f * FMath::Sin(X.X * 0.1f + Tick * 0.1f);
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
			FRDGBufferRef Counters = nullptr;
			AddChiffonSimulationPasses(GraphBuilder, ERHIFeatureLevel::SM6, State, Data, Targets, Output, Tangents, nullptr, 1.f / 60.f, Tick == 0, Frame, bCounters ? &Counters : nullptr);
			GraphBuilder.AddPass(RDG_EVENT_NAME("CollisionTest.End"), ERDGPassFlags::None,
				[End](FRHICommandList& Cmd) { Cmd.EndRenderQuery(End); });
			auto Readback = MakeUnique<FRHIGPUBufferReadback>(TEXT("CollisionTest.Readback"));
			AddEnqueueCopyPass(GraphBuilder, Readback.Get(), GraphBuilder.RegisterExternalBuffer(State.Positions), Count * sizeof(FVector4f));
			if (bCounters)
			{
				auto CounterReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("CollisionTest.Counters"));
				AddEnqueueCopyPass(GraphBuilder, CounterReadback.Get(), Counters, 12 * sizeof(uint32));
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
			const auto* P = static_cast<const FVector4f*>(Readbacks[Tick]->Lock(Count * sizeof(FVector4f)));
			Result.Positions.AddDefaulted_GetRef().Append(P, Count);
			Readbacks[Tick]->Unlock();
			if (bCounters)
			{
				if (!CounterReadbacks[Tick]->IsReady()) { Result.bOK = false; break; }
				const auto* Values = static_cast<const uint32*>(CounterReadbacks[Tick]->Lock(12 * sizeof(uint32)));
				for (int32 C = 0; C < 12; ++C) Result.Counters[C] += Values[C];
				CounterReadbacks[Tick]->Unlock();
			}
		}
		Result.Work = State.CollisionWork;
		Result.Work.Buffer.SafeRelease();
	});
	FlushRenderingCommands();
	Switch->SetWithCurrentPriority(Previous);
	CacheSwitch->SetWithCurrentPriority(PreviousCache);
	CacheCapacity->SetWithCurrentPriority(PreviousCapacity);
	CacheMargin->SetWithCurrentPriority(PreviousMargin);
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
	Frame.ShapeStiffness[0] = 1;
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

#endif
