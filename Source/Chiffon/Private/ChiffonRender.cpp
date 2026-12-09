#include "ChiffonRender.h"
#include "ChiffonQueue.h"
#include "ChiffonShaderPlatform.h"
#include "Rendering/SkinWeightVertexBuffer.h"
#include "ChiffonCpuSolver.h"
#if WITH_EDITOR
#include "ChiffonFrameProbe.h"
#include "ChiffonPreviewTiming.h"
#endif
#include "ProfilingDebugging/RealtimeGPUProfiler.h"
DECLARE_GPU_STAT_NAMED(Chiffon, TEXT("Chiffon"));

#include "ComputeSystemInterface.h"
#include "ComputeWorkerInterface.h"
#include "GlobalShader.h"
#include "Misc/ScopeLock.h"
#include "HAL/IConsoleManager.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "SceneInterface.h"
#include "ShaderCompilerCore.h"
#include "ShaderParameterStruct.h"
#include "SkeletalMeshDeformerHelpers.h"
#include "SkeletalRenderPublic.h"
#include "SkeletalMeshUpdater.h"

DEFINE_LOG_CATEGORY_STATIC(LogChiffon, Log, All);
#if WITH_EDITOR
static TAutoConsoleVariable<int32> CVarPreviewTiming(TEXT("chiffon.PreviewTiming"), 1,
	TEXT("Measure preview Chiffon GPU cost. 0 disables the editor monitor for overhead comparisons."), ECVF_RenderThreadSafe);
#endif

class FChiffonSkinningCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FChiffonSkinningCS);
	SHADER_USE_PARAMETER_STRUCT(FChiffonSkinningCS, FGlobalShader);

	class FUnlimited : SHADER_PERMUTATION_BOOL("GPUSKIN_UNLIMITED_BONE_INFLUENCE");
	class FIndex16 : SHADER_PERMUTATION_BOOL("GPUSKIN_BONE_INDEX_UINT16");
	class FWeight16 : SHADER_PERMUTATION_BOOL("GPUSKIN_BONE_WEIGHTS_UINT16");
	class FSeparateSkin : SHADER_PERMUTATION_BOOL("CHIFFON_SEPARATE_PHYSICS_SKIN");
	/** Also skins last frame's pose, which only chiffon.ValidateReadback reads. The engine keeps the previous render positions itself. */
	class FPreviousSkin : SHADER_PERMUTATION_BOOL("CHIFFON_PREVIOUS_SKIN");
	using FPermutationDomain = TShaderPermutationDomain<FUnlimited, FIndex16, FWeight16, FSeparateSkin, FPreviousSkin>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, BaseVertex)
		SHADER_PARAMETER(uint32, NumVertices)
		SHADER_PARAMETER(uint32, NumBoneInfluences)
		SHADER_PARAMETER(uint32, InputWeightStride)
		SHADER_PARAMETER(uint32, InputWeightIndexSize)
		SHADER_PARAMETER(uint32, HasMorph)
		SHADER_PARAMETER(uint32, HasPreviousMorph)
		SHADER_PARAMETER(uint32, ResetHistory)
		SHADER_PARAMETER_SRV(Buffer<float4>, BoneMatrices)
		SHADER_PARAMETER_SRV(Buffer<float4>, PreviousBoneMatrices)
		SHADER_PARAMETER_SRV(Buffer<uint>, InputWeightStream)
		SHADER_PARAMETER_SRV(Buffer<uint>, InputWeightLookupStream)
		SHADER_PARAMETER_SRV(Buffer<float>, PositionInput)
		SHADER_PARAMETER_SRV(Buffer<float4>, TangentInput)
		SHADER_PARAMETER_SRV(Buffer<float>, MorphInput)
		SHADER_PARAMETER_SRV(Buffer<float>, PreviousMorphInput)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float>, OutputPositions)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float4>, OutputTangents)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, ParticlePositions)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, UnmorphedSkin)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, PreviousParticlePositions)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
#if UE_BUILD_SHIPPING
		if (FPermutationDomain(Parameters.PermutationId).Get<FPreviousSkin>()) return false;
#endif
		return SupportsChiffonShaders(Parameters.Platform);
	}
};

IMPLEMENT_GLOBAL_SHADER(FChiffonSkinningCS, "/Plugin/Chiffon/Private/ChiffonSkinning.usf", "MainCS", SF_Compute);

class FChiffonEarlySkinCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FChiffonEarlySkinCS);
	SHADER_USE_PARAMETER_STRUCT(FChiffonEarlySkinCS, FGlobalShader);
	using FPermutationDomain = TShaderPermutationDomain<FChiffonSkinningCS::FUnlimited, FChiffonSkinningCS::FIndex16, FChiffonSkinningCS::FWeight16>;
	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, BaseVertex)
		SHADER_PARAMETER(uint32, NumVertices)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint2>, EarlyVertices)
		SHADER_PARAMETER(uint32, NumBoneInfluences)
		SHADER_PARAMETER(uint32, InputWeightStride)
		SHADER_PARAMETER(uint32, InputWeightIndexSize)
		SHADER_PARAMETER_SRV(Buffer<uint>, InputWeightStream)
		SHADER_PARAMETER_SRV(Buffer<uint>, InputWeightLookupStream)
		SHADER_PARAMETER_SRV(Buffer<float>, PositionInput)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, GatherBoneMap)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, FinalizedBones)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, ParticlePositions)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float>, OutputPositions)
	END_SHADER_PARAMETER_STRUCT()
	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P) { return SupportsChiffonShaders(P.Platform); }
};
IMPLEMENT_GLOBAL_SHADER(FChiffonEarlySkinCS, "/Plugin/Chiffon/Private/ChiffonSkinning.usf", "EarlySkinCS", SF_Compute);

class FChiffonPublishCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FChiffonPublishCS);
	SHADER_USE_PARAMETER_STRUCT(FChiffonPublishCS, FGlobalShader);
	class FCPU : SHADER_PERMUTATION_BOOL("CHIFFON_CPU_OUTPUT");
	using FPermutationDomain = TShaderPermutationDomain<FCPU>;
	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, NumVertices)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, EarlySkin)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<float>, SolvedPositions)
		SHADER_PARAMETER(uint32, HasCpuBinding)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, CpuOffsets)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int>, CpuMapping)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, CpuBinding)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, CpuWeights)
		SHADER_PARAMETER(uint32, HasCpuBindingOffsets)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, CpuBindingOffsets)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, CpuTargets)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float>, OutputPositions)
	END_SHADER_PARAMETER_STRUCT()
	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P) { return SupportsChiffonShaders(P.Platform); }
};
IMPLEMENT_GLOBAL_SHADER(FChiffonPublishCS, "/Plugin/Chiffon/Private/ChiffonSkinning.usf", "PublishCS", SF_Compute);

class FChiffonFollowCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FChiffonFollowCS);
	SHADER_USE_PARAMETER_STRUCT(FChiffonFollowCS, FGlobalShader);
public:
	static constexpr int32 Threads = 64;
	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, NumFollowers)
		SHADER_PARAMETER(uint32, DispatchStride)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FFollowBinding>, Followers)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, Skin)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float>, OutputPositions)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float4>, OutputTangents)
	END_SHADER_PARAMETER_STRUCT()
	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P) { return SupportsChiffonShaders(P.Platform); }
	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& P, FShaderCompilerEnvironment& Environment)
	{
		FGlobalShader::ModifyCompilationEnvironment(P, Environment);
		Environment.SetDefine(TEXT("CHIFFON_FOLLOW_THREADS"), Threads);
	}
};
IMPLEMENT_GLOBAL_SHADER(FChiffonFollowCS, "/Plugin/Chiffon/Private/ChiffonFollow.usf", "MainCS", SF_Compute);

void AddChiffonFollowPass(FRDGBuilder& Graph, ERHIFeatureLevel::Type Level, ERDGPassFlags Flags, int32 Count,
	FRDGBufferRef Bindings, FRDGBufferRef Skin, FRDGBufferRef Positions, FRDGBufferRef Tangents)
{
	auto* P = Graph.AllocParameters<FChiffonFollowCS::FParameters>();
	const FIntVector Groups = FComputeShaderUtils::GetGroupCountWrapped(Count, FChiffonFollowCS::Threads);
	P->NumFollowers = Count;
	P->DispatchStride = Groups.X * FChiffonFollowCS::Threads;
	P->Followers = Graph.CreateSRV(Bindings);
	P->Skin = Graph.CreateSRV(Skin);
	P->OutputPositions = Graph.CreateUAV(Positions, PF_R32_FLOAT);
	P->OutputTangents = Graph.CreateUAV(Tangents, PF_R16G16B16A16_SNORM);
	TShaderMapRef<FChiffonFollowCS> Shader(GetGlobalShaderMap(Level));
	FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("Chiffon.Follow"), Flags, Shader, P, Groups);
}

struct FChiffonEarlySkin
{
	uint32 ParticleCount = 0;
	TRefCountPtr<FRDGPooledBuffer> Vertices;
	FSkinWeightVertexBufferInfo Weights;
	FShaderResourceViewRHIRef Positions;
	TRefCountPtr<FRDGPooledBuffer> Map, Skin, Solved;
	uint32 MaxBone = 0;
	ERHIFeatureLevel::Type FeatureLevel = ERHIFeatureLevel::SM6;
	TRefCountPtr<FRDGPooledBuffer> Rest, Ranges, Influences;
	TSharedPtr<FChiffonQueueSlot> Output;
	FName QueueReason;
#if WITH_EDITOR
	TSharedPtr<FChiffonGpuTime> PreviewTime;
#endif
	FChiffonFrame Pose;
#if !UE_BUILD_SHIPPING || WITH_EDITOR
	FRenderQueryRHIRef Begin, End;
#endif
	bool bTeleport = false;
};

class FChiffonGatherBonesCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FChiffonGatherBonesCS);
	SHADER_USE_PARAMETER_STRUCT(FChiffonGatherBonesCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, NumGatherBones)
		SHADER_PARAMETER(uint32, NumRefBones)
		SHADER_PARAMETER_SRV(Buffer<float4>, BoneMatrices)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, GatherBoneMap)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, GatheredBoneRows)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return SupportsChiffonShaders(Parameters.Platform);
	}
	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& Environment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, Environment);
		Environment.SetDefine(TEXT("GPUSKIN_UNLIMITED_BONE_INFLUENCE"), 0);
		Environment.SetDefine(TEXT("GPUSKIN_BONE_INDEX_UINT16"), 0);
		Environment.SetDefine(TEXT("GPUSKIN_BONE_WEIGHTS_UINT16"), 0);
	}
};

IMPLEMENT_GLOBAL_SHADER(FChiffonGatherBonesCS, "/Plugin/Chiffon/Private/ChiffonSkinning.usf", "GatherBonesCS", SF_Compute);

namespace
{
constexpr uint32 ThreadGroupSize = 64;
#if !UE_BUILD_SHIPPING
TAutoConsoleVariable<int32> CVarProfileGPU(TEXT("chiffon.ProfileGPU"), 0, TEXT("Increment to measure 120 frames of full Chiffon skinning, solver and output; logs GPU median/p95 without waiting."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarValidateReadback(TEXT("chiffon.ValidateReadback"), 0,
	TEXT("Increment to read back M1 current/previous particle positions once per instance."), ECVF_RenderThreadSafe);
#endif

struct FChiffonWork
{
	FPrimitiveComponentId ComponentId;
	float DeltaSeconds;
	FChiffonFrame Frame;
	TSharedPtr<FChiffonRenderState, ESPMode::ThreadSafe> State;
	/** Engine-provided render-thread delegate restoring default skinning when this work cannot write outputs. */
	FSimpleDelegate Fallback;
};

/** Overwrites rows of skinned bones with the render bone buffers, matching OptimusDeformerInstance-style direct reads. */
void AddGatherBonePasses(FRDGBuilder& GraphBuilder, ERHIFeatureLevel::Type FeatureLevel, const FSkeletalMeshLODRenderData& LOD,
	const TArray<FRHIShaderResourceView*>& Bones, FRDGBufferRef BoneRows, uint32 NumRefBones, ERDGPassFlags PassFlags)
{
	TShaderMapRef<FChiffonGatherBonesCS> Shader(GetGlobalShaderMap(FeatureLevel));
	const bool bUnified = LOD.HasUnifiedBoneMap();
	for (int32 SectionIndex = 0; SectionIndex < LOD.RenderSections.Num(); ++SectionIndex)
	{
		const FSkelMeshRenderSection& Section = LOD.RenderSections[SectionIndex];
		if (!Bones[SectionIndex] || !Section.NumVertices || Section.bDisabled)
		{
			continue;
		}
		const TConstArrayView<FBoneIndexType> BoneMap = bUnified ? LOD.GetUnifiedBoneMap() : TConstArrayView<FBoneIndexType>(Section.BoneMap);
		if (BoneMap.IsEmpty())
		{
			continue;
		}
		TArray<uint32> Map;
		Map.Reserve(BoneMap.Num());
		for (FBoneIndexType Bone : BoneMap)
		{
			Map.Add(Bone);
		}
		auto* Parameters = GraphBuilder.AllocParameters<FChiffonGatherBonesCS::FParameters>();
		Parameters->NumGatherBones = Map.Num();
		Parameters->NumRefBones = NumRefBones;
		Parameters->BoneMatrices = Bones[SectionIndex];
		Parameters->GatherBoneMap = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("Chiffon.GatherBoneMap"),
			sizeof(uint32), Map.Num(), Map.GetData(), Map.Num() * sizeof(uint32)));
		Parameters->GatheredBoneRows = GraphBuilder.CreateUAV(BoneRows);
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("Chiffon.GatherBones %d", SectionIndex), PassFlags,
			Shader, Parameters, FIntVector(FMath::DivideAndRoundUp(uint32(Map.Num()), ThreadGroupSize), 1, 1));
		if (bUnified)
		{
			// Every section reads the same unified transform buffer.
			break;
		}
	}
}

// Retain the actual active weight profile and reference streams after UE has finished updating them.
TSharedPtr<FChiffonEarlySkin> CacheEarlySkin(FRDGBuilder& Graph, const FSkeletalMeshLODRenderData& LOD,
	const FSkinWeightVertexBufferInfo& Weights, FRHIShaderResourceView* Positions, ERHIFeatureLevel::Type FeatureLevel,
	const FChiffonSimulationData& Data)
{
	auto Source = MakeShared<FChiffonEarlySkin>();
	Source->FeatureLevel = FeatureLevel;
	Source->Weights = Weights;
	Source->Positions = Positions;
	const uint32 Count = LOD.GetNumVertices();
	if (Data.RenderToParticle.Num() != int32(Count) || Data.Particles.IsEmpty()) return nullptr;
	TBitArray<> Representatives(false, Count);
	for (const auto& Particle : Data.Particles)
	{
		if (Particle.X >= Count || Representatives[Particle.X]) return nullptr;
		Representatives[Particle.X] = true;
	}
	// Remeshed particles take their skin target from three render vertices: those are skinned early too.
	uint32 EarlyCount = Data.Particles.Num();
	for (const auto& Vertices : Data.ParticleSkinVertices) for (int32 K = 0; K < 3; ++K)
	{
		if (Vertices[K] >= Count) return nullptr;
		if (!Representatives[Vertices[K]]) { Representatives[Vertices[K]] = true; ++EarlyCount; }
	}
	Source->ParticleCount = EarlyCount;
	TArray<FUintVector2> Indices;
	Indices.SetNumUninitialized(Count);
	uint32 ParticleIndex = 0, OtherIndex = Source->ParticleCount;
	TArray<uint32> Bones;
	uint32 End = 0;
	for (const auto& Section : LOD.RenderSections)
	{
		if (!Section.NumVertices) continue;
		const auto Map = LOD.HasUnifiedBoneMap() ? LOD.GetUnifiedBoneMap() : TConstArrayView<FBoneIndexType>(Section.BoneMap);
		if (Section.bDisabled || Map.IsEmpty() || Section.BaseVertexIndex != End) return nullptr;
		if (Section.NumVertices > Count - End) return nullptr;
		for (uint32 V = End; V < End + Section.NumVertices; ++V)
			Indices[Representatives[V] ? ParticleIndex++ : OtherIndex++] = FUintVector2(V, Bones.Num());
		for (const auto Bone : Map)
		{
			Source->MaxBone = FMath::Max(Source->MaxBone, uint32(Bone));
			Bones.Add(Bone);
		}
		End += Section.NumVertices;
	}
	if (!End || End != LOD.GetNumVertices()) return nullptr;
#if PLATFORM_WINDOWS
	const auto& DefaultWeights = LOD.SkinWeightVertexBuffer;
	if (Weights.InputWeightStreamSRV == DefaultWeights.GetDataVertexBuffer()->GetSRV() &&
		(Weights.BoneInfluenceType != UnlimitedBoneInfluence || Weights.InputWeightLookupStreamSRV == DefaultWeights.GetLookupVertexBuffer()->GetSRV()))
	{
		const auto Skin = ReadChiffonSkinData(LOD, DefaultWeights, Data);
		if (Skin && Skin->Positions.Num() == int32(Count) && Skin->Ranges.Num() == int32(Count) && !Skin->Influences.IsEmpty())
		{
			auto Upload = [&Graph](const TCHAR* Name, const auto& Array)
			{
				const uint32 Stride = sizeof(Array[0]);
				return Graph.ConvertToExternalBuffer(CreateStructuredBuffer(Graph, Name, Stride, Array.Num(), Array.GetData(), uint64(Array.Num()) * Stride));
			};
			Source->Rest = Upload(TEXT("Chiffon.EarlyRest"), Skin->Positions);
			Source->Ranges = Upload(TEXT("Chiffon.EarlyRanges"), Skin->Ranges);
			Source->Influences = Upload(TEXT("Chiffon.EarlyInfluences"), Skin->Influences);
		}
	}
#endif
	Source->Vertices = Graph.ConvertToExternalBuffer(CreateStructuredBuffer(Graph, TEXT("Chiffon.EarlyVertices"),
		sizeof(FUintVector2), Count, Indices.GetData(), Count * sizeof(FUintVector2)));
	Source->Map = Graph.ConvertToExternalBuffer(CreateStructuredBuffer(Graph, TEXT("Chiffon.EarlyBoneMap"),
		sizeof(uint32), Bones.Num(), Bones.GetData(), Bones.Num() * sizeof(uint32)));
	return Source;
}

}

