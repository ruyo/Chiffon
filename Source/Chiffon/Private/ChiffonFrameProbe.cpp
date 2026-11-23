#if WITH_EDITOR
#include "ChiffonFrameProbe.h"
#include "ChiffonCpuSolver.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkinnedAsset.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Rendering/SkinWeightVertexBuffer.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "GlobalShader.h"
#include "ShaderParameterStruct.h"
#include "ShaderCompilerCore.h"
#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
THIRD_PARTY_INCLUDES_START
#include <d3d12.h>
THIRD_PARTY_INCLUDES_END
#include "Windows/HideWindowsPlatformTypes.h"
#endif

// The editor fixture tags one component. All mutable probe state below belongs to the render thread.
static TAutoConsoleVariable<int32> ProbeMode(TEXT("chiffon.FrameProbeMode"), 0,
	TEXT("Frame experiment: 0 solve on finalized pose, 1 solve at EOF, 2 upload a CPU position oracle, 3 time the existing solver."));
static TAutoConsoleVariable<int32> ProbeMark(TEXT("chiffon.FrameProbeMark"), 0, TEXT("Apply the E2 left/right marker."));
static TAutoConsoleVariable<int32> ProbeHold(TEXT("chiffon.FrameProbeHold"), 0, TEXT("Hold the pose marker at +75 cm."));
class FChiffonProbeSkinCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FChiffonProbeSkinCS);
	SHADER_USE_PARAMETER_STRUCT(FChiffonProbeSkinCS, FGlobalShader);
	BEGIN_SHADER_PARAMETER_STRUCT(FParameters,)
		SHADER_PARAMETER(uint32, Base)
		SHADER_PARAMETER(uint32, Count)
		SHADER_PARAMETER(uint32, WriteBase)
		SHADER_PARAMETER(float, Shift)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, Rest)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, Ranges)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, Weights)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, BoneRows)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, Skin)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float>, OutputPosition)
	END_SHADER_PARAMETER_STRUCT()
	static constexpr uint32 Threads = 64;
	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
	{
		return IsFeatureLevelSupported(P.Platform, ERHIFeatureLevel::SM6);
	}
	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& P, FShaderCompilerEnvironment& Env)
	{
		FGlobalShader::ModifyCompilationEnvironment(P,Env);
		Env.SetDefine(TEXT("PROBE_THREADS"), Threads);
	}
};
IMPLEMENT_GLOBAL_SHADER(FChiffonProbeSkinCS,"/Plugin/Chiffon/Private/ChiffonProbeSkin.usf","ParticleSkinCS",SF_Compute);

struct FProbeSkinSource
{
	TArray<FVector4f> Rest;
	TArray<FChiffonUInt4> Ranges;
	TArray<uint32> Influences;
	const FSkinWeightVertexBuffer* WeightBuffer = nullptr;
	TSharedPtr<const FChiffonSimulationData> Cook;
};

static TSharedPtr<const FProbeSkinSource> BuildSkinSource(const FSkeletalMeshLODRenderData& LOD,
	const FSkinWeightVertexBuffer& Weights, TSharedPtr<const FChiffonSimulationData> Cook, int32 BoneCount)
{
	auto Source = MakeShared<FProbeSkinSource>();
	Source->Cook = Cook;
	Source->WeightBuffer = &Weights;
	TBitArray<> Seen(false, LOD.GetNumVertices());
	auto Append = [&](int32 Vertex)
	{
		if (Vertex < 0 || Vertex >= Seen.Num() || Seen[Vertex]) return false;
		int32 SectionIndex, LocalVertex;
		LOD.GetSectionFromVertexIndex(Vertex, SectionIndex, LocalVertex);
		if (!LOD.RenderSections.IsValidIndex(SectionIndex)) return false;
		const auto& Section = LOD.RenderSections[SectionIndex];
		auto Map = LOD.HasUnifiedBoneMap() ? LOD.GetUnifiedBoneMap() : TConstArrayView<FBoneIndexType>(Section.BoneMap);
		const uint32 Start = Source->Influences.Num();
		for (uint32 J=0; J<Weights.GetMaxBoneInfluences(); ++J)
		{
			const uint32 W = Weights.GetBoneWeight(Vertex,J);
			if (!W) continue;
			const uint32 Local = Weights.GetBoneIndex(Vertex,J);
			if (!Map.IsValidIndex(Local) || Map[Local]>=BoneCount) return false;
			Source->Influences.Add((uint32(Map[Local]) << 16) | W);
		}
		Source->Rest.Emplace(LOD.StaticVertexBuffers.PositionVertexBuffer.VertexPosition(Vertex),1.f);
		Source->Ranges.Add({uint32(Vertex), Start, uint32(Source->Influences.Num())-Start, 0});
		Seen[Vertex] = true;
		return true;
	};
	for (const auto& Particle : Cook->Particles)
	{
		if (!Append(Particle.X)) return nullptr;
	}
	for (int32 V=0; V<Seen.Num(); ++V)
	{
		if (!Seen[V] && !Append(V)) return nullptr;
	}
	return Source;
}

