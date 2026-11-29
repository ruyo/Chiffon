#include "ChiffonSimulation.h"
#include "ChiffonQueue.h"
#include "ChiffonShaderPlatform.h"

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
	X(11, TriangleContact) X(12, LODTransfer) X(13, BodySkin) X(14, SnapshotOffsets) X(15, StoreFrameTargets) X(16, StoreFrameSkin) X(17, InertiaShift) X(18, StrainLimit) X(19, RefreshFaces) X(20, EdgeContact) X(21, ShapeJacobi) X(22, ShapeColored) X(23, ShapePose) X(24, ContactBuild) X(25, ContactSolve) X(26, ContactApply) X(27, ContactClamp) X(28, EdgeJacobi) X(29, StrainJacobi) X(30, StrainGather) X(31, EdgeContactBuild) X(32, EdgeContactSolve) X(33, EdgeCandidates) X(34, EdgeNarrowPhase) X(35, EdgeBounds) X(36, EdgeBoundsRefit) X(37, StrainParticle) X(38, ShapeDistance) X(39, ShapeGather) X(40, ContactCacheCheck) X(41, ContactCacheSnapshot) X(42, RegionBounds) X(43, RegionPairs) X(44, ValidateRegions) X(45, RegionFaceBounds) X(46, VerletReset) X(47, ParticleFinish) X(48, CapsulePushOut) X(49, CoarseStretchDelta) X(50, ProlongStretch)