bool ChiffonSameSolverInputs(const FChiffonFrame& A, const FChiffonFrame& B)
{
#if WITH_EDITOR
	if (A.PreviewGrabParticle != B.PreviewGrabParticle || A.PreviewGrabTarget != B.PreviewGrabTarget ||
		A.PreviewGrabNeighbors != B.PreviewGrabNeighbors) return false;
#endif
	return A.bUseMorphTargets == B.bUseMorphTargets && A.CpuMorphs == B.CpuMorphs && A.SolverMode == B.SolverMode && A.AsyncCompute == B.AsyncCompute && A.PoseFrame == B.PoseFrame && A.PoseSerial == B.PoseSerial && A.Transform.Equals(B.Transform)
		&& A.BoneRows == B.BoneRows && A.SolverGroups == B.SolverGroups && A.MotionGroups == B.MotionGroups
		&& A.Capsules == B.Capsules && A.CapsuleAssets == B.CapsuleAssets && A.CollisionRules == B.CollisionRules && A.SoftMaterials == B.SoftMaterials && A.SoftLumps == B.SoftLumps && A.ShapeStiffness == B.ShapeStiffness && A.SkinPositionRanges == B.SkinPositionRanges && A.TipVariation == B.TipVariation && A.SpringIterations == B.SpringIterations
		&& A.Thickness == B.Thickness && A.TetherSlack == B.TetherSlack && A.EdgeContacts == B.EdgeContacts
		&& A.ContinuousContacts == B.ContinuousContacts && A.bBendConstraints == B.bBendConstraints && A.bColored == B.bColored && A.bSoftColored == B.bSoftColored && A.Iterations == B.Iterations
		&& A.bCoarseToFineStretch == B.bCoarseToFineStretch && A.MaxStretchIterations == B.MaxStretchIterations && A.CapsulePushOutIterations == B.CapsulePushOutIterations
		&& A.MeshPushOutIterations == B.MeshPushOutIterations && A.MaxUpdatesPerFrame == B.MaxUpdatesPerFrame && A.TeleportDistance == B.TeleportDistance && A.ResetSerial == B.ResetSerial && A.WarmupTicks == B.WarmupTicks && A.bLargeEdgeCandidateLists == B.bLargeEdgeCandidateLists;
}

namespace
{
#if WITH_EDITOR
void UpdatePreviewGrabSurface(FRDGBuilder& Graph, FChiffonRenderState& State,
	const TSharedPtr<FChiffonPreviewGrabSurface>& Surface, FRDGBufferRef Positions, int32 LOD, int32 VertexCount)
{
	if (State.PendingGrabSurface)
	{
		if (!State.GrabReadback->IsReady()) return;
		if (Surface && Surface == State.PendingGrabSurface && LOD == State.GrabReadbackLOD && VertexCount == State.GrabReadbackVertexCount)
		{
			const uint32 Bytes = VertexCount * sizeof(FVector3f);
			TArray<FVector3f> Snapshot;
			if (const void* Data = State.GrabReadback->Lock(Bytes))
			{
				Snapshot.SetNumUninitialized(VertexCount);
				FMemory::Memcpy(Snapshot.GetData(), Data, Bytes);
				State.GrabReadback->Unlock();
				FScopeLock Lock(&Surface->Mutex);
				Swap(Surface->Positions, Snapshot);
				Surface->LOD = LOD;
			}
		}
		State.PendingGrabSurface.Reset();
	}
	if (!Surface)
	{
		State.GrabReadback.Reset();
		return;
	}
	if (!State.GrabReadback)
		State.GrabReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.PreviewGrab"));
	State.GrabReadback->ResetReady();
	State.PendingGrabSurface = Surface;
	State.GrabReadbackLOD = LOD;
	State.GrabReadbackVertexCount = VertexCount;
	AddEnqueueCopyPass(Graph, State.GrabReadback.Get(), Positions, VertexCount * sizeof(FVector3f));
}
#endif

/** Select against final render inputs before consuming any speculative result. */
struct FChiffonEarlyDecision
{
	FChiffonEarlyDecision(const FChiffonRenderState& State, const FChiffonFrame& Frame,
		const FSkinWeightVertexBufferInfo& Weights, FRHIShaderResourceView* Positions, bool bReset)
	{
		bRequested = ResolveChiffonSolver(Frame.SolverMode, Frame.bUseMorphTargets) == EChiffonSolverMode::GPUEarly;
		const FChiffonEarlySkin* Early = State.EarlySkin.Get();
		if (!Early) return;
		bSameSource = !bReset && Early->Positions == Positions &&
			Early->Weights.InputWeightStreamSRV == Weights.InputWeightStreamSRV &&
			Early->Weights.InputWeightLookupStreamSRV == Weights.InputWeightLookupStreamSRV;
		bHasStep = Early->Solved &&
			(Early->Pose.PoseFrame != State.LastPublishedPose || Early->Pose.PoseFrame == Frame.PoseFrame);
		bPublish = bRequested && bSameSource && Early->Solved && ChiffonSameSolverInputs(Early->Pose, Frame);
	}

	bool bRequested = false;
	bool bSameSource = false;
	bool bHasStep = false;
	bool bPublish = false;
};

/** Render resources of the deformed LOD, validated before any output is bound. */
struct FChiffonSkinInputs
{
	FSkeletalMeshObject* Mesh = nullptr;
	int32 LODIndex = INDEX_NONE;
	const FSkeletalMeshLODRenderData* LOD = nullptr;
	uint32 VertexCount = 0;
	FSkinWeightVertexBufferInfo Weights;
	FRHIShaderResourceView* Positions = nullptr;
	FRHIShaderResourceView* Tangents = nullptr;
	bool bUnlimited = false;
	TArray<FRHIShaderResourceView*> Bones;
};

/** Returns false when any required stream is missing, so no partially skinned buffer is ever published. */
bool GatherChiffonSkinInputs(const FComputeContext& Context, const FChiffonWork& Work, FChiffonSkinInputs& In)
{
	In.Mesh = FSkeletalMeshDeformerHelpers::GetSkeletalMeshObject(const_cast<FSceneInterface*>(Context.Scene), Work.ComponentId);
	if (!In.Mesh || !SupportsChiffonShaders(Context.Scene->GetShaderPlatform()))
	{
		return false;
	}
	In.LODIndex = In.Mesh->GetLOD();
	const FSkeletalMeshRenderData& RenderData = In.Mesh->GetSkeletalMeshRenderData();
	if (!RenderData.LODRenderData.IsValidIndex(In.LODIndex))
	{
		return false;
	}
	const FSkeletalMeshLODRenderData& LOD = RenderData.LODRenderData[In.LODIndex];
	In.LOD = &LOD;
	In.VertexCount = LOD.GetNumVertices();
	In.Weights = In.Mesh->GetSkinWeightVertexBuffer_RenderThread(In.LODIndex);
	In.Positions = LOD.StaticVertexBuffers.PositionVertexBuffer.GetSRV();
	In.Tangents = LOD.StaticVertexBuffers.StaticMeshVertexBuffer.GetTangentsSRV();
	In.bUnlimited = In.Weights.BoneInfluenceType == UnlimitedBoneInfluence;
	if (!In.VertexCount || !In.Positions || !In.Tangents || !In.Weights.InputWeightStreamSRV
		|| (In.bUnlimited && !In.Weights.InputWeightLookupStreamSRV))
	{
		return false;
	}
	// Validate every section before binding outputs.
	for (int32 SectionIndex = 0; SectionIndex < LOD.RenderSections.Num(); ++SectionIndex)
	{
		const FSkelMeshRenderSection& Section = LOD.RenderSections[SectionIndex];
		FRHIShaderResourceView* BoneSRV = FSkeletalMeshDeformerHelpers::GetBoneBufferForReading(In.Mesh, In.LODIndex, SectionIndex, false);
		if (Section.NumVertices && !Section.bDisabled && !BoneSRV)
		{
			return false;
		}
		In.Bones.Add(BoneSRV);
	}
	return FSkeletalMeshDeformerHelpers::GetIndexOfFirstAvailableSection(In.Mesh, In.LODIndex) != INDEX_NONE;
}

#if !UE_BUILD_SHIPPING
/** Logs the M1 validation readback once both copies have landed. */
void LogChiffonValidationReadback(FChiffonRenderState& State)
{
	if (!State.PositionReadback || !State.PositionReadback->IsReady() || !State.PreviousReadback->IsReady())
	{
		return;
	}
	const uint32 Bytes = State.ReadbackVertexCount * sizeof(FVector4f);
	const FVector4f* Current = static_cast<const FVector4f*>(State.PositionReadback->Lock(Bytes));
	const FVector4f* Previous = static_cast<const FVector4f*>(State.PreviousReadback->Lock(Bytes));
	uint32 Invalid = 0;
	float MaxDelta = 0;
	float MaxRadius = 0;
	for (uint32 Index = 0; Index < State.ReadbackVertexCount; ++Index)
	{
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			Invalid += !FMath::IsFinite(Current[Index][Axis]) || !FMath::IsFinite(Previous[Index][Axis]);
		}
		MaxDelta = FMath::Max(MaxDelta, FVector3f(Current[Index] - Previous[Index]).Size());
		MaxRadius = FMath::Max(MaxRadius, FVector3f(Current[Index]).Size());
	}
	State.PositionReadback->Unlock();
	State.PreviousReadback->Unlock();
	UE_LOG(LogChiffon, Display, TEXT("M1 GPU readback: request=%d vertices=%u invalid=%u maxDeltaCm=%.6f maxRadiusCm=%.6f"),
		State.ValidationRequest, State.ReadbackVertexCount, Invalid, MaxDelta, MaxRadius);
	State.PositionReadback.Reset();
	State.PreviousReadback.Reset();
}

/** Timestamps that close the skinning and whole-frame ranges of an active GPU profile. */
struct FChiffonProfileMarks
{
	FRHIRenderQuery* Middle = nullptr;
	FRHIRenderQuery* End = nullptr;
};

