#include "ChiffonRender.h"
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
	using FPermutationDomain = TShaderPermutationDomain<FUnlimited, FIndex16, FWeight16>;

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
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, PreviousParticlePositions)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM6);
	}
};

IMPLEMENT_GLOBAL_SHADER(FChiffonSkinningCS, "/Plugin/Chiffon/Private/ChiffonSkinning.usf", "MainCS", SF_Compute);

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
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM6);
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
	const TArray<FRHIShaderResourceView*>& Bones, FRDGBufferRef BoneRows, uint32 NumRefBones)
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
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("Chiffon.GatherBones %d", SectionIndex), GetChiffonComputePassFlags(),
			Shader, Parameters, FIntVector(FMath::DivideAndRoundUp(uint32(Map.Num()), ThreadGroupSize), 1, 1));
		if (bUnified)
		{
			// Every section reads the same unified transform buffer.
			break;
		}
	}
}

/** Returns false when no output was written; the caller must then run the engine fallback. */
bool AddSkinningPasses(FComputeContext& Context, const FChiffonWork& Work)
{
	FChiffonRenderState& State = *Work.State;
	if (State.bReleased)
	{
		return false;
	}
	#if !UE_BUILD_SHIPPING
	if (State.PositionReadback && State.PositionReadback->IsReady() && State.PreviousReadback->IsReady())
	{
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
#endif
	FSkeletalMeshObject* Mesh = FSkeletalMeshDeformerHelpers::GetSkeletalMeshObject(
		const_cast<FSceneInterface*>(Context.Scene), Work.ComponentId);
	if (!Mesh || Context.FeatureLevel < ERHIFeatureLevel::SM6)
	{
		return false;
	}
	const int32 LODIndex = Mesh->GetLOD();
	const FSkeletalMeshRenderData& RenderData = Mesh->GetSkeletalMeshRenderData();
	if (!RenderData.LODRenderData.IsValidIndex(LODIndex))
	{
		return false;
	}
	const FSkeletalMeshLODRenderData& LOD = RenderData.LODRenderData[LODIndex];
	const uint32 VertexCount = LOD.GetNumVertices();
	const FSkinWeightVertexBufferInfo Weights = Mesh->GetSkinWeightVertexBuffer_RenderThread(LODIndex);
	FRHIShaderResourceView* Positions = LOD.StaticVertexBuffers.PositionVertexBuffer.GetSRV();
	FRHIShaderResourceView* Tangents = LOD.StaticVertexBuffers.StaticMeshVertexBuffer.GetTangentsSRV();
	const bool bUnlimited = Weights.BoneInfluenceType == UnlimitedBoneInfluence;
	if (!VertexCount || !Positions || !Tangents || !Weights.InputWeightStreamSRV
		|| (bUnlimited && !Weights.InputWeightLookupStreamSRV))
	{
		return false;
	}
	// Validate every section before binding outputs: never publish partially skinned buffers.
	TArray<FRHIShaderResourceView*> Bones;
	TArray<FRHIShaderResourceView*> PreviousBones;
	for (int32 SectionIndex = 0; SectionIndex < LOD.RenderSections.Num(); ++SectionIndex)
	{
		const FSkelMeshRenderSection& Section = LOD.RenderSections[SectionIndex];
		FRHIShaderResourceView* BoneSRV = FSkeletalMeshDeformerHelpers::GetBoneBufferForReading(Mesh, LODIndex, SectionIndex, false);
		FRHIShaderResourceView* PreviousBoneSRV = FSkeletalMeshDeformerHelpers::GetBoneBufferForReading(Mesh, LODIndex, SectionIndex, true);
		if (Section.NumVertices && !Section.bDisabled && !BoneSRV)
		{
			return false;
		}
		Bones.Add(BoneSRV);
		PreviousBones.Add(PreviousBoneSRV ? PreviousBoneSRV : BoneSRV);
	}
	if (FSkeletalMeshDeformerHelpers::GetIndexOfFirstAvailableSection(Mesh, LODIndex) == INDEX_NONE)
	{
		return false;
	}
	FRDGBuilder& GraphBuilder = Context.GraphBuilder;
	RDG_EVENT_SCOPE_STAT(GraphBuilder, Chiffon, "Chiffon");
#if WITH_EDITOR
	FRHIRenderQuery* PreviewEnd = nullptr;
	const double PreviewNow = FPlatformTime::Seconds();
	for (auto& Query : State.PreviewQueries)
	{
		uint64 Begin = 0, End = 0;
		if (Query.bPending && RHIGetRenderQueryResult(Query.End.GetQuery(), End, false)
			&& RHIGetRenderQueryResult(Query.Begin.GetQuery(), Begin, false))
		{
			Query.bPending = false;
			if (End >= Begin)
			{
				const double Ms = double(End - Begin) / 1000.0;
				State.PreviewSumMs += Ms;
				State.PreviewPeakMs = FMath::Max(State.PreviewPeakMs, Ms);
				State.PreviewParticleCount = Query.Particles;
				State.PreviewOriginalParticleCount = Query.OriginalParticles;
				++State.PreviewSamples;
			}
		}
	}
	if (!Work.Frame.bCollectPreviewPerformance || CVarPreviewTiming.GetValueOnRenderThread() == 0 || !GSupportsTimestampRenderQueries)
	{
		State.PreviewWindowStart = 0;
		State.PreviewSumMs = State.PreviewPeakMs = 0;
		State.PreviewSamples = 0;
		FScopeLock Lock(&State.PreviewPerformanceMutex);
		State.PreviewPerformance = {};
		State.PreviewPerformance.bSupported = GSupportsTimestampRenderQueries;
	}
	else
	{
		if (State.PreviewWindowStart == 0) State.PreviewWindowStart = PreviewNow;
		if (PreviewNow - State.PreviewWindowStart >= 0.5 && State.PreviewSamples > 0)
		{
			FScopeLock Lock(&State.PreviewPerformanceMutex);
			State.PreviewPerformance = {State.PreviewSumMs / State.PreviewSamples, State.PreviewPeakMs,
				PreviewNow, State.PreviewParticleCount, State.PreviewOriginalParticleCount, State.PreviewSamples, true};
			State.PreviewWindowStart = PreviewNow;
			State.PreviewSumMs = State.PreviewPeakMs = 0;
			State.PreviewSamples = 0;
		}
		if (!State.PreviewQueryPool)
		{
			State.PreviewQueryPool = RHICreateRenderQueryPool(RQT_AbsoluteTime, 16);
			for (auto& Query : State.PreviewQueries)
			{
				Query.Begin = State.PreviewQueryPool->AllocateQuery();
				Query.End = State.PreviewQueryPool->AllocateQuery();
			}
		}
		for (auto& Query : State.PreviewQueries) if (!Query.bPending)
		{
			Query.bPending = true;
			const auto* Data = State.Input ? State.Input->LODs.Find(LODIndex) : nullptr;
			Query.Particles = Data ? (*Data)->Particles.Num() : 0;
			Query.OriginalParticles = Data ? (*Data)->OriginalParticleCount : 0;
			FRHIRenderQuery* Begin = Query.Begin.GetQuery();
			PreviewEnd = Query.End.GetQuery();
			GraphBuilder.AddPass(RDG_EVENT_NAME("Chiffon.PreviewTimeBegin"), ERDGPassFlags::None,
				[Begin](FRHICommandList& Cmd) { Cmd.EndRenderQuery(Begin); });
			break; // A full ring skips sampling instead of waiting for the GPU.
		}
	}
#endif
#if !UE_BUILD_SHIPPING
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
				if (!Ready) break;
				if (F<24) continue;
				SkinTimes.Add(double(T[1]-T[0])/1000.0); SolverTimes.Add(double(T[2]-T[1])/1000.0); TotalTimes.Add(double(T[2]-T[0])/1000.0);
				DeltaSum+=State.ProfileDeltas[F]*1000.0; FrameGpuTimes.Add(State.ProfileFrameGpu[F]);
			}
			if (Ready)
			{
				SkinTimes.Sort(); SolverTimes.Sort(); TotalTimes.Sort(); FrameGpuTimes.Sort(); const int32 Mid=TotalTimes.Num()/2,P95=FMath::FloorToInt(TotalTimes.Num()*0.95);
				UE_LOG(LogChiffon,Display,TEXT("Full GPU profile request=%d vertices=%u samples=%d frameDeltaMs=%.3f skinMedianMs=%.4f solverOutputMedianMs=%.4f totalMedianMs=%.4f totalP95Ms=%.4f frameGpuMedianMs=%.3f frameGpuP95Ms=%.3f async=%d"),State.ProfileRequest,VertexCount,TotalTimes.Num(),DeltaSum/TotalTimes.Num(),SkinTimes[Mid],SolverTimes[Mid],TotalTimes[Mid],TotalTimes[P95],FrameGpuTimes[Mid],FrameGpuTimes[P95],GetChiffonComputePassFlags()==ERDGPassFlags::AsyncCompute ? 1 : 0);
				State.ProfileQueries.Reset(); State.ProfileDeltas.Reset(); State.ProfileFrameGpu.Reset(); State.ProfilePool.SafeRelease();
			}
		}
	}
	const int32 ProfileRequest=CVarProfileGPU.GetValueOnRenderThread();
	if (ProfileRequest>0 && ProfileRequest!=State.ProfileRequest && State.ProfileQueries.IsEmpty() && GSupportsTimestampRenderQueries)
	{
		State.ProfileRequest=ProfileRequest; State.ProfilePool=RHICreateRenderQueryPool(RQT_AbsoluteTime,ProfileFrames*3);
	}
	FRHIRenderQuery* ProfileMiddle=nullptr; FRHIRenderQuery* ProfileEnd=nullptr;
	if (State.ProfilePool && State.ProfileQueries.Num()<ProfileFrames*3)
	{
		const int32 Base=State.ProfileQueries.Num();
		for (int32 K=0; K<3; ++K) State.ProfileQueries.Add(State.ProfilePool->AllocateQuery());
		State.ProfileDeltas.Add(Work.DeltaSeconds);
		// GPU time of the last completed frame, all pipes; the one number that shows async overlap.
		State.ProfileFrameGpu.Add(FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles()));
		FRHIRenderQuery* Begin=State.ProfileQueries[Base].GetQuery(); ProfileMiddle=State.ProfileQueries[Base+1].GetQuery(); ProfileEnd=State.ProfileQueries[Base+2].GetQuery();
		GraphBuilder.AddPass(RDG_EVENT_NAME("Chiffon.ProfileBegin"),ERDGPassFlags::None,[Begin](FRHICommandList& Cmd) { Cmd.EndRenderQuery(Begin); });
	}
