#include "ChiffonFrameGraph.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

#if HAS_GPU_STATS && WITH_RHI_BREADCRUMBS
namespace
{
class FViewportFrameStat final : public UE::RHI::GPUProfiler::FGPUStat
{
public:
	explicit FViewportFrameStat(TSharedRef<FChiffonWholeFrameTicket> InTicket)
		: FGPUStat(TEXT("ChiffonViewportFrame"), TEXT("Chiffon viewport frame"), nullptr), Ticket(MoveTemp(InTicket))
	{ bEmitToEngineStats = false; }

	EOnTimingResultsAction OnTimingResults(UE::RHI::GPUProfiler::FQueue, double, double, double) override
	{ return EOnTimingResultsAction::Delete; }

	~FViewportFrameStat()
	{
		// UE 5.8 ProcessFrame destroys this frame's stats immediately before pushing its whole-GPU time.
		// The next readable entry is therefore ours. A disjoint cursor must be discarded.
		uint64 Cycles;
		while (Ticket->Cursor.PopFrameCycles(Cycles) != FRHIGPUFrameTimeHistory::EResult::Empty) {}
		Ticket->Ready.store(true, std::memory_order_release);
	}
private:
	TSharedRef<FChiffonWholeFrameTicket> Ticket;
};
}
#endif

TSharedPtr<FChiffonWholeFrameTicket> MarkChiffonViewportFrame()
{
#if HAS_GPU_STATS && WITH_RHI_BREADCRUMBS
	auto Ticket = MakeShared<FChiffonWholeFrameTicket>();
	ENQUEUE_RENDER_COMMAND(ChiffonViewportFrame)([Ticket](FRHICommandListImmediate& Cmd)
	{
		RHI_BREADCRUMB_EVENT_PRIVATE_IMPL(Cmd, static_cast<UE::RHI::GPUProfiler::FGPUStat*>(new FViewportFrameStat(Ticket)), true, TEXT("ChiffonViewportFrame"), nullptr);
	});
	return Ticket;
#else
	return nullptr;
#endif
}

bool FChiffonComparison::Summarize()
{
	TArray<double> Baseline, Live, Jitter, FrameDifference;
	Delta.Reset();
	// Discard the transition frames at the same positions in every leg.
	for (int32 I = 12; I < Count; ++I)
	{
		if (Gpu[I] < 0 || Gpu[Count+I] < 0 || Gpu[2*Count+I] < 0 ||
			Wall[I] < 0 || Wall[Count+I] < 0 || Wall[2*Count+I] < 0)
		{
			Delta.Reset();
			return false;
		}
		const double B = (Gpu[Count+I] + Gpu[2*Count+I]) * .5;
		Baseline.Add(B);
		Live.Add(Gpu[I]);
		Delta.Add(Gpu[I] - B);
		Jitter.Add(FMath::Abs(Gpu[Count+I] - Gpu[2*Count+I]));
		FrameDifference.Add(Wall[I] - (Wall[Count+I]+Wall[2*Count+I])*.5);
	}
	auto Percentile = [](TArray<double> V, double P)
	{
		V.Sort();
		return FMath::Lerp(V[FMath::FloorToInt((V.Num()-1)*P)], V[FMath::CeilToInt((V.Num()-1)*P)], FMath::Frac((V.Num()-1)*P));
	};
	OffMedian = Percentile(Baseline,.5);
	OnMedian = Percentile(Live,.5);
	Median = Percentile(Delta,.5);
	P95 = Percentile(Delta,.95);
	Noise = Percentile(Jitter,.95);
	WallDelta = Percentile(FrameDifference,.5);
	return true;
}
