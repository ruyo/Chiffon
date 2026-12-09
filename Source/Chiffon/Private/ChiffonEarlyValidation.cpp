#if WITH_EDITOR
#include "ChiffonEarlyValidation.h"
#include "ChiffonCpuSolver.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
THIRD_PARTY_INCLUDES_START
#include <d3d12.h>
THIRD_PARTY_INCLUDES_END
#include "Windows/HideWindowsPlatformTypes.h"
#endif

// Early-path validation for tagged components (ChiffonValidateEarly) and the CPU Async output check.
// All state belongs to the render thread.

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
#endif
