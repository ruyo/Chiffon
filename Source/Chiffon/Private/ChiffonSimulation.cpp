#include "ChiffonSimulation.h"
#include "ChiffonSimulationDiagnostics.h"
#include "ChiffonSimulationPasses.h"
#include "ChiffonQueue.h"
#include "ChiffonShaderPlatform.h"

#include "Algo/MaxElement.h"
#include "GlobalShader.h"
#include "HAL/IConsoleManager.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "ProfilingDebugging/RealtimeGPUProfiler.h"

#define DECLARE_CJ_STAT(Index, Name) DECLARE_GPU_STAT_NAMED(Chiffon##Name, TEXT("Chiffon." #Name));
CHIFFON_PASS_STATS(DECLARE_CJ_STAT)
#undef DECLARE_CJ_STAT
#include "ShaderParameterStruct.h"

DEFINE_LOG_CATEGORY(LogChiffonSolver);

namespace
{
constexpr uint32 ThreadGroupSize = 64;
TAutoConsoleVariable<int32> CVarAsyncCompute(TEXT("chiffon.AsyncCompute"), -1, TEXT("-1 uses the deformer setting. 0 forces graphics and 1 requests async compute for GPU simulation. RDG hardware and debug policy still apply."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarEarlyStiffness(TEXT("chiffon.EarlyStiffness"), -1, TEXT("-1 early exit when all bend stiffnesses are zero, 0 reference, 1 force early exit"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarSolverMode(TEXT("chiffon.SolverMode"), -1, TEXT("-1 asset, 0 Jacobi, 1 colored Gauss-Seidel"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarColoredJacobiAux(TEXT("chiffon.ColoredJacobiAux"), 0, TEXT("Colored solver only, bit mask of the passes solved as Jacobi does instead of by distance colors: 0 (default) everything by colors; 1 the stretch limit (less GPU time); 2 the shape springs (fewer dispatches, but root motion travels down a strip more slowly and depends on the substeps)"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarTethers(TEXT("chiffon.Tethers"), -1, TEXT("-1 use each setting's Limit Stretch, 0 force tethers off, 1 force on"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCollision(TEXT("chiffon.Collision"), -1, TEXT("Debug: -1 use the settings, 0 disable capsule and triangle collision"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarClothContacts(TEXT("chiffon.ClothContacts"), 1, TEXT("Debug: 1 cloth against cloth (self collision, other swings) uses the XPBD contact solver: keeps its side, catches pass-through and shares the push; 2 also looks one more thickness around each triangle (slower); 0 the simple contact used for skinned surfaces"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarClothEdgeContacts(TEXT("chiffon.ClothEdgeContacts"), 1, TEXT("Debug: 1 swings with Edge Contacts also test their edges against cloth edges (once per substep, needs chiffon.ClothContacts), 0 never"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCandidateCache(TEXT("chiffon.CandidateCache"), 1, TEXT("1 reuse conservative nearby particle-triangle candidates within a substep; motion/cell changes and overflow use full search; 0 baseline"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<float> CVarCandidateMargin(TEXT("chiffon.CandidateMargin"), 1.0f, TEXT("Conservative candidate margin in cm (0.001-10); query and target each get half. Smaller values rebuild/fall back sooner."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCandidateCapacity(TEXT("chiffon.CandidateCapacity"), 64, TEXT("Cached face IDs per particle (1-256). Overflow uses the full search, never truncates contacts."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCompactCollision(TEXT("chiffon.CompactCollision"), -1, TEXT("-1 compact collision work lists when the colliding faces and receiving particles are at most chiffon.CompactCollisionRatio of all of them; 0 full dispatches; 1 always compact. Results are the same; only the dispatch sizes differ."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<float> CVarCompactCollisionRatio(TEXT("chiffon.CompactCollisionRatio"), 0.25f, TEXT("With chiffon.CompactCollision -1: the largest share of faces plus particles that take part in mesh collision for which the compact lists are used. Provisional; a 10,000-particle test at 0.46 gained nothing."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCollisionWorkStats(TEXT("chiffon.CollisionWorkStats"), 0, TEXT("Increment to log collision dispatch counts once per instance; GPU times are in stat GPU / Chiffon.*"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarEdgeCandidateCapacity(TEXT("chiffon.EdgeCandidateCapacity"), 64, TEXT("Parallel edge candidates per edge (1-64). Overflow uses the complete serial search. 0 always uses the serial search (reference)."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarEdgeCandidatePool(TEXT("chiffon.EdgeCandidatePool"), -1, TEXT("-1 use the deformer's Large Edge Candidate Lists, 0 off, 1 on: edges with more candidates than chiffon.EdgeCandidateCapacity borrow a shared list of up to 256 before falling back to the serial search"), ECVF_RenderThreadSafe);
/** Longest candidate list of an edge that borrows from the shared pool. */
constexpr uint32 MaxEdgeCandidates = 256;
/** Rest angle between the faces of an edge from which it counts as a fold for Borders and Folds Only. */
TAutoConsoleVariable<int32> CVarFusePasses(TEXT("chiffon.FusePasses"), 0, TEXT("1 merges per-particle solver passes: Verlet with the multiplier reset, and gather, pins, capsules, pose spring and (when adjacent) triangle contacts into one dispatch per iteration. 0 reference passes."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarFuseMask(TEXT("chiffon.FuseMask"), 15, TEXT("Debug, with chiffon.FusePasses 1: 1 Verlet with the multiplier reset, 2 pins with the pose spring, 4 also the Jacobi gather, 8 also triangle contacts; 16 keeps the pose spring a separate pass (only without 8)."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarLogDispatches(TEXT("chiffon.LogDispatches"), 0, TEXT("Increment to log the number of solver dispatches of each simulated mesh once."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarStrainLimit(TEXT("chiffon.StrainLimit"), 1, TEXT("Debug: 1 shorten over-stretched edges after the pins each iteration (settings with Limit Stretch), 0 off"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarIterations(TEXT("chiffon.Iterations"), 0, TEXT("Debug: 0 use the deformer's iterations, otherwise override (1-32)"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarSimulate(TEXT("chiffon.Simulate"), 1, TEXT("0 resets particles to skin targets; 1 runs the M3 solver"), ECVF_RenderThreadSafe);

}

class FChiffonSimulationCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FChiffonSimulationCS);
	SHADER_USE_PARAMETER_STRUCT(FChiffonSimulationCS, FGlobalShader);
public:
	class FPass : SHADER_PERMUTATION_INT("CJ_PASS", ChiffonPassCount);
	class FCompactCollision : SHADER_PERMUTATION_BOOL("CJ_COMPACT_COLLISION");
	class FCandidateCache : SHADER_PERMUTATION_BOOL("CJ_CANDIDATE_CACHE");
	class FEarlyStiffness : SHADER_PERMUTATION_BOOL("CJ_EARLY_STIFFNESS");
	class FFuseContacts : SHADER_PERMUTATION_BOOL("CJ_FUSE_CONTACTS");
	using FPermutationDomain = TShaderPermutationDomain<FPass, FCompactCollision, FCandidateCache, FEarlyStiffness, FFuseContacts>;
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
		SHADER_PARAMETER(uint32, HasSoftContacts)
		SHADER_PARAMETER(uint32, UseGroupBounds)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, GroupBoundsIn)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, GroupBoundsOut)
		SHADER_PARAMETER(uint32, SoftBoneCount)
		SHADER_PARAMETER(uint32, LocalVolumeIteration)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint2>, SoftBoneRanges)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, SoftBoneWeights)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, SoftParticles)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, SoftPrismTets)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint2>, SoftNodeRanges)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, SoftNodeCorners)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, SoftDeltas)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, SoftSafeFraction)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FSoftTet>, SoftTets)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, SoftBacking)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, PreviousSoftOffsets)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, OldSoftInterior)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, OldSoftPrevious)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, OldSoftOffsets)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, SoftInvMass)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, SoftMaterials)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, SoftInterior)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, SoftPrevious)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, SoftOffsets)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<FVector2f>, SoftLambdas)
		SHADER_PARAMETER(uint32, HasSoftLump)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, SoftLumps)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, SoftGroupParticles)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint2>, SoftGroupRanges)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, SoftLumpState)
		SHADER_PARAMETER(uint32, HasParticleSkin)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, ParticleSkinVertices)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, ParticleSkinWeights)
		SHADER_PARAMETER(uint32, StableContacts)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<int4>, HashCells)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, ContactFaces)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, ContactTimes)
		SHADER_PARAMETER(uint32, DispatchStride)
		SHADER_PARAMETER(uint32, NumQueryEdges)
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
		SHADER_PARAMETER(uint32, CandidateCapacity)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, CandidateFaces)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, CandidateBounds)
		SHADER_PARAMETER(float, CandidateMargin)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, CandidateQueries)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, ContactTotals)
		SHADER_PARAMETER(uint32, HashMask)
		SHADER_PARAMETER(float, MaxThickness)
		SHADER_PARAMETER(float, HashPad)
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
		SHADER_PARAMETER(uint32, HashSlotShift)
		SHADER_PARAMETER(uint32, HashSlotCapacity)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float4>, OutputTangents)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<float4>, SourceTangents)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, Members)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int2>, MemberRanges)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, PreviousOffsets)
		SHADER_PARAMETER(float, InterpolationAlpha)
		SHADER_PARAMETER(float, SimulationBlend)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int2>, Tethers)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, PinDistances)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, CapsuleMargins)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, TetherSlack)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, Springs)
		SHADER_PARAMETER(uint32, HasTipVariation)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, VariationGroups)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float>, OutTipStrength)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, TipStrength)
		SHADER_PARAMETER(float, FrameStep)
		SHADER_PARAMETER(float, FirstVelocityScale)
		SHADER_PARAMETER(FVector3f, ComponentDelta)
		SHADER_PARAMETER(float, RotationFraction)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, GroupExtras)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, NormalSigns)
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
#if WITH_EDITOR
		SHADER_PARAMETER(uint32, PreviewGrabParticle)
		SHADER_PARAMETER(FVector3f, PreviewGrabTarget)
		SHADER_PARAMETER(uint32, PreviewGrabDisplay)
		SHADER_PARAMETER(uint32, PreviewGrabNeighborCount)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FGrabPoint>, PreviewGrabNeighbors)
