#include "ChiffonSimulation.h"

#include "ChiffonCookCache.h"
#include "ChiffonDeformer.h"
#include "ChiffonSetting.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "GlobalShader.h"
#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "ProfilingDebugging/RealtimeGPUProfiler.h"

#define CHIFFON_PASS_STATS(X) \
	X(0, Targets) X(1, Verlet) X(2, Jacobi) X(3, Gather) X(4, Colored) X(5, PinAndCapsule) \
	X(6, Output) X(7, StoreTargets) X(8, ResetLambda) X(9, Tangents) X(10, Hash) \
	X(11, TriangleContact) X(12, LODTransfer) X(13, BodySkin) X(14, SnapshotOffsets) X(15, StoreFrameTargets) X(16, StoreFrameSkin) X(17, InertiaShift) X(18, StrainLimit) X(19, RefreshFaces) X(20, EdgeContact) X(21, ShapeJacobi) X(22, ShapeColored) X(23, ShapePose) X(24, ContactBuild) X(25, ContactSolve) X(26, ContactApply) X(27, ContactClamp) X(28, EdgeJacobi) X(29, StrainJacobi) X(30, StrainGather) X(31, EdgeContactBuild) X(32, EdgeContactSolve) X(33, EdgeCandidates) X(34, EdgeNarrowPhase) X(35, EdgeBounds) X(36, EdgeBoundsRefit) X(37, StrainParticle) X(38, ShapeDistance) X(39, ShapeGather) X(40, ContactCacheCheck) X(41, ContactCacheSnapshot) X(42, RegionBounds) X(43, RegionPairs) X(44, ValidateRegions) X(45, RegionFaceBounds)
namespace ChiffonPass
{
	enum : int32
	{
#define CHIFFON_PASS_ID(Index, Name) Name = Index,
		CHIFFON_PASS_STATS(CHIFFON_PASS_ID)
#undef CHIFFON_PASS_ID
	};
}

#define DECLARE_CJ_STAT(Index, Name) DECLARE_GPU_STAT_NAMED(Chiffon##Name, TEXT("Chiffon." #Name));
CHIFFON_PASS_STATS(DECLARE_CJ_STAT)
#undef DECLARE_CJ_STAT
#include "Async/Async.h"
#include "Engine/World.h"
#include "DrawDebugHelpers.h"
#include "ShaderParameterStruct.h"

DEFINE_LOG_CATEGORY_STATIC(LogChiffonSolver, Log, All);