static TAutoConsoleVariable<int32> ProbeValidateSkin(TEXT("chiffon.ProbeValidateSkin"),0,TEXT("Check GPU skin against CPU reference in separate frames."));
struct FProbePacket
{
	uint64 Generation = 0;
	int32 Mode = 0, LOD = 0;
	FChiffonFrame Frame;
	TArray<FVector4f> Skin;
	TSharedPtr<const FChiffonSimulationData> Data;
	FRenderQueryRHIRef Start, End, EOFStart, FirstGPU, Verlet;
	TSharedPtr<const FProbeSkinSource> Source;
	TUniquePtr<FRHIGPUBufferReadback> ValidateSkin;
	uint64 RTEntry = 0, GraphReady = 0, Enqueued = 0;
	TSharedPtr<TAtomic<uint64>> RHIMarker;
	float Shift = 0.f;
	bool bPipelineTiming = false;
	TRefCountPtr<FRDGPooledBuffer> Output;
	bool bPublished = false;
	bool bClothOnly = false;
	bool bTeleport = false;
};
struct FChiffonFrameProbe
{
	FChiffonSimulationState Simulation;
	TSharedPtr<const FProbeSkinSource> CachedSource;
	TRefCountPtr<FRDGPooledBuffer> Rest, Ranges, Influences;
	TSharedPtr<FProbePacket> Current;
	TArray<TSharedPtr<FProbePacket>> Timings;
};

static void Timestamp(FRDGBuilder& Graph, FRenderQueryRHIRef& Query)
{
	Query = RHICreateRenderQuery(RQT_AbsoluteTime);
	Graph.AddPass(RDG_EVENT_NAME("Chiffon.ProbeTimestamp"), ERDGPassFlags::None,
		[TimestampQuery = Query](FRHICommandList& Cmd) { Cmd.EndRenderQuery(TimestampQuery); });
}

struct FChiffonEarlyMeasurements
{
	struct FSample
	{
		FRenderQueryRHIRef Times[3];
		TUniquePtr<FRHIGPUBufferReadback> Buffers[4];
		TUniquePtr<FRHIGPUBufferReadback> ContactCounts;
		uint64 Notify = 0, Cpu = 0, Gpu = 0, Hz = 0;
		int32 Count = 0;
		bool bMorph = false, bUnsimulated = false, bPublishedEarly = false;
	};
	TMap<uint64, FSample> Samples;
};