#endif
	END_SHADER_PARAMETER_STRUCT()
	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		const FPermutationDomain Permutation(Parameters.PermutationId);
		const int32 Pass = Permutation.Get<FPass>();
		return SupportsChiffonShaders(Parameters.Platform) &&
			(!Permutation.Get<FCompactCollision>() || Pass == ChiffonPass::Hash || Pass == ChiffonPass::TriangleContact || Pass == ChiffonPass::RefreshFaces) &&
			(!Permutation.Get<FCandidateCache>() || Pass == ChiffonPass::Hash || Pass == ChiffonPass::TriangleContact || (Pass == ChiffonPass::ParticleFinish && Permutation.Get<FFuseContacts>())) &&
			(!Permutation.Get<FFuseContacts>() || Pass == ChiffonPass::ParticleFinish) &&
			(!Permutation.Get<FEarlyStiffness>() || Pass == ChiffonPass::Jacobi || Pass == ChiffonPass::Colored);
	}
	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& Environment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, Environment); Environment.SetDefine(TEXT("CHIFFON_THREAD_GROUP_SIZE"), ThreadGroupSize);
		// The shader names its passes (CJ_PASS == CJ_PASS_Verlet); the numbers come only from ChiffonSimulationPasses.h.
#define DEFINE_CJ_PASS(Index, Name) Environment.SetDefine(TEXT("CJ_PASS_" #Name), Index);
		CHIFFON_PASS_STATS(DEFINE_CJ_PASS)
#undef DEFINE_CJ_PASS
		Environment.SetDefine(TEXT("CHIFFON_CONTACT_SLOTS"), 12);
		Environment.SetDefine(TEXT("CHIFFON_EDGE_CONTACT_SLOTS"), 4);
		Environment.SetDefine(TEXT("CHIFFON_EDGE_MAX_CANDIDATES"), MaxEdgeCandidates);
	}
};
IMPLEMENT_GLOBAL_SHADER(FChiffonSimulationCS, "/Plugin/Chiffon/Private/ChiffonSimulation.usf", "MainCS", SF_Compute);

#if WITH_EDITOR
// Own entry point so normal solver passes have no grab checks on the GPU.
class FChiffonPreviewGrabCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FChiffonPreviewGrabCS);
	SHADER_USE_PARAMETER_STRUCT(FChiffonPreviewGrabCS, FGlobalShader);
public:
	using FParameters = FChiffonSimulationCS::FParameters;

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return SupportsChiffonShaders(Parameters.Platform);
	}
	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& Environment)
	{
		FChiffonSimulationCS::ModifyCompilationEnvironment(Parameters, Environment);
		Environment.SetDefine(TEXT("CJ_PREVIEW_GRAB"), 1);
	}
};
IMPLEMENT_GLOBAL_SHADER(FChiffonPreviewGrabCS, "/Plugin/Chiffon/Private/ChiffonSimulation.usf", "PreviewGrabCS", SF_Compute);
#endif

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

// Compute once per particle and reuse in the spring, collision and output passes.
static void BindTipVariation(FRDGBuilder& Graph,
	const FChiffonSimulationState& State, const FChiffonFrame& Frame,
	FChiffonSimulationCS::FParameters& Common)
{
	Common.HasTipVariation = !Frame.TipVariation.IsEmpty();
	if (!Common.HasTipVariation)
	{
		Common.TipStrength = Graph.CreateSRV(Graph.RegisterExternalBuffer(State.Static->PinDistances));
		return;
	}

	const int32 Count = State.Data->Particles.Num();
	auto* Output = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(float), Count), TEXT("Chiffon.TipStrength"));
	Common.RestPositions = Graph.CreateSRV(Graph.RegisterExternalBuffer(State.Static->RestPositions));
	Common.VariationGroups = Graph.CreateSRV(ChiffonQueue::Upload(Graph, TEXT("Chiffon.TipVariation"), sizeof(FVector4f),
		Frame.TipVariation.Num(), Frame.TipVariation.GetData(), Frame.TipVariation.Num() * sizeof(FVector4f)));
	Common.OutTipStrength = Graph.CreateUAV(Output);
	Common.TipStrength = Graph.CreateSRV(Output);
}

static bool NeedsClothTangents(const FChiffonSimulationState& State, const FChiffonFrame& Frame)
{
	if (!State.Static || State.Data->Corners.IsEmpty() || !CVarSimulate.GetValueOnRenderThread() || Frame.GetSimulationBlend() <= 0.f) return false;
	for (int32 Group = 0; Group < Frame.MotionGroups.Num(); ++Group)
		if (Frame.SkinStrength(Group, 0.f) < 1.f || Frame.MinimumTipStrength(Group) < 1.f) return true;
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
	P->SimulationBlend = Frame.GetSimulationBlend();
	P->Springs = UploadSprings(Graph, Frame, Frame.Iterations);
	BindTipVariation(Graph, State, Frame, *P);
	if (P->HasTipVariation)
	{
		auto* V = Graph.AllocParameters<FChiffonSimulationCS::FParameters>();
		*V = *P;
		V->NumParticles = State.Data->Particles.Num();
		const FIntVector Groups = FComputeShaderUtils::GetGroupCountWrapped(V->NumParticles, ThreadGroupSize);
		V->DispatchStride = Groups.X * ThreadGroupSize;
		Permutation.Set<FChiffonSimulationCS::FPass>(ChiffonPass::TipVariation);
		TShaderMapRef<FChiffonSimulationCS> VariationShader(GetGlobalShaderMap(FeatureLevel), Permutation);
		FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("Chiffon.TipVariation"), Frame.PassFlags, VariationShader, V, Groups);
	}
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

namespace
{
/**
 * Records one frame of the GPU solver: history and clock, the frame's buffers, collision setup, then
 * ticks > substeps > iterations of dispatches, and finally the render output. Each stage reads the
 * choices made before it from the members; the dispatches go to RDG or to the dedicated D3D12 queue.
 */
class FChiffonSolverRecorder
{
public:
	FChiffonSolverRecorder(FRDGBuilder& InGraphBuilder, ERHIFeatureLevel::Type InFeatureLevel, FChiffonSimulationState& InState,
		TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe> InData, const FChiffonFrame& InFrame, FChiffonSkinStages* InSkinStages)
		: GraphBuilder(InGraphBuilder), FeatureLevel(InFeatureLevel), State(InState), Data(MoveTemp(InData)), Frame(InFrame), SkinStages(InSkinStages)
	{
	}

	bool Record(FRDGBufferRef SkinPositions, FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents, FRDGBufferRef BoneRows,
		float DeltaSeconds, bool bReset, FRDGBufferRef* OutContactCounters, FRDGBufferRef DisplaySkin);

private:
	void PrepareHistory(bool& bReset);
	void AdvanceClock(float DeltaSeconds);
	FRDGBufferSRVRef UploadFrame(const TArray<FVector4f>& Array, const TCHAR* Name);
	void BindSoftBody(FRDGBufferRef BoneRows);
	void BindSoftLump();
	void BindFrame(FRDGBufferRef SkinPositions, FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents, FRDGBufferRef DisplaySkin, bool bReset);
	void ChooseCollision();
	void BindCollision(FRDGBufferRef BoneRows, bool bReset);
	void ChooseSolver();
	void Pass(int32 Type, uint32 Count, uint32 Start = 0);
	void StartFrame();
	void TransferLODHistory();
	void BuildClothContacts();
	void SolveClothContacts();
	void ApplyInertia(float FrameFraction);
	void RunTick(uint32 Tick);
	void RunWarmup();
	void RunSubstep(uint32 Tick, int32 Sub);
	void RunIteration(int32 Iteration, int32 Sub);
	void RunMeshContacts(int32 Iteration);
	void RunStrainLimit();
	void ApplyCoarseStretchLevel(int32 Level);
	void RunSoftVolume(int32 Sub);
	void LogFrame() const;
	void FinishFrame(FRDGBufferRef SkinPositions, FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents);
#if WITH_EDITOR
	void PrepareGrab();
	void ApplyGrab(bool bDisplay, bool bIncludeNeighbors = false);
#endif

	FRDGBuilder& GraphBuilder;
	const ERHIFeatureLevel::Type FeatureLevel;
	FChiffonSimulationState& State;
	const TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe> Data;
	const FChiffonFrame& Frame;
	FChiffonSkinStages* const SkinStages;
	ERDGPassFlags PassFlags = ERDGPassFlags::None;
	FChiffonSimulationCS::FParameters Common;

	// Mesh sizes for this frame.
	uint32 ParticleCount = 0, DistanceCount = 0, ConstraintCount = 0;
	int32 NumConstraintColors = 0;

	// History and clock.
	FVector Displacement = FVector::ZeroVector;
	FVector3f FrameShift = FVector3f::ZeroVector;
	// This frame's turn of the component as a rotation vector in component space (new = Turn applied to old),
	// and whether any group takes part of it (Rotation Inertia).
	FVector3f FrameTurn = FVector3f::ZeroVector;
	float FrameDelta = 0.f;
	bool bTurn = false, bBackstop = false, bRunSolver = false;
	bool bTeleport = false, bEnabled = true, bRequestedReset = false;
	int32 WarmupTicks = 0;
	const TArray<int32>* Transfer = nullptr;
	FRDGBufferRef OldPosition = nullptr, OldPrevious = nullptr, OldTargets = nullptr;
	FRDGBufferRef OldSoftInterior = nullptr, OldSoftPrevious = nullptr, OldSoftOffsets = nullptr;
	FChiffonStepPlan Plan;
	uint32 Ticks = 0;