namespace ChiffonPass
{
	enum : int32
	{
#define CHIFFON_PASS_ID(Index, Name) Name = Index,
		CHIFFON_PASS_STATS(CHIFFON_PASS_ID)
#undef CHIFFON_PASS_ID
	};
}
static_assert(ChiffonPass::ProlongStretch + 1 == ChiffonPassCount, "Update ChiffonPassCount with the pass list");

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
TAutoConsoleVariable<int32> CVarCompactCollision(TEXT("chiffon.CompactCollision"), -1, TEXT("-1 compact collision work lists in Lightweight Mode; 0 full dispatches; 1 compact in both modes."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCollisionWorkStats(TEXT("chiffon.CollisionWorkStats"), 0, TEXT("Increment to log collision dispatch counts once per instance; GPU times are in stat GPU / Chiffon.*"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarEdgeContactSolver(TEXT("chiffon.EdgeContactSolver"), 2, TEXT("2 parallel continuous edge contacts, 1 serial continuous contacts, 0 legacy discrete edges"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarEdgeCandidateCapacity(TEXT("chiffon.EdgeCandidateCapacity"), 64, TEXT("Parallel edge candidates per edge (1-64). Overflow uses the complete serial search."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarEdgeCandidatePool(TEXT("chiffon.EdgeCandidatePool"), -1, TEXT("-1 use the deformer's Large Edge Candidate Lists, 0 off, 1 on: edges with more candidates than chiffon.EdgeCandidateCapacity borrow a shared list of up to 256 before falling back to the serial search"), ECVF_RenderThreadSafe);
/** Longest candidate list of an edge that borrows from the shared pool. */
constexpr uint32 MaxEdgeCandidates = 256;
/** Rest angle between the faces of an edge from which it counts as a fold for Borders and Folds Only. */
TAutoConsoleVariable<int32> CVarContactHashSplit(TEXT("chiffon.ContactHashSplit"), 1, TEXT("1 self-collision hash uses cells half the padded face size (up to 27 nodes per inserted face instead of 8 per face) so each contact query walks fewer faces; buffers are sized by the faces that collide. Only without edge contacts. 0 reference grid."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarContactNeighborList(TEXT("chiffon.ContactNeighborList"), 1, TEXT("1 cloth contact build loads each particle's distance-constraint partners once (up to 16) instead of for every candidate face; same results. 0 reference."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarFusePasses(TEXT("chiffon.FusePasses"), 0, TEXT("1 merges per-particle solver passes: Verlet with the multiplier reset, and gather, pins, capsules, pose spring and (when adjacent) triangle contacts into one dispatch per iteration. 0 reference passes."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarFuseMask(TEXT("chiffon.FuseMask"), 15, TEXT("Debug, with chiffon.FusePasses 1: 1 Verlet with the multiplier reset, 2 pins with the pose spring, 4 also the Jacobi gather, 8 also triangle contacts; 16 keeps the pose spring a separate pass (only without 8)."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarLogDispatches(TEXT("chiffon.LogDispatches"), 0, TEXT("Increment to log the number of solver dispatches of each simulated mesh once."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarParallelStrain(TEXT("chiffon.ParallelStrain"), 2, TEXT("Jacobi strain: 2 fused particle sweeps, 1 separate constraint/gather reference, 0 distance colors. Both Jacobi modes use two sweeps."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarStrainLimit(TEXT("chiffon.StrainLimit"), 1, TEXT("Debug: 1 shorten over-stretched edges after the pins each iteration (settings with Limit Stretch), 0 off"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarIterations(TEXT("chiffon.Iterations"), 0, TEXT("Debug: 0 use the deformer's iterations, otherwise override (1-32)"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarSimulate(TEXT("chiffon.Simulate"), 1, TEXT("0 resets particles to skin targets; 1 runs the M3 solver"), ECVF_RenderThreadSafe);
#if !UE_BUILD_SHIPPING
TAutoConsoleVariable<int32> CVarProfileEdges(TEXT("chiffon.ProfileEdges"), 0, TEXT("Increment to measure edge candidate/build/solve GPU passes for one frame without blocking."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarDumpSolver(TEXT("chiffon.DumpSolver"), 0, TEXT("Write ValidateSolver snapshots under Chiffon/Intermediate/SiennaDiagnostic when enabled."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarDebug(TEXT("chiffon.Debug"), 0, TEXT("Bit mask: 1 particles, 2 constraints, 4 capsules, 8 hash cells, 16 preset mask, 32 final mask"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarLogTiming(TEXT("chiffon.LogTiming"), 0, TEXT("Debug: 1 logs the adaptive-step timing (delta, ticks, interpolation) of every simulated mesh each frame; 2 also logs the rendered positions of a free, a half-pinned and a pinned vertex"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarValidateSolver(TEXT("chiffon.ValidateSolver"), 0, TEXT("Increment to validate GPU output, pins and welded seams once"), ECVF_RenderThreadSafe);
#endif

float BitsFloat(uint32 Bits) { float Value; FMemory::Memcpy(&Value, &Bits, sizeof(Value)); return Value; }

}

class FChiffonSimulationCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FChiffonSimulationCS);
	SHADER_USE_PARAMETER_STRUCT(FChiffonSimulationCS, FGlobalShader);
public:
	class FPass : SHADER_PERMUTATION_INT("CJ_PASS", ChiffonPassCount);
	class FCompactCollision : SHADER_PERMUTATION_BOOL("CJ_COMPACT_COLLISION");
	class FCandidateCache : SHADER_PERMUTATION_BOOL("CJ_CANDIDATE_CACHE");
	class FContactCache : SHADER_PERMUTATION_BOOL("CJ_CONTACT_CACHE");
	class FEarlyStiffness : SHADER_PERMUTATION_BOOL("CJ_EARLY_STIFFNESS");
	class FRegions : SHADER_PERMUTATION_BOOL("CJ_CONTACT_REGIONS");
	class FLateNeighbors : SHADER_PERMUTATION_BOOL("CJ_LATE_NEIGHBORS");
	class FFuseContacts : SHADER_PERMUTATION_BOOL("CJ_FUSE_CONTACTS");
	using FPermutationDomain = TShaderPermutationDomain<FPass, FCompactCollision, FCandidateCache, FEarlyStiffness, FContactCache, FRegions, FLateNeighbors, FFuseContacts>;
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
		SHADER_PARAMETER(uint32, FuseFlags)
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
		SHADER_PARAMETER(uint32, SpringIteration)
		SHADER_PARAMETER(uint32, AdaptiveStretch)
		SHADER_PARAMETER(uint32, StretchSweep)
		SHADER_PARAMETER(uint32, CapsuleSweeps)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, StretchActivity)
		SHADER_PARAMETER(uint32, HasRenderBindings)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int>, NormalMapping)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, BindingParticles)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, BindingWeights)
		SHADER_PARAMETER(uint32, HasBindingOffsets)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, BindingOffsets)
		SHADER_PARAMETER(uint32, HasParticleSkin)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, ParticleSkinVertices)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, ParticleSkinWeights)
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
		SHADER_PARAMETER(uint32, ContactNeighborList)
		SHADER_PARAMETER(uint32, HashSlotShift)
		SHADER_PARAMETER(uint32, HashSlotCapacity)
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
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, Springs)
		SHADER_PARAMETER(float, FrameStep)
		SHADER_PARAMETER(float, FirstVelocityScale)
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
		return SupportsChiffonShaders(Parameters.Platform) &&
			(!Permutation.Get<FCompactCollision>() || Pass == ChiffonPass::Hash || Pass == ChiffonPass::TriangleContact || Pass == ChiffonPass::RefreshFaces || Pass == ChiffonPass::EdgeContact) &&
			(!Permutation.Get<FCandidateCache>() || Pass == ChiffonPass::Hash || Pass == ChiffonPass::TriangleContact || Pass == ChiffonPass::RefreshFaces || (Pass == ChiffonPass::ParticleFinish && Permutation.Get<FFuseContacts>())) &&
			(!Permutation.Get<FFuseContacts>() || Pass == ChiffonPass::ParticleFinish) &&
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
bool NeedsChiffonEdgeProfile(const FChiffonSimulationState& State)
{
	const int32 Request = CVarProfileEdges.GetValueOnRenderThread();
	return Request > 0 && Request != State.EdgeProfileRequest;
}

bool NeedsChiffonRenderDiagnostics(const FChiffonSimulationState& State)
{
	return CVarDebug.GetValueOnRenderThread() != 0 || CVarLogTiming.GetValueOnRenderThread() >= 2 ||
		CVarValidateSolver.GetValueOnRenderThread() > State.Request;
}
#endif

static FRDGBufferSRVRef UploadSprings(FRDGBuilder& Graph, const FChiffonFrame& Frame, int32 SolverCount)
{
	TArray<FVector4f> Springs;
	for (int32 Group = 0; Group < Frame.MotionGroups.Num(); ++Group)
	{
		const float Shape = Frame.ShapeStiffness.IsValidIndex(Group) ? Frame.ShapeStiffness[Group] : 0.f;
		const FIntPoint Counts = Frame.ResolveSpringIterations(Group, SolverCount);
		// Two byte-sized budgets fit exactly in the spare float of the spring parameters.
		Springs.Emplace(Shape, Frame.SkinStrength(Group, 0.f), Frame.SkinStrength(Group, 1.f), float(Counts.X | (Counts.Y << 8)));
	}
	if (Springs.IsEmpty()) Springs.Add(FVector4f::Zero());
	return Graph.CreateSRV(ChiffonQueue::Upload(Graph, TEXT("Chiffon.Springs"), sizeof(FVector4f), Springs.Num(),
		Springs.GetData(), Springs.Num() * sizeof(FVector4f)));
}

static bool NeedsClothTangents(const FChiffonSimulationState& State, const FChiffonFrame& Frame)
{
	if (!State.Static || State.Data->Corners.IsEmpty() || !CVarSimulate.GetValueOnRenderThread()) return false;
	for (int32 Group = 0; Group < Frame.MotionGroups.Num(); ++Group)
		if (Frame.SkinStrength(Group, 0.f) < 1.f || Frame.SkinStrength(Group, 1.f) < 1.f) return true;
	return false;
}

void AddChiffonPublishedTangents(FRDGBuilder& Graph, ERHIFeatureLevel::Type FeatureLevel,
	const FChiffonSimulationState& State, const FChiffonFrame& Frame, FRDGBufferRef Skin, FRDGBufferRef Position, FRDGBufferRef Tangent)
{
	if (!NeedsClothTangents(State, Frame)) return;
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
	P->HasRenderBindings = !State.Data->BindingParticles.IsEmpty();
	P->BindingWeights = Read(Buffers.BindingWeights);
	P->Springs = UploadSprings(Graph, Frame, Frame.Iterations);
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

#if !UE_BUILD_SHIPPING
static void ConsumeSolverReadback(FChiffonSimulationState& State)
{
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
			if (Radius > 0 && Sample.SkinStrength(Group, RenderMask)<1)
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
}
#endif

namespace
{
struct FChiffonContactPasses
{
	FRDGBuilder& GraphBuilder;
	const FChiffonSimulationCS::FParameters& Common;
	ERDGPassFlags PassFlags;
	TFunctionRef<void(int32, uint32, uint32, int32)> Dispatch;
	uint32 ParticleCount;
	uint32 FaceCount;
	bool bContactCache;
	bool bRegions;
	bool bEdgeManifold;

	void Pass(int32 Type, uint32 Count, uint32 Start = 0)
	{
		Dispatch(Type, Count, Start, INDEX_NONE);
	}
	void Build(bool bFirstBuild)
	{
		ChiffonQueue::Clear(GraphBuilder, Common.Heads, MAX_uint32, PassFlags);
		Pass(ChiffonPass::Hash, FaceCount);
		ChiffonQueue::Clear(GraphBuilder, Common.ContactTimes, 0x3f800000u, PassFlags);
		ChiffonQueue::Clear(GraphBuilder, Common.ContactDegrees, 0u, PassFlags);
		if (bContactCache)
		{
			ChiffonQueue::Clear(GraphBuilder, Common.ContactCacheMotion, bFirstBuild ? 1u : 0u, PassFlags);
			if (!bFirstBuild) Pass(ChiffonPass::ContactCacheCheck, ParticleCount);
			Pass(ChiffonPass::ContactCacheSnapshot, ParticleCount);
		}
		if (bRegions)
		{
			Pass(ChiffonPass::RegionFaceBounds, FaceCount);
			Pass(ChiffonPass::RegionBounds, Common.RegionCount);
			Pass(ChiffonPass::RegionPairs, Common.RegionCount * Common.RegionWords);
#if WITH_DEV_AUTOMATION_TESTS
			if (Common.CountContacts && CVarContactRegions.GetValueOnRenderThread() == 2)
				Pass(ChiffonPass::ValidateRegions, FaceCount);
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
				ChiffonQueue::Clear(GraphBuilder,Common.EdgePoolCounter,0u, PassFlags);
				Pass(ChiffonPass::EdgeCandidates, Common.NumQueryEdges);
				Pass(ChiffonPass::EdgeNarrowPhase, Common.NumQueryEdges * ThreadGroupSize);
			}
			Pass(ChiffonPass::EdgeContactBuild, Common.NumQueryEdges); // Complete serial path for overflowing candidate lists.
		}
		Pass(ChiffonPass::ContactClamp, ParticleCount);
	}

	void Solve()
	{
		ChiffonQueue::Clear(GraphBuilder, Common.ContactDeltas, 0u, PassFlags);
		Pass(ChiffonPass::ContactSolve, ParticleCount * 12);
		if (bEdgeManifold) Pass(ChiffonPass::EdgeContactSolve, Common.NumQueryEdges * 4);
		Pass(ChiffonPass::ContactApply, ParticleCount);
	}
};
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
	const uint32 ParticleCount = Data->Particles.Num();
	const uint32 DistanceCount = Data->NumDistanceConstraints();
	const uint32 ConstraintCount = Frame.bLightweightMode ? DistanceCount : Data->Constraints.Num();
	const int32 NumConstraintColors = Frame.bLightweightMode ? Data->NumDistanceColors : Data->ColorRanges.Num();
#if !UE_BUILD_SHIPPING
	ConsumeSolverReadback(State);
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
		State.Data = Data; State.Clock = {}; State.TickCount = 0; State.LastFrame = MAX_uint64;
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
	if (!bEnabled || bTeleport) State.Clock = {};
	const FChiffonStepPlan Plan = Frame.AdvanceClock(State.Clock, bEnabled && !bTeleport && bNewFrame ? DeltaSeconds : 0.f);
	const uint32 Ticks = Plan.Count;
	State.TickCount += Ticks;
#if !UE_BUILD_SHIPPING
	if (CVarLogTiming.GetValueOnRenderThread() != 0)
	{
		UE_LOG(LogChiffonSolver, Display, TEXT("Timing %s frame=%llu new=%d dt=%.5f ticks=%u acc=%.5f alpha=%.3f move=%.3f time=%.4f step=%.6f limit=%d"),
			*Data->Name, uint64(GFrameCounterRenderThread), bNewFrame ? 1 : 0, DeltaSeconds, Ticks, Plan.Remainder, Plan.InterpolationAlpha(),
			Displacement.Size(), FPlatformTime::Seconds(), Plan.Step, Frame.MaxUpdatesPerFrame);
	}
#endif
	FRDGBufferRef Targets = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), ParticleCount), TEXT("Chiffon.Targets"));
	FRDGBufferRef Lambda = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(float), FMath::Max(1u, ConstraintCount)), TEXT("Chiffon.Lambda"));
	FRDGBufferRef Correction = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), FMath::Max(1u, ConstraintCount * 4)), TEXT("Chiffon.Corrections"));
	FChiffonSimulationCS::FParameters Common;
	// The shader-parameter macro supplies an empty constructor. Inactive features
	// still contribute neutral scalar values, e.g. the contact-cache hash padding.
	FMemory::Memzero(&Common, sizeof(Common));
	Common.NumParticles = ParticleCount; Common.NumVertices = Data->RenderToParticle.Num(); Common.NumConstraints = ConstraintCount;
	if (Frame.MotionGroups.Num() != Data->NumGroups) return false;
	const FVector4f Dummy = FVector4f(0, 0, 0, 0);
	auto UploadFrame = [&](const TArray<FVector4f>& Array, const TCHAR* Name)
	{
		return GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder, Name, sizeof(FVector4f), FMath::Max(1, Array.Num()),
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
	const bool bSameCapsules = !bReset && !bTeleport && State.PreviousCapsules.Num() == Frame.Capsules.Num() &&
		State.PreviousCapsuleAssets == Frame.CapsuleAssets;
	Common.PreviousCapsules = UploadFrame(bSameCapsules ? State.PreviousCapsules : Frame.Capsules, TEXT("Chiffon.PreviousCapsules"));
	State.PreviousCapsules = Frame.Capsules;
	State.PreviousCapsuleAssets = Frame.CapsuleAssets;
	// The component's move this frame, in component space. It is applied to the particles spread over the
	// ticks by the time each covers (pass 17), not all at once, so a large move at a low frame rate does not
	// throw the cloth against its pin and tether limits in the first tick.
	const FVector3f FrameShift = FVector3f(Frame.Transform.InverseTransformVector(Displacement));
	Common.ResetState = bReset || bTeleport || !bEnabled; Common.FrameStep = Plan.Step; Common.NumTicks = Ticks;
	Common.FirstVelocityScale = Plan.FirstVelocityScale;
	Common.Meta = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Meta)); Common.Mapping = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Mapping));
	Common.Constraints = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Constraints)); Common.Groups = UploadFrame(Frame.SolverGroups, TEXT("Chiffon.LiveGroups"));
	const auto& GatherRanges = Frame.bLightweightMode && State.Static->DistanceOnlyRanges.IsValid() ? State.Static->DistanceOnlyRanges : State.Static->Ranges;
	Common.Ranges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(GatherRanges));
	Common.Adjacency = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Adjacency));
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
	Common.BindingOffsets = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BindingOffsets));
	Common.HasBindingOffsets = !Data->BindingOffsets.IsEmpty();
	Common.ParticleSkinVertices = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->ParticleSkinVertices));
	Common.ParticleSkinWeights = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->ParticleSkinWeights));
	Common.HasParticleSkin = !Data->ParticleSkinVertices.IsEmpty();
	Common.PreviousOffsets = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.PreviousOffsets));
	Common.FrameTargets = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.FrameTargets));
	Common.Tethers = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Tethers));
	Common.PinDistances = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->PinDistances));
	TArray<float> CapsuleMargins=Frame.Thickness; if (CapsuleMargins.IsEmpty()) CapsuleMargins.Init(0.f,FMath::Max(1,Frame.MotionGroups.Num()));
	Common.CapsuleMargins = GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder,TEXT("Chiffon.CapsuleMargins"),sizeof(float),CapsuleMargins.Num(),CapsuleMargins.GetData(),CapsuleMargins.Num()*sizeof(float)));
	const int32 IterationOverride = CVarIterations.GetValueOnRenderThread();
	const int32 NumIterations = IterationOverride > 0 ? FMath::Min(IterationOverride, 32) : Frame.Iterations;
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
		Common.TetherSlack = GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder, TEXT("Chiffon.TetherSlack"), sizeof(float), FMath::Max(1, Slack.Num()),
			Slack.IsEmpty() ? nullptr : Slack.GetData(), Slack.Num() * sizeof(float)));
		Common.Springs = UploadSprings(GraphBuilder, Frame, NumIterations);
	}
	Common.InterpolationAlpha = Common.ResetState ? 1.0f : Plan.InterpolationAlpha();
	FRDGBufferRef Totals = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,18),TEXT("Chiffon.ContactTotals"));
	Common.ContactTotals=GraphBuilder.CreateUAV(Totals);
