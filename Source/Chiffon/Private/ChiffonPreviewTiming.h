#pragma once

#if WITH_EDITOR
#include "ChiffonDeformerInstance.h"
#include "RenderGraphBuilder.h"

struct FChiffonRenderState;
struct FChiffonGpuTime
{
	double GraphicsBusy = 0, ComputeBusy = 0, GraphicsWait = 0, ComputeWait = 0;
	std::atomic<bool> Complete{false};
};

struct FChiffonFrameTime
{
	uint64 Frame = 0, ComparisonRun = 0;
	int32 ComparisonStep = INDEX_NONE;
	bool bReplayed = false;
	TSharedPtr<FChiffonGpuTime> Early, Output;
	FName Solver;
	bool bAsync = false;
	double CpuSolve = 0, RenderWait = 0;
	uint32 Particles = 0, OriginalParticles = 0;
};

struct FChiffonTimingMonitor
{
	TArray<FChiffonFrameTime> Pending;
	FChiffonPreviewPerformance Window;
	double WindowStart = 0;

	void Collect(FChiffonRenderState& State, bool bLog);
};

#if HAS_GPU_STATS && WITH_RHI_BREADCRUMBS
using FChiffonTimingScope = TOptional<TRDGEventScopeGuard<FRDGScope_RHI>>;
TSharedPtr<FChiffonGpuTime> BeginChiffonTiming(FRDGBuilder& Graph, FChiffonTimingScope& Scope);
#endif
#endif