	// Frame buffers. Position is the current particle buffer: fused passes swap it with StrainScratch.
	FRDGBufferRef Targets = nullptr, Totals = nullptr, Position = nullptr, PersistentPosition = nullptr, StrainScratch = nullptr;
	FRDGBufferUAVRef ShapeCorrections = nullptr;

	// Soft bodies.
	bool bSoftBody = false, bHasSoftViscosity = false, bSoftLump = false, bFreshSoftLump = false;
	uint32 NumSoftParticles = 0;
	int32 MaxSubsteps = 1;
	TArray<int32, TInlineAllocator<16>> LocalVolumeIterationsBySubstep;
	FRDGBufferRef SoftOffsetsBuffer = nullptr, PrevSoftOffsetsBuffer = nullptr;

	// Collision.
	bool bCollisionEnabled = true, bTriangles = false, bMovingSurfaces = false, bSkinnedContacts = false;
	bool bClothContacts = false, bStableContacts = false, bClothEdges = false, bEdgeManifold = false;
	bool bCandidateCache = false, bCompactCollision = false, bGroupBounds = false, bInitFrameSkin = false;
	int32 MeshSweeps = 0;
	uint32 BodyVertexCount = 0, SurfaceVertexCount = 0;
	int32 WorkStatsRequest = 0;
	bool bRecordCollisionWork = false, bProfileEdges = false;
	uint32 ContactDispatches = 0;
	uint64 ContactThreads = 0;

	// Solver.
	int32 NumIterations = 0, ShapeIterations = 0, PoseIterations = 0, FirstRound = 0, StretchSweeps = 0, CoarseLevels = 0;
	bool bStrainEnabled = false, bColored = false, bStrainByColors = false, bShapeByColors = false, bSoftColored = false, bEarlyStiffness = false, bFusedStrain = false;
	int32 FuseMask = 0;
	bool bFuseVerlet = false, bFusePasses = false, bFuseGather = false, bFuseContacts = false;
	uint32 DispatchCount = 0;

#if WITH_EDITOR
	bool bGrab = false;
	int32 NeighborCount = 0;
	FRDGBufferSRVRef GrabNeighbors = nullptr;
#endif
};

FRDGBufferSRVRef FChiffonSolverRecorder::UploadFrame(const TArray<FVector4f>& Array, const TCHAR* Name)
{
	static const FVector4f Dummy = FVector4f(0, 0, 0, 0);
	return GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder, Name, sizeof(FVector4f), FMath::Max(1, Array.Num()),
		Array.IsEmpty() ? &Dummy : Array.GetData(), FMath::Max(1, Array.Num()) * sizeof(FVector4f)));
}

// Teleports, LOD switches and resets: which history survives, and the persistent buffers.
void FChiffonSolverRecorder::PrepareHistory(bool& bReset)
{
	// A reset requested by the game (ResetSimulation) arrives as a new serial, so no frame can drop or repeat it.
	bRequestedReset = Frame.ResetSerial != State.ResetSerial;
	State.ResetSerial = Frame.ResetSerial;
	bReset |= bRequestedReset;
	bReset |= State.Data != Data || !State.Positions.IsValid() || !State.PreviousOffsets.IsValid() || !State.FrameTargets.IsValid();
	const FVector Location = Frame.Transform.GetLocation();
	Displacement = !State.Positions.IsValid() ? FVector::ZeroVector : Location - State.LastLocation;
	bTeleport = Frame.TeleportDistance > 0 && Displacement.SizeSquared() > FMath::Square(Frame.TeleportDistance);
	{
		// The turn that keeps a point's world position: new component space = Rotation^-1 * LastRotation * old.
		const FQuat Rotation = Frame.Transform.GetRotation().GetNormalized();
		FQuat Turn = State.Positions.IsValid() ? Rotation.Inverse() * State.LastRotation : FQuat::Identity;
		Turn.Normalize();
		if (Turn.W < 0) Turn = FQuat(-Turn.X, -Turn.Y, -Turn.Z, -Turn.W);
		FVector Axis;
		double Angle = 0;
		Turn.ToAxisAndAngle(Axis, Angle);
		FrameTurn = Angle > UE_DOUBLE_KINDA_SMALL_NUMBER ? FVector3f(Axis * Angle) : FVector3f::ZeroVector;
		bTeleport |= Frame.TeleportAngle > 0 && Angle > Frame.TeleportAngle;
		State.LastRotation = Rotation;
	}
	if (bTeleport) UE_LOG(LogChiffonSolver, Display, TEXT("Teleport reset: %s"), *Data->Name);
	State.LastLocation = Location;
	Transfer = State.Data && State.Data != Data && !bTeleport ? Data->TransferFrom.Find(State.Data->Name) : nullptr;
	if (Transfer && State.Positions.IsValid())
	{
		OldPosition = GraphBuilder.RegisterExternalBuffer(State.Positions);
		OldPrevious = GraphBuilder.RegisterExternalBuffer(State.PreviousPositions);
		OldTargets = GraphBuilder.RegisterExternalBuffer(State.LastTargets);
		if (State.SoftInterior.IsValid() && State.SoftPrevious.IsValid() && State.PreviousSoftOffsets.IsValid())
		{
			OldSoftInterior = GraphBuilder.RegisterExternalBuffer(State.SoftInterior);
			OldSoftPrevious = GraphBuilder.RegisterExternalBuffer(State.SoftPrevious);
			OldSoftOffsets = GraphBuilder.RegisterExternalBuffer(State.PreviousSoftOffsets);
		}
	}
	if (bReset)
	{
		State.CollisionWork.bValid = false;
		State.Data = Data; State.Clock = {}; State.TickCount = 0; State.LastFrame = MAX_uint64;
		auto Persistent = [&](const TCHAR* Name) { return GraphBuilder.ConvertToExternalBuffer(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), ParticleCount), Name)); };
		State.Positions = Persistent(TEXT("Chiffon.SimPosition")); State.PreviousPositions = Persistent(TEXT("Chiffon.SimPrevious")); State.LastTargets = Persistent(TEXT("Chiffon.LastTargets"));
		State.PreviousOffsets = Persistent(TEXT("Chiffon.PreviousOffsets"));
		State.FrameTargets = Persistent(TEXT("Chiffon.FrameTargets"));
		State.SoftInterior.SafeRelease();
		State.SoftPrevious.SafeRelease();
		State.PreviousSoftOffsets.SafeRelease();
		State.SoftLumpState.SafeRelease();
		if (!Data->SoftTets.IsEmpty())
		{
			State.SoftInterior = Persistent(TEXT("Chiffon.SoftInterior"));
			State.SoftPrevious = Persistent(TEXT("Chiffon.SoftPrevious"));
			State.PreviousSoftOffsets = Persistent(TEXT("Chiffon.PreviousSoftOffsets"));
		}
		State.Static = GetChiffonStaticBuffers(GraphBuilder, Data);
		UE_LOG(LogChiffonSolver, Display, TEXT("M3 allocated: %s particles=%u constraints=%u"), *Data->Name, ParticleCount, ConstraintCount);
	}
}

void FChiffonSolverRecorder::AdvanceClock(float DeltaSeconds)
{
	// A simulation blend of 0 pauses the solver like chiffon.Simulate 0: no ticks, the history held at the skin,
	// so raising the blend again starts from the current pose instead of a stale one.
	bEnabled = CVarSimulate.GetValueOnRenderThread() != 0 && Frame.GetSimulationBlend() > 0.f;
	const uint64 SimulationFrame = Frame.bUseMorphTargets || Frame.PoseFrame == MAX_uint64 ? uint64(GFrameCounterRenderThread) : Frame.PoseFrame;
	const bool bNewFrame = State.LastFrame != SimulationFrame;
	State.LastFrame = SimulationFrame;
	if (!bEnabled || bTeleport) State.Clock = {};
	Plan = Frame.AdvanceClock(State.Clock, bEnabled && !bTeleport && bNewFrame ? DeltaSeconds : 0.f);
	FrameDelta = bNewFrame ? DeltaSeconds : 0.f;
	Ticks = Plan.Count;
	State.TickCount += Ticks;
	WarmupTicks = bRequestedReset && bEnabled ? FMath::Clamp(Frame.WarmupTicks, 0, ChiffonMaxWarmupTicks) : 0;
	bRunSolver = Ticks > 0 || WarmupTicks > 0;
#if !UE_BUILD_SHIPPING
	ChiffonDiagnostics::LogTiming(*Data, Plan, bNewFrame, DeltaSeconds, Displacement.Size(), Frame.MaxUpdatesPerFrame);
#endif
}