void MarkChiffonEarlyStage(FRDGBuilder& Graph, FChiffonRenderState& State, const FChiffonFrame& Frame, int32 Stage)
{
	if (!State.EarlyMeasurements) State.EarlyMeasurements = MakeShared<FChiffonEarlyMeasurements>();
	auto& Samples = State.EarlyMeasurements->Samples;
	auto& S = Samples.FindOrAdd(Frame.PoseFrame);
	S.bMorph = Frame.bUseMorphTargets;
	for (int32 G = 0; G < Frame.MotionGroups.Num(); ++G)
		S.bUnsimulated |= Frame.CollisionRules[G * (Frame.MotionGroups.Num()+2)] != 0;
#if PLATFORM_WINDOWS
	if (Stage == 0 && RHIGetInterfaceType() == ERHIInterfaceType::D3D12)
	{
		S.Notify = Frame.NotificationQpc;
		auto* Queue = static_cast<ID3D12CommandQueue*>(GDynamicRHI->RHIGetNativeGraphicsQueue());
		if (Queue && SUCCEEDED(Queue->GetTimestampFrequency(&S.Hz)))
			Queue->GetClockCalibration(&S.Gpu, &S.Cpu);
	}
#endif
	if (!S.Times[Stage]) Timestamp(Graph, S.Times[Stage]);
	if (Stage != 2) return;
	for (auto It = Samples.CreateIterator(); It; ++It)
	{
		if (It.Key() >= Frame.PoseFrame) continue;
		auto& Old = It.Value();
		uint64 T[3] = {};
		bool bReady = true;
		for (int32 I = 0; I < 3; ++I)
			bReady &= Old.Times[I] && RHIGetRenderQueryResult(Old.Times[I],T[I],false);
		if (!bReady)
		{
			if (Frame.PoseFrame - It.Key() > 120) It.RemoveCurrent();
			continue;
		}
		int32 Contacts = -1;
		if (Old.ContactCounts)
		{
			if (!Old.ContactCounts->IsReady()) continue;
			Contacts = *static_cast<const uint32*>(Old.ContactCounts->Lock(sizeof(uint32)));
			Old.ContactCounts->Unlock();
		}
		if (Old.Count)
		{
			bool bBuffersReady = true;
			for (auto& B : Old.Buffers) bBuffersReady &= B->IsReady();
			if (!bBuffersReady) continue;
			const uint32 N = Old.Count;
			const auto* Bone = static_cast<const FVector4f*>(Old.Buffers[0]->Lock(N*16));
			const auto* Solved = static_cast<const FVector3f*>(Old.Buffers[1]->Lock(N*12));
			const auto* Display = static_cast<const FVector4f*>(Old.Buffers[2]->Lock(N*16));
			const auto* Actual = static_cast<const FVector3f*>(Old.Buffers[3]->Lock(N*12));
			float Error = 0, Morph = 0, Cloth = 0;
			uint32 Invalid = 0;
			for (uint32 V = 0; V < N; ++V)
			{
				const FVector3f Offset = Solved[V] - FVector3f(Bone[V]);
				const FVector3f D = FVector3f(Display[V]);
				Invalid += Offset.ContainsNaN() || D.ContainsNaN() || Actual[V].ContainsNaN();
				Error = FMath::Max(Error, (Actual[V] - (D + Offset)).Size());
				Morph = FMath::Max(Morph, (D - FVector3f(Bone[V])).Size());
				Cloth = FMath::Max(Cloth, Offset.Size());
			}
			for (auto& B : Old.Buffers) B->Unlock();
			UE_LOG(LogTemp,Display,TEXT("EARLY_OUTPUT frame=%llu count=%u errorCm=%.7f displayDeltaCm=%.5f clothCm=%.5f invalid=%u"),It.Key(),N,Error,Morph,Cloth,Invalid);
		}
		const double LatencyMs = Old.Notify && Old.Hz && Old.Cpu
			? (double(Old.Cpu) - double(Old.Notify)) * FPlatformTime::GetSecondsPerCycle64() * 1000.
				+ (double(T[0]) - double(Old.Gpu) * 1.e6 / double(Old.Hz)) / 1000. : -1.;
		UE_LOG(LogTemp,Display,TEXT("EARLY_GPU frame=%llu morph=%d collision=%d published=%d start=%llu end=%llu eof=%llu notifyMs=%.4f unsimulatedContacts=%d"),
			It.Key(),Old.bMorph,Old.bUnsimulated,Old.bPublishedEarly,T[0],T[1],T[2],LatencyMs,Contacts);
		It.RemoveCurrent();
	}
}

void SampleChiffonEarlyContacts(FRDGBuilder& Graph, FChiffonRenderState& State, const FChiffonFrame& Frame, FRDGBufferRef Counts)
{
	auto& S = State.EarlyMeasurements->Samples.FindChecked(Frame.PoseFrame);
	S.ContactCounts = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.UnsimulatedContacts"));
	AddEnqueueCopyPass(Graph, S.ContactCounts.Get(), Counts, sizeof(uint32));
}

struct FChiffonCpuReadback
{
	FRHIGPUBufferReadback Skin{TEXT("Chiffon.TestCpuSkin")}, Output{TEXT("Chiffon.TestCpuOutput")};
	TArray<FVector3f> Expected;
	int32 MorphVertex = INDEX_NONE;
	FVector3f MorphTarget;
	float MorphDelta;
	uint64 Frame;
};

