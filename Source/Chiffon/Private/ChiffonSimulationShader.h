#pragma once

#include "ChiffonSimulationPasses.h"
#include "ChiffonShaderPlatform.h"
#include "GlobalShader.h"
#include "ShaderParameterStruct.h"

class FChiffonSimulationCS : public FGlobalShader
{
public:
	static constexpr uint32 ThreadGroupSize = 64;
	static constexpr uint32 MaxEdgeCandidates = 256;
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
		SHADER_PARAMETER(uint32, SplitStretch)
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
		SHADER_PARAMETER(uint32, SoftColorEnd)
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
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, SoftInterior)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, SoftPrevious)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, SoftOffsets)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<FVector2f>, SoftLambdas)
		SHADER_PARAMETER(uint32, HasSoftLump)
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
		SHADER_PARAMETER(float, CandidateMargin)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, CandidateQueries)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, ContactTotals)
		SHADER_PARAMETER(uint32, HashMask)
		SHADER_PARAMETER(float, MaxThickness)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, HashPadding)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, CollisionRules)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, Faces)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, ParticleFaces)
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
		SHADER_PARAMETER(uint32, HasTipVariation)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float>, OutTipStrength)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, TipStrength)
		SHADER_PARAMETER(float, FrameStep)
		SHADER_PARAMETER(FVector4f, WindTravel)
		SHADER_PARAMETER(float, WindStartPhase)
		SHADER_PARAMETER(float, FirstVelocityScale)
		SHADER_PARAMETER(FVector3f, ComponentDelta)
		SHADER_PARAMETER(float, RotationFraction)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, NormalSigns)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, Capsules)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, PreviousCapsules)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, FrameSkin)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, Meta)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int>, Mapping)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FChiffonGpuGroup>, GroupData)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FConstraint>, Constraints)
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
			(!Permutation.Get<FCompactCollision>() || Pass == ChiffonPass::Hash || Pass == ChiffonPass::TriangleContact || Pass == ChiffonPass::SkinContact || Pass == ChiffonPass::RefreshFaces) &&
			(!Permutation.Get<FCandidateCache>() || Pass == ChiffonPass::TriangleContact || Pass == ChiffonPass::SkinContact || (Pass == ChiffonPass::ParticleFinish && Permutation.Get<FFuseContacts>())) &&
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