void FChiffonSolverRecorder::BindSoftBody(FRDGBufferRef BoneRows)
{
	bSoftBody = !Data->SoftTets.IsEmpty() && Frame.SoftMaterials.Num() == Data->NumGroups * 2;
	NumSoftParticles = bSoftBody ? uint32(Data->SoftParticles.Num()) : 0u;
	for (int32 I = 1; I < Frame.SolverGroups.Num(); I += 2) MaxSubsteps = FMath::Max(MaxSubsteps, int32(Frame.SolverGroups[I].W));
	Common.HasSoftContacts = bSoftBody;
	if (!bSoftBody)
	{
		Common.SoftInvMass = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->PinDistances));
		State.SoftLumpState.SafeRelease();
		State.SoftLumpFade = 0.f;
		return;
	}
	// INDEX_NONE means no active soft body; zero still needs the interior pin pass.
	LocalVolumeIterationsBySubstep.Init(INDEX_NONE, MaxSubsteps);
	for (int32 G = 0; G < Data->NumGroups; ++G)
	{
		if (Frame.SoftMaterials[2 * G].X == 0.f) continue;
		const FVector4f& Material = Frame.SoftMaterials[2 * G + 1];
		bHasSoftViscosity |= Material.X > 0.f;
		// Use the effective count after contact islands synchronize their substeps.
		const int32 GroupSubsteps = int32(Frame.SolverGroups[2 * G + 1].W);
		for (int32 Sub = 0; Sub < GroupSubsteps; ++Sub)
		{
			LocalVolumeIterationsBySubstep[Sub] = FMath::Max(LocalVolumeIterationsBySubstep[Sub], int32(Material.Y));
		}
	}
	Common.SoftBoneRanges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->SoftBoneRanges));
	Common.SoftBoneWeights = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->SoftBoneWeights));
	Common.SoftParticles = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->SoftParticles));
	Common.SoftBoneCount = Frame.BoneRows.Num() / 3;
	Common.BoneRows = BoneRows ? GraphBuilder.CreateSRV(BoneRows) : UploadFrame(Frame.BoneRows, TEXT("Chiffon.SoftBones"));
	Common.SoftBacking = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->SoftBacking));
	Common.SoftInvMass = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->SoftInvMass));
	Common.SoftInterior = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.SoftInterior));
	Common.SoftPrevious = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.SoftPrevious));
	SoftOffsetsBuffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, ParticleCount), TEXT("Chiffon.SoftOffsets"));
	PrevSoftOffsetsBuffer = GraphBuilder.RegisterExternalBuffer(State.PreviousSoftOffsets);
	Common.SoftOffsets = GraphBuilder.CreateUAV(SoftOffsetsBuffer);
	Common.PreviousSoftOffsets = GraphBuilder.CreateSRV(PrevSoftOffsetsBuffer);
	if (bRunSolver)
	{
		Common.SoftPrismTets = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->SoftPrismTets));
		Common.SoftNodeRanges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->SoftNodeRanges));
		Common.SoftNodeCorners = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->SoftNodeCorners));
		const int32 SoftDeltaCount = FMath::Max(4 * Data->SoftTets.Num(), 2 * int32(NumSoftParticles));
		Common.SoftDeltas = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, FMath::Max(1, SoftDeltaCount)), TEXT("Chiffon.SoftDeltas")));
		Common.SoftSafeFraction = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, ParticleCount), TEXT("Chiffon.SoftLocalFractions")));
		Common.SoftMaterials = UploadFrame(Frame.SoftMaterials, TEXT("Chiffon.SoftMaterials"));
		Common.SoftTets = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->SoftTets));
		Common.SoftLambdas = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector2f), Data->SoftTets.Num()), TEXT("Chiffon.SoftLambdas")));
	}
	BindSoftLump();
}

// Whole-body swing: one damped spring per soft-body card moves the skin targets of its region. After the
// last card turns it off, the swing keeps running with zero strength for a moment so the region eases back.
void FChiffonSolverRecorder::BindSoftLump()
{
	const int32 ParamCount = 2 * Data->NumGroups;
	const float SimulatedSeconds = Ticks * Plan.Step;
	TArray<FVector4f> Params;
	if (Frame.SoftLumps.Num() == ParamCount && !Data->SoftGroupRanges.IsEmpty())
	{
		Params = Frame.SoftLumps;
		State.LastSoftLumps = Frame.SoftLumps;
		State.SoftLumpFade = 0.5f;
	}
	else if (State.SoftLumpFade > 0.f && State.SoftLumpState.IsValid() && State.LastSoftLumps.Num() == ParamCount)
	{
		Params = State.LastSoftLumps;
		for (int32 G = 0; G < Data->NumGroups; ++G) Params[2 * G].X = 0.f;
		State.SoftLumpFade -= SimulatedSeconds;
	}
	bSoftLump = !Params.IsEmpty();
	if (!bSoftLump)
	{
		State.SoftLumpState.SafeRelease();
		State.SoftLumpFade = 0.f;
		return;
	}
	const uint32 Elements = uint32(ChiffonSoftLumpStride * Data->NumGroups);
	bFreshSoftLump = !State.SoftLumpState.IsValid() || State.SoftLumpState->Desc.NumElements != Elements;
	if (bFreshSoftLump)
	{
		State.SoftLumpState = GraphBuilder.ConvertToExternalBuffer(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), Elements), TEXT("Chiffon.SoftLumpState")));
	}
	Common.HasSoftLump = 1;
	Common.SoftLumpState = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.SoftLumpState));
	if (bRunSolver)
	{
		Common.SoftLumps = UploadFrame(Params, TEXT("Chiffon.SoftLumps"));
		Common.SoftGroupParticles = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->SoftGroupParticles));
		Common.SoftGroupRanges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->SoftGroupRanges));
	}
}

// Per-frame settings, the mesh and the particle history: everything the cloth passes read.
void FChiffonSolverRecorder::BindFrame(FRDGBufferRef SkinPositions, FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents, FRDGBufferRef DisplaySkin, bool bReset)
{
	Targets = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), ParticleCount), TEXT("Chiffon.Targets"));
	Common.NumParticles = ParticleCount; Common.NumVertices = Data->RenderToParticle.Num(); Common.NumConstraints = ConstraintCount;
	bCollisionEnabled = CVarCollision.GetValueOnRenderThread() != 0;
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
	// ticks by the time each covers (InertiaShift), not all at once, so a large move at a low frame rate does
	// not throw the cloth against its pin and tether limits in the first tick.
	FrameShift = FVector3f(Frame.Transform.InverseTransformVector(Displacement));
	{
		// Per group: the part of the frame's turn the cloth resists (Rotation Inertia, capped by Max Rotation
		// Speed), friction and the backstop limits.
		const float Angle = FrameTurn.Size();
		const FVector3f Axis = Angle > 0.f ? FrameTurn / Angle : FVector3f::ZeroVector;
		const bool bSkinNormals = Data->HasSkinNormals();
		TArray<FVector4f> Extras;
		Extras.SetNumUninitialized(2 * Data->NumGroups);
		bTurn = false;
		bBackstop = false;
		for (int32 G = 0; G < Data->NumGroups; ++G)
		{
			const FChiffonGroupMotionLimits& Limits = Frame.GetGroupMotionLimits(G);
			const FVector3f Turn = Axis * Limits.GetResistedAngle(Angle, FrameDelta);
			const float Clearance = bSkinNormals && Limits.BackstopClearanceCm >= 0.f ? Limits.BackstopClearanceCm : -1.f;
			bTurn |= !Turn.IsZero();
			bBackstop |= Clearance >= 0.f;
			// GroupExtras shader layout: two float4 elements per group (16-byte structured buffer stride).
			Extras[2 * G] = FVector4f(Turn, FMath::Clamp(Limits.CollisionFriction, 0.f, 1.f));
			Extras[2 * G + 1] = FVector4f(Clearance, FMath::Max(0.f, Limits.BackstopRadiusCm), 0.f, 0.f);
		}
		Common.GroupExtras = UploadFrame(Extras, TEXT("Chiffon.GroupExtras"));
		Common.NormalSigns = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->NormalSigns));
	}
	Common.ResetState = bReset || bTeleport || !bEnabled; Common.FrameStep = Plan.Step; Common.NumTicks = Ticks;
	Common.FirstVelocityScale = Plan.FirstVelocityScale;
	Common.Meta = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Meta)); Common.Mapping = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Mapping));
	Common.Groups = UploadFrame(Frame.SolverGroups, TEXT("Chiffon.LiveGroups"));
	Common.SkinPositions = GraphBuilder.CreateSRV(SkinPositions);
	Common.HasDisplayMorph = DisplaySkin != nullptr;
	Common.DisplaySkin = DisplaySkin ? GraphBuilder.CreateSRV(DisplaySkin) : Common.SkinPositions;
	Position = GraphBuilder.RegisterExternalBuffer(State.Positions);
	Common.Positions = GraphBuilder.CreateUAV(Position); Common.PreviousPositions = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.PreviousPositions));
	Common.LastTargets = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.LastTargets)); Common.Targets = GraphBuilder.CreateUAV(Targets);
	Common.OutputPositions = GraphBuilder.CreateUAV(OutputPositions, PF_R32_FLOAT);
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
	Common.PinDistances = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->PinDistances));
	TArray<float> CapsuleMargins=Frame.Thickness; if (CapsuleMargins.IsEmpty()) CapsuleMargins.Init(0.f,FMath::Max(1,Frame.MotionGroups.Num()));
	Common.CapsuleMargins = GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder,TEXT("Chiffon.CapsuleMargins"),sizeof(float),CapsuleMargins.Num(),CapsuleMargins.GetData(),CapsuleMargins.Num()*sizeof(float)));
	const int32 IterationOverride = CVarIterations.GetValueOnRenderThread();
	NumIterations = IterationOverride > 0 ? FMath::Min(IterationOverride, 32) : Frame.Iterations;
	if (bRunSolver)
	{
		FRDGBufferRef Lambda = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(float), FMath::Max(1u, ConstraintCount)), TEXT("Chiffon.Lambda"));
		FRDGBufferRef Correction = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), FMath::Max(1u, ConstraintCount * 4)), TEXT("Chiffon.Corrections"));
		Common.Constraints = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Constraints));
		const auto& GatherRanges = !Frame.bBendConstraints && State.Static->DistanceOnlyRanges.IsValid() ? State.Static->DistanceOnlyRanges : State.Static->Ranges;
		Common.Ranges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(GatherRanges));
		Common.Adjacency = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Adjacency));
		Common.ShapeLambdas = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), FMath::Max(1u, ConstraintCount + ParticleCount)), TEXT("Chiffon.ShapeLambda")));
		Common.Lambdas = GraphBuilder.CreateUAV(Lambda);
		Common.Corrections = GraphBuilder.CreateUAV(Correction);
		Common.Tethers = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Tethers));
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
	}
	Common.Springs = UploadSprings(GraphBuilder, Frame, NumIterations);
	BindTipVariation(GraphBuilder, State, Frame, Common);
	Common.InterpolationAlpha = Common.ResetState ? 1.0f : Plan.InterpolationAlpha();
	Common.SimulationBlend = Frame.GetSimulationBlend();
	Totals = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,18),TEXT("Chiffon.ContactTotals"));
	Common.ContactTotals=GraphBuilder.CreateUAV(Totals);