#endif
	const bool bReset = State.VertexCount != VertexCount || State.LODIndex != LODIndex
		|| State.MeshIdentity != Mesh || !State.ParticlePositions.IsValid();
	if (bReset)
	{
		State.ParticlePositions.SafeRelease();
		State.PreviousParticlePositions.SafeRelease();
		const FRDGBufferDesc Desc = FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), VertexCount);
		State.ParticlePositions = GraphBuilder.ConvertToExternalBuffer(GraphBuilder.CreateBuffer(Desc, TEXT("Chiffon.Particles")));
		State.PreviousParticlePositions = GraphBuilder.ConvertToExternalBuffer(GraphBuilder.CreateBuffer(Desc, TEXT("Chiffon.PreviousParticles")));
		State.VertexCount = VertexCount;
		State.LODIndex = LODIndex;
		State.MeshIdentity = Mesh;
		UE_LOG(LogChiffon, Display, TEXT("Allocated M1 state: vertices=%u LOD=%d"), VertexCount, LODIndex);
	}
	FRDGBufferRef Particles = GraphBuilder.RegisterExternalBuffer(State.ParticlePositions);
	FRDGBufferRef PreviousParticles = GraphBuilder.RegisterExternalBuffer(State.PreviousParticlePositions);
	FRDGExternalAccessQueue ExternalAccessQueue;
	FRDGBufferRef OutputPosition = FSkeletalMeshDeformerHelpers::AllocateVertexFactoryPositionBuffer(
		GraphBuilder, ExternalAccessQueue, Mesh, LODIndex, TEXT("Chiffon.Position"));
	FRDGBufferRef OutputTangent = FSkeletalMeshDeformerHelpers::AllocateVertexFactoryTangentBuffer(
		GraphBuilder, ExternalAccessQueue, Mesh, LODIndex, TEXT("Chiffon.Tangent"));

	FRHIShaderResourceView* Morph = FSkeletalMeshDeformerHelpers::GetMorphTargetBufferForReading(Mesh, LODIndex, false);
	FRHIShaderResourceView* PreviousMorph = FSkeletalMeshDeformerHelpers::GetMorphTargetBufferForReading(Mesh, LODIndex, true);
	FChiffonSkinningCS::FPermutationDomain Permutation;
	Permutation.Set<FChiffonSkinningCS::FUnlimited>(bUnlimited);
	Permutation.Set<FChiffonSkinningCS::FIndex16>(Weights.bUse16BitBoneIndex);
	Permutation.Set<FChiffonSkinningCS::FWeight16>(Weights.bUse16BitBoneWeight);
	TShaderMapRef<FChiffonSkinningCS> Shader(GetGlobalShaderMap(Context.FeatureLevel), Permutation);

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
		Parameters->NumBoneInfluences = Weights.MaxBoneInfluences;
		Parameters->InputWeightStride = Weights.InputWeightStride;
		Parameters->InputWeightIndexSize = Weights.InputWeightIndexSize;
		Parameters->HasMorph = Morph ? 1 : 0;
		Parameters->HasPreviousMorph = PreviousMorph ? 1 : 0;
		Parameters->ResetHistory = bReset ? 1 : 0;
		Parameters->BoneMatrices = Bones[SectionIndex];
		Parameters->PreviousBoneMatrices = PreviousBones[SectionIndex];
		Parameters->InputWeightStream = Weights.InputWeightStreamSRV;
		Parameters->InputWeightLookupStream = bUnlimited ? Weights.InputWeightLookupStreamSRV : Weights.InputWeightStreamSRV;
		Parameters->PositionInput = Positions;
		Parameters->TangentInput = Tangents;
		Parameters->MorphInput = Morph ? Morph : Positions;
		Parameters->PreviousMorphInput = PreviousMorph ? PreviousMorph : Positions;
		Parameters->OutputPositions = GraphBuilder.CreateUAV(OutputPosition, PF_R32_FLOAT);
		Parameters->OutputTangents = GraphBuilder.CreateUAV(OutputTangent, PF_R16G16B16A16_SNORM);
		Parameters->ParticlePositions = GraphBuilder.CreateUAV(Particles);
		Parameters->PreviousParticlePositions = GraphBuilder.CreateUAV(PreviousParticles);
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("Chiffon.Section %d", SectionIndex), GetChiffonComputePassFlags(),
			Shader, Parameters, FIntVector(FMath::DivideAndRoundUp(Section.NumVertices, ThreadGroupSize), 1, 1));
	}
	#if !UE_BUILD_SHIPPING
	const int32 Request = CVarValidateReadback.GetValueOnRenderThread();
	if (Request > 0 && Request != State.ValidationRequest && !State.PositionReadback)
	{
		State.ValidationRequest = Request;
		State.ReadbackVertexCount = VertexCount;
		State.PositionReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.ValidationCurrent"));
		State.PreviousReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.ValidationPrevious"));
		AddEnqueueCopyPass(GraphBuilder, State.PositionReadback.Get(), Particles, VertexCount * sizeof(FVector4f));
		AddEnqueueCopyPass(GraphBuilder, State.PreviousReadback.Get(), PreviousParticles, VertexCount * sizeof(FVector4f));
	}