namespace
{
constexpr uint32 ThreadGroupSize = 64;
TAutoConsoleVariable<int32> CVarAsyncCompute(TEXT("chiffon.AsyncCompute"), -1, TEXT("-1 uses the deformer setting. 0 forces graphics and 1 requests async compute for GPU simulation. RDG hardware and debug policy still apply."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCompactShape(TEXT("chiffon.CompactShape"), 1, TEXT("1 distance-only Jacobi shape corrections and adjacency, 0 reference"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarEarlyStiffness(TEXT("chiffon.EarlyStiffness"), -1, TEXT("-1 early exit when all bend stiffnesses are zero, 0 reference, 1 force early exit"), ECVF_RenderThreadSafe);
constexpr float FixedFrameStep = 1.0f / 60.0f;
// Up to 8 fixed ticks per frame (down to 7.5 fps) before the cloth falls behind the animation.
constexpr int32 MaxCatchupTicks = 8;
TAutoConsoleVariable<int32> CVarSolverMode(TEXT("chiffon.SolverMode"), -1, TEXT("-1 asset, 0 Jacobi, 1 colored Gauss-Seidel"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarTethers(TEXT("chiffon.Tethers"), -1, TEXT("-1 use each setting's Limit Stretch, 0 force tethers off, 1 force on"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCollision(TEXT("chiffon.Collision"), -1, TEXT("Debug: -1 use the settings, 0 disable capsule and triangle collision"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarClothContacts(TEXT("chiffon.ClothContacts"), 1, TEXT("Debug: 1 cloth against cloth (self collision, other swings) keeps its side, catches pass-through and shares the push; 2 also looks one more thickness around each triangle (slower); 0 the simple contact used for skinned surfaces"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarClothEdgeContacts(TEXT("chiffon.ClothEdgeContacts"), 1, TEXT("Debug: 1 swings with Edge Contacts also test their edges against cloth edges (once per substep, needs chiffon.ClothContacts), 0 never"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarContactSolver(TEXT("chiffon.ContactSolver"), 1, TEXT("1 bounded bilateral XPBD cloth contacts, 0 legacy vertex projection"), ECVF_RenderThreadSafe);
// Opt-in: candidate management can exceed the saved search work; measure before enabling.
TAutoConsoleVariable<int32> CVarEarlyContactNeighbors(TEXT("chiffon.EarlyContactNeighbors"), 1, TEXT("Reject structural neighbors before narrow phase; 0 compares the original ordering."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCompactEdgeQueries(TEXT("chiffon.CompactEdgeQueries"), 0, TEXT("Experimental: reduce edge dispatches and slot storage. Smaller buffers but slightly slower on Sienna; 0 uses full constraint domain."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarContactRegions(TEXT("chiffon.ContactRegions"), 0,
	TEXT("Experimental: 1 shares swept mesh-region pairs for point-face and edge-edge contacts; 2 also runs an exhaustive oracle when automation counters are requested."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarContactCache(TEXT("chiffon.ContactCache"), 0, TEXT("Experimental: 0 reference (default), 1 reuse conservative cloth candidates; 2 validate completeness against full search (diagnostic counters). Excess motion or overflow uses full search."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<float> CVarContactCacheMargin(TEXT("chiffon.ContactCacheMargin"), 1.f, TEXT("Cloth candidate expansion in cm. Rebuild when any particle/sweep endpoint moves beyond half this margin."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarContactCacheCapacity(TEXT("chiffon.ContactCacheCapacity"), 64, TEXT("Conservative cloth candidates per particle (1-256). Overflow never truncates contact search."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCandidateCache(TEXT("chiffon.CandidateCache"), 1, TEXT("1 reuse conservative nearby particle-triangle candidates within a substep; motion/cell changes and overflow use full search; 0 baseline"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<float> CVarCandidateMargin(TEXT("chiffon.CandidateMargin"), 1.0f, TEXT("Conservative candidate margin in cm (0.001-10); query and target each get half. Smaller values rebuild/fall back sooner."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCandidateCapacity(TEXT("chiffon.CandidateCapacity"), 64, TEXT("Cached face IDs per particle (1-256). Overflow uses the full search, never truncates contacts."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCompactCollision(TEXT("chiffon.CompactCollision"), 0, TEXT("Experimental: 1 cache collision-only dispatch lists; 0 original full dispatches. Profile before enabling; fewer threads can still be slower."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCollisionWorkStats(TEXT("chiffon.CollisionWorkStats"), 0, TEXT("Increment to log collision dispatch counts once per instance; GPU times are in stat GPU / Chiffon.*"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarEdgeContactSolver(TEXT("chiffon.EdgeContactSolver"), 2, TEXT("2 parallel continuous edge contacts, 1 serial continuous contacts, 0 legacy discrete edges"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarEdgeCandidateCapacity(TEXT("chiffon.EdgeCandidateCapacity"), 64, TEXT("Parallel edge candidates per edge (1-64). Overflow uses the complete serial search."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarEdgeCandidatePool(TEXT("chiffon.EdgeCandidatePool"), -1, TEXT("-1 use the deformer's Large Edge Candidate Lists, 0 off, 1 on: edges with more candidates than chiffon.EdgeCandidateCapacity borrow a shared list of up to 256 before falling back to the serial search"), ECVF_RenderThreadSafe);
/** Longest candidate list of an edge that borrows from the shared pool. */
constexpr uint32 MaxEdgeCandidates = 256;
/** Rest angle between the faces of an edge from which it counts as a fold for Borders and Folds Only. */
constexpr float FoldAngleDegrees = 30.0f;

/**
 * Marks the border and fold edges of the cloth faces: bit K+3 of a face's edge bits for its owned edge K, and one
 * flag per distance constraint. Edges of more than two faces (non-manifold) count as borders.
 */
uint32 MarkBorderAndFoldEdges(const FChiffonSimulationData& Data, TArray<uint32>& FaceEdges, TArray<uint32>& ConstraintFlags)
{
	FaceEdges = Data.FaceEdges;
	ConstraintFlags.Init(0, Data.Constraints.Num());
	struct FEdgeFaces { int32 Count = 0; FVector3f Normal = FVector3f::ZeroVector; bool bFold = false; };
	TMap<uint64, FEdgeFaces> Edges;
	auto Key = [](uint32 A, uint32 B) { return (uint64(FMath::Min(A, B)) << 32) | FMath::Max(A, B); };
	auto Corners = [&Data](int32 Face, int32 Out[3])
	{
		const auto& F = Data.Faces[Face];
		if (F.W < 1 || F.W > uint32(Data.Groups.Num() / 2)) return false;
		Out[0] = Data.RenderToParticle[F.X]; Out[1] = Data.RenderToParticle[F.Y]; Out[2] = Data.RenderToParticle[F.Z];
		return Out[0] >= 0 && Out[1] >= 0 && Out[2] >= 0;
	};
	const float FoldDot = FMath::Cos(FMath::DegreesToRadians(FoldAngleDegrees));
	for (int32 Face = 0; Face < Data.Faces.Num(); ++Face)
	{
		int32 P[3];
		if (!Corners(Face, P)) continue;
		const FVector3f Normal = ((Data.RestPositions[P[1]] - Data.RestPositions[P[0]]) ^ (Data.RestPositions[P[2]] - Data.RestPositions[P[0]])).GetSafeNormal();
		for (int32 K = 0; K < 3; ++K)
		{
			FEdgeFaces& Edge = Edges.FindOrAdd(Key(P[K], P[(K + 1) % 3]));
			if (Edge.Count == 0) Edge.Normal = Normal;
			else if ((Edge.Normal | Normal) < FoldDot) Edge.bFold = true;
			++Edge.Count;
		}
	}
	auto Marked = [&](uint32 A, uint32 B) { const FEdgeFaces* Edge = Edges.Find(Key(A, B)); return Edge && (Edge->Count != 2 || Edge->bFold); };
	for (int32 Face = 0; Face < Data.Faces.Num(); ++Face)
	{
		int32 P[3];
		if (!Corners(Face, P)) continue;
		for (uint32 K = 0; K < 3; ++K)
			if ((Data.FaceEdges[Face] & (1u << K)) != 0 && Marked(P[K], P[(K + 1) % 3])) FaceEdges[Face] |= 8u << K;
	}
	uint32 Count = 0;
	for (int32 C = 0; C < Data.Constraints.Num(); ++C)
	{
		const auto& Constraint = Data.Constraints[C];
		if (Constraint.Rest.Y == 0 && Marked(Constraint.Indices.X, Constraint.Indices.Y)) { ConstraintFlags[C] = 1; ++Count; }
	}
	return Count;
}
TAutoConsoleVariable<int32> CVarParallelStrain(TEXT("chiffon.ParallelStrain"), 2, TEXT("Jacobi strain: 2 fused particle sweeps, 1 separate constraint/gather reference, 0 distance colors. Both Jacobi modes use two sweeps."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarStrainLimit(TEXT("chiffon.StrainLimit"), 1, TEXT("Debug: 1 shorten over-stretched edges after the pins each iteration (settings with Limit Stretch), 0 off"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarIterations(TEXT("chiffon.Iterations"), 0, TEXT("Debug: 0 use the deformer's iterations, otherwise override (1-32)"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarSimulate(TEXT("chiffon.Simulate"), 1, TEXT("0 resets particles to skin targets; 1 runs the M3 solver"), ECVF_RenderThreadSafe);
#if !UE_BUILD_SHIPPING
TAutoConsoleVariable<int32> CVarProfileEdges(TEXT("chiffon.ProfileEdges"), 0, TEXT("Increment to measure edge candidate/build/solve GPU passes for one frame without blocking."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarDumpSolver(TEXT("chiffon.DumpSolver"), 0, TEXT("Write ValidateSolver snapshots under Chiffon/Intermediate/SiennaDiagnostic when enabled."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarDebug(TEXT("chiffon.Debug"), 0, TEXT("Bit mask: 1 particles, 2 constraints, 4 capsules, 8 hash cells, 16 preset mask, 32 final mask"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarLogTiming(TEXT("chiffon.LogTiming"), 0, TEXT("Debug: 1 logs the fixed-step timing (delta, ticks, interpolation) of every simulated mesh each frame; 2 also logs the rendered positions of a free, a half-pinned and a pinned vertex"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarValidateSolver(TEXT("chiffon.ValidateSolver"), 0, TEXT("Increment to validate GPU output, pins and welded seams once"), ECVF_RenderThreadSafe);
#endif

uint32 FloatBits(float Value) { uint32 Bits; FMemory::Memcpy(&Bits, &Value, sizeof(Bits)); return Bits; }
float BitsFloat(uint32 Bits) { float Value; FMemory::Memcpy(&Value, &Bits, sizeof(Value)); return Value; }

TSharedPtr<FChiffonSimulationData, ESPMode::ThreadSafe> Snapshot(const UChiffonDeformer& Deformer, const UChiffonCookCache& Cache)
{
	const FChiffonCookedData& Cook = Cache.Data;
	if (Cache.FormatVersion != UChiffonCookCache::CurrentFormatVersion || Cache.Fingerprint.IsEmpty() || Cache.BuiltSettings != Deformer.Settings || Cook.Particles.IsEmpty()) return nullptr;
	auto Out = MakeShared<FChiffonSimulationData, ESPMode::ThreadSafe>();
	if (Cook.CpuSkin.Positions.Num() == Cook.RenderToParticle.Num() && Cook.CpuSkin.Ranges.Num() == Cook.RenderToParticle.Num())
		Out->CpuSkin = MakeShared<FChiffonCpuSkinData>(Cook.CpuSkin);
	Out->OriginalParticleCount = FMath::Max(Cook.OriginalParticleCount, Cook.Particles.Num());
	Out->Name = Cache.GetName(); Out->RenderToParticle = Cook.RenderToParticle;
	Out->NormalMapping = Cook.RenderNormalGroups.IsEmpty() ? Cook.RenderToParticle : Cook.RenderNormalGroups;
	Out->BindingWeights = Cook.RenderBindingWeights;
	for (const auto& B : Cook.RenderBindingParticles) Out->BindingParticles.Add({uint32(B.X),uint32(B.Y),uint32(B.Z),0});
	if (!Out->BindingParticles.IsEmpty() && (Out->BindingParticles.Num()!=Out->RenderToParticle.Num() || Out->BindingWeights.Num()!=Out->RenderToParticle.Num())) return nullptr;
	Out->Iterations = FMath::Clamp(Deformer.SolverIterations, 1, 32); Out->bColored = Deformer.bUseColoredSolver;
	for (const UChiffonSetting* Setting : Deformer.Settings)
	{
		if (!Setting || Setting->Gravity.ContainsNaN() || !FMath::IsFinite(Setting->Stiffness) || !FMath::IsFinite(Setting->BendStiffness) ||
			!FMath::IsFinite(Setting->Damping) || !FMath::IsFinite(Setting->MaxDistance)) return nullptr;
		const int32 Steps = FMath::Clamp(Setting->Substeps, 1, 16); Out->MaxSubsteps = FMath::Max(Out->MaxSubsteps, Steps);
		Out->Groups.Emplace(FVector3f(Setting->Gravity), FMath::Clamp(Setting->Damping, 0.0f, 1.0f));
		Out->Groups.Emplace(FMath::Clamp(Setting->Stiffness, 0.0f, 1.0f), FMath::Clamp(Setting->BendStiffness, 0.0f, 1.0f), FMath::Max(0.0f, Setting->MaxDistance), float(Steps));
	}
	for (int32 P : Cook.RenderToParticle) if (P != INDEX_NONE && !Cook.Particles.IsValidIndex(P)) return nullptr;
	if (!Cook.RenderBindingParticles.IsEmpty())
	{
		if (Cook.RenderNormalGroups.Num()!=Cook.RenderToParticle.Num() || Cook.OriginalParticleCount<Cook.Particles.Num()) return nullptr;
		for (int32 V=0; V<Cook.RenderToParticle.Num(); ++V)
		{
			const int32 P=Cook.RenderToParticle[V];
			if (P==INDEX_NONE) { if (Cook.RenderNormalGroups[V]!=INDEX_NONE) return nullptr; continue; }
			const auto& B=Cook.RenderBindingParticles[V]; const auto& W=Cook.RenderBindingWeights[V];
			if (Cook.RenderNormalGroups[V]<0 || Cook.RenderNormalGroups[V]>=Cook.OriginalParticleCount || W.ContainsNaN() || W.W<0 || W.W>1 || !FMath::IsNearlyEqual(W.X+W.Y+W.Z,1.f,1.e-4f)) return nullptr;
			for (int32 K=0; K<3; ++K) if (!Cook.Particles.IsValidIndex(B[K]) || W[K]<0 || Cook.Particles[B[K]].Group!=Cook.Particles[P].Group) return nullptr;
		}
	}
	else if (!Cook.RenderBindingWeights.IsEmpty() || !Cook.RenderNormalGroups.IsEmpty()) return nullptr;
	for (const auto& T:Cook.Triangles) for (int32 K=0; K<3; ++K) if (!Cook.Particles.IsValidIndex(T[K])) return nullptr;

	for (int32 I = 0; I < Cook.Particles.Num(); ++I)
	{
		const auto& P = Cook.Particles[I];
		if (!Deformer.Settings.IsValidIndex(P.Group) || !Cook.RenderToParticle.IsValidIndex(P.RenderVertex) || Cook.RenderToParticle[P.RenderVertex] != I ||
			!FMath::IsFinite(P.Mask) || P.Mask < 0 || P.Mask > 1) return nullptr;
		if (!FMath::IsFinite(P.PinDistance) || P.PinDistance<0) return nullptr;
		Out->PinDistances.Add(P.PinDistance);
		Out->RestPositions.Add(P.Position);
		Out->Particles.Add({uint32(P.RenderVertex), uint32(P.Group), FloatBits(P.Mask), FloatBits(P.PresetMask)});
		if (P.TetherAnchor != INDEX_NONE && (!Cook.Particles.IsValidIndex(P.TetherAnchor) || Cook.Particles[P.TetherAnchor].Group != P.Group || !FMath::IsFinite(P.TetherLength))) return nullptr;
		Out->Tethers.Emplace(P.TetherAnchor, int32(FloatBits(P.TetherLength)));
	}
	if (!Cook.RenderTriangles.IsEmpty())
	{
		if (Cook.RenderUV.Num() != Cook.RenderToParticle.Num()) return nullptr;
		Out->UV = Cook.RenderUV;
		TArray<TArray<FIntPoint>> Corners;
		Corners.SetNum(Out->UV.Num());
		for (const auto& T : Cook.RenderTriangles)
		{
			for (int32 K = 0; K < 3; ++K) if (!Corners.IsValidIndex(T[K])) return nullptr;
			int32 Group = INDEX_NONE;
			const int32 P = Cook.RenderToParticle[T.X];
			if (P >= 0) Group = Cook.Particles[P].Group;
			bool bUniform = true;
			for (int32 K = 0; K < 3; ++K)
			{
				Corners[T[K]].Emplace(T[(K + 1) % 3], T[(K + 2) % 3]);
				const int32 Other = Cook.RenderToParticle[T[K]];
				bUniform &= (Other < 0 ? INDEX_NONE : Cook.Particles[Other].Group) == Group;
			}
			if (bUniform && Group == INDEX_NONE) Out->Faces.Add({uint32(T.X), uint32(T.Y), uint32(T.Z), uint32(Group + 1)});
		}
		// Collision triangles use the cooked simulation surface, never the dense render mesh.
		for (const auto& T : Cook.Triangles)
		{
			Out->Faces.Add({uint32(Cook.Particles[T.X].RenderVertex),uint32(Cook.Particles[T.Y].RenderVertex),uint32(Cook.Particles[T.Z].RenderVertex),uint32(Cook.Particles[T.X].Group+1)});
		}
		for (const auto& List : Corners)
		{
			Out->CornerRanges.Emplace(Out->Corners.Num(), List.Num());
			Out->Corners.Append(List);
		}
		// Welded render vertices share one particle; normals are gathered across all of them
		// (the shader still keeps hard edges apart by comparing the skinned source normals).
		TArray<TArray<uint32>> Members;
		Members.SetNum(Cook.RenderNormalGroups.IsEmpty() ? Cook.Particles.Num() : Cook.OriginalParticleCount);
		for (int32 Vertex = 0; Vertex < Cook.RenderToParticle.Num(); ++Vertex)
		{
			const int32 Particle = Out->NormalMapping[Vertex];
			if (Particle != INDEX_NONE)
			{
				Members[Particle].Add(uint32(Vertex));
			}
		}
		for (const TArray<uint32>& List : Members)
		{
			Out->MemberRanges.Emplace(Out->Members.Num(), List.Num());
			Out->Members.Append(List);
		}
	}
	if (!Cook.BodyPositions.IsEmpty())
	{
		if (Cook.BodyWeightRanges.Num()!=Cook.BodyPositions.Num() || Cook.BodyWeights.Num()!=Cook.BodyBones.Num()) return nullptr;
		Out->BodyRanges=Cook.BodyWeightRanges;
		for (const auto& P : Cook.BodyPositions) Out->BodyRest.Emplace(P,1);
		for (int32 I=0; I<Cook.BodyBones.Num(); ++I) Out->BodyWeights.Emplace(Cook.BodyBones[I],FloatBits(Cook.BodyWeights[I]));
		const uint32 Base=Cook.RenderToParticle.Num();
		for(const auto& T : Cook.BodyTriangles) Out->Faces.Add({Base+T.X,Base+T.Y,Base+T.Z,uint32(Deformer.Settings.Num()+1)});
	}
	{
		// Every cloth edge (welded particles) is tested from one of its faces only.
		TSet<uint64> SeenEdges;
		Out->FaceEdges.Init(0, Out->Faces.Num());
		for (int32 I = 0; I < Out->Faces.Num(); ++I)
		{
			const FChiffonUInt4& Face = Out->Faces[I];
			if (Face.W < 1 || int32(Face.W) > Deformer.Settings.Num()) continue;
			const uint32 Corner[3] = { Face.X, Face.Y, Face.Z };
			for (int32 K = 0; K < 3; ++K)
			{
				const uint32 A = uint32(Cook.RenderToParticle[Corner[K]]), B = uint32(Cook.RenderToParticle[Corner[(K + 1) % 3]]);
				bool bSeen = false;
				SeenEdges.Add((uint64(FMath::Min(A, B)) << 32) | FMath::Max(A, B), &bSeen);
				if (!bSeen) Out->FaceEdges[I] |= 1u << K;
			}
		}
	}
	for (const auto& C : Cook.Distances) Out->Constraints.Add({{uint32(C.A), uint32(C.B), 0, 0}, FVector4f(C.RestLength, 0, 0, 0)});
	for (const auto& C : Cook.Bends) Out->Constraints.Add({{uint32(C.A), uint32(C.B), uint32(C.C), uint32(C.D)}, FVector4f(C.RestAngle, 1, 0, 0)});
	TArray<TArray<uint32>> Adj; Adj.SetNum(Cook.Particles.Num());
	for (int32 I = 0; I < Out->Constraints.Num(); ++I)
	{
		const auto& C = Out->Constraints[I]; const uint32 Ids[4] = {C.Indices.X, C.Indices.Y, C.Indices.Z, C.Indices.W};
		const uint32 Count = C.Rest.Y > 0 ? 4 : 2;
		if (!FMath::IsFinite(C.Rest.X)) return nullptr;
		for (uint32 K = 0; K < Count; ++K)
		{
			if (!Out->Particles.IsValidIndex(Ids[K]) || Out->Particles[Ids[K]].Y != Out->Particles[Ids[0]].Y) return nullptr;
			for (uint32 J = 0; J < K; ++J) if (Ids[J] == Ids[K]) return nullptr;
			Adj[Ids[K]].Add(I * 4 + K);
		}
	}
	for (const auto& List : Adj)
	{
		Out->AdjacencyRanges.Add({uint32(Out->Adjacency.Num()), uint32(List.Num()), 0, 0}); Out->Adjacency.Append(List);
	}
	auto AddColors = [&](const TArray<int32>& Offsets, int32 Base, int32 Count)
	{
		if (Offsets.IsEmpty() || Offsets[0] != 0 || Offsets.Last() != Count) return false;
		for (int32 Color = 0; Color + 1 < Offsets.Num(); ++Color)
		{
			if (Offsets[Color] > Offsets[Color + 1]) return false;
			TSet<uint32> Used;
			for (int32 I = Base + Offsets[Color]; I < Base + Offsets[Color + 1]; ++I)
			{
				if (!Out->Constraints.IsValidIndex(I)) return false;
				const auto& C = Out->Constraints[I]; const uint32 Ids[4] = {C.Indices.X, C.Indices.Y, C.Indices.Z, C.Indices.W};
				for (int32 K = 0; K < (C.Rest.Y > 0 ? 4 : 2); ++K) { if (Used.Contains(Ids[K])) return false; Used.Add(Ids[K]); }
			}
			Out->ColorRanges.Emplace(Base + Offsets[Color], Offsets[Color + 1] - Offsets[Color]);
		}
		return true;
	};
	if (!AddColors(Cook.DistanceColorOffsets, 0, Cook.Distances.Num())) return nullptr;
	Out->NumDistanceColors = Out->ColorRanges.Num();
	if (!AddColors(Cook.BendColorOffsets, Cook.Distances.Num(), Cook.Bends.Num())) return nullptr;
	return Out;
}
}

TSharedPtr<const FChiffonInstanceData, ESPMode::ThreadSafe> BuildChiffonInstanceData(const UChiffonDeformer* Deformer, const USkinnedMeshComponent* Component)
{
	auto Result = MakeShared<FChiffonInstanceData, ESPMode::ThreadSafe>();
	if (!Deformer || !Component) return Result;
	FString Key = FString::Printf(TEXT("%s|%s|%d|%d"), *Deformer->GetPathName(), *GetPathNameSafe(Component->GetSkinnedAsset()), Deformer->SolverIterations, Deformer->bUseColoredSolver);
	for (const UChiffonCookCache* Cache : Deformer->CookCaches)
	{
		if (!Cache || Cache->Mesh != Component->GetSkinnedAsset() || Cache->BuiltSettings != Deformer->Settings) continue;
		Key += TEXT("|") + Cache->GetPathName() + TEXT(":") + Cache->Fingerprint;
	}
	static FCriticalSection CacheLock;
	static TMap<FString, TWeakPtr<const FChiffonInstanceData, ESPMode::ThreadSafe>> Shared;
	FScopeLock Guard(&CacheLock);
	if (const auto* Existing = Shared.Find(Key)) if (auto Pinned = Existing->Pin()) return Pinned;
	for (auto It = Shared.CreateIterator(); It; ++It) if (!It.Value().IsValid()) It.RemoveCurrent();
	TArray<TSharedPtr<FChiffonSimulationData, ESPMode::ThreadSafe>> Built;
	for (const UChiffonCookCache* Cache : Deformer->CookCaches)
	{
		if (!Cache || Cache->Mesh != Component->GetSkinnedAsset()) continue;
		if (auto Data = Snapshot(*Deformer, *Cache))
		{
			Built.Add(Data);
			Result->LODs.Add(Cache->LOD, Data);
			UE_LOG(LogChiffonSolver, Display, TEXT("M3 snapshot: %s particles=%d constraints=%d groups=%d maxSubsteps=%d iterations=%d mode=%s"),
				*Cache->GetName(), Data->Particles.Num(), Data->Constraints.Num(), Deformer->Settings.Num(), Data->MaxSubsteps, Data->Iterations, Data->bColored ? TEXT("Colored") : TEXT("Jacobi"));
		}
		else UE_LOG(LogChiffonSolver, Error, TEXT("M3 rejected invalid/stale cache: %s; rebuild before creating the instance"), *Cache->GetPathName());
	}
	// Map by reference-space proximity within the same group. Newly visible or distant areas start at skin.
	constexpr float CellSize = 4.f;
	auto Cell = [](FVector3f P) { return FIntVector(FMath::FloorToInt(P.X / CellSize), FMath::FloorToInt(P.Y / CellSize), FMath::FloorToInt(P.Z / CellSize)); };
	for (const auto& Source : Built)
	{
		if (Built.Num() < 2) break;
		TMap<FIntVector, TArray<int32>> Buckets;
		for (int32 P = 0; P < Source->Particles.Num(); ++P) Buckets.FindOrAdd(Cell(Source->RestPositions[P])).Add(P);
		for (const auto& Dest : Built)
		{
			if (Source == Dest) continue;
			auto& Map = Dest->TransferFrom.Add(Source->Name);
			for (int32 P = 0; P < Dest->Particles.Num(); ++P)
			{
				const FIntVector Center = Cell(Dest->RestPositions[P]);
				int32 Best = INDEX_NONE;
				float BestDist = CellSize * CellSize;
				for (int32 X = -1; X <= 1; ++X) for (int32 Y = -1; Y <= 1; ++Y) for (int32 Z = -1; Z <= 1; ++Z)
				{
					const auto* Candidates = Buckets.Find(Center + FIntVector(X,Y,Z));
					if (!Candidates) continue;
					for (int32 S : *Candidates)
					{
						if (Source->Particles[S].Y != Dest->Particles[P].Y) continue;
						const float Dist = FVector3f::DistSquared(Source->RestPositions[S], Dest->RestPositions[P]);
						if (Dist < BestDist) { Best = S; BestDist = Dist; }
					}
				}
				Map.Add(Best);
			}
		}
	}
	Shared.Add(Key, Result);
	return Result;
}

class FChiffonSimulationCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FChiffonSimulationCS);
	SHADER_USE_PARAMETER_STRUCT(FChiffonSimulationCS, FGlobalShader);
public:
	class FPass : SHADER_PERMUTATION_INT("CJ_PASS", 46);
	class FCompactCollision : SHADER_PERMUTATION_BOOL("CJ_COMPACT_COLLISION");
	class FCandidateCache : SHADER_PERMUTATION_BOOL("CJ_CANDIDATE_CACHE");
	class FContactCache : SHADER_PERMUTATION_BOOL("CJ_CONTACT_CACHE");
	class FEarlyStiffness : SHADER_PERMUTATION_BOOL("CJ_EARLY_STIFFNESS");
	class FRegions : SHADER_PERMUTATION_BOOL("CJ_CONTACT_REGIONS");
	class FLateNeighbors : SHADER_PERMUTATION_BOOL("CJ_LATE_NEIGHBORS");
	using FPermutationDomain = TShaderPermutationDomain<FPass, FCompactCollision, FCandidateCache, FEarlyStiffness, FContactCache, FRegions, FLateNeighbors>;
	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, NumParticles)
		SHADER_PARAMETER(uint32, NumVertices)
		SHADER_PARAMETER(uint32, NumConstraints)
		SHADER_PARAMETER(uint32, RangeStart)
		SHADER_PARAMETER(uint32, RangeCount)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, CollisionWork)
		SHADER_PARAMETER(uint32, Substep)
		SHADER_PARAMETER(uint32, TickIndex)
		SHADER_PARAMETER(float, TickStartFrac)
		SHADER_PARAMETER(float, TickEndFrac)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, FrameTargets)
		SHADER_PARAMETER(uint32, NumTicks)
		SHADER_PARAMETER(uint32, ResetState)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int>, TransferMap)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, StrainPositions)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, OldPositions)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, OldPrevious)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, OldTargets)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float3>, RestPositions)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, BodyRest)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int2>, BodyRanges)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int2>, BodyWeights)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, BoneRows)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, BodySkinned)
		SHADER_PARAMETER(uint32, GroupCount)
		SHADER_PARAMETER(uint32, CountContacts)
		SHADER_PARAMETER(uint32, ContactIteration)
		SHADER_PARAMETER(uint32, HasRenderBindings)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int>, NormalMapping)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, BindingParticles)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, BindingWeights)
		SHADER_PARAMETER(uint32, StableContacts)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<int4>, HashCells)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, ContactFaces)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, ContactTimes)
		SHADER_PARAMETER(uint32, DispatchStride)
		SHADER_PARAMETER(uint32, RegionCount)
		SHADER_PARAMETER(uint32, RegionWords)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, RegionOwners)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, RegionRanges)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, RegionEntries)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, RegionBoundsOut)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, RegionBoundsIn)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, RegionFaceBoundsOut)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, RegionFaceBoundsIn)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, RegionPairsOut)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, RegionPairsIn)
		SHADER_PARAMETER(uint32, NumQueryEdges)
		SHADER_PARAMETER(uint32, UseBorderEdgeIndices)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, BorderEdgeIndices)
		SHADER_PARAMETER(uint32, EdgeLeafCount)
		SHADER_PARAMETER(uint32, EdgeLeafBase)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, EdgeLeaves)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, EdgeQueryFlags)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, EdgeBoundsLow)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, EdgeBoundsHigh)
		SHADER_PARAMETER(uint32, EdgeCandidateCapacity)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint2>, EdgeCandidates)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, EdgeCandidateCounts)
		SHADER_PARAMETER(uint32, EdgePoolEdges)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint2>, EdgeCandidatePool)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, EdgePoolIndex)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, EdgePoolCounter)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint4>, EdgeContactParticles)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, EdgeContactWeights)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, EdgeContactPlanes)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float>, EdgeContactLambdas)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, ContactNormals)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, ContactBarycentrics)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float>, ContactLambdas)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, ContactDegrees)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<int4>, ContactDeltas)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, ContactCacheMotionRead)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, ContactCacheLists)
		SHADER_PARAMETER(uint32, ContactCacheValidate)
		SHADER_PARAMETER(uint32, ContactCacheCapacity)
		SHADER_PARAMETER(float, ContactCacheMargin)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, ContactCacheMotion)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, ContactCacheReference)
		SHADER_PARAMETER(uint32, CandidateCapacity)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, CandidateFaces)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, CandidateBounds)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, CandidateMotion)
		SHADER_PARAMETER(float, CandidateMargin)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, CandidateQueries)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, ContactTotals)
		SHADER_PARAMETER(uint32, HashMask)
		SHADER_PARAMETER(float, MaxThickness)
		SHADER_PARAMETER(float, HashPad)
		SHADER_PARAMETER(float, ClothReach)
		SHADER_PARAMETER(uint32, ClothContacts)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, Thickness)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, EdgeContacts)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, ContinuousContacts)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, CollisionRules)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, Faces)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, FaceEdges)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float2>, UV)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int2>, Corners)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int2>, CornerRanges)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, Heads)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, Links)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, FacePositions)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, FacePrevious)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float4>, OutputTangents)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<float4>, SourceTangents)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, Members)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int2>, MemberRanges)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, PreviousOffsets)
		SHADER_PARAMETER(float, InterpolationAlpha)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int2>, Tethers)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, PinDistances)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, CapsuleMargins)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, TetherSlack)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, ShapeStiffness)
		SHADER_PARAMETER(float, FrameStep)
		SHADER_PARAMETER(FVector3f, ComponentDelta)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, MotionGroups)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, Capsules)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, PreviousCapsules)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, FrameSkin)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, Meta)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int>, Mapping)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FConstraint>, Constraints)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, Groups)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint2>, ShapeRanges)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, Ranges)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, Adjacency)
		SHADER_PARAMETER(uint32, HasDisplayMorph)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, DisplaySkin)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, SkinPositions)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, Positions)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, PreviousPositions)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, LastTargets)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, Targets)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float>, Lambdas)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, ShapeLambdas)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, Corrections)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float>, OutputPositions)
	END_SHADER_PARAMETER_STRUCT()
	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		const FPermutationDomain Permutation(Parameters.PermutationId);
		const int32 Pass = Permutation.Get<FPass>();
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM6) &&
			(!Permutation.Get<FCompactCollision>() || Pass == ChiffonPass::Hash || Pass == ChiffonPass::TriangleContact || Pass == ChiffonPass::RefreshFaces || Pass == ChiffonPass::EdgeContact) &&
			(!Permutation.Get<FCandidateCache>() || Pass == ChiffonPass::Hash || Pass == ChiffonPass::TriangleContact || Pass == ChiffonPass::RefreshFaces) &&
			(!Permutation.Get<FEarlyStiffness>() || Pass == ChiffonPass::Jacobi || Pass == ChiffonPass::Colored) &&
			(!Permutation.Get<FContactCache>() || Pass == ChiffonPass::ContactBuild) &&
			(!Permutation.Get<FLateNeighbors>() || (Pass == ChiffonPass::ContactBuild && !Permutation.Get<FRegions>() && !Permutation.Get<FContactCache>())) &&
			(!Permutation.Get<FRegions>() || ((Pass == ChiffonPass::ContactBuild || Pass == ChiffonPass::EdgeCandidates) && !Permutation.Get<FContactCache>()));
	}
	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& Environment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, Environment); Environment.SetDefine(TEXT("CHIFFON_THREAD_GROUP_SIZE"), ThreadGroupSize);
		Environment.SetDefine(TEXT("CHIFFON_CONTACT_SLOTS"), 12);
		Environment.SetDefine(TEXT("CHIFFON_EDGE_CONTACT_SLOTS"), 4);
		Environment.SetDefine(TEXT("CHIFFON_EDGE_MAX_CANDIDATES"), MaxEdgeCandidates);
	}
};
IMPLEMENT_GLOBAL_SHADER(FChiffonSimulationCS, "/Plugin/Chiffon/Private/ChiffonSimulation.usf", "MainCS", SF_Compute);