void VerifyChiffonCpuOutput(FRDGBuilder& Graph, FChiffonRenderState& State, const FChiffonFrame& Frame,
	const FChiffonCpuResult* Result, FRDGBufferRef Skin, FRDGBufferRef Output)
{
	if (auto Check=State.CpuReadback)
	{
		if (!Check->Skin.IsReady() || !Check->Output.IsReady()) return;
		const int32 N=Check->Expected.Num();
		const auto* Base=static_cast<const FVector4f*>(Check->Skin.Lock(N*sizeof(FVector4f)));
		const auto* Final=static_cast<const FVector3f*>(Check->Output.Lock(N*sizeof(FVector3f)));
		float Error=0, Motion=0;
		int32 Invalid=0;
		for (int32 I=0; I<N; ++I)
		{
			const FVector3f Offset=Final[I]-FVector3f(Base[I]);
			Invalid+=Offset.ContainsNaN() || Check->Expected[I].ContainsNaN();
			Error=FMath::Max(Error,(Offset-Check->Expected[I]).Size());
			Motion=FMath::Max(Motion,Offset.Size());
		}
		if (Check->MorphVertex != INDEX_NONE)
			UE_LOG(LogTemp,Display,TEXT("CPU_MORPH frame=%llu vertex=%d inputDeltaCm=%.5f targetErrorCm=%.6f"),
				Check->Frame, Check->MorphVertex, Check->MorphDelta, (FVector3f(Base[Check->MorphVertex])-Check->MorphTarget).Size());
		Check->Skin.Unlock(); Check->Output.Unlock();
		UE_LOG(LogTemp,Display,TEXT("CPU_PUBLISH frame=%llu vertices=%d errorCm=%.7f motionCm=%.4f invalid=%d"),Check->Frame,N,Error,Motion,Invalid);
		State.CpuReadback.Reset();
	}
	if (!Result || Frame.PoseFrame%4) return;
	const auto& Data=*State.Simulation.Data;
	auto Check=MakeShared<FChiffonCpuReadback>();
	Check->Frame=Frame.PoseFrame;
	Check->MorphVertex=Result->MorphCheckVertex;
	Check->MorphTarget=Result->MorphCheckTarget;
	Check->MorphDelta=Result->MorphCheckDelta;
	Check->Expected.SetNumZeroed(Data.RenderToParticle.Num());
	for (int32 V=0; V<Check->Expected.Num(); ++V)
	{
		const int32 P=Data.RenderToParticle[V];
		if (P<0) continue;
		if (Data.BindingParticles.IsEmpty()) Check->Expected[V]=FVector3f(Result->ParticleOffsets[P]);
		else
		{
			const auto B=Data.BindingParticles[V]; const auto W=Data.BindingWeights[V];
			const auto& D=Result->ParticleOffsets;
			Check->Expected[V]=FVector3f(D[B.X]*W.X+D[B.Y]*W.Y+D[B.Z]*W.Z).GetClampedToMaxSize(W.W*D[P].W);
		}
	}
	AddEnqueueCopyPass(Graph,&Check->Skin,Skin,Check->Expected.Num()*sizeof(FVector4f));
	AddEnqueueCopyPass(Graph,&Check->Output,Output,Check->Expected.Num()*sizeof(FVector3f));
	State.CpuReadback=MoveTemp(Check);
}

void CheckChiffonEarlyOutput(FRDGBuilder& Graph, FChiffonRenderState& State, const FChiffonFrame& Frame, FRDGBufferRef BoneSkin,
	FRDGBufferRef Solved, FRDGBufferRef DisplaySkin, FRDGBufferRef Published)
{
	auto& S = State.EarlyMeasurements->Samples.FindChecked(Frame.PoseFrame);
	S.bPublishedEarly = true;
	if (Frame.PoseFrame % 17 || S.Count) return;
	S.Count = DisplaySkin->Desc.NumElements;
	FRDGBufferRef Sources[] = { BoneSkin, Solved, DisplaySkin, Published };
	for (int32 I = 0; I < 4; ++I)
	{
		S.Buffers[I] = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.EarlyValidation"));
		AddEnqueueCopyPass(Graph, S.Buffers[I].Get(), Sources[I], S.Count * (I % 2 == 0 ? 16 : 12));
	}
}