#if !UE_BUILD_SHIPPING
	Common.CountContacts=CVarValidateSolver.GetValueOnRenderThread()>0 && CVarValidateSolver.GetValueOnRenderThread()!=State.Request;
#endif
	if (OutContactCounters) { *OutContactCounters = Totals; Common.CountContacts = 1; }
	ChiffonQueue::Clear(GraphBuilder,Common.ContactTotals,0u, PassFlags);
	const int32 MeshSweeps = FMath::Clamp(Frame.MeshPushOutIterations, 0, 32);
	Common.CapsuleSweeps = Frame.CapsulePushOutIterations < 0 ? MAX_uint32 : uint32(FMath::Min(Frame.CapsulePushOutIterations, 32));
	const bool bTriangles = MeshSweeps > 0 && bCollisionEnabled && Frame.bTriangleCollision && !Data->Faces.IsEmpty();
	bool bMovingSurfaces = false;
	bool bSkinnedContacts = false;
	if (bTriangles)
	{
		const int32 Groups = Frame.MotionGroups.Num();
		for (int32 Group = 0; Group < Groups; ++Group)
		{
			const int32 Row = Group * (Groups + 2);
			bSkinnedContacts |= Frame.CollisionRules[Row] != 0 || Frame.CollisionRules[Row + Groups + 1] != 0;
			for (int32 Source = 1; !bMovingSurfaces && Source <= Groups; ++Source)
				bMovingSurfaces = Frame.CollisionRules[Row + Source] != 0;
			if (bMovingSurfaces && bSkinnedContacts) break;
		}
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
	const int32 CompactMode = CVarCompactCollision.GetValueOnRenderThread();
	const bool bCompactCollision = bTriangles && (CompactMode < 0 ? Frame.bLightweightMode : CompactMode != 0);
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
	const uint32 BodyVertexCount = Frame.bLightweightMode ? 0u : uint32(Data->BodyRest.Num());
	const uint32 SurfaceVertexCount = Data->RenderToParticle.Num() + BodyVertexCount;
	if (!bTriangles) State.FrameSkin.SafeRelease();
	bool bInitFrameSkin = false;
	FRDGBufferRef Heads = nullptr;
	if (bTriangles)
	{
		Common.BodySkinned = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,FMath::Max(1u,BodyVertexCount)), TEXT("Chiffon.BodySkinned")));
		Common.RestPositions = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->RestPositions));
		if (BodyVertexCount)
		{
			Common.BodyRest = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyRest));
			Common.BodyRanges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyRanges));
			Common.BodyWeights = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyWeights));
			// Prefer the cloth's render bone matrices when skinning an external body.
			Common.BoneRows = BoneRows ? GraphBuilder.CreateSRV(BoneRows) : UploadFrame(Frame.BoneRows, TEXT("Chiffon.BoneRows"));
		}
		Common.GroupCount = Frame.Thickness.Num();
		TArray<uint32> ContinuousContacts = Frame.ContinuousContacts;
		if (ContinuousContacts.Num() != Frame.Thickness.Num()) ContinuousContacts.Init(1u, Frame.Thickness.Num());
		Common.ContinuousContacts = GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder, TEXT("Chiffon.ContinuousContacts"), sizeof(uint32), ContinuousContacts.Num(), ContinuousContacts.GetData(), ContinuousContacts.Num() * sizeof(uint32)));
		Common.MaxThickness = FMath::Max(0.001f, *std::max_element(Frame.Thickness.GetData(), Frame.Thickness.GetData() + Frame.Thickness.Num()));
		const uint32 Count = Data->Faces.Num();
		// Edge queries decode a 2x2x2 node layout; the finer grid is only for vertex-face contacts.
		Common.HashSlotShift = bStableContacts && !bClothEdges && CVarContactHashSplit.GetValueOnRenderThread() != 0 ? 5u : 3u;
		uint32 NodeFaces = Count;
		if (Common.HashSlotShift != 3)
		{
			// Only faces that some group collides with are hashed (the hash pass's Needed test).
			if (State.FaceGroupCountsData != Data.Get())
			{
				State.FaceGroupCounts.Reset();
				for (const auto& Face : Data->Faces)
				{
					if (State.FaceGroupCounts.Num() <= int32(Face.W)) State.FaceGroupCounts.SetNumZeroed(Face.W + 1);
					++State.FaceGroupCounts[Face.W];
				}
				State.FaceGroupCountsData = Data.Get();
			}
			const uint32 Groups = Common.GroupCount, Row = Groups + 2;
			NodeFaces = 0;
			for (int32 W = 0; W < State.FaceGroupCounts.Num(); ++W)
			{
				bool bNeeded = false;
				for (uint32 G = 0; G < Groups; ++G) bNeeded |= Frame.CollisionRules.IsValidIndex(G * Row + W) && Frame.CollisionRules[G * Row + W] != 0;
				if (bNeeded) NodeFaces += State.FaceGroupCounts[W];
			}
			if (bCompactCollision) NodeFaces = FMath::Max(NodeFaces, uint32(State.CollisionWork.HashFaces.Y));
			NodeFaces = FMath::Min(FMath::Max(1u, NodeFaces), Count);
		}
		Common.HashSlotCapacity = NodeFaces;
		Common.HashMask = FMath::RoundUpToPowerOfTwo(NodeFaces * (bStableContacts ? 8 : 2) << (Common.HashSlotShift - 3)) - 1;
		Common.Thickness = GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder, TEXT("Chiffon.Thickness"), sizeof(float), Frame.Thickness.Num(), Frame.Thickness.GetData(), Frame.Thickness.Num() * sizeof(float)));
		Common.EdgeContacts = GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder, TEXT("Chiffon.EdgeContacts"), sizeof(uint32), Frame.EdgeContacts.Num(), Frame.EdgeContacts.GetData(), Frame.EdgeContacts.Num() * sizeof(uint32)));
		Common.CollisionRules = GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder, TEXT("Chiffon.CollisionRules"), sizeof(uint32), Frame.CollisionRules.Num(), Frame.CollisionRules.GetData(), Frame.CollisionRules.Num() * sizeof(uint32)));
		Common.Faces = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Faces));
		Common.FaceEdges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->FaceEdges));
		Common.EdgeQueryFlags = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->EdgeQueryFlags));
		Heads = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, Common.HashMask + 3), TEXT("Chiffon.HashHeads"));
		const bool bFreshSkin = bReset || bTeleport || !State.FrameSkin.IsValid() || State.FrameSkin->Desc.NumElements != SurfaceVertexCount;
		if (bFreshSkin)
		{
			State.FrameSkin = GraphBuilder.ConvertToExternalBuffer(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), FMath::Max(1u, SurfaceVertexCount)), TEXT("Chiffon.FrameSkin")));
		}
		Common.FrameSkin = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.FrameSkin));
		bInitFrameSkin = bFreshSkin;
		Common.Heads = GraphBuilder.CreateUAV(Heads);
		Common.Links = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, NodeFaces << Common.HashSlotShift), TEXT("Chiffon.HashLinks")));
		Common.HashCells = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, NodeFaces << Common.HashSlotShift), TEXT("Chiffon.HashCells")));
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
		Common.ContactNeighborList = CVarContactNeighborList.GetValueOnRenderThread() != 0 ? 1u : 0u;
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
		State.EdgeProfilePool=RHICreateRenderQueryPool(RQT_AbsoluteTime,Ticks*MaxSubsteps*(NumIterations*MeshSweeps+BuildPasses)*2);
	}