ERDGPassFlags ResolveChiffonQueue(const FRDGBuilder& Graph, EChiffonAsyncCompute Setting, bool bEarly, FName& Reason)
{
	const int32 Override = CVarAsyncCompute.GetValueOnRenderThread();
	const bool bRequested = Override >= 0 ? Override != 0 :
		Setting == EChiffonAsyncCompute::On || (Setting == EChiffonAsyncCompute::Auto && bEarly);
	Reason = Override >= 0 ? FName(TEXT("chiffon.AsyncCompute override")) : NAME_None;
	if (!Graph.IsAsyncComputeEnabled())
	{
		if (bRequested) Reason = TEXT("Async queue unavailable in this render graph");
		return ERDGPassFlags::Compute;
	}
	static const auto* RDGPolicy = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.RDG.AsyncCompute"));
	if (!bRequested && RDGPolicy && RDGPolicy->GetValueOnRenderThread() == 2)
	{
		Reason = TEXT("RDG forces async compute");
		return ERDGPassFlags::AsyncCompute;
	}
	return bRequested ? ERDGPassFlags::AsyncCompute : ERDGPassFlags::Compute;
}

#if !UE_BUILD_SHIPPING
bool NeedsChiffonRenderDiagnostics(const FChiffonSimulationState& State)
{
	return CVarDebug.GetValueOnRenderThread() != 0 || CVarLogTiming.GetValueOnRenderThread() >= 2 ||
		CVarValidateSolver.GetValueOnRenderThread() > State.Request;
}
#endif

TArray<uint32> GetChiffonBorderEdgeFlags(const FChiffonSimulationData& Data)
{
	TArray<uint32> FaceBits, Flags;
	MarkBorderAndFoldEdges(Data, FaceBits, Flags);
	return Flags;
}

TSharedPtr<FChiffonStaticBuffers> GetChiffonStaticBuffers(FRDGBuilder& GraphBuilder, const TSharedPtr<const FChiffonSimulationData>& Data)
{
	auto Upload = [&](const auto& Array, const TCHAR* Name)
	{
		using TElement = typename std::decay_t<decltype(Array)>::ElementType;
		const TElement Dummy{};
		return GraphBuilder.ConvertToExternalBuffer(CreateStructuredBuffer(GraphBuilder, Name, sizeof(TElement), FMath::Max(1, Array.Num()), Array.IsEmpty() ? &Dummy : Array.GetData(), FMath::Max(1, Array.Num()) * sizeof(TElement)));
	};
	auto Buffers = Data->GPU.Pin();
	if (!Buffers)
	{
		Buffers = MakeShared<FChiffonStaticBuffers, ESPMode::ThreadSafe>();
		Buffers->RestPositions = Upload(Data->RestPositions,TEXT("Chiffon.RestPositions"));
		Buffers->BodyRest = Upload(Data->BodyRest,TEXT("Chiffon.BodyRest"));
		Buffers->BodyRanges = Upload(Data->BodyRanges,TEXT("Chiffon.BodyRanges"));
		Buffers->BodyWeights = Upload(Data->BodyWeights,TEXT("Chiffon.BodyWeights"));
		Buffers->Faces = Upload(Data->Faces, TEXT("Chiffon.Faces"));
		TArray<uint32> FaceEdgeBits, EdgeQueryFlags;
		const uint32 MarkedEdges = MarkBorderAndFoldEdges(*Data, FaceEdgeBits, EdgeQueryFlags);
		UE_LOG(LogChiffonSolver, Display, TEXT("Edge contacts %s: %u of %d distance edges are borders or folds"), *Data->Name, MarkedEdges,
			Data->Constraints.FilterByPredicate([](const auto& C) { return C.Rest.Y == 0; }).Num());
		TArray<uint32> BorderEdges;
		for (int32 Index = 0; Index < EdgeQueryFlags.Num(); ++Index)
			if (EdgeQueryFlags[Index]) BorderEdges.Add(Index);
		Buffers->BorderEdgeCount = BorderEdges.Num();
		Buffers->BorderEdgeIndices = Upload(BorderEdges, TEXT("Chiffon.BorderEdgeIndices"));
		Buffers->FaceEdges = Upload(FaceEdgeBits, TEXT("Chiffon.FaceEdges"));
		Buffers->EdgeQueryFlags = Upload(EdgeQueryFlags, TEXT("Chiffon.EdgeQueryFlags"));
		// Immutable edge ordering is shared by instances. Only the swept bounds are refitted on the GPU.
		TArray<FChiffonUInt4> EdgeLeaves;
		for (int32 Face=0; Face<Data->Faces.Num(); ++Face)
		{
			const auto& F=Data->Faces[Face];
			if (F.W<1 || F.W>uint32(Data->Groups.Num()/2)) continue;
			const int32 Corners[3]={Data->RenderToParticle[F.X],Data->RenderToParticle[F.Y],Data->RenderToParticle[F.Z]};
			if (Corners[0]<0 || Corners[1]<0 || Corners[2]<0) continue;
			// Bit 31 of the group: a border or fold edge.
			for (uint32 K=0; K<3; ++K) if ((FaceEdgeBits[Face]&(1u<<K))!=0)
				EdgeLeaves.Add({uint32(Corners[K]),uint32(Corners[(K+1)%3]),uint32(Corners[(K+2)%3]),(F.W-1)|((FaceEdgeBits[Face]&(8u<<K))!=0 ? 0x80000000u : 0u)});
		}
		FVector3f Low(FLT_MAX),High(-FLT_MAX);
		for (const auto& E:EdgeLeaves)
		{
			const FVector3f Center=(Data->RestPositions[E.X]+Data->RestPositions[E.Y])*0.5f;
			Low=Low.ComponentMin(Center); High=High.ComponentMax(Center);
		}
		auto Spread=[](uint32 X) { X&=1023; X=(X|(X<<16))&0x030000ff; X=(X|(X<<8))&0x0300f00f; X=(X|(X<<4))&0x030c30c3; return (X|(X<<2))&0x09249249; };
		auto Morton=[&](const FChiffonUInt4& E)
		{
			const FVector3f Center=(Data->RestPositions[E.X]+Data->RestPositions[E.Y])*0.5f;
			uint32 Key=0;
			for (int32 Axis=0; Axis<3; ++Axis) Key|=Spread(uint32(FMath::Clamp((Center[Axis]-Low[Axis])/FMath::Max(High[Axis]-Low[Axis],1.e-6f)*1023.f,0.f,1023.f)))<<Axis;
			return Key;
		};
		EdgeLeaves.Sort([&](const FChiffonUInt4& A,const FChiffonUInt4& B) { const uint32 KA=Morton(A),KB=Morton(B); return KA!=KB ? KA<KB : (A.X!=B.X ? A.X<B.X : A.Y<B.Y); });
		Buffers->EdgeLeafCount=EdgeLeaves.Num();
		Buffers->EdgeLeafBase=FMath::RoundUpToPowerOfTwo(FMath::Max(1u,Buffers->EdgeLeafCount));
		Buffers->EdgeLeaves=Upload(EdgeLeaves,TEXT("Chiffon.EdgeLeaves"));
		Buffers->UV = Upload(Data->UV, TEXT("Chiffon.UV"));
		Buffers->Corners = Upload(Data->Corners, TEXT("Chiffon.Corners"));
		Buffers->CornerRanges = Upload(Data->CornerRanges, TEXT("Chiffon.CornerRanges"));
		Buffers->Members = Upload(Data->Members, TEXT("Chiffon.Members"));
		Buffers->MemberRanges = Upload(Data->MemberRanges, TEXT("Chiffon.MemberRanges"));
		Buffers->NormalMapping = Upload(Data->NormalMapping.IsEmpty() ? Data->RenderToParticle : Data->NormalMapping, TEXT("Chiffon.NormalMapping"));
		Buffers->BindingParticles = Upload(Data->BindingParticles, TEXT("Chiffon.BindingParticles"));
		Buffers->BindingWeights = Upload(Data->BindingWeights, TEXT("Chiffon.BindingWeights"));
		Buffers->Tethers = Upload(Data->Tethers, TEXT("Chiffon.Tethers"));
		TArray<float> PinDistances=Data->PinDistances; if (PinDistances.IsEmpty()) PinDistances.Init(1.e20f,Data->Particles.Num());
		Buffers->PinDistances = Upload(PinDistances, TEXT("Chiffon.PinDistances"));
		Buffers->Meta = Upload(Data->Particles, TEXT("Chiffon.Meta")); Buffers->Mapping = Upload(Data->RenderToParticle, TEXT("Chiffon.Mapping"));
		Buffers->Constraints = Upload(Data->Constraints, TEXT("Chiffon.Constraints"));
		// Keep distance-only neighbors alongside the general solver adjacency. Build once per
		// shared GPU cache, so strain sweeps never walk the much larger bend adjacency.
		TArray<FChiffonUInt4> Ranges = Data->AdjacencyRanges;
		TArray<uint32> Adjacency = Data->Adjacency;
		for (FChiffonUInt4& Range : Ranges)
		{
			Range.Z = Adjacency.Num();
			for (uint32 K = 0; K < Range.Y; ++K)
			{
				const uint32 Entry = Data->Adjacency[Range.X + K];
				const auto& Constraint = Data->Constraints[Entry / 4];
				if (Constraint.Rest.Y == 0 && Entry % 4 < 2)
				{
					const uint32 Corner = Entry % 4;
					const uint32 Other = Corner == 0 ? Constraint.Indices.Y : Constraint.Indices.X;
					Adjacency.Add(Other * 2 + Corner);
					Adjacency.Add(FloatBits(Constraint.Rest.X));
				}
			}
			Range.W = (Adjacency.Num() - Range.Z) / 2;
		}
		// Keep the original summation order, omitting the zero bend corrections.
		TArray<FIntPoint> ShapeRanges;
		for (const FChiffonUInt4& Range : Data->AdjacencyRanges)
		{
			const int32 Start = Adjacency.Num();
			for (uint32 K = 0; K < Range.Y; ++K)
			{
				const uint32 Entry = Data->Adjacency[Range.X + K];
				if (Data->Constraints[Entry / 4].Rest.Y == 0 && Entry % 4 < 2)
				{
					Adjacency.Add((Entry / 4) * 2 + Entry % 4);
				}
			}
			ShapeRanges.Emplace(Start, Adjacency.Num() - Start);
		}
		Buffers->ShapeRanges = Upload(ShapeRanges, TEXT("Chiffon.ShapeRanges"));
		Buffers->Ranges = Upload(Ranges, TEXT("Chiffon.AdjRanges")); Buffers->Adjacency = Upload(Adjacency, TEXT("Chiffon.Adjacency"));
		Data->GPU = Buffers;
	}
	return Buffers;
}