/** Logs a finished chiffon.ProfileGPU run and opens this frame's timestamps while one is active. */
FChiffonProfileMarks BeginChiffonProfile(FRDGBuilder& GraphBuilder, FChiffonRenderState& State, const FChiffonWork& Work,
	const FChiffonEarlySkin* MeasuredEarly, uint32 VertexCount)
{
	FChiffonProfileMarks Marks;
	constexpr int32 ProfileFrames=120;
	if (State.ProfileQueries.Num()==ProfileFrames*3)
	{
		uint64 Last=0;
		if (RHIGetRenderQueryResult(State.ProfileQueries.Last().GetQuery(),Last,false))
		{
			TArray<double> SkinTimes,SolverTimes,TotalTimes,FrameGpuTimes; double DeltaSum=0; bool Ready=true;
			for (int32 F=0; F<ProfileFrames; ++F)
			{
				uint64 T[3];
				for (int32 K=0; K<3; ++K) Ready &= RHIGetRenderQueryResult(State.ProfileQueries[F*3+K].GetQuery(),T[K],false);
				uint64 EarlyBegin = 0, EarlyEnd = 0;
				const auto& Early = State.EarlyProfileQueries[F];
				if (Early.Key) Ready &= RHIGetRenderQueryResult(Early.Key, EarlyBegin, false) && RHIGetRenderQueryResult(Early.Value, EarlyEnd, false);
				if (!Ready) break;
				if (F<24) continue;
				SkinTimes.Add(double(T[1]-T[0])/1000.0); SolverTimes.Add((double(T[2]-T[1])+double(EarlyEnd-EarlyBegin))/1000.0); TotalTimes.Add((double(T[2]-T[0])+double(EarlyEnd-EarlyBegin))/1000.0);
				DeltaSum+=State.ProfileDeltas[F]*1000.0; FrameGpuTimes.Add(State.ProfileFrameGpu[F]);
			}
			if (Ready)
			{
				SkinTimes.Sort(); SolverTimes.Sort(); TotalTimes.Sort(); FrameGpuTimes.Sort(); const int32 Mid=TotalTimes.Num()/2,P95=FMath::FloorToInt(TotalTimes.Num()*0.95);
				UE_LOG(LogChiffon,Display,TEXT("Full GPU profile request=%d vertices=%u samples=%d frameDeltaMs=%.3f skinMedianMs=%.4f solverOutputMedianMs=%.4f totalMedianMs=%.4f totalP95Ms=%.4f frameGpuMedianMs=%.3f frameGpuP95Ms=%.3f async=%d"),State.ProfileRequest,VertexCount,TotalTimes.Num(),DeltaSum/TotalTimes.Num(),SkinTimes[Mid],SolverTimes[Mid],TotalTimes[Mid],TotalTimes[P95],FrameGpuTimes[Mid],FrameGpuTimes[P95],State.Execution.bAsync ? 1 : 0);
				State.ProfileQueries.Reset(); State.EarlyProfileQueries.Reset(); State.ProfileDeltas.Reset(); State.ProfileFrameGpu.Reset(); State.ProfilePool.SafeRelease();
			}
		}
	}
	const int32 ProfileRequest=CVarProfileGPU.GetValueOnRenderThread();
	if (ProfileRequest>0 && ProfileRequest!=State.ProfileRequest && State.ProfileQueries.IsEmpty() && GSupportsTimestampRenderQueries)
	{
		State.ProfileRequest=ProfileRequest; State.ProfilePool=RHICreateRenderQueryPool(RQT_AbsoluteTime,ProfileFrames*3);
	}
	if (State.ProfilePool && State.ProfileQueries.Num()<ProfileFrames*3)
	{
		const int32 Base=State.ProfileQueries.Num();
		for (int32 K=0; K<3; ++K) State.ProfileQueries.Add(State.ProfilePool->AllocateQuery());
		State.EarlyProfileQueries.Emplace(MeasuredEarly ? MeasuredEarly->Begin : nullptr, MeasuredEarly ? MeasuredEarly->End : nullptr);
		State.ProfileDeltas.Add(Work.DeltaSeconds);
		// GPU time of the last completed frame, all pipes; the one number that shows async overlap.
		State.ProfileFrameGpu.Add(FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles()));
		FRHIRenderQuery* Begin=State.ProfileQueries[Base].GetQuery(); Marks.Middle=State.ProfileQueries[Base+1].GetQuery(); Marks.End=State.ProfileQueries[Base+2].GetQuery();
		GraphBuilder.AddPass(RDG_EVENT_NAME("Chiffon.ProfileBegin"),ERDGPassFlags::None,[Begin](FRHICommandList& Cmd) { Cmd.EndRenderQuery(Begin); });
	}
	return Marks;
}

void AddChiffonProfileMark(FRDGBuilder& GraphBuilder, FRHIRenderQuery* Query, FRDGEventName&& Name)
{
	if (Query)
	{
		GraphBuilder.AddPass(MoveTemp(Name), ERDGPassFlags::None, [Query](FRHICommandList& Cmd) { Cmd.EndRenderQuery(Query); });
	}
}
#endif

/** Inputs of one frame's skinning dispatches. */
struct FChiffonSkinTargets
{
	ERDGPassFlags PassFlags = ERDGPassFlags::Compute;
	bool bReset = false;
	bool bSeparateSkin = false;
	FRHIShaderResourceView* Morph = nullptr;
	FRHIShaderResourceView* PreviousMorph = nullptr;
	FRDGBufferRef Particles = nullptr;
	FRDGBufferRef PreviousParticles = nullptr;
	FRDGBufferRef PhysicsSkin = nullptr;
	FRDGBufferRef OutputPosition = nullptr;
	FRDGBufferRef OutputTangent = nullptr;
};

/** Skins every enabled section into the particles and the vertex factory streams. */
void AddChiffonSkinSectionPasses(FRDGBuilder& GraphBuilder, ERHIFeatureLevel::Type FeatureLevel, const FChiffonSkinInputs& In,
	const FChiffonSkinTargets& Out)
{
	FChiffonSkinningCS::FPermutationDomain Permutation;
	Permutation.Set<FChiffonSkinningCS::FSeparateSkin>(Out.bSeparateSkin);
	Permutation.Set<FChiffonSkinningCS::FPreviousSkin>(Out.PreviousParticles != nullptr);
	Permutation.Set<FChiffonSkinningCS::FUnlimited>(In.bUnlimited);
	Permutation.Set<FChiffonSkinningCS::FIndex16>(In.Weights.bUse16BitBoneIndex);
	Permutation.Set<FChiffonSkinningCS::FWeight16>(In.Weights.bUse16BitBoneWeight);
	TShaderMapRef<FChiffonSkinningCS> Shader(GetGlobalShaderMap(FeatureLevel), Permutation);

	const FSkeletalMeshLODRenderData& LOD = *In.LOD;
	for (int32 SectionIndex = 0; SectionIndex < LOD.RenderSections.Num(); ++SectionIndex)
	{
		const FSkelMeshRenderSection& Section = LOD.RenderSections[SectionIndex];
		if (!Section.NumVertices || Section.bDisabled)
		{
			continue;
		}
		auto* Parameters = GraphBuilder.AllocParameters<FChiffonSkinningCS::FParameters>();
		Parameters->BaseVertex = Section.BaseVertexIndex;
		Parameters->NumVertices = Section.NumVertices;
		Parameters->NumBoneInfluences = In.Weights.MaxBoneInfluences;
		Parameters->InputWeightStride = In.Weights.InputWeightStride;
		Parameters->InputWeightIndexSize = In.Weights.InputWeightIndexSize;
		Parameters->HasMorph = Out.Morph ? 1 : 0;
		Parameters->HasPreviousMorph = Out.PreviousMorph ? 1 : 0;
		Parameters->ResetHistory = Out.bReset ? 1 : 0;
		Parameters->BoneMatrices = In.Bones[SectionIndex];
		if (Out.PreviousParticles)
		{
			FRHIShaderResourceView* PreviousBones = FSkeletalMeshDeformerHelpers::GetBoneBufferForReading(In.Mesh, In.LODIndex, SectionIndex, true);
			Parameters->PreviousBoneMatrices = PreviousBones ? PreviousBones : In.Bones[SectionIndex];
			Parameters->PreviousMorphInput = Out.PreviousMorph ? Out.PreviousMorph : In.Positions;
			Parameters->PreviousParticlePositions = GraphBuilder.CreateUAV(Out.PreviousParticles);
		}
		Parameters->InputWeightStream = In.Weights.InputWeightStreamSRV;
		Parameters->InputWeightLookupStream = In.bUnlimited ? In.Weights.InputWeightLookupStreamSRV : In.Weights.InputWeightStreamSRV;
		Parameters->PositionInput = In.Positions;
		Parameters->TangentInput = In.Tangents;
		Parameters->MorphInput = Out.Morph ? Out.Morph : In.Positions;
		Parameters->OutputPositions = GraphBuilder.CreateUAV(Out.OutputPosition, PF_R32_FLOAT);
		Parameters->OutputTangents = GraphBuilder.CreateUAV(Out.OutputTangent, PF_R16G16B16A16_SNORM);
		Parameters->ParticlePositions = GraphBuilder.CreateUAV(Out.Particles);
		if (Out.bSeparateSkin) Parameters->UnmorphedSkin = GraphBuilder.CreateUAV(Out.PhysicsSkin);
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("Chiffon.Section %d", SectionIndex), Out.PassFlags,
			Shader, Parameters, FIntVector(FMath::DivideAndRoundUp(Section.NumVertices, ThreadGroupSize), 1, 1));
	}
}