#if !UE_BUILD_SHIPPING
	Common.CountContacts = ChiffonDiagnostics::WantsReadback(State);
#endif
}

// Which kinds of mesh collision run this frame. Cloth contacts always use the bounded XPBD contact solver
// ("stable" contacts); the candidate cache and the simple contact serve the other surfaces.
void FChiffonSolverRecorder::ChooseCollision()
{
	MeshSweeps = FMath::Clamp(Frame.MeshPushOutIterations, 0, 32);
	Common.CapsuleSweeps = Frame.CapsulePushOutIterations < 0 ? MAX_uint32 : uint32(FMath::Min(Frame.CapsulePushOutIterations, 32));
	bTriangles = bEnabled && MeshSweeps > 0 && bCollisionEnabled && Frame.bTriangleCollision && !Data->Faces.IsEmpty();
	BodyVertexCount = bTriangles && Frame.UsesBodyMesh() ? uint32(Data->BodyRest.Num()) : 0u;
	SurfaceVertexCount = Data->RenderToParticle.Num() + BodyVertexCount;
	if (!bTriangles) State.FrameSkin.SafeRelease();
	if (!bRunSolver) return;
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
	bClothContacts = bTriangles && bMovingSurfaces && CVarClothContacts.GetValueOnRenderThread() != 0;
	bStableContacts = bClothContacts;
	bClothEdges = bClothContacts && CVarClothEdgeContacts.GetValueOnRenderThread() != 0 && Frame.EdgeContacts.ContainsByPredicate([](uint32 Mode) { return Mode != 0; });
	bool bContinuousEdges = false;
	for (int32 Group = 0; Group < Frame.EdgeContacts.Num(); ++Group)
	{
		bContinuousEdges |= Frame.EdgeContacts[Group] != 0 &&
			(!Frame.ContinuousContacts.IsValidIndex(Group) || Frame.ContinuousContacts[Group] != 0);
	}
	bEdgeManifold=bStableContacts && bClothEdges && bContinuousEdges;
	Common.NumQueryEdges = ConstraintCount;
	Common.StableContacts = bStableContacts;
	bCandidateCache = !bStableContacts && bTriangles && NumIterations > 1 && CVarCandidateCache.GetValueOnRenderThread() != 0;
	if (bCandidateCache)
	{
		Common.CandidateCapacity = FMath::Clamp(CVarCandidateCapacity.GetValueOnRenderThread(), 1, 256);
		Common.CandidateMargin = FMath::Clamp(CVarCandidateMargin.GetValueOnRenderThread(), 0.001f, 10.0f);
		Common.CandidateBounds = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), Data->Faces.Num() * 2), TEXT("Chiffon.CandidateBounds")));
		Common.CandidateFaces = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), ParticleCount * Common.CandidateCapacity), TEXT("Chiffon.CandidateFaces")));
		Common.CandidateQueries = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), ParticleCount), TEXT("Chiffon.CandidateQueries")));
		// No clear is needed: iteration zero builds every active receiver before it can reuse a list.
	}
	const int32 CompactMode = CVarCompactCollision.GetValueOnRenderThread();
	if (bTriangles && CompactMode != 0)
	{
		// The lists are rebuilt only when the collision rules change, so measuring them each frame is cheap.
		UpdateChiffonCollisionWork(*Data, Frame, State.CollisionWork);
		const FChiffonCollisionWork& Work = State.CollisionWork;
		const double Active = double(Work.HashFaces.Y) + Work.Particles.Y;
		const double Total = FMath::Max(1.0, double(Data->Faces.Num()) + ParticleCount);
		bCompactCollision = CompactMode > 0 || Active <= Total * FMath::Clamp(CVarCompactCollisionRatio.GetValueOnRenderThread(), 0.f, 1.f);
	}
	FRDGBufferSRVRef CollisionWorkSRV = nullptr;
	if (bCompactCollision)
	{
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
	bGroupBounds = bStableContacts && Frame.Thickness.Num() > 1 && !(bClothEdges && !bEdgeManifold);
	Common.UseGroupBounds = bGroupBounds;
}

// The triangle hash, the skinned surfaces and the contact buffers.
void FChiffonSolverRecorder::BindCollision(FRDGBufferRef BoneRows, bool bReset)
{
	Common.BodySkinned = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,FMath::Max(1u,BodyVertexCount)), TEXT("Chiffon.BodySkinned")));
	if (BodyVertexCount)
	{
		Common.BodyRest = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyRest));
		Common.BodyRanges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyRanges));
		Common.BodyWeights = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyWeights));
		// Prefer the cloth's render bone matrices when skinning an external body.
		Common.BoneRows = BoneRows ? GraphBuilder.CreateSRV(BoneRows) : UploadFrame(Frame.BoneRows, TEXT("Chiffon.BoneRows"));
	}
	const bool bFreshSkin = bReset || bTeleport || !State.FrameSkin.IsValid() || State.FrameSkin->Desc.NumElements != SurfaceVertexCount;
	if (bFreshSkin)
	{
		State.FrameSkin = GraphBuilder.ConvertToExternalBuffer(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), FMath::Max(1u, SurfaceVertexCount)), TEXT("Chiffon.FrameSkin")));
	}
	Common.FrameSkin = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.FrameSkin));
	bInitFrameSkin = bFreshSkin;
	if (!bRunSolver) return;
	FRDGBufferRef GroupBoundsBuffer = GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), FMath::Max(1, Frame.Thickness.Num()) * 6), TEXT("Chiffon.GroupBounds"));
	Common.GroupBoundsOut = GraphBuilder.CreateUAV(GroupBoundsBuffer);
	Common.GroupBoundsIn = GraphBuilder.CreateSRV(GroupBoundsBuffer);
	if (!bGroupBounds) ChiffonQueue::Clear(GraphBuilder, Common.GroupBoundsOut, 0u, PassFlags);
	Common.RestPositions = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->RestPositions));
	Common.GroupCount = Frame.Thickness.Num();
	TArray<uint32> ContinuousContacts = Frame.ContinuousContacts;
	if (ContinuousContacts.Num() != Frame.Thickness.Num()) ContinuousContacts.Init(1u, Frame.Thickness.Num());
	Common.ContinuousContacts = GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder, TEXT("Chiffon.ContinuousContacts"), sizeof(uint32), ContinuousContacts.Num(), ContinuousContacts.GetData(), ContinuousContacts.Num() * sizeof(uint32)));
	Common.MaxThickness = FMath::Max(0.001f, *Algo::MaxElement(Frame.Thickness));
	const uint32 Count = Data->Faces.Num();
	// Edge queries decode a 2x2x2 node layout; the finer grid is only for vertex-face contacts.
	Common.HashSlotShift = bStableContacts && !bClothEdges ? 5u : 3u;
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
	FRDGBufferRef Heads = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, Common.HashMask + 3), TEXT("Chiffon.HashHeads"));
	Common.Heads = GraphBuilder.CreateUAV(Heads);
	Common.Links = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, NodeFaces << Common.HashSlotShift), TEXT("Chiffon.HashLinks")));
	Common.HashCells = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, NodeFaces << Common.HashSlotShift), TEXT("Chiffon.HashCells")));
	if (bStableContacts)
	{
		if (bEdgeManifold)
		{
			Common.EdgeLeafCount=State.Static->EdgeLeafCount; Common.EdgeLeafBase=State.Static->EdgeLeafBase;
			Common.EdgeLeaves=GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->EdgeLeaves));
			Common.EdgeBoundsLow=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,Common.EdgeLeafBase*2),TEXT("Chiffon.EdgeBoundsLow")));
			Common.EdgeBoundsHigh=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,Common.EdgeLeafBase*2),TEXT("Chiffon.EdgeBoundsHigh")));
			Common.EdgeCandidateCapacity=FMath::Clamp(CVarEdgeCandidateCapacity.GetValueOnRenderThread(),0,64);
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

// Solver mode, spring rounds, stretch limiting and pass fusion.
void FChiffonSolverRecorder::ChooseSolver()
{
	PersistentPosition = Position;
	if (!bRunSolver) return;
	const int32 Mode = CVarSolverMode.GetValueOnRenderThread();
	bColored = Mode < 0 ? Frame.bColored : Mode != 0;
	bSoftColored = Mode < 0 ? Frame.bSoftColored : bColored;
	// Shape springs and the stretch limit by distance colors, or (as Jacobi does) in a few gather passes.
	const int32 JacobiAux = CVarColoredJacobiAux.GetValueOnRenderThread();
	bStrainByColors = bColored && (JacobiAux & 1) == 0;
	bShapeByColors = bColored && (JacobiAux & 2) == 0;
	const FIntPoint SpringCounts = Frame.MaxSpringIterations(NumIterations);
	ShapeIterations = SpringCounts.X; PoseIterations = SpringCounts.Y;
	FirstRound = NumIterations - FMath::Max3(NumIterations, ShapeIterations, PoseIterations);
	const bool bCompactShape = ShapeIterations > 0 && !bShapeByColors;
	ShapeCorrections = bCompactShape ? GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), FMath::Max(1u, DistanceCount * 2)), TEXT("Chiffon.ShapeCorrections"))) : nullptr;
	Common.ShapeRanges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->ShapeRanges));
	// The early permutation helps when bends are disabled, but is slightly slower for
	// mixed stiffnesses on the measured workload. Keep that case on the reference shader.
	bool bAllBendsDisabled = true;
	for (int32 G = 1; G < Frame.SolverGroups.Num(); G += 2) bAllBendsDisabled &= Frame.SolverGroups[G].Y <= 0;
	const int32 EarlyStiffnessMode = CVarEarlyStiffness.GetValueOnRenderThread();
	bEarlyStiffness = EarlyStiffnessMode < 0 ? bAllBendsDisabled : EarlyStiffnessMode != 0;
	StretchSweeps = Frame.MaxStretchIterations < 0 ? (!bStrainByColors ? 2 : 1) : FMath::Min(Frame.MaxStretchIterations, 32);
	Common.AdaptiveStretch = Frame.MaxStretchIterations > 0;
	Common.StretchSweep = 0;
	bStrainEnabled &= StretchSweeps > 0;
	Common.StretchActivity = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), StretchSweeps + 1), TEXT("Chiffon.StretchActivity")));
	CoarseLevels = bStrainEnabled && Frame.bCoarseToFineStretch && State.Static->CoarseRanges.IsValid() ?
		Data->StretchLevelsForBudget(StretchSweeps, ParticleCount) : 0;
	bFusedStrain = bStrainEnabled && !bStrainByColors;
	FuseMask = CVarFusePasses.GetValueOnRenderThread() != 0 ? CVarFuseMask.GetValueOnRenderThread() : 0;
	bFuseVerlet = (FuseMask & 1) != 0; bFusePasses = (FuseMask & 2) != 0;
	bFuseGather = bFusePasses && (FuseMask & 4) != 0 && !bColored && ConstraintCount > 0;
	// Fused passes read their neighbors from an untouched copy: the two position buffers swap roles.
	StrainScratch = bFusedStrain || CoarseLevels > 0 || bFusePasses ? GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), ParticleCount), TEXT("Chiffon.StrainScratch")) : nullptr;
	// Triangle contacts directly follow the pins only without cloth contacts (no face refresh or contact solve between them).
	bFuseContacts = MeshSweeps == 1 && bFusePasses && (FuseMask & 8) != 0 && bTriangles && !bClothContacts && !bCompactCollision;
}