#endif
#if !UE_BUILD_SHIPPING
	if (ProfileMiddle) GraphBuilder.AddPass(RDG_EVENT_NAME("Chiffon.ProfileSkinEnd"),ERDGPassFlags::None,[ProfileMiddle](FRHICommandList& Cmd) { Cmd.EndRenderQuery(ProfileMiddle); });
#endif
	bool bTeleport = false;
	if (State.Input)
	{
		const auto* Data = State.Input->LODs.Find(LODIndex);
		if (Data && (*Data)->RenderToParticle.Num() == int32(VertexCount))
		{
			FRDGBufferRef BoneRows = nullptr;
			const uint32 NumRefBones = uint32(Work.Frame.BoneRows.Num() / 3);
			if (NumRefBones > 0 && Work.Frame.bTriangleCollision && !(*Data)->BodyRest.IsEmpty())
			{
				// Start from the game-thread render matrices (covers bones this LOD does not skin), then
				// overwrite every bone the cloth sections use with the render bone buffers.
				BoneRows = CreateStructuredBuffer(GraphBuilder, TEXT("Chiffon.BoneRows"), sizeof(FVector4f), NumRefBones * 3,
					Work.Frame.BoneRows.GetData(), NumRefBones * 3 * sizeof(FVector4f));
				AddGatherBonePasses(GraphBuilder, Context.FeatureLevel, LOD, Bones, BoneRows, NumRefBones);
			}
			bTeleport = AddChiffonSimulationPasses(GraphBuilder, Context.FeatureLevel, State.Simulation, *Data, Particles, OutputPosition, OutputTangent,
				BoneRows, Work.DeltaSeconds, bReset, Work.Frame);
		}
	}
	// Helpers retain last frame's rendered position. Particle history is independently owned by this instance.
	const bool bHistoryGap = State.LastFrame != MAX_uint64 && GFrameCounterRenderThread > State.LastFrame + 1;
	FSkeletalMeshDeformerHelpers::UpdateVertexFactoryBufferOverrides(GraphBuilder, Mesh, LODIndex, bReset || bHistoryGap || bTeleport);
	ExternalAccessQueue.Submit(GraphBuilder);