void AddChiffonPublishedTangents(FRDGBuilder& Graph, ERHIFeatureLevel::Type FeatureLevel,
	const FChiffonSimulationState& State, const FChiffonFrame& Frame, FRDGBufferRef Skin, FRDGBufferRef Position, FRDGBufferRef Tangent)
{
	if (!State.Static || State.Data->Corners.IsEmpty() || !CVarSimulate.GetValueOnRenderThread()) return;
	FChiffonSimulationCS::FPermutationDomain Permutation;
	Permutation.Set<FChiffonSimulationCS::FPass>(ChiffonPass::Tangents);
	TShaderMapRef<FChiffonSimulationCS> Shader(GetGlobalShaderMap(FeatureLevel), Permutation);
	auto* P = Graph.AllocParameters<FChiffonSimulationCS::FParameters>();
	FMemory::Memzero(P, sizeof(*P));
	P->RangeCount = P->NumVertices = State.Data->RenderToParticle.Num();
	const auto& Buffers = *State.Static;
	auto Read = [&Graph](const TRefCountPtr<FRDGPooledBuffer>& Buffer) { return Graph.CreateSRV(Graph.RegisterExternalBuffer(Buffer)); };
	P->Mapping = Read(Buffers.Mapping);
	P->Meta = Read(Buffers.Meta);
	P->NormalMapping = Read(Buffers.NormalMapping);
	P->Members = Read(Buffers.Members);
	P->MemberRanges = Read(Buffers.MemberRanges);
	P->CornerRanges = Read(Buffers.CornerRanges);
	P->Corners = Read(Buffers.Corners);
	P->UV = Read(Buffers.UV);
	P->ShapeStiffness = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("Chiffon.PublishShape"), sizeof(float),
		Frame.ShapeStiffness.Num(), Frame.ShapeStiffness.GetData(), Frame.ShapeStiffness.Num() * sizeof(float)));
	P->SkinPositions = Graph.CreateSRV(Skin);
	P->OutputPositions = Graph.CreateUAV(Position, PF_R32_FLOAT);
	P->OutputTangents = Graph.CreateUAV(Tangent, PF_R16G16B16A16_SNORM);
	auto* Source = Graph.CreateBuffer(Tangent->Desc, TEXT("Chiffon.PublishSourceTangents"));
	AddCopyBufferPass(Graph, Source, Tangent);
	P->SourceTangents = Graph.CreateSRV(Source, PF_R16G16B16A16_SNORM);
	const FIntVector Groups = FComputeShaderUtils::GetGroupCountWrapped(P->NumVertices, ThreadGroupSize);
	P->DispatchStride = Groups.X * ThreadGroupSize;
	FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("Chiffon.PublishTangents"), Frame.PassFlags, Shader, P, Groups);
}