/** Publishes a finished early or CPU solve in place of the production solver. Returns the teleport flag. */
bool AddChiffonPublishPasses(FRDGBuilder& GraphBuilder, ERHIFeatureLevel::Type FeatureLevel, FChiffonRenderState& State,
	FChiffonWork& Work, const FChiffonEarlyDecision& Early, const FChiffonCpuJob* Job, const FChiffonCpuResult* CPU,
	bool bDedicated, uint32 VertexCount, const FChiffonSkinTargets& Out)
{
	auto* P = GraphBuilder.AllocParameters<FChiffonPublishCS::FParameters>();
	P->NumVertices = VertexCount;
	if (CPU)
	{
		// A later LOD transfer must never read positions last written by a different backend.
		if (!State.bLastWasCPU) State.Simulation.Positions.SafeRelease();
		State.Simulation.Data = Job->Data;
		State.Simulation.Static = GetChiffonStaticBuffers(GraphBuilder, Job->Data);
		const auto& Buffers = *State.Simulation.Static;
		auto Read = [&GraphBuilder](const auto& B) { return GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(B)); };
		P->HasCpuBinding = !Job->Data->BindingParticles.IsEmpty();
		P->CpuOffsets = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("Chiffon.CpuOffsets"), sizeof(FVector4f),
			CPU->ParticleOffsets.Num(), CPU->ParticleOffsets.GetData(), CPU->ParticleOffsets.Num()*sizeof(FVector4f)));
		P->CpuMapping = Read(Buffers.Mapping);
		P->CpuBinding = Read(Buffers.BindingParticles);
		P->CpuWeights = Read(Buffers.BindingWeights);
		P->HasCpuBindingOffsets = !Job->Data->BindingOffsets.IsEmpty();
		P->CpuBindingOffsets = Read(Buffers.BindingOffsets);
		TArray<FVector4f> Targets;
		Targets.Reserve(FMath::Max(1, CPU->Targets.Num()));
		for (const FVector3f& Target : CPU->Targets) Targets.Emplace(Target, 1);
		if (Targets.IsEmpty()) Targets.Emplace(0, 0, 0, 0);
		P->CpuTargets = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("Chiffon.CpuTargets"), sizeof(FVector4f),
			Targets.Num(), Targets.GetData(), Targets.Num()*sizeof(FVector4f)));
	}
	else
	{
		if (bDedicated)
			ChiffonQueue::Acquire(GraphBuilder, State.EarlySkin->Output, GraphBuilder.RegisterExternalBuffer(State.EarlySkin->Skin),
				GraphBuilder.RegisterExternalBuffer(State.EarlySkin->Solved));
		P->EarlySkin = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.EarlySkin->Skin));
		P->SolvedPositions = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.EarlySkin->Solved), PF_R32_FLOAT);
	}
	P->OutputPositions = GraphBuilder.CreateUAV(Out.OutputPosition, PF_R32_FLOAT);
	FChiffonPublishCS::FPermutationDomain PublishPermutation;
	PublishPermutation.Set<FChiffonPublishCS::FCPU>(CPU != nullptr);
	TShaderMapRef<FChiffonPublishCS> Publish(GetGlobalShaderMap(FeatureLevel), PublishPermutation);
	FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("Chiffon.PublishCloth"), Out.PassFlags,
		Publish, P, FIntVector(FMath::DivideAndRoundUp(VertexCount, ThreadGroupSize), 1, 1));
	AddChiffonPublishedTangents(GraphBuilder, FeatureLevel, State.Simulation, Work.Frame, Out.Particles, Out.OutputPosition, Out.OutputTangent);
#if WITH_EDITOR
	if (Early.bPublish && Work.Frame.bValidateEarly) CheckChiffonEarlyOutput(GraphBuilder, State, Work.Frame,
		GraphBuilder.RegisterExternalBuffer(State.EarlySkin->Skin), GraphBuilder.RegisterExternalBuffer(State.EarlySkin->Solved), Out.Particles, Out.OutputPosition);
#endif
	return CPU ? CPU->bReset : State.EarlySkin->bTeleport;
}

/** Runs the cooked GPU solver on this frame's skin. Leaves bTeleport untouched when the LOD has no matching data. */
void AddChiffonProductionSolver(FRDGBuilder& GraphBuilder, ERHIFeatureLevel::Type FeatureLevel, FChiffonRenderState& State,
	FChiffonWork& Work, const FChiffonSkinInputs& In, bool bResetSolver, const FChiffonSkinTargets& Out, bool& bTeleport)
{
	const auto* Data = State.Input->LODs.Find(In.LODIndex);
	if (!Data || (*Data)->RenderToParticle.Num() != int32(In.VertexCount))
	{
		return;
	}
	FRDGBufferRef BoneRows = nullptr;
	const uint32 NumRefBones = uint32(Work.Frame.BoneRows.Num() / 3);
	if (NumRefBones > 0 && (!(*Data)->SoftTets.IsEmpty() || (Work.Frame.UsesBodyMesh() && !(*Data)->BodyRest.IsEmpty())))
	{
		// Start from the game-thread render matrices (covers bones this LOD does not skin), then
		// overwrite every bone the cloth sections use with the render bone buffers.
		BoneRows = CreateStructuredBuffer(GraphBuilder, TEXT("Chiffon.BoneRows"), sizeof(FVector4f), NumRefBones * 3,
			Work.Frame.BoneRows.GetData(), NumRefBones * 3 * sizeof(FVector4f));
		AddGatherBonePasses(GraphBuilder, FeatureLevel, *In.LOD, In.Bones, BoneRows, NumRefBones, Out.PassFlags);
	}
#if WITH_EDITOR
	if (Work.Frame.bValidateEarly) MarkChiffonEarlyStage(GraphBuilder, State, Work.Frame, 0);
	if (State.FrameProbe) MarkChiffonProductionSolver(GraphBuilder, State, Work.Frame, true);
#endif
	bTeleport = AddChiffonSimulationPasses(GraphBuilder, FeatureLevel, State.Simulation, *Data, Out.PhysicsSkin, Out.OutputPosition, Out.OutputTangent,
		BoneRows, Work.DeltaSeconds, bResetSolver, Work.Frame, nullptr, nullptr, Out.bSeparateSkin ? Out.Particles : nullptr);
#if WITH_EDITOR
	if (Work.Frame.bValidateEarly) MarkChiffonEarlyStage(GraphBuilder, State, Work.Frame, 1);
	if (State.FrameProbe) MarkChiffonProductionSolver(GraphBuilder, State, Work.Frame, false);
#endif
}

/** Records which solver produced this frame and why, for the editor status line. */
void UpdateChiffonExecution(FChiffonRenderState& State, const FChiffonWork& Work, const FChiffonEarlyDecision& Early,
	int32 LODIndex, bool bPreviewReplay, bool bCpu, bool bHasJob, FName QueueReason)
{
	const bool bSimulated = State.Input && State.Input->LODs.Contains(LODIndex);
	FName Reason;
	if (bPreviewReplay) Reason = TEXT("Solver OFF comparison");
	else if (!bSimulated) Reason = TEXT("No cooked simulation for this LOD");
	else if (bCpu) Reason = NAME_None;
	else if (!Work.Frame.CpuUnavailable.IsNone()) Reason = Work.Frame.CpuUnavailable;
	else if (bHasJob) Reason = TEXT("CPU result or LOD unavailable");
	else if (Work.Frame.bUseMorphTargets) Reason = TEXT("Physics morph enabled");
	else if (Early.bRequested && !Early.bPublish)
		Reason = Early.bHasStep ? FName(TEXT("Finalized inputs changed")) :
			State.LastEarlyAttempt == Work.Frame.PoseFrame && !State.EarlyReason.IsNone() ? State.EarlyReason : FName(TEXT("No matching finalized pose or LOD resources"));
	FScopeLock Lock(&State.ExecutionMutex);
	State.Execution = {Work.Frame.SolverMode, Work.Frame.AsyncCompute, bPreviewReplay ? FName(TEXT("Replay")) : !bSimulated ? FName(TEXT("Skin only")) :
		bCpu ? FName(TEXT("CPU Async")) : Early.bPublish ? FName(TEXT("GPU Early")) : FName(TEXT("GPU Normal")), Reason,
		bCpu ? FName(TEXT("CPU solver")) : Early.bPublish ? State.EarlySkin->QueueReason : QueueReason, bSimulated && !bPreviewReplay && !bCpu && State.Simulation.bSolverOnAsyncPipe};
}