static void DispatchSkin(FRDGBuilder& Graph, FChiffonFrameProbe& Probe, FProbePacket& Packet,
	FRDGBufferRef Bones, FRDGBufferRef Skin, FRDGBufferRef Position, uint32 Base, uint32 Count)
{
	if (!Count) return;
	if (Packet.Source != Probe.CachedSource)
	{
		auto Upload = [&Graph](const auto& V, const TCHAR* Name)
		{
			return Graph.ConvertToExternalBuffer(CreateStructuredBuffer(Graph,Name,V.GetTypeSize(),V.Num(),V.GetData(),V.Num()*V.GetTypeSize()));
		};
		Probe.Rest = Upload(Packet.Source->Rest,TEXT("Probe.Rest"));
		Probe.Ranges = Upload(Packet.Source->Ranges,TEXT("Probe.WeightRanges"));
		Probe.Influences = Upload(Packet.Source->Influences,TEXT("Probe.Influences"));
		Probe.CachedSource = Packet.Source;
	}
	auto* P = Graph.AllocParameters<FChiffonProbeSkinCS::FParameters>();
	P->Base = Base; P->Count = Count; P->WriteBase = !Packet.bClothOnly; P->Shift = Packet.Shift;
	P->Rest = Graph.CreateSRV(Graph.RegisterExternalBuffer(Probe.Rest));
	P->Ranges = Graph.CreateSRV(Graph.RegisterExternalBuffer(Probe.Ranges));
	P->Weights = Graph.CreateSRV(Graph.RegisterExternalBuffer(Probe.Influences));
	P->BoneRows = Graph.CreateSRV(Bones);
	P->Skin = Graph.CreateUAV(Skin);
	P->OutputPosition = Graph.CreateUAV(Position,PF_R32_FLOAT);
	TShaderMapRef<FChiffonProbeSkinCS> Shader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
	FComputeShaderUtils::AddPass(Graph,RDG_EVENT_NAME("Probe.Skin %u vertices",Count),ERDGPassFlags::Compute,Shader,P,
		FIntVector(FMath::DivideAndRoundUp(Count,FChiffonProbeSkinCS::Threads),1,1));
}

static void RunPacket(FRDGBuilder& Graph, FChiffonFrameProbe& Probe, FProbePacket& Packet)
{
	const uint32 Count = Packet.Data->RenderToParticle.Num();
	auto* Position = Graph.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(4, Count * 3), TEXT("Probe.SolverPosition"));
	// Collapsing vertices outside the solver ensures the pixel test sees only its output.
	if (Packet.Mode == 2)
	{
		TArray<FVector3f> Positions;
		Positions.SetNumZeroed(Count);
		for (uint32 I = 0; I < Count; ++I)
		{
			if (Packet.Data->RenderToParticle[I] >= 0) Positions[I] = FVector3f(Packet.Skin[I]);
		}
		Graph.QueueBufferUpload(Position, Positions.GetData(), Positions.Num() * sizeof(FVector3f));
	}
	else
	{
		auto* Skin = Packet.Source ? Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f),Count),TEXT("Probe.GPUSkin")) : CreateStructuredBuffer(Graph, TEXT("Probe.FinalizedSkin"), sizeof(FVector4f), Count, Packet.Skin.GetData(), Count * sizeof(FVector4f));
		auto* Tangent = Graph.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(8, Count * 2), TEXT("Probe.ScratchTangents"));
		if (Packet.bClothOnly)
		{
			AddClearUAVPass(Graph, Graph.CreateUAV(Position, PF_R32_FLOAT), 0.f);
		}
		else if (!Packet.Source)
		{
			TArray<FVector3f> SourcePositions;
			SourcePositions.Reserve(Count);
			for (const auto& SkinVertex : Packet.Skin) SourcePositions.Emplace(SkinVertex);
			Graph.QueueBufferUpload(Position,SourcePositions.GetData(),SourcePositions.Num()*sizeof(FVector3f));
		}
		AddClearUAVPass(Graph, Graph.CreateUAV(Tangent, PF_R16G16B16A16_SNORM), 0u);
		FRDGBufferRef Bones = nullptr;
		if (!Packet.Frame.BoneRows.IsEmpty())
		{
			Bones = CreateStructuredBuffer(Graph, TEXT("Probe.FinalizedBones"), sizeof(FVector4f), Packet.Frame.BoneRows.Num(),
				Packet.Frame.BoneRows.GetData(), Packet.Frame.BoneRows.Num() * sizeof(FVector4f));
		}
		if (Packet.bPipelineTiming)
		{
			Packet.FirstGPU = RHICreateRenderQuery(RQT_AbsoluteTime);
			Packet.RHIMarker = MakeShared<TAtomic<uint64>>(0);
			Graph.AddPass(RDG_EVENT_NAME("Probe.PipelineEntry"), ERDGPassFlags::None,[Marker=Packet.RHIMarker,Query=Packet.FirstGPU](FRHICommandList& Cmd)
			{
				Cmd.EnqueueLambda([Marker](FRHICommandListBase&) { Marker->Store(FPlatformTime::Cycles64()); });
				Cmd.EndRenderQuery(Query);
			});
		}
		const uint32 Particles = Packet.Data->Particles.Num();
		bool bPending = Packet.Source.IsValid();
		if (bPending) DispatchSkin(Graph,Probe,Packet,Bones,Skin,Position,0,Particles);
		FChiffonSkinStages Stages;
		Stages.BeforeVerlet = [&] { Timestamp(Graph, Packet.Verlet); };
		Stages.CompleteRenderSkin = [&]
		{
			if (bPending)
			{
				DispatchSkin(Graph,Probe,Packet,Bones,Skin,Position,Particles,Count-Particles);
				bPending = false;
			}
		};
		Timestamp(Graph, Packet.Start);
		Packet.bTeleport = AddChiffonSimulationPasses(Graph, GMaxRHIFeatureLevel, Probe.Simulation, Packet.Data, Skin, Position, Tangent, Bones,
			1.f / 60.f, !Probe.Simulation.Data.IsValid(), Packet.Frame,nullptr,Packet.bPipelineTiming ? &Stages : nullptr);
		Timestamp(Graph, Packet.End);
		if (Packet.ValidateSkin) AddEnqueueCopyPass(Graph,Packet.ValidateSkin.Get(),Skin,Count*sizeof(FVector4f));
	}
	Packet.Output = Graph.ConvertToExternalBuffer(Position);
}