void FChiffonSolverRecorder::Pass(int32 Type, uint32 Count, uint32 Start)
{
	const bool bContactPass = Type == ChiffonPass::Hash || Type == ChiffonPass::TriangleContact || Type == ChiffonPass::RefreshFaces;
	if (bCompactCollision && bContactPass)
	{
		const auto& Work = State.CollisionWork;
		const FIntPoint Range = Type == ChiffonPass::Hash ? Work.HashFaces : Type == ChiffonPass::TriangleContact ? Work.Particles : Work.MovingFaces;
		Start = Range.X; Count = Range.Y;
	}
	if (!Count) return;
	++DispatchCount;
	FChiffonSimulationCS::FPermutationDomain Permutation; Permutation.Set<FChiffonSimulationCS::FPass>(Type);
	Permutation.Set<FChiffonSimulationCS::FCompactCollision>(bCompactCollision && bContactPass);
	Permutation.Set<FChiffonSimulationCS::FCandidateCache>(bCandidateCache && (Type == ChiffonPass::Hash || Type == ChiffonPass::TriangleContact ||
		(Type == ChiffonPass::ParticleFinish && (Common.FuseFlags & 4) != 0)));
	Permutation.Set<FChiffonSimulationCS::FFuseContacts>(Type == ChiffonPass::ParticleFinish && (Common.FuseFlags & 4) != 0);
	Permutation.Set<FChiffonSimulationCS::FEarlyStiffness>(bEarlyStiffness && (Type == ChiffonPass::Jacobi || Type == ChiffonPass::Colored));
	if (bRecordCollisionWork && bContactPass)
	{
		++ContactDispatches;
		ContactThreads += uint64(FMath::DivideAndRoundUp(Count, ThreadGroupSize)) * ThreadGroupSize;
	}
	const uint32 Groups=FMath::DivideAndRoundUp(Count,ThreadGroupSize);
	// The narrow phase uses one workgroup per source edge; tile large meshes.
	const uint32 Columns=Type==ChiffonPass::EdgeNarrowPhase ? FMath::Min(Groups,128u) : Groups;
	const FIntVector DispatchSize(Columns,FMath::DivideAndRoundUp(Groups,Columns),1);
	const bool bShapeCorrections = Type == ChiffonPass::ShapeDistance || Type == ChiffonPass::ShapeGather;
#if PLATFORM_WINDOWS
	if (ChiffonQueue::Recording())
	{
		// The queue reads the parameters while recording, so it takes the shared block with this
		// dispatch's fields filled in: no copy and no shader map lookup.
		static_assert(ChiffonPassCount <= 63 && ThreadGroupSize == 64 && MaxEdgeCandidates == 256, "Update BuildQueueShaders.py for changed solver dimensions");
		const int32 Flags = (int32(Permutation.Get<FChiffonSimulationCS::FCompactCollision>()) << 0)
			| (int32(Permutation.Get<FChiffonSimulationCS::FCandidateCache>()) << 1)
			| (int32(Permutation.Get<FChiffonSimulationCS::FEarlyStiffness>()) << 2)
			| (int32(Permutation.Get<FChiffonSimulationCS::FFuseContacts>()) << 3);
		const int32 Key = Type + 64 * Flags;
		Common.RangeStart = Start; Common.RangeCount = Count; Common.DispatchStride = Columns * ThreadGroupSize;
		const FRDGBufferUAVRef SharedCorrections = Common.Corrections;
		if (bShapeCorrections) Common.Corrections = ShapeCorrections;
		const auto& P = Common;
		uint8* Dst = ChiffonQueue::Prepare(Key);
#include "ChiffonQueueConstants.inl"
		switch (Key)
		{
#include "ChiffonQueueBindings.inl"
		default: checkNoEntry(); break;
		}
		ChiffonQueue::Dispatch(DispatchSize);
		Common.Corrections = SharedCorrections;
		State.bSolverOnAsyncPipe = true;
		return;
	}
#endif
	TShaderMapRef<FChiffonSimulationCS> Shader(GetGlobalShaderMap(FeatureLevel), Permutation);
	auto* Parameters = GraphBuilder.AllocParameters<FChiffonSimulationCS::FParameters>(); *Parameters = Common;
	Parameters->RangeStart = Start; Parameters->RangeCount = Count; Parameters->DispatchStride = Columns * ThreadGroupSize;
	if (bShapeCorrections) Parameters->Corrections = ShapeCorrections;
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
}

// Before the first tick: skinned surfaces, skin targets and soft-body setup.
void FChiffonSolverRecorder::StartFrame()
{
	if (bTriangles && BodyVertexCount) Pass(ChiffonPass::BodySkin, BodyVertexCount);
	const bool bSkinReadyBeforeTargets = !SkinStages || bInitFrameSkin || Ticks == 0;
	if (SkinStages && (bInitFrameSkin || Ticks == 0)) SkinStages->CompleteRenderSkin();
	if (bInitFrameSkin) Pass(ChiffonPass::StoreFrameSkin, SurfaceVertexCount);
	if (Common.HasTipVariation) Pass(ChiffonPass::TipVariation, ParticleCount);
	Pass(ChiffonPass::Targets, ParticleCount, bBackstop && bSkinReadyBeforeTargets ? 1u : 0u);
	if (bSoftBody)
	{
		Pass(ChiffonPass::SoftPrepare, NumSoftParticles);
		if (Common.ResetState) ChiffonQueue::Copy(GraphBuilder, PrevSoftOffsetsBuffer, SoftOffsetsBuffer);
		// Zero is "not started": the first substep places the swing at rest on the current pose.
		if (bSoftLump && (bFreshSoftLump || Common.ResetState)) ChiffonQueue::Clear(GraphBuilder, Common.SoftLumpState, 0u, PassFlags);
	}
}

// Carries the particle history over from the previous LOD's mesh.
void FChiffonSolverRecorder::TransferLODHistory()
{
	Common.TransferMap = GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder, TEXT("Chiffon.TransferMap"), sizeof(int32), Transfer->Num(), Transfer->GetData(), Transfer->Num() * sizeof(int32)));
	Common.OldPositions = GraphBuilder.CreateSRV(OldPosition);
	Common.OldPrevious = GraphBuilder.CreateSRV(OldPrevious);
	Common.OldTargets = GraphBuilder.CreateSRV(OldTargets);
	if (OldSoftInterior)
	{
		Common.OldSoftInterior = GraphBuilder.CreateSRV(OldSoftInterior);
		Common.OldSoftPrevious = GraphBuilder.CreateSRV(OldSoftPrevious);
		Common.OldSoftOffsets = GraphBuilder.CreateSRV(OldSoftOffsets);
	}
	else
	{
		TArray<FVector4f> ZeroOffsets;
		ZeroOffsets.Init(FVector4f(0, 0, 0, 0), OldPosition->Desc.NumElements);
		Common.OldSoftInterior = Common.OldPositions;
		Common.OldSoftPrevious = Common.OldPrevious;
		Common.OldSoftOffsets = UploadFrame(ZeroOffsets, TEXT("Chiffon.ZeroSoftOffsets"));
	}
	if (!bSoftBody)
	{
		Common.SoftInterior = Common.Targets;
		Common.SoftPrevious = Common.Targets;
		Common.SoftOffsets = Common.Targets;
	}
	Pass(ChiffonPass::LODTransfer, ParticleCount);
	UE_LOG(LogChiffonSolver, Display, TEXT("LOD history transferred to %s"), *Data->Name);
}

// Cloth contacts of a substep: hash the surfaces, then find each particle's (and edge's) contacts.
void FChiffonSolverRecorder::BuildClothContacts()
{
	if (bGroupBounds)
	{
		ChiffonQueue::Clear(GraphBuilder, Common.GroupBoundsOut, 0u, PassFlags);
		Pass(ChiffonPass::GroupBounds, ParticleCount);
	}
	ChiffonQueue::Clear(GraphBuilder, Common.Heads, MAX_uint32, PassFlags);
	Pass(ChiffonPass::Hash, Data->Faces.Num());
	ChiffonQueue::Clear(GraphBuilder, Common.ContactTimes, 0x3f800000u, PassFlags);
	ChiffonQueue::Clear(GraphBuilder, Common.ContactDegrees, 0u, PassFlags);
	Pass(ChiffonPass::ContactBuild, ParticleCount);
	if (bEdgeManifold)
	{
		if (Common.EdgeCandidateCapacity>0)
		{
			Pass(ChiffonPass::EdgeBounds, Common.EdgeLeafBase);
			for (uint32 Level = Common.EdgeLeafBase / 2; Level > 0; Level /= 2)
				Pass(ChiffonPass::EdgeBoundsRefit, Level, Level);
			ChiffonQueue::Clear(GraphBuilder,Common.EdgePoolCounter,0u, PassFlags);
			Pass(ChiffonPass::EdgeCandidates, Common.NumQueryEdges);
			Pass(ChiffonPass::EdgeNarrowPhase, Common.NumQueryEdges * ThreadGroupSize);
		}
		Pass(ChiffonPass::EdgeContactBuild, Common.NumQueryEdges); // Complete serial path for overflowing candidate lists.
	}
	Pass(ChiffonPass::ContactClamp, ParticleCount);
}