/** Returns false when no output was written; the caller must then run the engine fallback. */
bool AddSkinningPasses(FComputeContext& Context, FChiffonWork& Work)
{
	FChiffonRenderState& State = *Work.State;
	if (State.bReleased)
	{
		return false;
	}
#if !UE_BUILD_SHIPPING
	LogChiffonValidationReadback(State);
#endif
	FChiffonSkinInputs In;
	if (!GatherChiffonSkinInputs(Context, Work, In))
	{
		return false;
	}
	FSkeletalMeshObject* Mesh = In.Mesh;
	const int32 LODIndex = In.LODIndex;
	const uint32 VertexCount = In.VertexCount;
	FRDGBuilder& GraphBuilder = Context.GraphBuilder;
#if !UE_BUILD_SHIPPING
	const auto* MeasuredEarly = State.EarlySkin && State.EarlySkin->Pose.PoseFrame == Work.Frame.PoseFrame && State.EarlySkin->Begin
		? State.EarlySkin.Get() : nullptr;
#endif
	RDG_EVENT_SCOPE_STAT(GraphBuilder, Chiffon, "Chiffon");
#if WITH_EDITOR
	const bool bMeasure = Work.Frame.bCollectPreviewPerformance && CVarPreviewTiming.GetValueOnRenderThread() != 0;
	FChiffonFrameTime Cost;
	if (bMeasure)
	{
		if (!State.TimingMonitor) State.TimingMonitor = MakeShared<FChiffonTimingMonitor>();
		State.TimingMonitor->Collect(State, CVarPreviewTiming.GetValueOnRenderThread() >= 2);
	}
	else if (State.TimingMonitor)
	{
		State.TimingMonitor.Reset();
		FScopeLock Lock(&State.PreviewPerformanceMutex);
		State.PreviewPerformance = {};
	}
#if HAS_GPU_STATS && WITH_RHI_BREADCRUMBS
	FChiffonTimingScope OutputScope;
	if (bMeasure && State.TimingMonitor->Pending.Num() < 16)
	{
		Cost.Output = BeginChiffonTiming(GraphBuilder, OutputScope);
		if (State.EarlySkin && State.EarlySkin->Pose.PoseFrame == Work.Frame.PoseFrame)
			Cost.Early = State.EarlySkin->PreviewTime;
	}
#else
	if (bMeasure)
	{
		FScopeLock Lock(&State.PreviewPerformanceMutex);
		State.PreviewPerformance.bSupported = false;
	}
#endif
#endif
#if !UE_BUILD_SHIPPING
	const FChiffonProfileMarks Profile = BeginChiffonProfile(GraphBuilder, State, Work, MeasuredEarly, VertexCount);
#endif
	const bool bReset = State.VertexCount != VertexCount || State.LODIndex != LODIndex
		|| State.MeshIdentity != Mesh || !State.ParticlePositions.IsValid();
	if (bReset)
	{
		State.ParticlePositions.SafeRelease();
		const FRDGBufferDesc Desc = FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), VertexCount);
		State.ParticlePositions = GraphBuilder.ConvertToExternalBuffer(GraphBuilder.CreateBuffer(Desc, TEXT("Chiffon.Particles")));
		State.VertexCount = VertexCount;
		State.LODIndex = LODIndex;
		State.MeshIdentity = Mesh;
		UE_LOG(LogChiffon, Display, TEXT("Allocated M1 state: vertices=%u LOD=%d"), VertexCount, LODIndex);
	}
	FChiffonSkinTargets Out;
	Out.bReset = bReset;
	Out.Particles = GraphBuilder.RegisterExternalBuffer(State.ParticlePositions);
#if !UE_BUILD_SHIPPING
	const int32 ReadbackRequest = CVarValidateReadback.GetValueOnRenderThread();
	const bool bValidateReadback = ReadbackRequest > 0 && ReadbackRequest != State.ValidationRequest && !State.PositionReadback;
	if (bValidateReadback) Out.PreviousParticles = GraphBuilder.CreateBuffer(Out.Particles->Desc, TEXT("Chiffon.PreviousParticles"));
#endif
	FRDGExternalAccessQueue ExternalAccessQueue;
	Out.OutputPosition = FSkeletalMeshDeformerHelpers::AllocateVertexFactoryPositionBuffer(
		GraphBuilder, ExternalAccessQueue, Mesh, LODIndex, TEXT("Chiffon.Position"));
	Out.OutputTangent = FSkeletalMeshDeformerHelpers::AllocateVertexFactoryTangentBuffer(
		GraphBuilder, ExternalAccessQueue, Mesh, LODIndex, TEXT("Chiffon.Tangent"));

	bool bPreviewReplay = false;
#if WITH_EDITOR
	const int32 Step = Work.Frame.ComparisonStep;
	if (State.RecordingRun != Work.Frame.ComparisonRun || bReset)
	{
		State.Recording.Reset();
		State.RecordingRun = Work.Frame.ComparisonRun;
	}
	const int32 Slot = Step >= 0 ? Step % ChiffonComparisonLength : INDEX_NONE;
	const bool bRecord = Step >= 0 && Step < ChiffonComparisonLength &&
		uint64(ChiffonComparisonLength) * (Out.OutputPosition->Desc.GetSize() + Out.OutputTangent->Desc.GetSize()) <= 192ull * 1024 * 1024;
	auto* FactoryPosition = Out.OutputPosition;
	auto* FactoryTangent = Out.OutputTangent;
	if (bRecord)
	{
		State.Recording.SetNum(ChiffonComparisonLength);
		Out.OutputPosition = GraphBuilder.CreateBuffer(FactoryPosition->Desc, TEXT("Chiffon.ComparePosition"));
		Out.OutputTangent = GraphBuilder.CreateBuffer(FactoryTangent->Desc, TEXT("Chiffon.CompareTangent"));
	}
	bPreviewReplay = Step >= ChiffonComparisonLength && State.Recording.IsValidIndex(Slot) &&
		State.Recording[Slot].Position && State.Recording[Slot].Tangent;
#endif
	Out.Morph = FSkeletalMeshDeformerHelpers::GetMorphTargetBufferForReading(Mesh, LODIndex, false);
	Out.PreviousMorph = Out.PreviousParticles ? FSkeletalMeshDeformerHelpers::GetMorphTargetBufferForReading(Mesh, LODIndex, true) : nullptr;
	const bool bOff = !Work.Frame.bUseMorphTargets;
	const FChiffonEarlyDecision Early(State, Work.Frame, In.Weights, In.Positions, bReset);
	const auto& Job = Work.Frame.CpuJob;
	const bool bUseJob = Job && Job->LOD == LODIndex && State.Input && Job->Data == State.Input->LODs.FindRef(LODIndex);
#if WITH_EDITOR
	const uint64 WaitStart = Cost.Output && bUseJob && !Job->Task.IsCompleted() ? FPlatformTime::Cycles64() : 0;
#endif
	const auto CPU = bUseJob ? Job->Task.GetResult() : nullptr;
#if WITH_EDITOR
	if (WaitStart) Cost.RenderWait = FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - WaitStart);
	if (CPU) Cost.CpuSolve = CPU->SolveMs;
#endif
	FName QueueReason;
	Work.Frame.PassFlags = CPU ? ERDGPassFlags::Compute :
		ResolveChiffonQueue(GraphBuilder, Work.Frame.AsyncCompute, Early.bPublish, QueueReason);
#if WITH_EDITOR
	if (bPreviewReplay) Work.Frame.PassFlags = State.Recording[Slot].SkinFlags;
#endif
	const bool bDedicated = Early.bPublish && State.EarlySkin->Output && !CPU && !bPreviewReplay;
	if (bDedicated) Work.Frame.PassFlags = ERDGPassFlags::Compute;
	else ChiffonQueue::Restore(GraphBuilder, State.Simulation.DedicatedQueue);
	Out.PassFlags = Work.Frame.PassFlags;
	const bool bResetSolver = bReset ||
#if WITH_EDITOR
		State.bWasReplaying ||
#endif
		State.bLastWasCPU || State.bLastUsedMorph != Work.Frame.bUseMorphTargets || (Early.bHasStep && !Early.bPublish);
	Out.bSeparateSkin = bOff && Out.Morph && !Early.bPublish && !CPU;
#if WITH_EDITOR
	if (bPreviewReplay) Out.bSeparateSkin = State.Recording[Slot].bSeparateSkin;
#endif
	Out.PhysicsSkin = Out.bSeparateSkin ? GraphBuilder.CreateBuffer(Out.Particles->Desc, TEXT("Chiffon.UnmorphedSkin")) : Out.Particles;
	AddChiffonSkinSectionPasses(GraphBuilder, Context.FeatureLevel, In, Out);
#if !UE_BUILD_SHIPPING
	if (bValidateReadback)
	{
		State.ValidationRequest = ReadbackRequest;
		State.ReadbackVertexCount = VertexCount;
		State.PositionReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.ValidationCurrent"));
		State.PreviousReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.ValidationPrevious"));
		AddEnqueueCopyPass(GraphBuilder, State.PositionReadback.Get(), Out.Particles, VertexCount * sizeof(FVector4f));
		AddEnqueueCopyPass(GraphBuilder, State.PreviousReadback.Get(), Out.PreviousParticles, VertexCount * sizeof(FVector4f));
	}
	AddChiffonProfileMark(GraphBuilder, Profile.Middle, RDG_EVENT_NAME("Chiffon.ProfileSkinEnd"));
#endif
	bool bTeleport = false;
	bool bRunProductionSolver = State.Input.IsValid() && !bPreviewReplay;
#if WITH_EDITOR
	if (State.FrameProbe && PublishChiffonFrameProbe(GraphBuilder, State, Work.Frame.ProbeGeneration,
		Work.Frame.ProbeSerial, LODIndex, Out.OutputPosition, bTeleport))
	{
		bRunProductionSolver = false;
	}
#endif
	if (!bPreviewReplay && (Early.bPublish || CPU))
	{
		bTeleport = AddChiffonPublishPasses(GraphBuilder, Context.FeatureLevel, State, Work, Early, Job.Get(), CPU.Get(),
			bDedicated, VertexCount, Out);
		bRunProductionSolver = false;
	}
	if (bRunProductionSolver)
	{
		AddChiffonProductionSolver(GraphBuilder, Context.FeatureLevel, State, Work, In, bResetSolver, Out, bTeleport);
	}
	// Follow the final displayed surface, including proxy interpolation, morphs and early/CPU publication.
	if (!bPreviewReplay && State.Input)
	{
		const auto Data = State.Input->LODs.FindRef(LODIndex);
		if (Data && !Data->Followers.IsEmpty() && Data->RenderToParticle.Num() == int32(VertexCount))
		{
			auto Buffers = GetChiffonStaticBuffers(GraphBuilder, Data);
			AddChiffonFollowPass(GraphBuilder, Context.FeatureLevel, Out.PassFlags, Data->Followers.Num(),
				GraphBuilder.RegisterExternalBuffer(Buffers->Followers), Out.Particles, Out.OutputPosition, Out.OutputTangent);
		}
	}