bool ChiffonProbeNeedsPose()
{
	return ProbeMode.GetValueOnGameThread() != 3;
}

void CaptureChiffonFrameProbe(USkinnedMeshComponent& Component, TSharedPtr<FChiffonRenderState> State, FChiffonFrame Frame, uint64 NotificationTime, TSharedPtr<const FProbeSkinSource>& SkinCache)
{
	const int32 LOD = Component.GetPredictedLODLevel();
	const auto* Data = State->Input ? State->Input->LODs.Find(LOD) : nullptr;
	const auto* Mesh = Component.GetSkinnedAsset();
	const auto* Render = Mesh ? Mesh->GetResourceForRendering() : nullptr;
	if (!Data || !Render || !Render->LODRenderData.IsValidIndex(LOD)) return;
	const int32 Mode = ProbeMode.GetValueOnGameThread();
	const bool bValidate = Mode == 4 && ProbeValidateSkin.GetValueOnGameThread() != 0;
	if (Mode == 4)
	{
		const auto* Weights = Component.GetSkinWeightBuffer(LOD);
		if (!Weights || Frame.BoneRows.IsEmpty()) return;
		if (!SkinCache || SkinCache->WeightBuffer != Weights || SkinCache->Cook != *Data)
		{
			SkinCache = BuildSkinSource(Render->LODRenderData[LOD],*Weights,*Data,Frame.BoneRows.Num()/3);
			if (!SkinCache) return;
			UE_LOG(LogTemp,Display,TEXT("SKIN_STATIC vertices=%d particles=%d influences=%d bones=%d"),
				SkinCache->Rest.Num(),(*Data)->Particles.Num(),SkinCache->Influences.Num(),Frame.BoneRows.Num()/3);
		}
	}
	TArray<FVector3f> Positions;
	if ((Mode != 4 && ChiffonProbeNeedsPose()) || bValidate)
	{
		const auto* Weights = Component.GetSkinWeightBuffer(LOD);
		if (!Weights || !Weights->GetDataVertexBuffer()->GetWeightData() || !Render->LODRenderData[LOD].StaticVertexBuffers.PositionVertexBuffer.GetVertexData()) return;
		TArray<FMatrix44f> Matrices;
		Component.GetCurrentRefToLocalMatrices(Matrices, LOD);
		if (Matrices.IsEmpty()) return;
		USkinnedMeshComponent::ComputeSkinnedPositions(&Component, Positions, Matrices, Render->LODRenderData[LOD], *Weights);
		if (Positions.Num() != (*Data)->RenderToParticle.Num()) return;
	}

	auto Packet = MakeShared<FProbePacket>();
	Packet->Generation = GFrameCounter;
	Packet->LOD = LOD;
	Packet->Mode = Mode;
	Packet->bPipelineTiming = FParse::Param(FCommandLine::Get(),TEXT("ChiffonParticleSkinProbe"));
	if (Mode == 4) { Packet->Source = SkinCache; Packet->bPipelineTiming = true; }
	if (bValidate) Packet->ValidateSkin = MakeUnique<FRHIGPUBufferReadback>(TEXT("Probe.SkinOracle"));
	Packet->Frame = MoveTemp(Frame);
	Packet->Data = *Data;
	Packet->bClothOnly = ProbeMark.GetValueOnGameThread() != 0;
	if (Packet->bClothOnly) Packet->Frame.TeleportDistance = 4.f;
	UE_LOG(LogTemp, Display, TEXT("E1_POSE gen=%llu lod=%d id=%u boneSample=%.4f"), GFrameCounter, LOD,
		Component.GetPrimitiveSceneId().PrimIDValue, Positions.IsEmpty() ? 0.f : Positions.Last().Z);
	float Shift = 0.f;
	if (ProbeMark.GetValueOnGameThread()) Shift = (ProbeHold.GetValueOnGameThread() || (GFrameCounter & 1)) ? 75.f : -75.f;
	Packet->Shift = Shift;
	for (const FVector3f& Position : Positions)
	{
		Packet->Skin.Emplace(Position + FVector3f(Shift,0,0), 1.f);
	}
	const uint64 EnqueueTime = FPlatformTime::Cycles64();
	Packet->Enqueued = EnqueueTime;
	ENQUEUE_RENDER_COMMAND(ChiffonProbePose)([State, Packet, NotificationTime, EnqueueTime](FRHICommandListImmediate& Cmd)
	{
		Packet->RTEntry = FPlatformTime::Cycles64();
		if (State->bReleased) return;
		if (!State->FrameProbe) State->FrameProbe = MakeShared<FChiffonFrameProbe>();
		auto& Probe = *State->FrameProbe;
		if (Probe.Current && Probe.Current->Generation == Packet->Generation) return;
		for (int32 I = Probe.Timings.Num()-1; I >= 0; --I)
		{
			const auto& P = *Probe.Timings[I];
			uint64 Begin, End, EOFTime;
			if (RHIGetRenderQueryResult(P.EOFStart, EOFTime, false) && RHIGetRenderQueryResult(P.End, End, false) && RHIGetRenderQueryResult(P.Start, Begin, false))
			{
				if (P.bPipelineTiming)
				{
					uint64 First=0, Integration=0;
					if (!P.FirstGPU || !RHIGetRenderQueryResult(P.FirstGPU,First,false)) continue;
					if (P.Verlet && !RHIGetRenderQueryResult(P.Verlet,Integration,false)) continue;
					if (P.ValidateSkin)
					{
						if (!P.ValidateSkin->IsReady()) continue;
						auto* Values = static_cast<const FVector4f*>(P.ValidateSkin->Lock(P.Skin.Num()*sizeof(FVector4f)));
						float MaxParticle=0, MaxAll=0;
						uint32 Invalid=0;
						auto Error = [&](uint32 V)
						{
							const float D = FVector3f(Values[V]-P.Skin[V]).Size();
							if (!FMath::IsFinite(D)) ++Invalid;
							return D;
						};
						for (const auto& Particle : P.Data->Particles) MaxParticle=FMath::Max(MaxParticle,Error(Particle.X));
						for (int32 V=0; V<P.Skin.Num(); ++V) MaxAll=FMath::Max(MaxAll,Error(V));
						P.ValidateSkin->Unlock();
						UE_LOG(LogTemp,Display,TEXT("SKIN_ORACLE gen=%llu maxParticleCm=%.8f maxAllCm=%.8f invalid=%u"),P.Generation,MaxParticle,MaxAll,Invalid);
					}
					UE_LOG(LogTemp,Display,TEXT("SKIN_PIPE gen=%llu mode=%d enqueue=%llu rt=%llu graph=%llu rhi=%llu gpuFirst=%llu gpuSolver=%llu gpuVerlet=%llu gpuEnd=%llu skinBytes=%d"),
						P.Generation,P.Mode,P.Enqueued,P.RTEntry,P.GraphReady,P.RHIMarker->Load(),First,Begin,Integration,End,
						P.Source ? P.Frame.BoneRows.Num()*int32(sizeof(FVector4f)) : P.Skin.Num()*int32(sizeof(FVector4f)));
				}
				UE_LOG(LogTemp, Display, TEXT("E1_GPU gen=%llu mode=%d start=%llu end=%llu eof=%llu particles=%d"), P.Generation,P.Mode,Begin,End,EOFTime,P.Data->Particles.Num());
				Probe.Timings.RemoveAtSwap(I);
			}
		}
		UE_LOG(LogTemp, Display, TEXT("E1_CPU gen=%llu notifyQpc=%llu prepMs=%.4f toRTMs=%.4f"), Packet->Generation, NotificationTime,
			FPlatformTime::ToMilliseconds64(EnqueueTime-NotificationTime), FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64()-NotificationTime));
#if PLATFORM_WINDOWS
		if ((!Probe.Current || Packet->Generation % 32 == 0) && RHIGetInterfaceType() == ERHIInterfaceType::D3D12)
		{
			auto* Queue = static_cast<ID3D12CommandQueue*>(GDynamicRHI->RHIGetNativeGraphicsQueue());
			uint64 GpuTicks, CpuTicks, Frequency;
			if (Queue && SUCCEEDED(Queue->GetTimestampFrequency(&Frequency)) && SUCCEEDED(Queue->GetClockCalibration(&GpuTicks,&CpuTicks)))
			{
				UE_LOG(LogTemp,Display,TEXT("E1_CLOCK gen=%llu gpu=%llu cpu=%llu gpuHz=%llu cpuSecPerTick=%.12f"),
					Packet->Generation,GpuTicks,CpuTicks,Frequency,FPlatformTime::GetSecondsPerCycle64());
			}
		}
#endif
		Probe.Current = Packet;
		if (Packet->Mode == 0 || Packet->Mode == 2 || Packet->Mode == 4)
		{
			FRDGBuilder Graph(Cmd, RDG_EVENT_NAME("Chiffon.FinalizedPoseExperiment"));
			RunPacket(Graph, Probe, *Packet);
			Packet->GraphReady = FPlatformTime::Cycles64();
			Graph.Execute();
		}
	});
}