bool AddChiffonSimulationPasses(FRDGBuilder& GraphBuilder, ERHIFeatureLevel::Type FeatureLevel,
	FChiffonSimulationState& State, TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe> Data,
	FRDGBufferRef SkinPositions, FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents, FRDGBufferRef BoneRows,
	float DeltaSeconds, bool bReset, const FChiffonFrame& Frame, FRDGBufferRef* OutContactCounters, FChiffonSkinStages* SkinStages, FRDGBufferRef DisplaySkin)
{
	check(IsInRenderingThread());
	RDG_EVENT_SCOPE(GraphBuilder, "Chiffon.Solver");
	FName QueueReason;
	const ERDGPassFlags PassFlags = Frame.PassFlags == ERDGPassFlags::None ?
		ResolveChiffonQueue(GraphBuilder, Frame.AsyncCompute, false, QueueReason) : Frame.PassFlags;
	if (!Data || Data->Particles.IsEmpty()) return false;
	const uint32 ParticleCount = Data->Particles.Num(), ConstraintCount = Data->Constraints.Num();
#if !UE_BUILD_SHIPPING
	if (State.RenderReadback && State.RenderReadback->IsReady() && State.PositionReadback->IsReady() && State.TargetReadback->IsReady() && State.SkinReadback->IsReady() && State.ContactReadback->IsReady() && State.TangentReadback->IsReady())
	{
		const auto& ReadData = *State.ReadbackData;
		const auto* X = static_cast<const FVector4f*>(State.PositionReadback->Lock(ReadData.Particles.Num() * sizeof(FVector4f)));
		const auto* T = static_cast<const FVector4f*>(State.TargetReadback->Lock(ReadData.Particles.Num() * sizeof(FVector4f)));
		const auto* Skin = static_cast<const FVector4f*>(State.SkinReadback->Lock(ReadData.RenderToParticle.Num()*sizeof(FVector4f)));
		const auto* R = static_cast<const float*>(State.RenderReadback->Lock(ReadData.RenderToParticle.Num() * 3 * sizeof(float)));
		float WorstPenetration = 0;
		uint32 InsideCapsule = 0, InsideSolid = 0;
		float WorstSolid = 0;
		const auto& Sample = State.ValidationFrame;
		uint32 Invalid = 0; float MaxOffset = 0, MaxPinError = 0, MaxSeamError = 0, MaxParticleOffset = 0;
		for (int32 P = 0; P < ReadData.Particles.Num(); ++P)
		{
			Invalid += FVector3f(X[P]).ContainsNaN() || FVector3f(T[P]).ContainsNaN();
			MaxParticleOffset = FMath::Max(MaxParticleOffset, FVector3f(X[P] - T[P]).Size());
		}
		for (int32 V = 0; V < ReadData.RenderToParticle.Num(); ++V)
		{
			const FVector3f Position(R[V * 3], R[V * 3 + 1], R[V * 3 + 2]); Invalid += Position.ContainsNaN();
			const int32 P = ReadData.RenderToParticle[V]; if (P == INDEX_NONE) continue;
			const uint32 Representative = ReadData.Particles[P].X;
			const uint32 NormalRepresentative = !ReadData.BindingParticles.IsEmpty() && !ReadData.NormalMapping.IsEmpty()
				? ReadData.Members[ReadData.MemberRanges[ReadData.NormalMapping[V]].X] : Representative;
			const FVector3f Rep(R[NormalRepresentative * 3], R[NormalRepresentative * 3 + 1], R[NormalRepresentative * 3 + 2]);
			MaxSeamError = FMath::Max(MaxSeamError, (Position - Rep).Size());
			const float Offset = (Position - FVector3f(Skin[V])).Size(); MaxOffset = FMath::Max(MaxOffset,Offset);
			const uint32 Group = ReadData.Particles[P].Y;
			const float RenderMask=ReadData.BindingWeights.IsEmpty()?BitsFloat(ReadData.Particles[P].Z):ReadData.BindingWeights[V].W;
			const float Radius = RenderMask * Sample.SolverGroups[Group * 2 + 1].Z;
			if (Radius > 0 && Sample.ShapeStiffness[Group]<1)
			{
				const auto& Motion = Sample.MotionGroups[Group];
				float Depth = 0, SolidDepth = 0;
				for (int32 C=int32(Motion.Z); C<int32(Motion.Z+Motion.W); ++C)
				{
					const FVector3f A(Sample.Capsules[2*C]), B(Sample.Capsules[2*C+1]);
					const FVector3f Axis = B-A;
					const float H = FMath::Clamp(FVector3f::DotProduct(Position-A,Axis)/FMath::Max(Axis.SizeSquared(),1.e-8f),0.f,1.f);
					const float FullDepth=Sample.Capsules[2*C].W-(Position-A-H*Axis).Size();
					const float Margin=FMath::Min(Sample.Thickness[Group],ReadData.PinDistances.IsEmpty()?1.e20f:ReadData.PinDistances[P]*0.25f);
					Depth=FMath::Max(Depth,FullDepth-Sample.Thickness[Group]+Margin);
					SolidDepth=FMath::Max(SolidDepth,FullDepth-Sample.Thickness[Group]);
				}
				InsideCapsule += Depth > 0.01f;
				WorstPenetration = FMath::Max(WorstPenetration,Depth);
				InsideSolid += SolidDepth>0.001f;
				WorstSolid=FMath::Max(WorstSolid,SolidDepth);
			}
			MaxPinError = FMath::Max(MaxPinError, FMath::Max(0.0f, Offset - Radius));
		}
		const auto* Totals=static_cast<const uint32*>(State.ContactReadback->Lock(52));
		if (CVarContactSolver.GetValueOnRenderThread()!=0 && Sample.EdgeContacts.ContainsByPredicate([](uint32 Mode) { return Mode != 0; })) UE_LOG(LogChiffonSolver,Display,TEXT("Edge manifold request=%d constraints=%u swept=%u conservative=%u overflowEdges=%u"),State.Request,Totals[10],Totals[11],Totals[9],Totals[12]);
		const auto* Tangents=static_cast<const int16*>(State.TangentReadback->Lock(ReadData.RenderToParticle.Num()*16));
		float NormalError=0, OrthogonalError=0;
		for(int32 V=0; V<ReadData.RenderToParticle.Num(); ++V)
		{
			if (ReadData.RenderToParticle[V]==INDEX_NONE) continue;
			const int16* Packed=Tangents+V*8;
			const FVector3f Tangent=FVector3f(Packed[0],Packed[1],Packed[2])/32767.f;
			const FVector3f Normal=FVector3f(Packed[4],Packed[5],Packed[6])/32767.f;
			NormalError=FMath::Max(NormalError,FMath::Abs(1.f-Normal.Size()));
			OrthogonalError=FMath::Max(OrthogonalError,FMath::Abs(FVector3f::DotProduct(Normal,Tangent)));
		}
		if (CVarDebug.GetValueOnRenderThread()==0)
			UE_LOG(LogChiffonSolver,Display,TEXT("Surface sample %s request=%d body=%u group=%u self=%u external=%u normalError=%.5f tangentDot=%.5f"),*ReadData.Name,State.Request,Totals[0],Totals[1],Totals[2],Totals[3],NormalError,OrthogonalError);
		if (CVarContactSolver.GetValueOnRenderThread()!=0 && Totals[5]>0)
		{
			UE_LOG(LogChiffonSolver, Display, TEXT("Contact manifold %s solved=%u queries=%u reduced=%u bucketNodes=%u constraints=%u"), *ReadData.Name, Totals[4], Totals[5], Totals[6], Totals[7], Totals[8]);
		}
		else if (Totals[4] + Totals[5] + Totals[6] > 0)
		{
			UE_LOG(LogChiffonSolver, Display, TEXT("Candidate cache %s reused=%u rebuilt=%u motionOrOverflowFallback=%u bucketNodes=%u surfaceMotion=%u queryMoved=%u overflow=%u"), *ReadData.Name, Totals[4], Totals[5], Totals[6], Totals[7], Totals[8], Totals[9], Totals[10]);
		}
		State.ContactReadback->Unlock(); State.TangentReadback->Unlock();
		State.ContactReadback.Reset(); State.TangentReadback.Reset();
		const int32 Debug = CVarDebug.GetValueOnRenderThread();
		if (Debug)
		{
			TArray<FVector> Points, Ends, Centers, Extents;
			TArray<FColor> Colors;
			const FTransform& Transform = Sample.Transform;
			if (Debug & (1 | 16 | 32))
			{
				for (int32 P = 0; P < ReadData.Particles.Num(); P += FMath::Max(1, ReadData.Particles.Num()/1200))
				{
					Points.Add(Transform.TransformPosition(FVector(FVector3f(X[P]))));
					const float Mask = BitsFloat((Debug & 32) ? ReadData.Particles[P].Z : ReadData.Particles[P].W);
					Colors.Add(Debug & 48 ? FColor(uint8(Mask*255), 40, uint8((1-Mask)*255)) : FColor::Green);
				}
			}
			if (Debug & 2)
			{
				for (int32 I=0; I<ReadData.Constraints.Num(); I+=FMath::Max(1,ReadData.Constraints.Num()/600))
				{
					const auto& Indices=ReadData.Constraints[I].Indices;
					Ends.Add(Transform.TransformPosition(FVector(FVector3f(X[Indices.X]))));
					Ends.Add(Transform.TransformPosition(FVector(FVector3f(X[Indices.Y]))));
				}
			}
			if ((Debug & 8) && Sample.bTriangleCollision && !Sample.Thickness.IsEmpty())
			{
				const float Pad = *std::max_element(Sample.Thickness.GetData(),Sample.Thickness.GetData()+Sample.Thickness.Num());
				for (int32 I=0; I<ReadData.Faces.Num(); I+=FMath::Max(1,ReadData.Faces.Num()/120))
				{
					const auto& F=ReadData.Faces[I];
					if (F.X >= uint32(ReadData.RenderToParticle.Num())) continue;
					FBox Box(ForceInit);
					for (uint32 V : {F.X,F.Y,F.Z}) Box+=FVector(R[V*3],R[V*3+1],R[V*3+2]);
					Box=Box.ExpandBy(Pad);
					const double Size=FMath::Pow(2.0,FMath::Clamp(FMath::CeilToInt(FMath::Log2(FMath::Max(1.0, Box.GetSize().GetMax()))),0,15));
					const FVector Low=Box.Min/Size, High=Box.Max/Size;
					for (int32 A=FMath::FloorToInt(Low.X); A<=FMath::FloorToInt(High.X); ++A)
						for (int32 B=FMath::FloorToInt(Low.Y); B<=FMath::FloorToInt(High.Y); ++B)
							for (int32 C=FMath::FloorToInt(Low.Z); C<=FMath::FloorToInt(High.Z); ++C)
							{
								Centers.Add(Transform.TransformPosition((FVector(A,B,C)+FVector(0.5))*Size));
								Extents.Add(Transform.GetScale3D().GetAbs()*(Size*0.5));
							}
				}
			}
			AsyncTask(ENamedThreads::GameThread, [World=Sample.World, Transform, Debug, Capsules=Sample.Capsules, Points=MoveTemp(Points), Colors=MoveTemp(Colors), Ends=MoveTemp(Ends), Centers=MoveTemp(Centers), Extents=MoveTemp(Extents)]()
			{
				if (!World.IsValid()) return;
				for(int32 I=0; I<Points.Num(); ++I) DrawDebugPoint(World.Get(),Points[I],3,Colors[I],false,0.12f);
				for(int32 I=0; I<Ends.Num(); I+=2) DrawDebugLine(World.Get(),Ends[I],Ends[I+1],FColor::Yellow,false,0.12f);
				for(int32 I=0; I<Centers.Num(); ++I) DrawDebugBox(World.Get(),Centers[I],Extents[I],Transform.GetRotation(),FColor::Cyan,false,0.12f);
				if (Debug & 4) for(int32 I=0; I<Capsules.Num(); I+=2)
				{
					const FVector A=Transform.TransformPosition(FVector(FVector3f(Capsules[I]))), B=Transform.TransformPosition(FVector(FVector3f(Capsules[I+1])));
					const FVector Axis=B-A;
					const float Radius=Capsules[I].W*Transform.GetScale3D().GetAbsMin();
					DrawDebugCapsule(World.Get(),(A+B)*0.5,Axis.Size()*0.5+Radius,Radius,Axis.IsNearlyZero()? FQuat::Identity : FQuat::FindBetweenNormals(FVector::UpVector,Axis.GetSafeNormal()),FColor::Orange,false,0.12f);
				}
			});
		}
		{
			// Edge strain (length / rest - 1) of distance constraints of at least 0.3 cm (tiny edges dominate a plain maximum),
			// and the strain of the straight particle-anchor distance against the tether's rest surface distance (>= 2 cm).
			TArray<float> Strains, SkinStrains, TetherStrains;
			for (const FChiffonGPUConstraint& C : ReadData.Constraints)
			{
				if (C.Rest.Y > 0 || C.Rest.X < 0.3f) continue;
				Strains.Add(FVector3f(X[C.Indices.X] - X[C.Indices.Y]).Size() / C.Rest.X - 1.0f);
				// The same edge on the skinned targets: stretch that comes from skinning, not from the solver.
				SkinStrains.Add(FVector3f(T[C.Indices.X] - T[C.Indices.Y]).Size() / C.Rest.X - 1.0f);
			}
			for (int32 P = 0; P < ReadData.Tethers.Num(); ++P)
			{
				const FIntPoint& Tether = ReadData.Tethers[P];
				const float Rest = BitsFloat(uint32(Tether.Y));
				if (Tether.X < 0 || Rest < 2.0f) continue;
				TetherStrains.Add(FVector3f(X[P] - X[Tether.X]).Size() / Rest - 1.0f);
			}
			{
				// The most stretched edges, with the masks and skin offsets of their ends, to tell what holds them apart.
				TArray<TPair<float, int32>> Worst;
				for (int32 I = 0; I < ReadData.Constraints.Num(); ++I)
				{
					const FChiffonGPUConstraint& C = ReadData.Constraints[I];
					if (C.Rest.Y > 0 || C.Rest.X < 0.3f) continue;
					Worst.Emplace(FVector3f(X[C.Indices.X] - X[C.Indices.Y]).Size() / C.Rest.X - 1.0f, I);
				}
				Worst.Sort([](const TPair<float, int32>& A, const TPair<float, int32>& B) { return A.Key > B.Key; });
				for (int32 K = 0; K < FMath::Min(5, Worst.Num()); ++K)
				{
					const FChiffonGPUConstraint& C = ReadData.Constraints[Worst[K].Value];
					const uint32 A = C.Indices.X, B = C.Indices.Y;
					UE_LOG(LogChiffonSolver, Display, TEXT("Worst edge %s #%d strain=%.3f rest=%.3f maskA=%.3f maskB=%.3f offsetA=%.2f offsetB=%.2f"),
						*ReadData.Name, K, Worst[K].Key, C.Rest.X, BitsFloat(ReadData.Particles[A].Z), BitsFloat(ReadData.Particles[B].Z),
						FVector3f(X[A] - T[A]).Size(), FVector3f(X[B] - T[B]).Size());
				}
			}
			auto Percentile = [](TArray<float>& Values, float Fraction) { return Values.IsEmpty() ? 0.0f : Values[FMath::Min(Values.Num() - 1, int32(Fraction * Values.Num()))]; };
			Strains.Sort();
			SkinStrains.Sort();
			TetherStrains.Sort();
			UE_LOG(LogChiffonSolver, Display, TEXT("Skin stretch sample %s request=%d strain p50=%.4f p99=%.4f max=%.4f"),
				*ReadData.Name, State.Request, Percentile(SkinStrains, 0.5f), Percentile(SkinStrains, 0.99f), Percentile(SkinStrains, 1.0f));
			UE_LOG(LogChiffonSolver, Display, TEXT("Stretch sample %s request=%d collision=%d iterations=%d solver=%d tethersCVar=%d edges=%d strain p50=%.4f p99=%.4f max=%.4f | tethers=%d strain p50=%.4f p99=%.4f max=%.4f"),
				*ReadData.Name, State.Request, CVarCollision.GetValueOnRenderThread(), CVarIterations.GetValueOnRenderThread(), CVarSolverMode.GetValueOnRenderThread(),
				CVarTethers.GetValueOnRenderThread(), Strains.Num(), Percentile(Strains, 0.5f), Percentile(Strains, 0.99f), Percentile(Strains, 1.0f),
				TetherStrains.Num(), Percentile(TetherStrains, 0.5f), Percentile(TetherStrains, 0.99f), Percentile(TetherStrains, 1.0f));
		}
		{
			// Cloth edges that pass through a cloth triangle they share no particle with. 0 = the cloth does not cut through itself.
			TArray<FIntVector> ClothTriangles;
			for (const auto& Face : ReadData.Faces)
			{
				if (Face.W < 1 || int32(Face.W) > Sample.Thickness.Num() || !ReadData.RenderToParticle.IsValidIndex(Face.X)) continue;
				ClothTriangles.Emplace(ReadData.RenderToParticle[Face.X], ReadData.RenderToParticle[Face.Y], ReadData.RenderToParticle[Face.Z]);
			}
			TArray<int32> Edges;
			for (int32 I = 0; I < ReadData.Constraints.Num(); ++I) if (ReadData.Constraints[I].Rest.Y <= 0) Edges.Add(I);
			const int32 Step = FMath::Max(1, Edges.Num() / 2000);
			// Counted for the simulated cloth and for the skinned (modeled) shape: crossings the model already has are not the solver's.
			int32 Tested = 0, Crossings = 0, SkinCrossings = 0, RestCrossings=0;
			TSet<uint64> Pairs[3];
			TArray<FVector4f> Rest; for (const auto& P:ReadData.RestPositions) Rest.Emplace(P,1);
			for (int32 E = 0; E < Edges.Num() && !ClothTriangles.IsEmpty(); E += Step, ++Tested)
			{
				const FChiffonGPUConstraint& C = ReadData.Constraints[Edges[E]];
				const int32 A = C.Indices.X, B = C.Indices.Y;
				for (int32 Pose = 0; Pose < 3; ++Pose)
				{
					const FVector4f* Points = Pose == 0 ? X : Pose == 1 ? T : Rest.GetData();
					const FVector3f P0(Points[A]), P1(Points[B]), D = P1 - P0;
					const FVector3f Lo = P0.ComponentMin(P1), Hi = P0.ComponentMax(P1);
					for (int32 TI=0; TI<ClothTriangles.Num(); ++TI)
					{
						const auto& Tri=ClothTriangles[TI];
						if (Tri.X == A || Tri.Y == A || Tri.Z == A || Tri.X == B || Tri.Y == B || Tri.Z == B) continue;
						const FVector3f T0(Points[Tri.X]), T1(Points[Tri.Y]), T2(Points[Tri.Z]);
						const FVector3f TLo = T0.ComponentMin(T1).ComponentMin(T2), THi = T0.ComponentMax(T1).ComponentMax(T2);
						if (TLo.X > Hi.X || TLo.Y > Hi.Y || TLo.Z > Hi.Z || THi.X < Lo.X || THi.Y < Lo.Y || THi.Z < Lo.Z) continue;
						const FVector3f E1 = T1 - T0, E2 = T2 - T0, H = FVector3f::CrossProduct(D, E2);
						const float Det = FVector3f::DotProduct(E1, H);
						if (FMath::Abs(Det) < 1.e-12f) continue;
						const FVector3f S = P0 - T0, Q = FVector3f::CrossProduct(S, E1);
						const float U = FVector3f::DotProduct(S, H) / Det, V = FVector3f::DotProduct(D, Q) / Det, Along = FVector3f::DotProduct(E2, Q) / Det;
						if (U < 0 || V < 0 || U + V > 1 || Along <= 0 || Along >= 1) continue;
						++(Pose == 0 ? Crossings : Pose == 1 ? SkinCrossings : RestCrossings);
						Pairs[Pose].Add((uint64(Edges[E])<<32)|uint32(TI));
					}
				}
			}
			int32 NewCrossings=0, AdjacentNew=0, ExistingSkin=0, ExistingRest=0;
			for (uint64 Key:Pairs[0])
			{
				if (Pairs[1].Contains(Key)) { ++ExistingSkin; continue; }
				if (Pairs[2].Contains(Key)) { ++ExistingRest; continue; }
				++NewCrossings;
				const auto& C=ReadData.Constraints[int32(Key>>32)]; const auto& Tri=ClothTriangles[int32(uint32(Key))];
				bool Neighbor=false;
				for (uint32 P:{C.Indices.X,C.Indices.Y})
				{
					const auto& NeighborRange=ReadData.AdjacencyRanges[P];
					for (uint32 J=0; J<NeighborRange.Y; ++J)
					{
						const auto& E=ReadData.Constraints[ReadData.Adjacency[NeighborRange.X+J]/4]; if (E.Rest.Y!=0) continue;
						const int32 Other=E.Indices.X==P?E.Indices.Y:E.Indices.X;
						Neighbor|=Other==Tri.X || Other==Tri.Y || Other==Tri.Z;
					}
				}
				AdjacentNew+=Neighbor;
			}
			UE_LOG(LogChiffonSolver,Display,TEXT("Intersection classes request=%d new=%d adjacentNew=%d sharedSkin=%d sharedRest=%d restTotal=%d"),State.Request,NewCrossings,AdjacentNew,ExistingSkin,ExistingRest,RestCrossings);
			UE_LOG(LogChiffonSolver, Display, TEXT("Self intersection sample %s request=%d clothContacts=%d edges=%d triangles=%d crossings=%d skinCrossings=%d"),
				*ReadData.Name, State.Request, CVarClothContacts.GetValueOnRenderThread(), Tested, ClothTriangles.Num(), Crossings, SkinCrossings);
		}
		const FString DumpPath=FPaths::Combine(FPaths::ProjectPluginsDir(),TEXT("Chiffon/Intermediate/SiennaDiagnostic"),FString::Printf(TEXT("solver_%d.csv"),State.Request));
		if (CVarDumpSolver.GetValueOnRenderThread()!=0 && State.Request>0)
		{
			FString CSV;
			for (int32 P=0; P<ReadData.Particles.Num(); ++P)
			{
				const auto& ReferencePosition=ReadData.RestPositions[P];
				CSV+=FString::Printf(TEXT("P,%d,%u,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g\n"),P,ReadData.Particles[P].Y,BitsFloat(ReadData.Particles[P].Z),X[P].X,X[P].Y,X[P].Z,T[P].X,T[P].Y,T[P].Z,ReferencePosition.X,ReferencePosition.Y,ReferencePosition.Z);
			}
			for (int32 E=0; E<ReadData.Constraints.Num(); ++E)
			{
				const auto& C=ReadData.Constraints[E];
				if (C.Rest.Y==0) CSV+=FString::Printf(TEXT("E,%d,%u,%u,%.9g\n"),E,C.Indices.X,C.Indices.Y,C.Rest.X);
			}
			for (int32 I=0; I<ReadData.Faces.Num(); ++I)
			{
				const auto& F=ReadData.Faces[I];
				if (F.W>=1 && F.W<=uint32(Sample.MotionGroups.Num())) CSV+=FString::Printf(TEXT("F,%d,%d,%d,%d\n"),I,ReadData.RenderToParticle[F.X],ReadData.RenderToParticle[F.Y],ReadData.RenderToParticle[F.Z]);
			}
			for (int32 I=0; I<Sample.Capsules.Num(); I+=2)
			{
				const auto& A=Sample.Capsules[I]; const auto& B=Sample.Capsules[I+1];
				CSV+=FString::Printf(TEXT("C,%d,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g\n"),I/2,A.X,A.Y,A.Z,A.W,B.X,B.Y,B.Z);
			}
			UE_LOG(LogChiffonSolver,Display,TEXT("Solver snapshot request=%d saved=%d path=%s"),State.Request,FFileHelper::SaveStringToFile(CSV,*DumpPath),*DumpPath);
		}
		State.SkinReadback->Unlock(); State.PositionReadback->Unlock(); State.TargetReadback->Unlock(); State.RenderReadback->Unlock();
		UE_LOG(LogChiffonSolver, Display, TEXT("M3 GPU validation: %s request=%d particles=%d ticks=%llu invalid=%u maxOffsetCm=%.6f particleOffsetCm=%.6f pinViolationCm=%.6f seamErrorCm=%.9f"),
			*ReadData.Name, State.Request, ReadData.Particles.Num(), State.TickCount, Invalid, MaxOffset, MaxParticleOffset, MaxPinError, MaxSeamError);
		if (!Debug)
			UE_LOG(LogChiffonSolver, Display, TEXT("Contact sample %s request=%d capsules=%d marginInside=%u marginCm=%.4f solidInside=%u solidCm=%.4f"), *ReadData.Name, State.Request, Sample.Capsules.Num()/2, InsideCapsule, WorstPenetration, InsideSolid, WorstSolid);
		State.SkinReadback.Reset(); State.PositionReadback.Reset(); State.TargetReadback.Reset(); State.RenderReadback.Reset();
	}
#endif
	bReset |= State.Data != Data || !State.Positions.IsValid() || !State.PreviousOffsets.IsValid() || !State.FrameTargets.IsValid();
	const FVector Location = Frame.Transform.GetLocation();
	const FVector Displacement = !State.Positions.IsValid() ? FVector::ZeroVector : Location - State.LastLocation;
	const bool bTeleport = Frame.TeleportDistance > 0 && Displacement.SizeSquared() > FMath::Square(Frame.TeleportDistance);
	if (bTeleport) UE_LOG(LogChiffonSolver, Display, TEXT("Teleport reset: %s"), *Data->Name);
	State.LastLocation = Location;
	const TArray<int32>* Transfer = State.Data && State.Data != Data && !bTeleport ? Data->TransferFrom.Find(State.Data->Name) : nullptr;
	FRDGBufferRef OldPosition = nullptr, OldPrevious = nullptr, OldTargets = nullptr;
	if (Transfer && State.Positions.IsValid())
	{
		OldPosition = GraphBuilder.RegisterExternalBuffer(State.Positions);
		OldPrevious = GraphBuilder.RegisterExternalBuffer(State.PreviousPositions);
		OldTargets = GraphBuilder.RegisterExternalBuffer(State.LastTargets);
	}
	if (bReset)
	{
		State.CollisionWork.bValid = false;
		State.Data = Data; State.Accumulator = 0; State.TickCount = 0; State.LastFrame = MAX_uint64;
		auto Persistent = [&](const TCHAR* Name) { return GraphBuilder.ConvertToExternalBuffer(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), ParticleCount), Name)); };
		State.Positions = Persistent(TEXT("Chiffon.SimPosition")); State.PreviousPositions = Persistent(TEXT("Chiffon.SimPrevious")); State.LastTargets = Persistent(TEXT("Chiffon.LastTargets"));
		State.PreviousOffsets = Persistent(TEXT("Chiffon.PreviousOffsets"));
		State.FrameTargets = Persistent(TEXT("Chiffon.FrameTargets"));
		State.Static = GetChiffonStaticBuffers(GraphBuilder, Data);
		UE_LOG(LogChiffonSolver, Display, TEXT("M3 allocated: %s particles=%u constraints=%u"), *Data->Name, ParticleCount, ConstraintCount);
	}
	const bool bEnabled = CVarSimulate.GetValueOnRenderThread() != 0;
	const uint64 SimulationFrame = Frame.bUseMorphTargets || Frame.PoseFrame == MAX_uint64 ? uint64(GFrameCounterRenderThread) : Frame.PoseFrame;
	const bool bNewFrame = State.LastFrame != SimulationFrame;
	State.LastFrame = SimulationFrame;
	if (bTeleport) State.Accumulator = 0;
	// Time this frame adds; the fixed ticks taken now end inside (now - FrameDelta, now].
	const float FrameDelta = (!bEnabled || bTeleport || !bNewFrame || !FMath::IsFinite(DeltaSeconds)) ? 0.0f : FMath::Clamp(DeltaSeconds, 0.0f, MaxCatchupTicks * FixedFrameStep);
	if (!bEnabled || bTeleport) State.Accumulator = 0;
	else State.Accumulator += FrameDelta;
	const uint32 Ticks = FMath::Min(MaxCatchupTicks, FMath::FloorToInt((State.Accumulator + 1.e-7) / FixedFrameStep));
	State.Accumulator = FMath::Max(0.0, State.Accumulator - Ticks * FixedFrameStep); State.TickCount += Ticks;
	if (CVarLogTiming.GetValueOnRenderThread() != 0)
	{
		UE_LOG(LogChiffonSolver, Display, TEXT("Timing %s frame=%llu new=%d dt=%.5f ticks=%u acc=%.5f alpha=%.3f move=%.3f time=%.4f"),
			*Data->Name, uint64(GFrameCounterRenderThread), bNewFrame ? 1 : 0, DeltaSeconds, Ticks, State.Accumulator, float(State.Accumulator / FixedFrameStep),
			Displacement.Size(), FPlatformTime::Seconds());
	}
	FRDGBufferRef Targets = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), ParticleCount), TEXT("Chiffon.Targets"));
	FRDGBufferRef Lambda = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(float), FMath::Max(1u, ConstraintCount)), TEXT("Chiffon.Lambda"));
	FRDGBufferRef Correction = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), FMath::Max(1u, ConstraintCount * 4)), TEXT("Chiffon.Corrections"));
	FChiffonSimulationCS::FParameters Common;
	// The shader-parameter macro supplies an empty constructor. Inactive features
	// still contribute neutral scalar values, e.g. the contact-cache hash padding.
	FMemory::Memzero(&Common, sizeof(Common));
	Common.NumParticles = ParticleCount; Common.NumVertices = Data->RenderToParticle.Num(); Common.NumConstraints = ConstraintCount;
	if (Frame.MotionGroups.Num() * 2 != Data->Groups.Num()) return false;
	const FVector4f Dummy = FVector4f(0, 0, 0, 0);
	auto UploadFrame = [&](const TArray<FVector4f>& Array, const TCHAR* Name)
	{
		return GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, Name, sizeof(FVector4f), FMath::Max(1, Array.Num()),
			Array.IsEmpty() ? &Dummy : Array.GetData(), FMath::Max(1, Array.Num()) * sizeof(FVector4f)));
	};
	const bool bCollisionEnabled = CVarCollision.GetValueOnRenderThread() != 0;
	{
		TArray<FVector4f> Motion = Frame.MotionGroups;
		if (!bCollisionEnabled)
		{
			for (FVector4f& Group : Motion) Group.W = 0;
		}
		Common.MotionGroups = UploadFrame(Motion, TEXT("Chiffon.MotionGroups"));
	}
	Common.Capsules = UploadFrame(Frame.Capsules, TEXT("Chiffon.Capsules"));
	// Capsules move with the bones; ticks inside this frame see them between last frame and now.
	const bool bSameCapsules = !bReset && !bTeleport && State.PreviousCapsules.Num() == Frame.Capsules.Num();
	Common.PreviousCapsules = UploadFrame(bSameCapsules ? State.PreviousCapsules : Frame.Capsules, TEXT("Chiffon.PreviousCapsules"));
	State.PreviousCapsules = Frame.Capsules;
	// The component's move this frame, in component space. It is applied to the particles spread over the
	// ticks by the time each covers (pass 17), not all at once, so a large move at a low frame rate does not
	// throw the cloth against its pin and tether limits in the first tick.
	const FVector3f FrameShift = FVector3f(Frame.Transform.InverseTransformVector(Displacement));
	Common.ResetState = bReset || bTeleport || !bEnabled; Common.FrameStep = FixedFrameStep; Common.NumTicks = Ticks;
	Common.Meta = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Meta)); Common.Mapping = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Mapping));
	Common.Constraints = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Constraints)); Common.Groups = UploadFrame(Frame.SolverGroups, TEXT("Chiffon.LiveGroups"));
	Common.Ranges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Ranges)); Common.Adjacency = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Adjacency));
	Common.SkinPositions = GraphBuilder.CreateSRV(SkinPositions);
	Common.HasDisplayMorph = DisplaySkin != nullptr;
	Common.DisplaySkin = DisplaySkin ? GraphBuilder.CreateSRV(DisplaySkin) : Common.SkinPositions;
	FRDGBufferRef Position = GraphBuilder.RegisterExternalBuffer(State.Positions);
	Common.Positions = GraphBuilder.CreateUAV(Position); Common.PreviousPositions = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.PreviousPositions));
	Common.LastTargets = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.LastTargets)); Common.Targets = GraphBuilder.CreateUAV(Targets);
	Common.ShapeLambdas = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), FMath::Max(1u, ConstraintCount + ParticleCount)), TEXT("Chiffon.ShapeLambda")));
	Common.Lambdas = GraphBuilder.CreateUAV(Lambda); Common.Corrections = GraphBuilder.CreateUAV(Correction); Common.OutputPositions = GraphBuilder.CreateUAV(OutputPositions, PF_R32_FLOAT);
	if (OutputTangents) Common.OutputTangents = GraphBuilder.CreateUAV(OutputTangents, PF_R16G16B16A16_SNORM);
	Common.UV = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->UV));
	Common.Corners = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Corners));
	Common.CornerRanges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->CornerRanges));
	Common.Members = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Members));
	Common.MemberRanges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->MemberRanges));
	Common.NormalMapping = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->NormalMapping));
	Common.BindingParticles = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BindingParticles));
	Common.BindingWeights = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BindingWeights));
	Common.HasRenderBindings = !Data->BindingParticles.IsEmpty();
	Common.PreviousOffsets = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.PreviousOffsets));
	Common.FrameTargets = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.FrameTargets));
	Common.Tethers = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Tethers));
	Common.PinDistances = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->PinDistances));
	TArray<float> CapsuleMargins=Frame.Thickness; if (CapsuleMargins.IsEmpty()) CapsuleMargins.Init(0.f,FMath::Max(1,Frame.MotionGroups.Num()));
	Common.CapsuleMargins = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder,TEXT("Chiffon.CapsuleMargins"),sizeof(float),CapsuleMargins.Num(),CapsuleMargins.GetData(),CapsuleMargins.Num()*sizeof(float)));
	bool bStrainEnabled = false;
	{
		TArray<float> Slack = Frame.TetherSlack;
		Slack.SetNum(Frame.MotionGroups.Num());
		const int32 TetherMode = CVarTethers.GetValueOnRenderThread();
		for (int32 Group = 0; Group < Slack.Num(); ++Group)
		{
			if (TetherMode == 0) Slack[Group] = -1.0f;
			else if (TetherMode > 0 && Slack[Group] < 0.0f) Slack[Group] = 0.05f;
		}
		bStrainEnabled = CVarStrainLimit.GetValueOnRenderThread() != 0 && Slack.ContainsByPredicate([](float Value) { return Value >= 0; });
		Common.TetherSlack = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("Chiffon.TetherSlack"), sizeof(float), FMath::Max(1, Slack.Num()),
			Slack.IsEmpty() ? nullptr : Slack.GetData(), Slack.Num() * sizeof(float)));
		TArray<float> Shape = Frame.ShapeStiffness;
		Shape.SetNumZeroed(FMath::Max(1, Frame.MotionGroups.Num()));
		Common.ShapeStiffness = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("Chiffon.ShapeStiffness"), sizeof(float), Shape.Num(),
			Shape.GetData(), Shape.Num() * sizeof(float)));
	}
	// Output renders between the previous and the latest fixed tick: Accumulator holds the not-yet-simulated time.
	Common.InterpolationAlpha = Common.ResetState ? 1.0f : FMath::Clamp(float(State.Accumulator / FixedFrameStep), 0.0f, 1.0f);
	FRDGBufferRef Totals = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,18),TEXT("Chiffon.ContactTotals"));
	Common.ContactTotals=GraphBuilder.CreateUAV(Totals);