#if WITH_EDITOR
	// Both legs copy both streams to the real vertex factory. Retain the live leg's private outputs
	// without an additional capture pass. Playback submits no CPU or GPU solver.
	if (bRecord)
	{
		auto& Geometry = State.Recording[Slot];
		Geometry.SkinFlags = Out.PassFlags;
		Geometry.bSeparateSkin = Out.bSeparateSkin;
		Geometry.Position = GraphBuilder.ConvertToExternalBuffer(Out.OutputPosition);
		Geometry.Tangent = GraphBuilder.ConvertToExternalBuffer(Out.OutputTangent);
	}
	if (bRecord || bPreviewReplay)
	{
		auto& Geometry = State.Recording[Slot];
		AddCopyBufferPass(GraphBuilder, FactoryPosition, GraphBuilder.RegisterExternalBuffer(Geometry.Position));
		AddCopyBufferPass(GraphBuilder, FactoryTangent, GraphBuilder.RegisterExternalBuffer(Geometry.Tangent));
	}
	if (Work.Frame.PreviewGrabSurface || State.GrabReadback)
		UpdatePreviewGrabSurface(GraphBuilder, State, Work.Frame.PreviewGrabSurface, FactoryPosition, LODIndex, VertexCount);
	State.bWasReplaying = bPreviewReplay;
#endif
	if (!Early.bRequested) State.EarlySkin.Reset();
	else if (!Early.bSameSource)
	{
		const auto Data = State.Input ? State.Input->LODs.FindRef(LODIndex) : nullptr;
		State.EarlySkin = Data ? CacheEarlySkin(GraphBuilder, *In.LOD, In.Weights, In.Positions, Context.FeatureLevel, *Data) : nullptr;
	}
	else if (!Early.bPublish) State.EarlySkin->Solved.SafeRelease();
	UpdateChiffonExecution(State, Work, Early, LODIndex, bPreviewReplay, CPU.IsValid(), Job.IsValid(), QueueReason);
#if WITH_EDITOR
	if (Work.Frame.bValidateExecution) VerifyChiffonCpuOutput(GraphBuilder, State, Work.Frame, CPU.Get(), Out.Particles, Out.OutputPosition);
#endif
	State.bLastWasCPU = CPU.IsValid();
	State.bLastUsedMorph = Work.Frame.bUseMorphTargets;
	State.LastPublishedPose = Work.Frame.PoseFrame;
	// Helpers retain last frame's rendered position. Particle history is independently owned by this instance.
	const bool bHistoryGap = State.LastFrame != MAX_uint64 && GFrameCounterRenderThread > State.LastFrame + 1;
	FSkeletalMeshDeformerHelpers::UpdateVertexFactoryBufferOverrides(GraphBuilder, Mesh, LODIndex, bReset || bHistoryGap || bTeleport);
	ExternalAccessQueue.Submit(GraphBuilder);
#if !UE_BUILD_SHIPPING
	AddChiffonProfileMark(GraphBuilder, Profile.End, RDG_EVENT_NAME("Chiffon.ProfileEnd"));
#endif
#if WITH_EDITOR
	if (Cost.Output && (!Early.bPublish || Cost.Early))
	{
		Cost.Frame = Work.Frame.PoseFrame;
		Cost.ComparisonRun = Work.Frame.ComparisonRun;
		Cost.ComparisonStep = (bRecord || bPreviewReplay) ? Step : INDEX_NONE;
		Cost.bReplayed = bPreviewReplay;
		Cost.Solver = State.Execution.Actual;
		Cost.bAsync = State.Execution.bAsync;
		const auto Data = State.Input ? State.Input->LODs.FindRef(LODIndex) : nullptr;
		if (Data)
		{
			Cost.Particles = Data->Particles.Num();
			Cost.OriginalParticles = Data->OriginalParticleCount;
		}
		State.TimingMonitor->Pending.Add(MoveTemp(Cost));
	}
#endif
	State.LastFrame = GFrameCounterRenderThread;
	return true;
}

class FChiffonWorker : public IComputeTaskWorker
{
public:
	TArray<FChiffonWork> Pending;

	virtual bool HasWork(FName Group) const override
	{
		return Group == ComputeTaskExecutionGroup::EndOfFrameUpdate && !Pending.IsEmpty();
	}
	virtual void SubmitWork(FComputeContext& Context) override
	{
#if WITH_EDITOR
		for (const FChiffonWork& Item : Pending)
		{
			if (Item.Frame.bValidateEarly) MarkChiffonEarlyStage(Context.GraphBuilder, *Item.State, Item.Frame, 2);
			if (Item.State->FrameProbe) MarkChiffonProbeEOF(Context.GraphBuilder, *Item.State);
		}
#endif
		FSkeletalMeshUpdater::WaitForStage(Context.GraphBuilder, ESkeletalMeshUpdateStage::MeshDeformer);
		TArray<FChiffonWork> Work = MoveTemp(Pending);
		Pending.Reset();
		for (FChiffonWork& Item : Work)
		{
			if (!AddSkinningPasses(Context, Item))
			{
				{
					FScopeLock Lock(&Item.State->ExecutionMutex);
					Item.State->Execution = {Item.Frame.SolverMode, Item.Frame.AsyncCompute, TEXT("Skin only"), TEXT("Mesh render resources unavailable"), NAME_None, false};
				}
				// The fallback resets the buffers of the mesh object it captured. That object is gone when the
				// component was unregistered or the scene is being released (end of play) with work still pending.
				if (!Item.State->bReleased && FSkeletalMeshDeformerHelpers::GetSkeletalMeshObject(const_cast<FSceneInterface*>(Context.Scene), Item.ComponentId))
				{
					Item.Fallback.ExecuteIfBound();
				}
			}
		}
	}
};

class FChiffonComputeSystem : public IComputeSystem
{
public:
	FCriticalSection Mutex;
	TMap<const FSceneInterface*, TSharedPtr<FChiffonWorker, ESPMode::ThreadSafe>> Workers;

	virtual void CreateWorkers(const FSceneInterface* Scene, TArray<IComputeTaskWorker*>& OutWorkers) override
	{
		FScopeLock Lock(&Mutex);
		TSharedPtr<FChiffonWorker, ESPMode::ThreadSafe> Worker = MakeShared<FChiffonWorker, ESPMode::ThreadSafe>();
		OutWorkers.Add(Worker.Get());
		Workers.Add(Scene, MoveTemp(Worker));
	}
	virtual void DestroyWorkers(const FSceneInterface* Scene, TArray<IComputeTaskWorker*>& InOutWorkers) override
	{
		FScopeLock Lock(&Mutex);
		if (auto* Worker = Workers.Find(Scene))
		{
			InOutWorkers.Remove(Worker->Get());
			Workers.Remove(Scene);
		}
	}
	TSharedPtr<FChiffonWorker, ESPMode::ThreadSafe> FindWorker(const FSceneInterface* Scene)
	{
		FScopeLock Lock(&Mutex);
		return Workers.FindRef(Scene);
	}
};

FChiffonComputeSystem* ComputeSystem = nullptr;
}