#endif
	const int32 Mode = CVarSolverMode.GetValueOnRenderThread(); const bool bColored = Mode < 0 ? Frame.bColored : Mode != 0;
	const FIntPoint SpringCounts = Frame.MaxSpringIterations(NumIterations);
	const int32 ShapeIterations = SpringCounts.X, PoseIterations = SpringCounts.Y;
	const int32 FirstRound = NumIterations - FMath::Max3(NumIterations, ShapeIterations, PoseIterations);
	const bool bCompactShape = ShapeIterations > 0 && !bColored && CVarCompactShape.GetValueOnRenderThread() != 0;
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
	const int32 StretchSweeps = Frame.MaxStretchIterations < 0 ? ((!bColored && ParallelStrain != 0) ? 2 : 1) : FMath::Min(Frame.MaxStretchIterations, 32);
	Common.AdaptiveStretch = Frame.MaxStretchIterations > 0;
	Common.StretchSweep = 0;
	bStrainEnabled &= StretchSweeps > 0;
	Common.StretchActivity = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), StretchSweeps + 1), TEXT("Chiffon.StretchActivity")));
	const int32 CoarseLevels = bStrainEnabled && Frame.bCoarseToFineStretch && State.Static->CoarseRanges.IsValid() ?
		Data->StretchLevelsForBudget(StretchSweeps, ParticleCount) : 0;
	const bool bFusedStrain = bStrainEnabled && !bColored && ParallelStrain >= 2;
	const int32 FuseMask = CVarFusePasses.GetValueOnRenderThread() != 0 ? CVarFuseMask.GetValueOnRenderThread() : 0;
	const bool bFuseVerlet = (FuseMask & 1) != 0, bFusePasses = (FuseMask & 2) != 0;
	const bool bFuseGather = bFusePasses && (FuseMask & 4) != 0 && !bColored && ConstraintCount > 0;
	// Fused passes read their neighbors from an untouched copy: the two position buffers swap roles.
	FRDGBufferRef StrainScratch = bFusedStrain || CoarseLevels > 0 || bFusePasses ? GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), ParticleCount), TEXT("Chiffon.StrainScratch")) : nullptr;
	const FRDGBufferRef PersistentPosition = Position;
	// Triangle contacts directly follow the pins only without cloth contacts (no face refresh or contact solve between them).
	const bool bFuseContacts = MeshSweeps == 1 && bFusePasses && (FuseMask & 8) != 0 && bTriangles && !bClothContacts && !bCompactCollision;
	uint32 DispatchCount = 0;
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
		++DispatchCount;
		FChiffonSimulationCS::FPermutationDomain Permutation; Permutation.Set<FChiffonSimulationCS::FPass>(Type);
		Permutation.Set<FChiffonSimulationCS::FCompactCollision>(bCompactCollision && bContactPass);
		Permutation.Set<FChiffonSimulationCS::FCandidateCache>(bCandidateCache && (Type == ChiffonPass::Hash || Type == ChiffonPass::TriangleContact || Type == ChiffonPass::RefreshFaces ||
			(Type == ChiffonPass::ParticleFinish && (Common.FuseFlags & 4) != 0)));
		Permutation.Set<FChiffonSimulationCS::FFuseContacts>(Type == ChiffonPass::ParticleFinish && (Common.FuseFlags & 4) != 0);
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
#if PLATFORM_WINDOWS
		if (ChiffonQueue::Recording())
		{
			static_assert(ChiffonPassCount == 51 && ThreadGroupSize == 64 && MaxEdgeCandidates == 256, "Update BuildQueueShaders.py for changed solver dimensions");
			const int32 Flags = (int32(Permutation.Get<FChiffonSimulationCS::FCompactCollision>()) << 0)
				| (int32(Permutation.Get<FChiffonSimulationCS::FCandidateCache>()) << 1)
				| (int32(Permutation.Get<FChiffonSimulationCS::FEarlyStiffness>()) << 2)
				| (int32(Permutation.Get<FChiffonSimulationCS::FContactCache>()) << 3)
				| (int32(Permutation.Get<FChiffonSimulationCS::FRegions>()) << 4)
				| (int32(Permutation.Get<FChiffonSimulationCS::FLateNeighbors>()) << 5)
				| (int32(Permutation.Get<FChiffonSimulationCS::FFuseContacts>()) << 6);
			const int32 Key = Type + 64 * Flags;
			const auto& P = *Parameters;
			uint8* Dst = ChiffonQueue::Prepare(Key);
#include "ChiffonQueueConstants.inl"
			switch (Key)
			{
#include "ChiffonQueueBindings.inl"
			default: checkNoEntry(); break;
			}
			ChiffonQueue::Dispatch(DispatchSize);
			State.bSolverOnAsyncPipe = true;
			return;
		}
