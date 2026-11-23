#if WITH_EDITOR
#include "ChiffonPreviewTiming.h"
#include "ChiffonRender.h"
#include "GPUProfiler.h"

#if HAS_GPU_STATS && WITH_RHI_BREADCRUMBS
namespace
{
using namespace UE::RHI::GPUProfiler;

// The GPU profiler deletes a per-scope stat after delivering every queue's result.
class FChiffonTimingStat final : public FGPUStat
{
public:
	explicit FChiffonTimingStat(TSharedRef<FChiffonGpuTime> InData)
		: FGPUStat(TEXT("ChiffonTiming"), TEXT("Chiffon timing"), nullptr), Data(MoveTemp(InData))
	{
		bEmitToEngineStats = false;
	}
	~FChiffonTimingStat() { Data->Complete.store(true, std::memory_order_release); }

	EOnTimingResultsAction OnTimingResults(FQueue Queue, double Busy, double Idle, double Wait) override
	{
		if (Queue.GPU == 0 && Queue.Type == FQueue::EType::Graphics)
		{
			Data->GraphicsBusy += Busy;
			Data->GraphicsWait += Wait;
		}
		if (Queue.GPU == 0 && Queue.Type == FQueue::EType::Compute)
		{
			Data->ComputeBusy += Busy;
			Data->ComputeWait += Wait;
		}
		return EOnTimingResultsAction::Delete;
	}
private:
	TSharedRef<FChiffonGpuTime> Data;
};
}

TSharedPtr<FChiffonGpuTime> BeginChiffonTiming(FRDGBuilder& Graph, FChiffonTimingScope& Scope)
{
	constexpr auto Flags = ERDGScopeFlags::Stat | ERDGScopeFlags::AlwaysEnable;
	if (!Graph.ShouldAllocScope(Scope, Flags)) return nullptr;
	auto Data = MakeShared<FChiffonGpuTime>();
	UE::RHI::GPUProfiler::FGPUStat* Stat = new FChiffonTimingStat(Data);
	RDG_EVENT_SCOPE_CONSTRUCT(Scope, Graph, true, Flags, Stat, TEXT("ChiffonTiming"), nullptr);
	return Data;
}
#endif

void FChiffonTimingMonitor::Collect(FChiffonRenderState& State, bool bLog)
{
	const double Now = FPlatformTime::Seconds();
	for (int32 I = 0; I < Pending.Num();)
	{
		const auto& Frame = Pending[I];
		if (!Frame.Output->Complete.load(std::memory_order_acquire) ||
			(Frame.Early && !Frame.Early->Complete.load(std::memory_order_acquire)))
		{
			++I;
			continue;
		}
		const auto& Out = *Frame.Output;
		const auto* Early = Frame.Early.Get();
		const double GB = Out.GraphicsBusy + (Early ? Early->GraphicsBusy : 0);
		const double CB = Out.ComputeBusy + (Early ? Early->ComputeBusy : 0);
		const double GW = Out.GraphicsWait + (Early ? Early->GraphicsWait : 0);
		const double CW = Out.ComputeWait + (Early ? Early->ComputeWait : 0);
		if (bLog)
			UE_LOG(LogTemp, Display, TEXT("CHIFFON_COST frame=%llu solver=%s async=%d gfxBusy=%.6f computeBusy=%.6f gfxWait=%.6f computeWait=%.6f cpuSolve=%.6f renderWait=%.6f earlyGfxWait=%.6f earlyComputeWait=%.6f outputGfxWait=%.6f outputComputeWait=%.6f"),
				Frame.Frame, *Frame.Solver.ToString(), Frame.bAsync, GB, CB, GW, CW, Frame.CpuSolve, Frame.RenderWait,
				Early ? Early->GraphicsWait : 0.0, Early ? Early->ComputeWait : 0.0, Out.GraphicsWait, Out.ComputeWait);

		{
			FScopeLock Lock(&State.PreviewPerformanceMutex);
			// A closed or hidden editor must not accumulate an unbounded mailbox.
			if (State.ReadyFrames.Num() >= 128) State.ReadyFrames.RemoveAt(0, 64, EAllowShrinking::No);
			auto& Point = State.ReadyFrames.AddDefaulted_GetRef();
			Point.Frame = Frame.Frame;
			Point.ComparisonRun = Frame.ComparisonRun;
			Point.ComparisonStep = Frame.ComparisonStep;
			Point.bReplayed = Frame.bReplayed;
			Point.Solver = Frame.Solver;
			Point.bAsync = Frame.bAsync;
			Point.ClothMs = GB + CB;
			Point.GraphicsWait = GW;
			Point.ComputeWait = CW;
			if (Frame.Solver == FName(TEXT("CPU Async")))
			{
				Point.CpuMs = Frame.CpuSolve;
				Point.RenderWait = Frame.RenderWait;
			}
		}
		if (WindowStart == 0 || Window.Solver != Frame.Solver || Window.bAsync != Frame.bAsync)
		{
			Window = {};
			WindowStart = Now;
			Window.Solver = Frame.Solver;
			Window.bAsync = Frame.bAsync;
		}
		Window.GraphicsBusyMs += GB;
		Window.ComputeBusyMs += CB;
		Window.GraphicsWaitMs += GW;
		Window.ComputeWaitMs += CW;
		Window.CpuSolveMs += Frame.CpuSolve;
		Window.RenderWaitMs += Frame.RenderWait;
		Window.PeakMs = FMath::Max(Window.PeakMs, GB + CB);
		Window.Particles = Frame.Particles;
		Window.OriginalParticles = Frame.OriginalParticles;
		++Window.Samples;
		Pending.RemoveAt(I);
	}
	if (Now - WindowStart >= .5 && Window.Samples)
	{
		auto Result = Window;
		Result.UpdatedAt = Now;
		Result.GraphicsBusyMs /= Result.Samples;
		Result.ComputeBusyMs /= Result.Samples;
		Result.AverageMs = Result.GraphicsBusyMs + Result.ComputeBusyMs;
		Result.GraphicsWaitMs /= Result.Samples;
		Result.ComputeWaitMs /= Result.Samples;
		Result.CpuSolveMs /= Result.Samples;
		Result.RenderWaitMs /= Result.Samples;
		FScopeLock Lock(&State.PreviewPerformanceMutex);
		State.PreviewPerformance = Result;
		WindowStart = 0;
		Window = {};
	}
}
#endif