void EnqueueChiffonEarlySolver(TSharedPtr<FChiffonRenderState> State, int32 LOD, float Delta, FChiffonFrame Frame)
{
	ENQUEUE_RENDER_COMMAND(ChiffonFinalizedSolver)([State, LOD, Delta, Frame = MoveTemp(Frame)](FRHICommandListImmediate& Cmd) mutable
	{
		if (State->bReleased || !State->Input) return;
#if WITH_EDITOR
		if (State->bWasReplaying) return;
#endif
		State->LastEarlyAttempt = Frame.PoseFrame;
		State->EarlyReason = NAME_None;
		if (State->LODIndex != LOD) { State->EarlyReason = TEXT("LOD changed"); return; }
		if (!State->EarlySkin || State->bLastUsedMorph || State->LastPublishedPose + 1 != Frame.PoseFrame)
		{
			State->EarlyReason = TEXT("Waiting for current LOD skin streams");
			return;
		}
		auto& Source = *State->EarlySkin;
		const auto Data = State->Input->LODs.FindRef(LOD);
		if (!Data || Data->Particles.IsEmpty() || Frame.MotionGroups.Num() != Data->NumGroups ||
			Source.MaxBone >= uint32(Frame.BoneRows.Num() / 3) || Source.Pose.PoseFrame == Frame.PoseFrame) return;
#if !UE_BUILD_SHIPPING
		if (NeedsChiffonRenderDiagnostics(State->Simulation))
		{
			State->EarlyReason = TEXT("Render diagnostics require the end-of-frame solver");
			return;
		}
#endif
		const uint32 Count = State->VertexCount;
		FRDGBuilder Graph(Cmd, RDG_EVENT_NAME("Chiffon.FinalizedBoneSolver"));
		Frame.PassFlags = ResolveChiffonQueue(Graph, Frame.AsyncCompute, true, Source.QueueReason);
		Source.Output.Reset();
		bool bUseQueue = Source.Rest && Frame.PassFlags == ERDGPassFlags::AsyncCompute && !FRDGBuilder::IsImmediateMode();
#if WITH_EDITOR
		// This probe reads per-pass RDG timestamps and contact counters from the early graph.
		bUseQueue &= !Frame.bValidateEarly;
		// The viewport grab constraint is an editor RDG shader, outside the dedicated queue's baked shaders.
		bUseQueue &= Frame.PreviewGrabParticle == INDEX_NONE;
#endif
#if !UE_BUILD_SHIPPING
		bUseQueue &= !State->ProfilePool.IsValid() && !NeedsChiffonEdgeProfile(State->Simulation);
#endif
		TSharedPtr<FChiffonGpuTime> NativeTiming;
#if WITH_EDITOR && HAS_GPU_STATS && WITH_RHI_BREADCRUMBS
		FChiffonTimingScope EarlyScope;
		Source.PreviewTime.Reset();
		const bool bMeasureEarly = Frame.bCollectPreviewPerformance && CVarPreviewTiming.GetValueOnRenderThread() != 0 &&
			State->TimingMonitor && State->TimingMonitor->Pending.Num() < 16;
		if (bUseQueue && bMeasureEarly) NativeTiming = MakeShared<FChiffonGpuTime>();
#endif
		const bool bDedicated = bUseQueue && ChiffonQueue::Begin(Graph, State->Simulation.DedicatedQueue, NativeTiming);
		if (bDedicated) Source.QueueReason = TEXT("Dedicated D3D12 compute");
		else ChiffonQueue::Restore(Graph, State->Simulation.DedicatedQueue);
#if WITH_EDITOR && HAS_GPU_STATS && WITH_RHI_BREADCRUMBS
		if (bMeasureEarly) Source.PreviewTime = bDedicated ? NativeTiming : BeginChiffonTiming(Graph, EarlyScope);
#endif
#if !UE_BUILD_SHIPPING || WITH_EDITOR
		bool bTimeEarly = false;

#if !UE_BUILD_SHIPPING
		bTimeEarly |= State->ProfilePool.IsValid();
#endif
		auto Mark = [&Graph](FRenderQueryRHIRef& Query)
		{
			Query = RHICreateRenderQuery(RQT_AbsoluteTime);
			Graph.AddPass(RDG_EVENT_NAME("Chiffon.EarlyTime"), ERDGPassFlags::None, [Query](FRHICommandList& List) { List.EndRenderQuery(Query); });
		};
		Source.Begin.SafeRelease();
		Source.End.SafeRelease();
		if (bTimeEarly && GSupportsTimestampRenderQueries) Mark(Source.Begin);
#endif
		auto* Bones = ChiffonQueue::Upload(Graph, TEXT("Chiffon.FinalizedBones"), sizeof(FVector4f), Frame.BoneRows.Num(),
			Frame.BoneRows.GetData(), Frame.BoneRows.Num() * sizeof(FVector4f));
		auto* Skin = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), Count), TEXT("Chiffon.EarlySkin"));
		auto* Position = Graph.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(float), 3*Count), TEXT("Chiffon.EarlySolved"));
		auto* Map = Graph.RegisterExternalBuffer(Source.Map);
		const auto& Weights = Source.Weights;
		const bool bUnlimited = Weights.BoneInfluenceType == UnlimitedBoneInfluence;
		FChiffonEarlySkinCS::FPermutationDomain Permutation;
		Permutation.Set<FChiffonSkinningCS::FUnlimited>(bUnlimited);
		Permutation.Set<FChiffonSkinningCS::FIndex16>(Weights.bUse16BitBoneIndex);
		Permutation.Set<FChiffonSkinningCS::FWeight16>(Weights.bUse16BitBoneWeight);
		TShaderMapRef<FChiffonEarlySkinCS> Shader(GetGlobalShaderMap(Source.FeatureLevel), Permutation);
		auto* Vertices = Graph.RegisterExternalBuffer(Source.Vertices);
		auto SkinRange = [&](uint32 Base, uint32 Num)
		{
			if (!Num) return;
			if (bDedicated)
			{
				FRDGBufferRef Inputs[] = {Vertices, Graph.RegisterExternalBuffer(Source.Rest),
					Graph.RegisterExternalBuffer(Source.Ranges), Graph.RegisterExternalBuffer(Source.Influences), Bones};
				ChiffonQueue::Skin(Base, Num, Weights.bUse16BitBoneWeight, Inputs, Skin, Position);
				return;
			}
			auto* P = Graph.AllocParameters<FChiffonEarlySkinCS::FParameters>();
			P->BaseVertex = Base;
			P->NumVertices = Num;
			P->EarlyVertices = Graph.CreateSRV(Vertices);
			P->NumBoneInfluences = Weights.MaxBoneInfluences;
			P->InputWeightStride = Weights.InputWeightStride;
			P->InputWeightIndexSize = Weights.InputWeightIndexSize;
			P->InputWeightStream = Weights.InputWeightStreamSRV;
			P->InputWeightLookupStream = bUnlimited ? Weights.InputWeightLookupStreamSRV : Weights.InputWeightStreamSRV;
			P->PositionInput = Source.Positions;
			P->GatherBoneMap = Graph.CreateSRV(Map);
			P->FinalizedBones = Graph.CreateSRV(Bones);
			P->ParticlePositions = Graph.CreateUAV(Skin);
			P->OutputPositions = Graph.CreateUAV(Position, PF_R32_FLOAT);
			FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("Chiffon.EarlySkin"), Frame.PassFlags, Shader, P,
				FIntVector(FMath::DivideAndRoundUp(Num, ThreadGroupSize), 1, 1));
		};
		SkinRange(0, Source.ParticleCount);
		bool bRemaining = true;
		FChiffonSkinStages Stages;
		Stages.CompleteRenderSkin = [&]
		{
			if (!bRemaining) return;
			SkinRange(Source.ParticleCount, Count - Source.ParticleCount);
			bRemaining = false;
		};
#if WITH_EDITOR
		if (Frame.bValidateEarly) MarkChiffonEarlyStage(Graph, *State, Frame, 0);
#endif
		FRDGBufferRef* ContactOutput = nullptr;
#if WITH_EDITOR
		FRDGBufferRef ContactCounts = nullptr;
		if (Frame.bValidateEarly && Frame.PoseFrame % 17 == 0) ContactOutput = &ContactCounts;
#endif
		Source.bTeleport = AddChiffonSimulationPasses(Graph, Source.FeatureLevel, State->Simulation, Data,
			Skin, Position, nullptr, Bones, Delta, false, Frame, ContactOutput, &Stages);
#if WITH_EDITOR
		if (Frame.bValidateEarly) MarkChiffonEarlyStage(Graph, *State, Frame, 1);
		if (ContactCounts) SampleChiffonEarlyContacts(Graph, *State, Frame, ContactCounts);
#endif
		if (bDedicated) Source.Output = ChiffonQueue::Close(Graph);
		Source.Skin = Graph.ConvertToExternalBuffer(Skin);
		Source.Solved = Graph.ConvertToExternalBuffer(Position);
#if !UE_BUILD_SHIPPING || WITH_EDITOR
		if (Source.Begin) Mark(Source.End);
#endif
#if WITH_EDITOR && HAS_GPU_STATS && WITH_RHI_BREADCRUMBS
		EarlyScope.Reset();
#endif
		Source.Pose = MoveTemp(Frame);
		Graph.Execute();
		if (bDedicated) ChiffonQueue::Execute(Cmd, Source.Output);
	});
}

void RegisterChiffonComputeSystem()
{
	check(!ComputeSystem);
	ComputeSystem = new FChiffonComputeSystem();
	ComputeSystemInterface::RegisterSystem(ComputeSystem);
}

void UnregisterChiffonComputeSystem()
{
	if (ComputeSystem)
	{
		ComputeSystemInterface::UnregisterSystem(ComputeSystem);
		ChiffonQueue::Shutdown();
		delete ComputeSystem;
		ComputeSystem = nullptr;
	}
}

void EnqueueChiffonSkinning(FSceneInterface* Scene, FPrimitiveComponentId ComponentId,
	TSharedPtr<FChiffonRenderState, ESPMode::ThreadSafe> State, float DeltaSeconds, FChiffonFrame Frame, FSimpleDelegate Fallback)
{
	TSharedPtr<FChiffonWorker, ESPMode::ThreadSafe> Worker = ComputeSystem && Scene ? ComputeSystem->FindWorker(Scene) : nullptr;
	if (!Worker || !State)
	{
		// Same contract as OptimusDeformerInstance: the fallback always runs on the render thread.
		ENQUEUE_RENDER_COMMAND(ChiffonEnqueueFallback)([Fallback = MoveTemp(Fallback)](FRHICommandListImmediate& RHICmdList)
		{
			Fallback.ExecuteIfBound();
		});
		return;
	}
	{
		ENQUEUE_RENDER_COMMAND(ChiffonEnqueue)(
			[Worker, ComponentId, State, DeltaSeconds, Frame = MoveTemp(Frame), Fallback = MoveTemp(Fallback)](FRHICommandListImmediate& RHICmdList) mutable
			{
				if (State->bReleased)
				{
					Fallback.ExecuteIfBound();
					return;
				}
				// End-of-frame updates may enqueue more than once before the scene submits.
				for (FChiffonWork& Work : Worker->Pending)
				{
					if (Work.State == State)
					{
						Work.ComponentId = ComponentId;
						Work.DeltaSeconds = DeltaSeconds;
						Work.Frame = MoveTemp(Frame);
						Work.Fallback = MoveTemp(Fallback);
						return;
					}
				}
				Worker->Pending.Add({ComponentId, DeltaSeconds, MoveTemp(Frame), State, MoveTemp(Fallback)});
			});
	}
}