void FChiffonSolverRecorder::SolveClothContacts()
{
	ChiffonQueue::Clear(GraphBuilder, Common.ContactDeltas, 0u, PassFlags);
	Pass(ChiffonPass::ContactSolve, ParticleCount * 12);
	if (bEdgeManifold) Pass(ChiffonPass::EdgeContactSolve, Common.NumQueryEdges * 4);
	Pass(ChiffonPass::ContactApply, ParticleCount);
}

void FChiffonSolverRecorder::ApplyInertia(float FrameFraction)
{
	Common.ComponentDelta = FrameShift * FrameFraction;
	Common.RotationFraction = bTurn ? FrameFraction : 0.f;
	if (!Common.ResetState && (!Common.ComponentDelta.IsZero() || Common.RotationFraction > 0.f))
	{
		Pass(ChiffonPass::InertiaShift, ParticleCount);
		if (bSoftBody) Pass(ChiffonPass::SoftInertiaShift, NumSoftParticles);
		if (bSoftLump) Pass(ChiffonPass::SoftLumpShift, Data->NumGroups);
	}
}

#if WITH_EDITOR
void FChiffonSolverRecorder::PrepareGrab()
{
	bGrab = bEnabled && Data->Particles.IsValidIndex(Frame.PreviewGrabParticle) && !Frame.PreviewGrabTarget.ContainsNaN();
	NeighborCount = Frame.PreviewGrabNeighbors ? Frame.PreviewGrabNeighbors->Num() : 0;
	if (bGrab)
	{
		const TArray<FChiffonPreviewGrabPoint> Empty;
		GrabNeighbors = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("Chiffon.GrabNeighbors"),
			NeighborCount ? *Frame.PreviewGrabNeighbors : Empty));
	}
}

void FChiffonSolverRecorder::ApplyGrab(bool bDisplay, bool bIncludeNeighbors)
{
	auto* Params = GraphBuilder.AllocParameters<FChiffonPreviewGrabCS::FParameters>();
	*Params = Common;
	Params->PreviewGrabParticle = Frame.PreviewGrabParticle;
	Params->PreviewGrabTarget = Frame.PreviewGrabTarget;
	Params->PreviewGrabDisplay = bDisplay;
	Params->PreviewGrabNeighbors = GrabNeighbors;
	Params->PreviewGrabNeighborCount = bIncludeNeighbors ? NeighborCount : 0;
	TShaderMapRef<FChiffonPreviewGrabCS> GrabShader(GetGlobalShaderMap(FeatureLevel));
	FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("Chiffon.PreviewGrab"), PassFlags, GrabShader, Params,
		FComputeShaderUtils::GetGroupCount(1 + Params->PreviewGrabNeighborCount, ThreadGroupSize));
}
#endif

// Where each tick ends between the previous frame's pose (0) and this frame's pose (1). Using this
// frame's pose for every tick would advance the skin unevenly whenever the frame rate is not 60.
void FChiffonSolverRecorder::RunTick(uint32 Tick)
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
	for (int32 Sub = 0; Sub < MaxSubsteps; ++Sub) RunSubstep(Tick, Sub);
}

// Right after a requested reset: extra ticks at this frame's pose, so the first displayed frame already
// hangs settled instead of starting at the skin and falling. The pose, capsules and body surface stay
// at the end of the frame (fractions 1), the component does not move, and no tick index is 0 (the
// render skin stages and the first-tick velocity scale belong to the frame's regular ticks).
void FChiffonSolverRecorder::RunWarmup()
{
	if (WarmupTicks <= 0) return;
	const uint32 ResetState = Common.ResetState;
	Common.ResetState = 0;
	Common.TickStartFrac = Common.TickEndFrac = 1.0f;
	Common.ComponentDelta = FVector3f::ZeroVector;
	Common.RotationFraction = 0.f;
	for (int32 Warm = 0; Warm < WarmupTicks; ++Warm)
	{
		const uint32 Tick = Ticks + 1 + uint32(Warm);
		Common.TickIndex = Tick;
		if (Warm + 1 == WarmupTicks)
		{
			// Like the last regular tick: the interpolation origin of later frames without a tick.
			Common.Substep = 0;
			Pass(ChiffonPass::SnapshotOffsets, ParticleCount);
		}
		for (int32 Sub = 0; Sub < MaxSubsteps; ++Sub) RunSubstep(Tick, Sub);
	}
	// The rest of the frame is still the reset frame: targets latch at this pose and the output takes the solved offset whole.
	Common.ResetState = ResetState;
}

void FChiffonSolverRecorder::RunSubstep(uint32 Tick, int32 Sub)
{
	Common.Substep = Sub;
#if WITH_EDITOR
	if (SkinStages && SkinStages->BeforeVerlet && Tick == 0 && Sub == 0) SkinStages->BeforeVerlet();
#endif
	// The swing moves first: this substep's skin targets (Anchor) include its offset.
	if (bSoftLump) Pass(ChiffonPass::SoftLump, Data->NumGroups * ThreadGroupSize);
	if (bFuseVerlet) Pass(ChiffonPass::VerletReset, FMath::Max(ParticleCount, ConstraintCount));
	else Pass(ChiffonPass::Verlet, ParticleCount);
	if (SkinStages && Tick == 0 && Sub == 0)
	{
		SkinStages->CompleteRenderSkin();
		if (bBackstop && !bInitFrameSkin) Pass(ChiffonPass::SkinNormals, ParticleCount);
	}
	if (!bFuseVerlet) Pass(ChiffonPass::ResetLambda, ConstraintCount);
	if (bSoftBody) Pass(ChiffonPass::SoftIntegrate, NumSoftParticles);
#if WITH_EDITOR
	if (bGrab) ApplyGrab(false, true);
#endif
	// Rebuild the triangle hash every tick: skinned surfaces are interpolated to the tick's time.
	if (bTriangles && !bStableContacts && (bMovingSurfaces || Sub == 0))
	{
		ChiffonQueue::Clear(GraphBuilder, Common.Heads, MAX_uint32, PassFlags);
		Pass(ChiffonPass::Hash, Data->Faces.Num());
	}
	for (int32 Iteration = FirstRound; Iteration < NumIterations; ++Iteration) RunIteration(Iteration, Sub);
	if (bSoftBody) RunSoftVolume(Sub);
}

void FChiffonSolverRecorder::RunIteration(int32 Iteration, int32 Sub)
{
	const int32 SpringIndex = FChiffonFrame::SpringIterationIndex(Iteration, NumIterations);
	Common.SpringIteration = SpringIndex;
	const bool bPoseEnabled = SpringIndex < PoseIterations;
	if (SpringIndex < ShapeIterations)
	{
		if (bShapeByColors)
		{
			for (int32 Color = 0; Color < Data->NumDistanceColors; ++Color)
				Pass(ChiffonPass::ShapeColored, Data->ColorRanges[Color].Y, Data->ColorRanges[Color].X);
		}
		else { Pass(ChiffonPass::ShapeDistance, DistanceCount); Pass(ChiffonPass::ShapeGather, ParticleCount); }
	}
	// Rounds before zero only pull toward the shape springs.
	if (Iteration < 0)
	{
		if (bPoseEnabled) Pass(ChiffonPass::ShapePose, ParticleCount);
		return;
	}
	Common.ContactIteration = Iteration;
	if (bSoftBody && !bSoftColored)
	{
		Pass(ChiffonPass::SoftJacobi, Data->SoftTets.Num());
		Pass(ChiffonPass::SoftGather, NumSoftParticles * 2);
	}
	else if (bSoftBody)
	{
		for (int32 Color = 0; Color + 1 < Data->SoftPrismColorOffsets.Num(); ++Color)
		{
			const int32 Start = Data->SoftPrismColorOffsets[Color];
			Pass(ChiffonPass::SoftElastic, Data->SoftPrismColorOffsets[Color + 1] - Start, Start);
		}
	}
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
	RunMeshContacts(Iteration);
	if (bStrainEnabled) RunStrainLimit();
	if (Frame.CapsulePushOutIterations > 0 && bCollisionEnabled && !Frame.Capsules.IsEmpty())
		Pass(ChiffonPass::CapsulePushOut, ParticleCount);
#if WITH_EDITOR
	if (bGrab) ApplyGrab(false);
#endif
}

// Contacts inside the iteration loop: the next constraint solve spreads each push to the
// neighbors instead of leaving single vertices pulled away from their edges.
void FChiffonSolverRecorder::RunMeshContacts(int32 Iteration)
{
	for (int32 ContactSweep = 0; bTriangles && ContactSweep < MeshSweeps; ++ContactSweep)
	{
		if (bStableContacts)
		{
			if (Iteration == 0 && ContactSweep == 0) BuildClothContacts();
			SolveClothContacts();
		}
		if ((!bStableContacts || bSkinnedContacts) && !bFuseContacts) Pass(ChiffonPass::TriangleContact, ParticleCount);
		// Edges against edges once per substep, by distance colors: each dispatch moves both ends of its edges.
		if (bClothEdges && !bEdgeManifold && Iteration + 1 == NumIterations)
		{
			Pass(ChiffonPass::RefreshFaces, Data->Faces.Num());
			Pass(ChiffonPass::EdgeJacobi, ConstraintCount); Pass(ChiffonPass::Gather, ParticleCount); Pass(ChiffonPass::PinAndCapsule, ParticleCount);
		}
	}
}