#if !UE_BUILD_SHIPPING
	if (ProfileEnd) GraphBuilder.AddPass(RDG_EVENT_NAME("Chiffon.ProfileEnd"),ERDGPassFlags::None,[ProfileEnd](FRHICommandList& Cmd) { Cmd.EndRenderQuery(ProfileEnd); });
#endif
#if WITH_EDITOR
	if (PreviewEnd) GraphBuilder.AddPass(RDG_EVENT_NAME("Chiffon.PreviewTimeEnd"), ERDGPassFlags::None,
		[PreviewEnd](FRHICommandList& Cmd) { Cmd.EndRenderQuery(PreviewEnd); });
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
		FSkeletalMeshUpdater::WaitForStage(Context.GraphBuilder, ESkeletalMeshUpdateStage::MeshDeformer);
		TArray<FChiffonWork> Work = MoveTemp(Pending);
		Pending.Reset();
		for (const FChiffonWork& Item : Work)
		{
			if (!AddSkinningPasses(Context, Item))
			{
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
			[Worker, ComponentId, State, DeltaSeconds, Frame = MoveTemp(Frame), Fallback = MoveTemp(Fallback)](FRHICommandListImmediate& RHICmdList)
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
						Work.Frame = Frame;
						Work.Fallback = Fallback;
						return;
					}
				}
				Worker->Pending.Add({ComponentId, DeltaSeconds, Frame, State, Fallback});
			});
	}
}