#if !UE_BUILD_SHIPPING
	Common.CountContacts=CVarValidateSolver.GetValueOnRenderThread()>0 && CVarValidateSolver.GetValueOnRenderThread()!=State.Request;
#endif
	if (OutContactCounters) { *OutContactCounters = Totals; Common.CountContacts = 1; }
	AddClearUAVPass(GraphBuilder,Common.ContactTotals,0u, PassFlags);
	const bool bTriangles = bCollisionEnabled && Frame.bTriangleCollision && !Data->Faces.IsEmpty();
	const int32 IterationOverride = CVarIterations.GetValueOnRenderThread();
	const int32 NumIterations = IterationOverride > 0 ? FMath::Min(IterationOverride, 32) : Frame.Iterations;
	bool bMovingSurfaces = false;
	for (int32 G=0; G<Frame.MotionGroups.Num(); ++G)
	{
		for (int32 S=1; S<=Frame.MotionGroups.Num(); ++S) bMovingSurfaces |= Frame.CollisionRules[G*(Frame.MotionGroups.Num()+2)+S] != 0;
	}
	const bool bClothContacts = bTriangles && bMovingSurfaces && CVarClothContacts.GetValueOnRenderThread() != 0;
	const bool bStableContacts = bClothContacts && CVarContactSolver.GetValueOnRenderThread() != 0;
	const bool bClothEdges = bClothContacts && CVarClothEdgeContacts.GetValueOnRenderThread() != 0 && Frame.EdgeContacts.ContainsByPredicate([](uint32 Mode) { return Mode != 0; });
	bool bContinuousEdges = false;
	for (int32 Group = 0; Group < Frame.EdgeContacts.Num(); ++Group)
	{
		bContinuousEdges |= Frame.EdgeContacts[Group] != 0 &&
			(!Frame.ContinuousContacts.IsValidIndex(Group) || Frame.ContinuousContacts[Group] != 0);
	}
	const bool bEdgeManifold=bStableContacts && bClothEdges && bContinuousEdges && CVarEdgeContactSolver.GetValueOnRenderThread()!=0;
	const uint32 DistanceCount = Data->NumDistanceColors > 0
		? Data->ColorRanges[Data->NumDistanceColors - 1].X + Data->ColorRanges[Data->NumDistanceColors - 1].Y : 0;
	const bool bCompactEdges = CVarCompactEdgeQueries.GetValueOnRenderThread() != 0;
	const bool bBorderQueriesOnly = bCompactEdges && !Frame.EdgeContacts.Contains(1u);
	Common.UseBorderEdgeIndices = bBorderQueriesOnly;
	Common.NumQueryEdges = bBorderQueriesOnly ? State.Static->BorderEdgeCount : (bCompactEdges ? DistanceCount : ConstraintCount);
	Common.StableContacts = bStableContacts;
	const bool bContactCache = bStableContacts && CVarContactCache.GetValueOnRenderThread() != 0;
	const bool bRequestRegions = bStableContacts && !bContactCache && CVarContactRegions.GetValueOnRenderThread() != 0;
	if (bRequestRegions && !State.Static->bTriedContactRegions)
		BuildChiffonContactRegions(GraphBuilder, *Data, *State.Static);
	const bool bRegions = bRequestRegions && State.Static->NumContactRegions > 0;
	if (bRegions)
	{
		Common.RegionCount = State.Static->NumContactRegions;
		Common.RegionWords = FMath::DivideAndRoundUp(Common.RegionCount, 32u);
		Common.RegionOwners = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->RegionOwners));
		Common.RegionRanges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->RegionRanges));
		Common.RegionEntries = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->RegionEntries));
		FRDGBufferRef Bounds = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Common.RegionCount * 2), TEXT("Chiffon.RegionBounds"));
		Common.RegionBoundsOut = GraphBuilder.CreateUAV(Bounds);
		Common.RegionBoundsIn = GraphBuilder.CreateSRV(Bounds);
		FRDGBufferRef FaceBounds = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Data->Faces.Num() * 2), TEXT("Chiffon.RegionFaceBounds"));
		Common.RegionFaceBoundsOut = GraphBuilder.CreateUAV(FaceBounds);
		Common.RegionFaceBoundsIn = GraphBuilder.CreateSRV(FaceBounds);
		FRDGBufferRef Pairs = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, Common.RegionCount * Common.RegionWords), TEXT("Chiffon.RegionPairs"));
		Common.RegionPairsOut = GraphBuilder.CreateUAV(Pairs);
		Common.RegionPairsIn = GraphBuilder.CreateSRV(Pairs);
	}
	if (bContactCache)
	{
		Common.ContactCacheValidate = CVarContactCache.GetValueOnRenderThread() == 2;
		Common.ContactCacheCapacity = FMath::Clamp(CVarContactCacheCapacity.GetValueOnRenderThread(), 1, 256);
		Common.ContactCacheMargin = FMath::Clamp(CVarContactCacheMargin.GetValueOnRenderThread(), 0.001f, 10.f);
		Common.ContactCacheMotion = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(4, 1), TEXT("Chiffon.ContactCacheMotion")));
		Common.ContactCacheReference = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(16, ParticleCount), TEXT("Chiffon.ContactCacheReference")));
		Common.ContactCacheLists = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(4, ParticleCount * (Common.ContactCacheCapacity + 1)), TEXT("Chiffon.ContactCacheLists")));
		Common.ContactCacheMotionRead = GraphBuilder.CreateSRV(Common.ContactCacheMotion->GetParent());
	}
	const bool bCandidateCache = !bStableContacts && bTriangles && NumIterations > 1 && CVarCandidateCache.GetValueOnRenderThread() != 0;
	if (bCandidateCache)
	{
		Common.CandidateCapacity = FMath::Clamp(CVarCandidateCapacity.GetValueOnRenderThread(), 1, 256);
		Common.CandidateMargin = FMath::Clamp(CVarCandidateMargin.GetValueOnRenderThread(), 0.001f, 10.0f);
		Common.CandidateBounds = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), Data->Faces.Num() * 2), TEXT("Chiffon.CandidateBounds")));
		Common.CandidateMotion = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), 1), TEXT("Chiffon.CandidateMotion")));
		Common.CandidateFaces = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), ParticleCount * Common.CandidateCapacity), TEXT("Chiffon.CandidateFaces")));
		Common.CandidateQueries = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), ParticleCount), TEXT("Chiffon.CandidateQueries")));
		// No clear is needed: iteration zero builds every active receiver before it can reuse a list.
	}
	const bool bCompactCollision = bTriangles && CVarCompactCollision.GetValueOnRenderThread() != 0;
	FRDGBufferSRVRef CollisionWorkSRV = nullptr;
	if (bCompactCollision)
	{
		UpdateChiffonCollisionWork(*Data, Frame, State.CollisionWork);
		if (!State.CollisionWork.Buffer)
		{
			const auto& Indices = State.CollisionWork.Indices;
			const uint32 Empty = 0;
			State.CollisionWork.Buffer = GraphBuilder.ConvertToExternalBuffer(CreateStructuredBuffer(GraphBuilder,
				TEXT("Chiffon.CollisionWork"), sizeof(uint32), FMath::Max(1, Indices.Num()),
				Indices.IsEmpty() ? &Empty : Indices.GetData(), FMath::Max(1, Indices.Num()) * sizeof(uint32)));
		}
		CollisionWorkSRV = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.CollisionWork.Buffer));
	}
	// Bound also on the baseline path; only the compact collision shader permutations read it.
	Common.CollisionWork = CollisionWorkSRV ? CollisionWorkSRV : GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Mapping));
	if (!bTriangles) State.FrameSkin.SafeRelease();
	bool bInitFrameSkin = false;
	FRDGBufferRef Heads = nullptr;
	if (bTriangles)
	{
		Common.BodySkinned = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,FMath::Max(1,Data->BodyRest.Num())), TEXT("Chiffon.BodySkinned")));
		Common.RestPositions = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->RestPositions));
		Common.BodyRest = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyRest));
		Common.BodyRanges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyRanges));
		Common.BodyWeights = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyWeights));
		// Prefer the rows gathered from the render bone buffers so the body uses the cloth's exact skinning matrices.
		Common.BoneRows = BoneRows ? GraphBuilder.CreateSRV(BoneRows) : UploadFrame(Frame.BoneRows, TEXT("Chiffon.BoneRows"));
		Common.GroupCount = Frame.Thickness.Num();
		TArray<uint32> ContinuousContacts = Frame.ContinuousContacts;
		if (ContinuousContacts.Num() != Frame.Thickness.Num()) ContinuousContacts.Init(1u, Frame.Thickness.Num());
		Common.ContinuousContacts = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("Chiffon.ContinuousContacts"), sizeof(uint32), ContinuousContacts.Num(), ContinuousContacts.GetData(), ContinuousContacts.Num() * sizeof(uint32)));
		Common.MaxThickness = FMath::Max(0.001f, *std::max_element(Frame.Thickness.GetData(), Frame.Thickness.GetData() + Frame.Thickness.Num()));
		const uint32 Count = Data->Faces.Num();
		Common.HashMask = FMath::RoundUpToPowerOfTwo(Count * (bStableContacts ? 8 : 2)) - 1;
		Common.Thickness = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("Chiffon.Thickness"), sizeof(float), Frame.Thickness.Num(), Frame.Thickness.GetData(), Frame.Thickness.Num() * sizeof(float)));
		Common.EdgeContacts = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("Chiffon.EdgeContacts"), sizeof(uint32), Frame.EdgeContacts.Num(), Frame.EdgeContacts.GetData(), Frame.EdgeContacts.Num() * sizeof(uint32)));
		Common.CollisionRules = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("Chiffon.CollisionRules"), sizeof(uint32), Frame.CollisionRules.Num(), Frame.CollisionRules.GetData(), Frame.CollisionRules.Num() * sizeof(uint32)));
		Common.Faces = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Faces));
		Common.FaceEdges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->FaceEdges));
		Common.EdgeQueryFlags = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->EdgeQueryFlags));
		Heads = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, Common.HashMask + 2), TEXT("Chiffon.HashHeads"));
		const uint32 SurfaceCount = Data->RenderToParticle.Num() + Data->BodyRest.Num();
		const bool bFreshSkin = bReset || bTeleport || !State.FrameSkin.IsValid() || State.FrameSkin->Desc.NumElements != SurfaceCount;
		if (bFreshSkin)
		{
			State.FrameSkin = GraphBuilder.ConvertToExternalBuffer(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), FMath::Max(1u, SurfaceCount)), TEXT("Chiffon.FrameSkin")));
		}
		Common.FrameSkin = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.FrameSkin));
		bInitFrameSkin = bFreshSkin;
		Common.Heads = GraphBuilder.CreateUAV(Heads);
		Common.Links = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, Count * 8), TEXT("Chiffon.HashLinks")));
		Common.HashCells = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Count * 8), TEXT("Chiffon.HashCells")));
		if (bStableContacts)
		{
			if (bEdgeManifold)
			{
				Common.BorderEdgeIndices = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BorderEdgeIndices));
				Common.EdgeLeafCount=State.Static->EdgeLeafCount; Common.EdgeLeafBase=State.Static->EdgeLeafBase;
				Common.EdgeLeaves=GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->EdgeLeaves));
				Common.EdgeBoundsLow=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,Common.EdgeLeafBase*2),TEXT("Chiffon.EdgeBoundsLow")));
				Common.EdgeBoundsHigh=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,Common.EdgeLeafBase*2),TEXT("Chiffon.EdgeBoundsHigh")));
				Common.EdgeCandidateCapacity=CVarEdgeContactSolver.GetValueOnRenderThread()>=2 ? FMath::Clamp(CVarEdgeCandidateCapacity.GetValueOnRenderThread(),1,64) : 0;
				// Few edges overflow; they share one pool instead of every edge reserving the long list.
				const int32 PoolRequest=CVarEdgeCandidatePool.GetValueOnRenderThread();
				const bool bPool=Common.EdgeCandidateCapacity>0 && (PoolRequest<0 ? Frame.bLargeEdgeCandidateLists : PoolRequest!=0);
				Common.EdgePoolEdges=bPool ? FMath::Clamp(ConstraintCount/16,64u,4096u) : 0;
				Common.EdgeCandidatePool=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(8,FMath::Max(1u,Common.EdgePoolEdges*(MaxEdgeCandidates-Common.EdgeCandidateCapacity))),TEXT("Chiffon.EdgeCandidatePool")));
				Common.EdgePoolIndex=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,FMath::Max(1u,Common.NumQueryEdges)),TEXT("Chiffon.EdgePoolIndex")));
				Common.EdgePoolCounter=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,1),TEXT("Chiffon.EdgePoolCounter")));
				Common.EdgeCandidates=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(8,FMath::Max(1u,Common.NumQueryEdges*Common.EdgeCandidateCapacity)),TEXT("Chiffon.EdgeCandidates")));
				Common.EdgeCandidateCounts=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,FMath::Max(1u,Common.NumQueryEdges)),TEXT("Chiffon.EdgeCandidateCounts")));
				const uint32 EdgeSlots=FMath::Max(1u,Common.NumQueryEdges * 4);
				Common.EdgeContactParticles=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,EdgeSlots),TEXT("Chiffon.EdgeContactParticles")));
				Common.EdgeContactWeights=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,EdgeSlots),TEXT("Chiffon.EdgeContactWeights")));
				Common.EdgeContactPlanes=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,EdgeSlots),TEXT("Chiffon.EdgeContactPlanes")));
				Common.EdgeContactLambdas=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,EdgeSlots),TEXT("Chiffon.EdgeContactLambdas")));
			}
			const uint32 Slots = ParticleCount * 12;
			Common.ContactTimes = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, ParticleCount), TEXT("Chiffon.ContactTimes")));
			Common.ContactFaces = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, Slots), TEXT("Chiffon.ContactFaces")));
			Common.ContactNormals = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Slots), TEXT("Chiffon.ContactNormals")));
			Common.ContactBarycentrics = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Slots), TEXT("Chiffon.ContactBarycentrics")));
			Common.ContactLambdas = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, Slots), TEXT("Chiffon.ContactLambdas")));
			Common.ContactDegrees = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, ParticleCount), TEXT("Chiffon.ContactDegrees")));
			Common.ContactDeltas = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, ParticleCount), TEXT("Chiffon.ContactDeltas")));
		}

		Common.FacePositions = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Count * 3), TEXT("Chiffon.FacePositions")));
		Common.FacePrevious = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Count * 3), TEXT("Chiffon.FacePrevious")));
	}
	
	int32 MaxSubsteps = 1;
	for (int32 I = 1; I < Frame.SolverGroups.Num(); I += 2) MaxSubsteps = FMath::Max(MaxSubsteps, int32(Frame.SolverGroups[I].W));
	const int32 WorkStatsRequest = CVarCollisionWorkStats.GetValueOnRenderThread();
	const bool bRecordCollisionWork = WorkStatsRequest > 0 && WorkStatsRequest != State.CollisionWorkStatsRequest && Ticks > 0;
	uint32 ContactDispatches = 0;
	uint64 ContactThreads = 0;