void MarkChiffonProbeEOF(FRDGBuilder& Graph, FChiffonRenderState& State)
{
	if (!State.FrameProbe || !State.FrameProbe->Current) return;
	auto& P = *State.FrameProbe->Current;
	if (!P.EOFStart && P.Mode != 2) Timestamp(Graph, P.EOFStart);
}

void MarkChiffonProductionSolver(FRDGBuilder& Graph, FChiffonRenderState& State, const FChiffonFrame& Frame, bool bStart)
{
	if (!State.FrameProbe || !State.FrameProbe->Current) return;
	auto& Probe = *State.FrameProbe;
	auto Packet = Probe.Current;
	if (Packet->Mode != 3 || Packet->Generation != Frame.ProbeGeneration || Packet->Frame.ProbeSerial != Frame.ProbeSerial || Packet->bPublished) return;
	if (bStart) Timestamp(Graph, Packet->Start);
	else if (Packet->Start && Packet->EOFStart)
	{
		Timestamp(Graph, Packet->End);
		Probe.Timings.Add(Packet);
		Packet->bPublished = true;
	}
}

bool PublishChiffonFrameProbe(FRDGBuilder& Graph, FChiffonRenderState& State, uint64 Generation, uint64 Serial, int32 LOD, FRDGBufferRef Position, bool& bTeleport)
{
	auto& Probe = *State.FrameProbe;
	auto Packet = Probe.Current;
	if (!Packet || Packet->Generation != Generation || Packet->Frame.ProbeSerial != Serial || Packet->LOD != LOD || (Packet->Mode != 3 && Packet->Data->RenderToParticle.Num()*3 != Position->Desc.NumElements))
	{
		UE_LOG(LogTemp, Display, TEXT("E2_MISS gt=%llu received=%llu lod=%d"), Generation, Packet ? Packet->Generation : MAX_uint64, LOD);
		return false;
	}
	if (Packet->Mode == 3) return false;
	if (!Packet->Output && Packet->Mode == 1) RunPacket(Graph, Probe, *Packet);
	if (!Packet->Output) return false;
	bTeleport = Packet->bTeleport;
	if (bTeleport) UE_LOG(LogTemp,Display,TEXT("E2_TELEPORT gen=%llu"),Generation);
	AddCopyBufferPass(Graph, Position, Graph.RegisterExternalBuffer(Packet->Output));
	if (!Packet->bPublished)
	{
		UE_LOG(LogTemp, Display, TEXT("E2_PUBLISH gen=%llu mode=%d lod=%d vertices=%d serial=%llu"), Generation,Packet->Mode,LOD,Packet->Data->RenderToParticle.Num(),Serial);
		if (Packet->Mode != 2 && Packet->EOFStart) Probe.Timings.Add(Packet);
		Packet->bPublished = true;
	}
	return true;
}
#endif
