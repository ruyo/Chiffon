#pragma once
#include "ChiffonDeformerInstance.h"
#include "GPUProfiler.h"
#include "ChiffonExecution.h"
class UAnimationAsset;

struct FChiffonWholeFrameTicket
{
	FRHIGPUFrameTimeHistory::FState Cursor;
	std::atomic<bool> Ready{false};
};

struct FChiffonGraphPoint : FChiffonPreviewFrame
{
	double UpdatedAt = 0, FrameMs = -1, GpuMs = -1;
	TSharedPtr<FChiffonWholeFrameTicket> Ticket;
};

TSharedPtr<FChiffonWholeFrameTicket> MarkChiffonViewportFrame();

struct FChiffonComparison
{
	uint64 Run = 0, LastTick = MAX_uint64;
	int32 Step = INDEX_NONE;
	static constexpr int32 Warmup = 12;
	int32 Count = 0;
	int32 End() const { return 3 * Count; }
	bool Prepare(int32 VertexCount);
	float AnimationStart = 0, SwayStart = 0, PlaySpeed = 0, SwaySpeed = 0, SavedFOV = 0;
	bool bPlaying = false, bReference = false;
	float SwayAmount = 0;
	FIntPoint ViewSize;
	FVector Camera;
	FRotator Rotation;
	TWeakObjectPtr<UAnimationAsset> Animation;
	TWeakObjectPtr<UChiffonDeformerInstance> Instance;
	EChiffonSolverMode RequestedMode{};
	EChiffonAsyncCompute RequestedQueue{};
	FName ActualMode;
	bool bActualAsync = false;
	double StartedAt = 0;
	TArray<double> Gpu, Wall, Delta;
	double OffMedian = 0, OnMedian = 0, Median = 0, P95 = 0, Noise = 0, WallDelta = 0;
	FString Status;
	bool Active() const { return Step >= 0; }
	bool Summarize();
};