#if !UE_BUILD_SHIPPING
	if (!State.EdgeProfileQueries.IsEmpty())
	{
		uint64 Last=0;
		if (RHIGetRenderQueryResult(State.EdgeProfileQueries.Last().GetQuery(),Last,false))
		{
			double Milliseconds[6]={}; bool Ready=true;
			for (int32 Q=0; Q<State.EdgeProfileTypes.Num(); ++Q)
			{
				uint64 Begin=0,End=0;
				const bool PairReady=RHIGetRenderQueryResult(State.EdgeProfileQueries[Q*2].GetQuery(),Begin,false) && RHIGetRenderQueryResult(State.EdgeProfileQueries[Q*2+1].GetQuery(),End,false);
				Ready &= PairReady;
				if (PairReady && End>=Begin) Milliseconds[State.EdgeProfileTypes[Q]-31]+=double(End-Begin)/1000.;
			}
			if (Ready)
			{
				UE_LOG(LogChiffonSolver,Display,TEXT("Edge GPU profile request=%d ticks=%u serialBuildMs=%.4f solveMs=%.4f candidatesMs=%.4f narrowMs=%.4f boundsMs=%.4f refitMs=%.4f"),State.EdgeProfileRequest,State.EdgeProfileTicks,Milliseconds[0],Milliseconds[1],Milliseconds[2],Milliseconds[3],Milliseconds[4],Milliseconds[5]);
				State.EdgeProfileQueries.Reset(); State.EdgeProfileTypes.Reset(); State.EdgeProfilePool.SafeRelease();
			}
		}
	}
	const int32 EdgeProfileRequest=CVarProfileEdges.GetValueOnRenderThread();
	const bool bProfileEdges=bEdgeManifold && Ticks>0 && GSupportsTimestampRenderQueries && EdgeProfileRequest>0 && EdgeProfileRequest!=State.EdgeProfileRequest && State.EdgeProfileQueries.IsEmpty();
	if (bProfileEdges)
	{
		State.EdgeProfileRequest=EdgeProfileRequest; State.EdgeProfileTicks=Ticks;
		uint32 BuildPasses=4;
		for (uint32 Level=Common.EdgeLeafBase/2; Level>0; Level/=2) ++BuildPasses;
		State.EdgeProfilePool=RHICreateRenderQueryPool(RQT_AbsoluteTime,Ticks*MaxSubsteps*(NumIterations+BuildPasses)*2);
	}
#endif
	const int32 Mode = CVarSolverMode.GetValueOnRenderThread(); const bool bColored = Mode < 0 ? Frame.bColored : Mode != 0;
	const bool bShapeEnabled = Frame.ShapeStiffness.ContainsByPredicate([](float Value) { return Value > 0 && Value < 1; });
	const bool bCompactShape = bShapeEnabled && !bColored && CVarCompactShape.GetValueOnRenderThread() != 0;
	FRDGBufferUAVRef ShapeCorrections = bCompactShape ? GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), FMath::Max(1u, DistanceCount * 2)), TEXT("Chiffon.ShapeCorrections"))) : nullptr;
	Common.ShapeRanges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->ShapeRanges));
	// The early permutation helps when bends are disabled, but is slightly slower for
	// mixed stiffnesses on the measured workload. Keep that case on the reference shader.
	bool bAllBendsDisabled = true;
	for (int32 G = 1; G < Frame.SolverGroups.Num(); G += 2) bAllBendsDisabled &= Frame.SolverGroups[G].Y <= 0;
	const int32 EarlyStiffnessMode = CVarEarlyStiffness.GetValueOnRenderThread();
	const bool bEarlyStiffness = EarlyStiffnessMode < 0 ? bAllBendsDisabled : EarlyStiffnessMode != 0;
	const int32 ParallelStrain = CVarParallelStrain.GetValueOnRenderThread();
	const bool bFusedStrain = bStrainEnabled && !bColored && ParallelStrain >= 2;
	FRDGBufferRef StrainScratch = bFusedStrain ? GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), ParticleCount), TEXT("Chiffon.StrainScratch")) : nullptr;
	auto Pass = [&](int32 Type, uint32 Count, uint32 Start = 0, int32 EdgeColor = INDEX_NONE)
	{
		const bool bContactPass = Type == ChiffonPass::Hash || Type == ChiffonPass::TriangleContact || Type == ChiffonPass::RefreshFaces || Type == ChiffonPass::EdgeContact;
		if (bCompactCollision && bContactPass)
		{
			const auto& Work = State.CollisionWork;
			const FIntPoint Range = Type == ChiffonPass::Hash ? Work.HashFaces : Type == ChiffonPass::TriangleContact ? Work.Particles :
				Type == ChiffonPass::RefreshFaces ? Work.MovingFaces : Work.EdgeRanges[EdgeColor];
			Start = Range.X; Count = Range.Y;
		}
		if (!Count) return;
		FChiffonSimulationCS::FPermutationDomain Permutation; Permutation.Set<FChiffonSimulationCS::FPass>(Type);
		Permutation.Set<FChiffonSimulationCS::FCompactCollision>(bCompactCollision && bContactPass);
		Permutation.Set<FChiffonSimulationCS::FCandidateCache>(bCandidateCache && (Type == ChiffonPass::Hash || Type == ChiffonPass::TriangleContact || Type == ChiffonPass::RefreshFaces));
		Permutation.Set<FChiffonSimulationCS::FEarlyStiffness>(bEarlyStiffness && (Type == ChiffonPass::Jacobi || Type == ChiffonPass::Colored));
		Permutation.Set<FChiffonSimulationCS::FContactCache>(bContactCache && Type == ChiffonPass::ContactBuild);
		Permutation.Set<FChiffonSimulationCS::FRegions>(bRegions && (Type == ChiffonPass::ContactBuild || Type == ChiffonPass::EdgeCandidates));
		Permutation.Set<FChiffonSimulationCS::FLateNeighbors>(Type == ChiffonPass::ContactBuild && !bRegions && !bContactCache &&
			CVarEarlyContactNeighbors.GetValueOnRenderThread() == 0);
		TShaderMapRef<FChiffonSimulationCS> Shader(GetGlobalShaderMap(FeatureLevel), Permutation);
		auto* Parameters = GraphBuilder.AllocParameters<FChiffonSimulationCS::FParameters>(); *Parameters = Common;
		Parameters->RangeStart = Start; Parameters->RangeCount = Count;
		if (Type == ChiffonPass::ShapeDistance || Type == ChiffonPass::ShapeGather) Parameters->Corrections = ShapeCorrections;
		if (bRecordCollisionWork && bContactPass)
		{
			++ContactDispatches;
			ContactThreads += uint64(FMath::DivideAndRoundUp(Count, ThreadGroupSize)) * ThreadGroupSize;
		}
#if !UE_BUILD_SHIPPING
		FRHIRenderQuery* EdgeProfileEnd=nullptr;
		if (bProfileEdges && Type>=ChiffonPass::EdgeContactBuild && Type<=ChiffonPass::EdgeBoundsRefit)
		{
			const int32 Base=State.EdgeProfileQueries.Num();
			State.EdgeProfileQueries.Add(State.EdgeProfilePool->AllocateQuery()); State.EdgeProfileQueries.Add(State.EdgeProfilePool->AllocateQuery());
			State.EdgeProfileTypes.Add(Type);
			FRHIRenderQuery* Begin=State.EdgeProfileQueries[Base].GetQuery(); EdgeProfileEnd=State.EdgeProfileQueries[Base+1].GetQuery();
			GraphBuilder.AddPass(RDG_EVENT_NAME("Chiffon.EdgeProfileBegin"),ERDGPassFlags::None,[Begin](FRHICommandList& Cmd) { Cmd.EndRenderQuery(Begin); });
		}
#endif
#if WITH_DEV_AUTOMATION_TESTS
		FRHIRenderQuery* ProfileEnd = nullptr;
		if (FChiffonPassTiming* Timing = Frame.PassTiming)
		{
			const int32 Base = Timing->Queries.Num();
			Timing->Queries.Add(Timing->Pool->AllocateQuery());
			Timing->Queries.Add(Timing->Pool->AllocateQuery());
			Timing->Types.Add(Type);
			FRHIRenderQuery* Begin = Timing->Queries[Base].GetQuery();
			ProfileEnd = Timing->Queries[Base + 1].GetQuery();
			GraphBuilder.AddPass(RDG_EVENT_NAME("Chiffon.ProfileBegin"), ERDGPassFlags::None,
				[Begin](FRHICommandList& Cmd) { Cmd.EndRenderQuery(Begin); });
		}
#endif
		const uint32 Groups=FMath::DivideAndRoundUp(Count,ThreadGroupSize);
		// The narrow phase uses one workgroup per source edge; tile large meshes.
		const uint32 Columns=Type==ChiffonPass::EdgeNarrowPhase ? FMath::Min(Groups,128u) : Groups;
		const FIntVector DispatchSize(Columns,FMath::DivideAndRoundUp(Groups,Columns),1);
		Parameters->DispatchStride=Columns*ThreadGroupSize;
		switch (Type)
		{
#define DISPATCH_CJ_STAT(Index, Name) case Index: { \
			RDG_EVENT_SCOPE_STAT(GraphBuilder, Chiffon##Name, "Chiffon." #Name); \
			const FRDGPassRef Recorded = FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("Dispatch"), PassFlags, Shader, Parameters, DispatchSize); \
			if constexpr (Index == ChiffonPass::Targets) State.bSolverOnAsyncPipe = Recorded->GetPipeline() == ERHIPipeline::AsyncCompute; break; }
			CHIFFON_PASS_STATS(DISPATCH_CJ_STAT)
#undef DISPATCH_CJ_STAT
		default: checkNoEntry(); break;
		}
#if WITH_DEV_AUTOMATION_TESTS
		if (ProfileEnd) GraphBuilder.AddPass(RDG_EVENT_NAME("Chiffon.ProfileEnd"), ERDGPassFlags::None,
			[ProfileEnd](FRHICommandList& Cmd) { Cmd.EndRenderQuery(ProfileEnd); });
#endif
#if !UE_BUILD_SHIPPING
		if (EdgeProfileEnd) GraphBuilder.AddPass(RDG_EVENT_NAME("Chiffon.EdgeProfileEnd"),ERDGPassFlags::None,[EdgeProfileEnd](FRHICommandList& Cmd) { Cmd.EndRenderQuery(EdgeProfileEnd); });