#endif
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
	if (bTriangles && BodyVertexCount) Pass(ChiffonPass::BodySkin, BodyVertexCount);
	if (SkinStages && (bInitFrameSkin || Ticks == 0)) SkinStages->CompleteRenderSkin();
	if (bInitFrameSkin) Pass(ChiffonPass::StoreFrameSkin, SurfaceVertexCount);
	Pass(ChiffonPass::Targets, ParticleCount);
	if (OldPosition && bEnabled)
	{
		Common.TransferMap = GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder, TEXT("Chiffon.TransferMap"), sizeof(int32), Transfer->Num(), Transfer->GetData(), Transfer->Num() * sizeof(int32)));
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
	FChiffonContactPasses Contacts{ GraphBuilder, Common, PassFlags, Pass, ParticleCount,
		uint32(Data->Faces.Num()), bContactCache, bRegions, bEdgeManifold };
	auto ApplyCoarseStretchLevel = [&](int32 Level)
	{
		const uint32 Base = Level * ParticleCount;
		const auto FineRanges = Common.Ranges;
		const auto FineAdjacency = Common.Adjacency;
		Common.Ranges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->CoarseRanges));
		Common.Adjacency = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->CoarseAdjacency));
		Common.StrainPositions = GraphBuilder.CreateSRV(Position);
		Common.Positions = GraphBuilder.CreateUAV(StrainScratch);
		Pass(ChiffonPass::CoarseStretchDelta, ParticleCount, Base);
		Common.StrainPositions = GraphBuilder.CreateSRV(StrainScratch);
		Common.Positions = GraphBuilder.CreateUAV(Position);
		Pass(ChiffonPass::ProlongStretch, ParticleCount, Base);
		Common.StrainPositions = nullptr;
		Common.Ranges = FineRanges;
		Common.Adjacency = FineAdjacency;
	};
	auto ApplyInertia = [&](float FrameFraction)
	{
		Common.ComponentDelta = FrameShift * FrameFraction;
		if (!Common.ResetState && !Common.ComponentDelta.IsZero())
		{
			Pass(ChiffonPass::InertiaShift, ParticleCount);
		}
	};
	// Where each tick ends between the previous frame's pose (0) and this frame's pose (1). Using this
	// frame's pose for every tick would advance the skin unevenly whenever the frame rate is not 60.
	for (uint32 Tick = 0; Tick < Ticks; ++Tick)
	{
		Common.TickIndex = Tick;
		// Before the first tick this is where the previous tick ended (clamped to the frame); collision shapes use it.
		Common.TickStartFrac = Plan.PoseFraction(Tick);
		Common.TickEndFrac = Plan.PoseFraction(Tick + 1);
		ApplyInertia(Common.TickEndFrac - Common.TickStartFrac);
		if (Tick + 1 == Ticks)
		{
			// Offset at the start of the latest tick becomes the interpolation origin.
			Common.Substep = 0;
			Pass(ChiffonPass::SnapshotOffsets, ParticleCount);
		}
		for (int32 Sub = 0; Sub < MaxSubsteps; ++Sub)
		{
			Common.Substep = Sub;
			if (bCandidateCache) ChiffonQueue::Clear(GraphBuilder, Common.CandidateMotion, 0u, PassFlags);
			#if WITH_EDITOR
			if (SkinStages && SkinStages->BeforeVerlet && Tick == 0 && Sub == 0) SkinStages->BeforeVerlet();
#endif
			if (bFuseVerlet) Pass(ChiffonPass::VerletReset, FMath::Max(ParticleCount, ConstraintCount));
			else Pass(ChiffonPass::Verlet, ParticleCount);
			if (SkinStages && Tick == 0 && Sub == 0) SkinStages->CompleteRenderSkin();
			if (!bFuseVerlet) Pass(ChiffonPass::ResetLambda, ConstraintCount);
			// Rebuild the triangle hash every tick: skinned surfaces are interpolated to the tick's time.
			if (bTriangles && !bStableContacts && (bMovingSurfaces || Sub == 0))
			{
				ChiffonQueue::Clear(GraphBuilder, Common.Heads, MAX_uint32, PassFlags);
				Pass(ChiffonPass::Hash, Data->Faces.Num());
			}
			for (int32 Iteration = FirstRound; Iteration < NumIterations; ++Iteration)
			{
				const int32 SpringIndex = FChiffonFrame::SpringIterationIndex(Iteration, NumIterations);
				Common.SpringIteration = SpringIndex;
				const bool bPoseEnabled = SpringIndex < PoseIterations;
				if (SpringIndex < ShapeIterations)
				{
					if (bColored)
					{
						for (int32 Color = 0; Color < Data->NumDistanceColors; ++Color)
							Pass(ChiffonPass::ShapeColored, Data->ColorRanges[Color].Y, Data->ColorRanges[Color].X);
					}
					else if (bCompactShape) { Pass(ChiffonPass::ShapeDistance, DistanceCount); Pass(ChiffonPass::ShapeGather, ParticleCount); }
					else if (ConstraintCount) { Pass(ChiffonPass::ShapeJacobi, ConstraintCount); Pass(ChiffonPass::Gather, ParticleCount); }
				}
				if (Iteration < 0)
				{
					if (bPoseEnabled) Pass(ChiffonPass::ShapePose, ParticleCount);
					continue;
				}
				Common.ContactIteration = Iteration;
				if (bColored)
				{
					for (int32 Color = 0; Color < NumConstraintColors; ++Color)
					{
						const FIntPoint& Range = Data->ColorRanges[Color];
						Pass(ChiffonPass::Colored, Range.Y, Range.X);
					}
				}
				else if (ConstraintCount) { Pass(ChiffonPass::Jacobi, ConstraintCount); if (!bFuseGather) Pass(ChiffonPass::Gather, ParticleCount); }
				if (bFusePasses)
				{
					Common.FuseFlags = (bFuseGather ? 1u : 0u) | (bPoseEnabled && (FuseMask & 16) == 0 ? 2u : 0u) | (bFuseContacts ? 4u : 0u);
					Common.StrainPositions = GraphBuilder.CreateSRV(Position);
					Common.Positions = GraphBuilder.CreateUAV(StrainScratch);
					Pass(ChiffonPass::ParticleFinish, ParticleCount);
					Swap(Position, StrainScratch);
					Common.StrainPositions = nullptr;
					Common.FuseFlags = 0;
					if (bPoseEnabled && (FuseMask & 16) != 0) Pass(ChiffonPass::ShapePose, ParticleCount);
				}
				else
				{
					Pass(ChiffonPass::PinAndCapsule, ParticleCount);
					if (bPoseEnabled) Pass(ChiffonPass::ShapePose, ParticleCount);
				}
				// Contacts inside the iteration loop: the next constraint solve spreads each push to the
				// neighbors instead of leaving single vertices pulled away from their edges.
				for (int32 ContactSweep = 0; bTriangles && ContactSweep < MeshSweeps; ++ContactSweep)
				{
					if (bClothContacts && !bStableContacts) Pass(ChiffonPass::RefreshFaces, Data->Faces.Num());
					if (bStableContacts && bClothContacts)
					{
						if (Iteration == 0 && ContactSweep == 0) Contacts.Build(Tick == 0 && Sub == 0);
						Contacts.Solve();
					}
					if ((!bStableContacts || bSkinnedContacts) && !bFuseContacts) Pass(ChiffonPass::TriangleContact, ParticleCount);
					// Edges against edges once per substep, by distance colors: each dispatch moves both ends of its edges.
					if (bClothEdges && !bEdgeManifold && Iteration + 1 == NumIterations)
					{
						Pass(ChiffonPass::RefreshFaces, Data->Faces.Num());
						if (bStableContacts) { Pass(ChiffonPass::EdgeJacobi, ConstraintCount); Pass(ChiffonPass::Gather, ParticleCount); Pass(ChiffonPass::PinAndCapsule, ParticleCount); }
						else for (int32 Color = 0; Color < Data->NumDistanceColors; ++Color) Pass(ChiffonPass::EdgeContact, Data->ColorRanges[Color].Y, Data->ColorRanges[Color].X, Color);
					}
				}

				// Slots are written by one sweep and consumed only by the next dispatch. No CPU readback.
				if (bStrainEnabled)
				{
					if (Common.AdaptiveStretch) ChiffonQueue::Clear(GraphBuilder, Common.StretchActivity, 0u, PassFlags);
					for (int32 Sweep = 0; Sweep < StretchSweeps; ++Sweep)
					{
						if (Sweep < CoarseLevels)
						{
							ApplyCoarseStretchLevel(CoarseLevels - 1 - Sweep);
							continue;
						}
						// A slack coarse level says nothing about individual fine edges.
						Common.StretchSweep = Sweep - CoarseLevels;
						if (bFusedStrain)
						{
							Common.StrainPositions = GraphBuilder.CreateSRV(Position);
							Common.Positions = GraphBuilder.CreateUAV(StrainScratch);
							Pass(ChiffonPass::StrainParticle, ParticleCount);
							Swap(Position, StrainScratch);
							Common.Positions = GraphBuilder.CreateUAV(Position);
							Common.StrainPositions = nullptr;
						}
						else if (!bColored && ParallelStrain != 0)
						{
							Pass(ChiffonPass::StrainJacobi, ConstraintCount);
							Pass(ChiffonPass::StrainGather, ParticleCount);
						}
						else for (int32 Color = 0; Color < Data->NumDistanceColors; ++Color)
							Pass(ChiffonPass::StrainLimit, Data->ColorRanges[Color].Y, Data->ColorRanges[Color].X);
					}
				}
				if (Frame.CapsulePushOutIterations > 0 && bCollisionEnabled && !Frame.Capsules.IsEmpty())
					Pass(ChiffonPass::CapsulePushOut, ParticleCount);

			}
		}
	}
	if (Position != PersistentPosition)
	{
		ChiffonQueue::Copy(GraphBuilder, PersistentPosition, Position);
		Swap(Position, StrainScratch);
		Common.Positions = GraphBuilder.CreateUAV(Position);
	}
	if (const int32 LogRequest = CVarLogDispatches.GetValueOnRenderThread(); LogRequest != State.DispatchLogRequest)
	{
		State.DispatchLogRequest = LogRequest;
		UE_LOG(LogChiffonSolver, Display, TEXT("Solver dispatches %s fuse=%d contacts=%d colored=%d shape=%d strain=%d triangles=%d cloth=%d ticks=%u substeps=%d iterations=%d dispatches=%u particles=%u constraints=%u hashShift=%u hashFaces=%u/%d hashNodes=%u"),
			*Data->Name, FuseMask, bFuseContacts, bColored, ShapeIterations > 0, bStrainEnabled, bTriangles, bClothContacts, Ticks, MaxSubsteps, NumIterations, DispatchCount, ParticleCount, ConstraintCount, Common.HashSlotShift, Common.HashSlotCapacity, Data->Faces.Num(), Common.HashMask + 1);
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
	ApplyInertia(Ticks > 0 ? 1.0f - Plan.PoseFraction(Ticks) : 1.0f);
	if (Ticks > 0 || Common.ResetState)
	{
		Common.TickEndFrac = (Common.ResetState || Ticks == 0) ? 1.0f : Plan.PoseFraction(Ticks);
		Pass(ChiffonPass::StoreTargets, ParticleCount);
	}
	Pass(ChiffonPass::StoreFrameTargets, ParticleCount);
	if (bTriangles) Pass(ChiffonPass::StoreFrameSkin, SurfaceVertexCount);
	Pass(ChiffonPass::Output, Data->RenderToParticle.Num());
	if (OutputTangents && NeedsClothTangents(State, Frame))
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