// Slots are written by one sweep and consumed only by the next dispatch. No CPU readback.
void FChiffonSolverRecorder::RunStrainLimit()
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
		else for (int32 Color = 0; Color < Data->NumDistanceColors; ++Color)
			Pass(ChiffonPass::StrainLimit, Data->ColorRanges[Color].Y, Data->ColorRanges[Color].X);
	}
}

void FChiffonSolverRecorder::ApplyCoarseStretchLevel(int32 Level)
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
}

// Limit volume locally so a slender tetrahedron only pulls back its own particles.
// The first apply also enforces the interior pin when local volume correction is off.
void FChiffonSolverRecorder::RunSoftVolume(int32 Sub)
{
	const int32 LocalIterations = LocalVolumeIterationsBySubstep[Sub];
	const int32 Sweeps = LocalIterations == 0 ? 1 : LocalIterations;
	for (int32 Sweep = 0; Sweep < Sweeps; ++Sweep)
	{
		Common.LocalVolumeIteration = Sweep;
		ChiffonQueue::Clear(GraphBuilder, Common.SoftSafeFraction, 0x3f800000u, PassFlags);
		if (LocalIterations > 0) Pass(ChiffonPass::SoftVolumeBounds, Data->SoftTets.Num());
		Pass(ChiffonPass::SoftVolumeLimit, NumSoftParticles);
	}
	if (bHasSoftViscosity)
	{
		Pass(ChiffonPass::SoftViscosity, NumSoftParticles);
		Pass(ChiffonPass::SoftViscosityApply, NumSoftParticles);
	}
}

void FChiffonSolverRecorder::LogFrame() const
{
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
		UE_LOG(LogChiffonSolver, Display, TEXT("Collision work %s compact=%d triangles=%d cloth=%d edges=%d ticks=%u substeps=%d dispatches=%u threads=%llu hashFaces=%d/%d movingFaces=%d/%d particles=%d/%u rebuilds=%u"),
			*Data->Name, bCompactCollision, bTriangles, bClothContacts, bClothEdges, Ticks, MaxSubsteps, ContactDispatches, ContactThreads,
			bCompactCollision ? Work.HashFaces.Y : Data->Faces.Num(), Data->Faces.Num(),
			bCompactCollision ? Work.MovingFaces.Y : Data->Faces.Num(), Data->Faces.Num(),
			bCompactCollision ? Work.Particles.Y : int32(ParticleCount), ParticleCount, Work.Rebuilds);
	}
}

// After the last tick: latch the skin targets, then write the render vertices and their tangents.
void FChiffonSolverRecorder::FinishFrame(FRDGBufferRef SkinPositions, FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents)
{
	if (Position != PersistentPosition)
	{
		ChiffonQueue::Copy(GraphBuilder, PersistentPosition, Position);
		Swap(Position, StrainScratch);
		Common.Positions = GraphBuilder.CreateUAV(Position);
	}
	LogFrame();
	// Skin targets are only latched when a tick ran, so frames without a tick keep interpolating from the last tick.
	// The rest of the move (after the latest tick) so the rendered cloth is in this frame's component space.
	ApplyInertia(Ticks > 0 ? 1.0f - Plan.PoseFraction(Ticks) : 1.0f);
	if (Ticks > 0 || Common.ResetState)
	{
		Common.TickEndFrac = (Common.ResetState || Ticks == 0) ? 1.0f : Plan.PoseFraction(Ticks);
		Pass(ChiffonPass::StoreTargets, ParticleCount);
	}
#if WITH_EDITOR
	if (bGrab) ApplyGrab(true);
#endif
	Pass(ChiffonPass::StoreFrameTargets, ParticleCount);
	if (bSoftBody) ChiffonQueue::Copy(GraphBuilder, PrevSoftOffsetsBuffer, SoftOffsetsBuffer);
	if (bTriangles) Pass(ChiffonPass::StoreFrameSkin, SurfaceVertexCount);
	Pass(ChiffonPass::Output, Data->RenderToParticle.Num());
	if (OutputTangents && NeedsClothTangents(State, Frame))
	{
		// The tangent pass reads neighbor source normals while writing its own: gather from an untouched copy.
		FRDGBufferRef SourceTangents = GraphBuilder.CreateBuffer(OutputTangents->Desc, TEXT("Chiffon.SourceTangents"));
		AddCopyBufferPass(GraphBuilder, SourceTangents, OutputTangents);
		Common.SourceTangents = GraphBuilder.CreateSRV(SourceTangents, PF_R16G16B16A16_SNORM);
		Common.SkinPositions = Common.DisplaySkin;
		Pass(ChiffonPass::Tangents, Data->RenderToParticle.Num());
	}
#if !UE_BUILD_SHIPPING
	if (OutputTangents) ChiffonDiagnostics::EnqueueReadback(GraphBuilder, State, Data, Frame, Totals, SkinPositions, Position, Targets, OutputPositions, OutputTangents);
	ChiffonDiagnostics::TrackVertices(GraphBuilder, State, *Data, Frame, OutputPositions);
#endif
}

bool FChiffonSolverRecorder::Record(FRDGBufferRef SkinPositions, FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents, FRDGBufferRef BoneRows,
	float DeltaSeconds, bool bReset, FRDGBufferRef* OutContactCounters, FRDGBufferRef DisplaySkin)
{
	check(IsInRenderingThread());
	RDG_EVENT_SCOPE(GraphBuilder, "Chiffon.Solver");
	FName QueueReason;
	PassFlags = Frame.PassFlags == ERDGPassFlags::None ?
		ResolveChiffonQueue(GraphBuilder, Frame.AsyncCompute, false, QueueReason) : Frame.PassFlags;
	// Before anything is allocated: a rejected frame must not leave a history that was never written.
	if (!Data || Data->Particles.IsEmpty() || Frame.MotionGroups.Num() != Data->NumGroups) return false;
	ParticleCount = Data->Particles.Num();
	DistanceCount = Data->NumDistanceConstraints();
	// Bend constraints follow the distance constraints in cook order, so dropping them truncates the list and its colors.
	ConstraintCount = Frame.bBendConstraints ? Data->Constraints.Num() : DistanceCount;
	NumConstraintColors = Frame.bBendConstraints ? Data->ColorRanges.Num() : Data->NumDistanceColors;
#if !UE_BUILD_SHIPPING
	ChiffonDiagnostics::ConsumeReadback(State, { CVarClothContacts.GetValueOnRenderThread(), CVarCollision.GetValueOnRenderThread(),
		CVarIterations.GetValueOnRenderThread(), CVarSolverMode.GetValueOnRenderThread(), CVarTethers.GetValueOnRenderThread() });
#endif
	PrepareHistory(bReset);
	AdvanceClock(DeltaSeconds);
	// The shader-parameter macro supplies an empty constructor. Inactive features
	// still contribute neutral scalar values, e.g. the contact hash padding.
	FMemory::Memzero(&Common, sizeof(Common));
	BindSoftBody(BoneRows);
	BindFrame(SkinPositions, OutputPositions, OutputTangents, DisplaySkin, bReset);
	// Every pass that reads a skin target sees the swing state; without a swing it reads nothing from it (HasSoftLump 0).
	if (!bSoftLump) Common.SoftLumpState = Common.Targets;
	if (OutContactCounters) { *OutContactCounters = Totals; Common.CountContacts = 1; }
	ChiffonQueue::Clear(GraphBuilder,Common.ContactTotals,0u, PassFlags);
	ChooseCollision();
	if (bTriangles) BindCollision(BoneRows, bReset);
	WorkStatsRequest = CVarCollisionWorkStats.GetValueOnRenderThread();
	bRecordCollisionWork = WorkStatsRequest > 0 && WorkStatsRequest != State.CollisionWorkStatsRequest && Ticks > 0;
#if !UE_BUILD_SHIPPING
	ChiffonDiagnostics::ConsumeEdgeProfile(State);
	bProfileEdges = bEdgeManifold && Ticks > 0 && WarmupTicks == 0 &&
		ChiffonDiagnostics::BeginEdgeProfile(State, Ticks, Ticks * MaxSubsteps, NumIterations * MeshSweeps, Common.EdgeLeafBase);
#endif
	ChooseSolver();
	StartFrame();
	if (OldPosition && bEnabled) TransferLODHistory();
	// Mode 2 looks one more thickness around each triangle, to catch a particle that passed farther through it.
	const float ClothReach = bClothContacts && CVarClothContacts.GetValueOnRenderThread() >= 2 ? Common.MaxThickness : 0.0f;
	Common.HashPad = Common.MaxThickness + ClothReach;
#if WITH_EDITOR
	PrepareGrab();
#endif
	for (uint32 Tick = 0; Tick < Ticks; ++Tick) RunTick(Tick);
	RunWarmup();
	FinishFrame(SkinPositions, OutputPositions, OutputTangents);
	// A requested reset also restarts the motion vectors, like a teleport.
	return bTeleport || bRequestedReset;
}
}

bool AddChiffonSimulationPasses(FRDGBuilder& GraphBuilder, ERHIFeatureLevel::Type FeatureLevel,
	FChiffonSimulationState& State, TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe> Data,
	FRDGBufferRef SkinPositions, FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents, FRDGBufferRef BoneRows,
	float DeltaSeconds, bool bReset, const FChiffonFrame& Frame, FRDGBufferRef* OutContactCounters, FChiffonSkinStages* SkinStages, FRDGBufferRef DisplaySkin)
{
	FChiffonSolverRecorder Recorder(GraphBuilder, FeatureLevel, State, MoveTemp(Data), Frame, SkinStages);
	return Recorder.Record(SkinPositions, OutputPositions, OutputTangents, BoneRows, DeltaSeconds, bReset, OutContactCounters, DisplaySkin);
}