#endif
	};
	if (bTriangles && !Data->BodyRest.IsEmpty()) Pass(ChiffonPass::BodySkin, Data->BodyRest.Num());
	const uint32 SurfaceVertexCount = Data->RenderToParticle.Num() + Data->BodyRest.Num();
	if (SkinStages && (bInitFrameSkin || Ticks == 0)) SkinStages->CompleteRenderSkin();
	if (bInitFrameSkin) Pass(ChiffonPass::StoreFrameSkin, SurfaceVertexCount);
	Pass(ChiffonPass::Targets, ParticleCount);
	if (OldPosition && bEnabled)
	{
		Common.TransferMap = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("Chiffon.TransferMap"), sizeof(int32), Transfer->Num(), Transfer->GetData(), Transfer->Num() * sizeof(int32)));
		Common.OldPositions = GraphBuilder.CreateSRV(OldPosition);
		Common.OldPrevious = GraphBuilder.CreateSRV(OldPrevious);
		Common.OldTargets = GraphBuilder.CreateSRV(OldTargets);
		Pass(ChiffonPass::LODTransfer, ParticleCount);
		UE_LOG(LogChiffonSolver, Display, TEXT("LOD history transferred to %s"), *Data->Name);
	}
	Common.ClothContacts = bClothContacts;
	// Mode 2 looks one more thickness around each triangle, to catch a particle that passed farther through it.
	Common.ClothReach = bClothContacts && CVarClothContacts.GetValueOnRenderThread() >= 2 ? Common.MaxThickness : 0.0f;
	Common.HashPad = Common.MaxThickness + Common.ClothReach + Common.ContactCacheMargin;
	bool bSkinnedContacts = false;
	for (int32 G = 0; G < Frame.MotionGroups.Num(); ++G)
		bSkinnedContacts |= Frame.CollisionRules[G * (Frame.MotionGroups.Num() + 2)] != 0 || Frame.CollisionRules[G * (Frame.MotionGroups.Num() + 2) + Frame.MotionGroups.Num() + 1] != 0;
	auto BuildContacts = [&](bool bFirstBuild)
	{
		AddClearUAVPass(GraphBuilder, Common.Heads, MAX_uint32, PassFlags);
		Pass(ChiffonPass::Hash, Data->Faces.Num());
		AddClearUAVPass(GraphBuilder, Common.ContactTimes, 0x3f800000u, PassFlags);
		AddClearUAVPass(GraphBuilder, Common.ContactDegrees, 0u, PassFlags);
		if (bContactCache)
		{
			AddClearUAVPass(GraphBuilder, Common.ContactCacheMotion, bFirstBuild ? 1u : 0u, PassFlags);
			if (!bFirstBuild) Pass(ChiffonPass::ContactCacheCheck, ParticleCount);
			Pass(ChiffonPass::ContactCacheSnapshot, ParticleCount);
		}
		if (bRegions)
		{
			Pass(ChiffonPass::RegionFaceBounds, Data->Faces.Num());
			Pass(ChiffonPass::RegionBounds, Common.RegionCount);
			Pass(ChiffonPass::RegionPairs, Common.RegionCount * Common.RegionWords);
#if WITH_DEV_AUTOMATION_TESTS
			if (Common.CountContacts && CVarContactRegions.GetValueOnRenderThread() == 2)
				Pass(ChiffonPass::ValidateRegions, Data->Faces.Num());
#endif
		}
		Pass(ChiffonPass::ContactBuild, ParticleCount);
		if (bEdgeManifold)
		{
			if (Common.EdgeCandidateCapacity>0)
			{
				if (!bRegions)
				{
					Pass(ChiffonPass::EdgeBounds, Common.EdgeLeafBase);
					for (uint32 Level = Common.EdgeLeafBase / 2; Level > 0; Level /= 2)
						Pass(ChiffonPass::EdgeBoundsRefit, Level, Level);
				}
				AddClearUAVPass(GraphBuilder,Common.EdgePoolCounter,0u, PassFlags);
				Pass(ChiffonPass::EdgeCandidates, Common.NumQueryEdges);
				Pass(ChiffonPass::EdgeNarrowPhase, Common.NumQueryEdges * ThreadGroupSize);
			}
			Pass(ChiffonPass::EdgeContactBuild, Common.NumQueryEdges); // Complete serial path for overflowing candidate lists.
		}
		Pass(ChiffonPass::ContactClamp, ParticleCount);
	};
	auto SolveContacts = [&]()
	{
		AddClearUAVPass(GraphBuilder, Common.ContactDeltas, 0u, PassFlags);
		Pass(ChiffonPass::ContactSolve, ParticleCount * 12);
		if (bEdgeManifold) Pass(ChiffonPass::EdgeContactSolve, Common.NumQueryEdges * 4);
		Pass(ChiffonPass::ContactApply, ParticleCount);
	};
	// Where each tick ends between the previous frame's pose (0) and this frame's pose (1). Using this
	// frame's pose for every tick would advance the skin unevenly whenever the frame rate is not 60.
	const double Leftover = State.Accumulator;
	auto TickEnd = [&](uint32 Tick)
	{
		return FrameDelta > 0.0f ? FMath::Clamp(float(1.0 - (Leftover + double(Ticks - 1 - Tick) * FixedFrameStep) / FrameDelta), 0.0f, 1.0f) : 1.0f;
	};
	for (uint32 Tick = 0; Tick < Ticks; ++Tick)
	{
		Common.TickIndex = Tick;
		// Before the first tick this is where the previous tick ended (clamped to the frame); collision shapes use it.
		Common.TickStartFrac = Tick > 0 ? TickEnd(Tick - 1)
			: (FrameDelta > 0.0f ? FMath::Clamp(float(1.0 - (Leftover + double(Ticks) * FixedFrameStep) / FrameDelta), 0.0f, 1.0f) : 0.0f);
		Common.TickEndFrac = TickEnd(Tick);
		Common.ComponentDelta = FrameShift * (Common.TickEndFrac - Common.TickStartFrac);
		Pass(ChiffonPass::InertiaShift, ParticleCount);
		if (Tick + 1 == Ticks)
		{
			// Offset at the start of the latest tick becomes the interpolation origin.
			Common.Substep = 0;
			Pass(ChiffonPass::SnapshotOffsets, ParticleCount);
		}
		for (int32 Sub = 0; Sub < MaxSubsteps; ++Sub)
		{
			Common.Substep = Sub;
			if (bCandidateCache) AddClearUAVPass(GraphBuilder, Common.CandidateMotion, 0u, PassFlags);
			#if WITH_EDITOR
			if (SkinStages && SkinStages->BeforeVerlet && Tick == 0 && Sub == 0) SkinStages->BeforeVerlet();
#endif
			Pass(ChiffonPass::Verlet, ParticleCount);
			if (SkinStages && Tick == 0 && Sub == 0) SkinStages->CompleteRenderSkin();
			Pass(ChiffonPass::ResetLambda, ConstraintCount);
			// Rebuild the triangle hash every tick: skinned surfaces are interpolated to the tick's time.
			if (bTriangles && !bStableContacts && (bMovingSurfaces || Sub == 0))
			{
				AddClearUAVPass(GraphBuilder, Common.Heads, MAX_uint32, PassFlags);
				Pass(ChiffonPass::Hash, Data->Faces.Num());
			}
			for (int32 Iteration = 0; Iteration < NumIterations; ++Iteration)
			{
				Common.ContactIteration = Iteration;
				if (bShapeEnabled)
				{
					if (bColored)
					{
						for (int32 Color = 0; Color < Data->NumDistanceColors; ++Color)
							Pass(ChiffonPass::ShapeColored, Data->ColorRanges[Color].Y, Data->ColorRanges[Color].X);
					}
					else if (bCompactShape) { Pass(ChiffonPass::ShapeDistance, DistanceCount); Pass(ChiffonPass::ShapeGather, ParticleCount); }
					else if (ConstraintCount) { Pass(ChiffonPass::ShapeJacobi, ConstraintCount); Pass(ChiffonPass::Gather, ParticleCount); }
				}
				if (bColored) { for (const FIntPoint& Range : Data->ColorRanges) Pass(ChiffonPass::Colored, Range.Y, Range.X); }
				else if (ConstraintCount) { Pass(ChiffonPass::Jacobi, ConstraintCount); Pass(ChiffonPass::Gather, ParticleCount); }
				Pass(ChiffonPass::PinAndCapsule, ParticleCount);
				if (bShapeEnabled) Pass(ChiffonPass::ShapePose, ParticleCount);
				// Contacts inside the iteration loop: the next constraint solve spreads each push to the
				// neighbors instead of leaving single vertices pulled away from their edges.
				if (bTriangles)
				{
					if (bClothContacts && !bStableContacts) Pass(ChiffonPass::RefreshFaces, Data->Faces.Num());
					if (bStableContacts && bClothContacts)
					{
						if (Iteration == 0) BuildContacts(Tick == 0 && Sub == 0);
						SolveContacts();
					}
					if (!bStableContacts || bSkinnedContacts) Pass(ChiffonPass::TriangleContact, ParticleCount);
					// Edges against edges once per substep, by distance colors: each dispatch moves both ends of its edges.
					if (bClothEdges && !bEdgeManifold && Iteration + 1 == NumIterations)
					{
						Pass(ChiffonPass::RefreshFaces, Data->Faces.Num());
						if (bStableContacts) { Pass(ChiffonPass::EdgeJacobi, ConstraintCount); Pass(ChiffonPass::Gather, ParticleCount); Pass(ChiffonPass::PinAndCapsule, ParticleCount); }
						else for (int32 Color = 0; Color < Data->NumDistanceColors; ++Color) Pass(ChiffonPass::EdgeContact, Data->ColorRanges[Color].Y, Data->ColorRanges[Color].X, Color);
					}
				}

				// Keep two Jacobi sweeps, but fuse edge corrections and gathering per particle.
				if (bStrainEnabled)
				{
					if (bFusedStrain)
					{
						// Separate input/output buffers avoid unordered reads of neighboring particles.
						Common.StrainPositions = GraphBuilder.CreateSRV(Position);
						Common.Positions = GraphBuilder.CreateUAV(StrainScratch);
						Pass(ChiffonPass::StrainParticle, ParticleCount);
						Common.StrainPositions = GraphBuilder.CreateSRV(StrainScratch);
						Common.Positions = GraphBuilder.CreateUAV(Position);
						Pass(ChiffonPass::StrainParticle, ParticleCount);
						Common.StrainPositions = nullptr;
					}
					else if (!bColored && ParallelStrain != 0)
						for (int32 Sweep=0; Sweep<2; ++Sweep) { Pass(ChiffonPass::StrainJacobi,ConstraintCount); Pass(ChiffonPass::StrainGather,ParticleCount); }
					else for (int32 Color = 0; Color < Data->NumDistanceColors; ++Color) Pass(ChiffonPass::StrainLimit, Data->ColorRanges[Color].Y, Data->ColorRanges[Color].X);
				}

			}
		}
	}
	if (bRecordCollisionWork)
	{
		State.CollisionWorkStatsRequest = WorkStatsRequest;
		const auto& Work = State.CollisionWork;
		uint32 Edges = 0, FullEdges = 0;
		for (const FIntPoint& Range : Work.EdgeRanges) Edges += Range.Y;
		for (int32 Color = 0; Color < Data->NumDistanceColors; ++Color) FullEdges += Data->ColorRanges[Color].Y;
		UE_LOG(LogChiffonSolver, Display, TEXT("Collision work %s compact=%d triangles=%d cloth=%d edges=%d ticks=%u substeps=%d dispatches=%u threads=%llu hashFaces=%d/%d movingFaces=%d/%d particles=%d/%u edgeConstraints=%u/%u rebuilds=%u"),
			*Data->Name, bCompactCollision, bTriangles, bClothContacts, bClothEdges, Ticks, MaxSubsteps, ContactDispatches, ContactThreads,
			bCompactCollision ? Work.HashFaces.Y : Data->Faces.Num(), Data->Faces.Num(),
			bCompactCollision ? Work.MovingFaces.Y : Data->Faces.Num(), Data->Faces.Num(),
			bCompactCollision ? Work.Particles.Y : int32(ParticleCount), ParticleCount,
			bCompactCollision ? Edges : FullEdges, FullEdges, Work.Rebuilds);
	}
	// Skin targets are only latched when a tick ran, so frames without a tick keep interpolating from the last tick.
	// The rest of the move (after the latest tick) so the rendered cloth is in this frame's component space.
	Common.ComponentDelta = FrameShift * (Ticks > 0 ? 1.0f - TickEnd(Ticks - 1) : 1.0f);
	Pass(ChiffonPass::InertiaShift, ParticleCount);
	if (Ticks > 0 || Common.ResetState)
	{
		Common.TickEndFrac = (Common.ResetState || Ticks == 0) ? 1.0f : TickEnd(Ticks - 1);
		Pass(ChiffonPass::StoreTargets, ParticleCount);
	}
	Pass(ChiffonPass::StoreFrameTargets, ParticleCount);
	if (bTriangles) Pass(ChiffonPass::StoreFrameSkin, SurfaceVertexCount);
	Pass(ChiffonPass::Output, Data->RenderToParticle.Num());
	if (OutputTangents && bEnabled && !Data->Corners.IsEmpty())
	{
		// Pass 9 reads neighbor source normals while writing its own: gather from an untouched copy.
		FRDGBufferRef SourceTangents = GraphBuilder.CreateBuffer(OutputTangents->Desc, TEXT("Chiffon.SourceTangents"));
		AddCopyBufferPass(GraphBuilder, SourceTangents, OutputTangents);
		Common.SourceTangents = GraphBuilder.CreateSRV(SourceTangents, PF_R16G16B16A16_SNORM);
		Common.SkinPositions = Common.DisplaySkin;
		Pass(ChiffonPass::Tangents, Data->RenderToParticle.Num());
	}
#if !UE_BUILD_SHIPPING
	const int32 Request = CVarValidateSolver.GetValueOnRenderThread();
	const bool bDebugSample = CVarDebug.GetValueOnRenderThread() != 0 && (GFrameCounterRenderThread % 6 == 0);
	if (((Request > 0 && Request != State.Request) || bDebugSample) && !State.RenderReadback && OutputTangents)
	{
		State.Request = Request; State.ReadbackData = Data; State.ValidationFrame = Frame;
		State.ContactReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.Contacts"));
		State.TangentReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.Tangents"));
		AddEnqueueCopyPass(GraphBuilder, State.ContactReadback.Get(), Totals, 52);
		AddEnqueueCopyPass(GraphBuilder, State.TangentReadback.Get(), OutputTangents, Data->RenderToParticle.Num() * 16);
		State.PositionReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.SolverReadback"));
		State.TargetReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.TargetReadback"));
		State.SkinReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.SkinReadback"));
		AddEnqueueCopyPass(GraphBuilder,State.SkinReadback.Get(),SkinPositions,Data->RenderToParticle.Num()*sizeof(FVector4f));
		State.RenderReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.OutputReadback"));
		AddEnqueueCopyPass(GraphBuilder, State.PositionReadback.Get(), Position, ParticleCount * sizeof(FVector4f));
		AddEnqueueCopyPass(GraphBuilder, State.TargetReadback.Get(), Targets, ParticleCount * sizeof(FVector4f));
		AddEnqueueCopyPass(GraphBuilder, State.RenderReadback.Get(), OutputPositions, Data->RenderToParticle.Num() * 3 * sizeof(float));
	}
	if (CVarLogTiming.GetValueOnRenderThread() >= 2)
	{
		const int32 VertexCount = Data->RenderToParticle.Num();
		if (State.TrackData != Data.Get())
		{
			// Track the freest particle, one near mask 0.5 and a pinned one (by their representative render vertex).
			State.TrackData = Data.Get(); State.TrackVertices.Reset();
			int32 Free = INDEX_NONE, Middle = INDEX_NONE, Pinned = INDEX_NONE; float FreeMask = -1, MiddleError = 2, PinnedMask = 2;
			for (int32 P = 0; P < Data->Particles.Num(); ++P)
			{
				const float ParticleMask = FMath::Abs(*reinterpret_cast<const float*>(&Data->Particles[P].Z));
				if (ParticleMask > FreeMask) { FreeMask = ParticleMask; Free = P; }
				if (FMath::Abs(ParticleMask - 0.5f) < MiddleError) { MiddleError = FMath::Abs(ParticleMask - 0.5f); Middle = P; }
				if (ParticleMask < PinnedMask) { PinnedMask = ParticleMask; Pinned = P; }
			}
			for (int32 P : { Free, Middle, Pinned })
				if (P != INDEX_NONE) State.TrackVertices.Add(int32(Data->Particles[P].X));
		}
		for (int32 Slot = 0; Slot < FChiffonSimulationState::NumTrackSlots; ++Slot)
		{
			auto& Readback = State.TrackReadback[Slot];
			if (!Readback || !Readback->IsReady()) continue;
			const int32 Count = State.TrackVertexCount[Slot];
			const float* R = static_cast<const float*>(Readback->Lock(Count * 3 * sizeof(float)));
			FString Line = FString::Printf(TEXT("Track %s frame=%llu time=%.4f loc=%.3f,%.3f,%.3f"), *Data->Name, State.TrackFrame[Slot], State.TrackTime[Slot],
				State.TrackLocation[Slot].X, State.TrackLocation[Slot].Y, State.TrackLocation[Slot].Z);
			for (int32 V : State.TrackVertices)
				if (V >= 0 && V < Count) Line += FString::Printf(TEXT(" v%d=%.3f,%.3f,%.3f"), V, R[3 * V], R[3 * V + 1], R[3 * V + 2]);
			Readback->Unlock();
			Readback.Reset();
			UE_LOG(LogChiffonSolver, Display, TEXT("%s"), *Line);
		}
		for (int32 Slot = 0; Slot < FChiffonSimulationState::NumTrackSlots; ++Slot)
		{
			if (State.TrackReadback[Slot]) continue;
			State.TrackReadback[Slot] = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.Track"));
			State.TrackFrame[Slot] = GFrameCounterRenderThread; State.TrackTime[Slot] = FPlatformTime::Seconds();
			State.TrackLocation[Slot] = Frame.Transform.GetLocation(); State.TrackVertexCount[Slot] = VertexCount;
			AddEnqueueCopyPass(GraphBuilder, State.TrackReadback[Slot].Get(), OutputPositions, VertexCount * 3 * sizeof(float));
			break;
		}
	}
#endif
	return bTeleport;
}
