#pragma once

#include "CoreMinimal.h"
#include "PrimitiveComponentId.h"
#include "RenderGraphResources.h"
#include "RHIGPUReadback.h"
#include "ChiffonSimulation.h"
#include "ChiffonDeformerInstance.h"
#include "HAL/CriticalSection.h"

class FSceneInterface;

void AddChiffonFollowPass(FRDGBuilder& Graph, ERHIFeatureLevel::Type Level, ERDGPassFlags Flags, int32 Count,
	FRDGBufferRef Bindings, FRDGBufferRef Skin, FRDGBufferRef Positions, FRDGBufferRef Tangents);

// Owned by one deformer instance. Render commands retain it until their work completes.
// All fields below are accessed only on the render thread.
struct FChiffonRenderState
{
#if WITH_EDITOR
	TSharedPtr<struct FChiffonFrameProbe> FrameProbe;
	TSharedPtr<struct FChiffonEarlyMeasurements> EarlyMeasurements;
	TSharedPtr<struct FChiffonCpuReadback> CpuReadback;
#endif
	TSharedPtr<const FChiffonInstanceData, ESPMode::ThreadSafe> Input;
	FChiffonSimulationState Simulation;
	TSharedPtr<struct FChiffonEarlySkin> EarlySkin;
	bool bLastUsedMorph = true;
	bool bLastWasCPU = false;
	uint64 LastPublishedPose = MAX_uint64;
	uint64 LastEarlyAttempt = MAX_uint64;
	FName EarlyReason;
	TRefCountPtr<FRDGPooledBuffer> ParticlePositions;
	TRefCountPtr<FRDGPooledBuffer> PreviousParticlePositions;
	uint32 VertexCount = 0;
	int32 LODIndex = INDEX_NONE;
	const void* MeshIdentity = nullptr;
	uint64 LastFrame = MAX_uint64;
	bool bReleased = false;
	mutable FCriticalSection ExecutionMutex;
	struct FExecution
	{
		EChiffonSolverMode Requested = EChiffonSolverMode::GPUAuto;
		EChiffonAsyncCompute Queue = EChiffonAsyncCompute::Auto;
		FName Actual, Reason, QueueReason;
		bool bAsync = false;
	} Execution;
#if WITH_EDITOR
	// Only this mailbox crosses threads; render resources below stay render-thread owned.
	mutable FCriticalSection PreviewPerformanceMutex;
	FChiffonPreviewPerformance PreviewPerformance;
	TArray<FChiffonPreviewFrame> ReadyFrames;
	struct FRecordedGeometry
	{
		TRefCountPtr<FRDGPooledBuffer> Position, Tangent;
		ERDGPassFlags SkinFlags = ERDGPassFlags::Compute;
		bool bSeparateSkin = false;
	};
	TArray<FRecordedGeometry> Recording;
	uint64 RecordingRun = 0;
	bool bWasReplaying = false;
	TSharedPtr<struct FChiffonTimingMonitor> TimingMonitor;
#endif
#if !UE_BUILD_SHIPPING
	TUniquePtr<FRHIGPUBufferReadback> PositionReadback;
	TUniquePtr<FRHIGPUBufferReadback> PreviousReadback;
	uint32 ReadbackVertexCount = 0;
	int32 ValidationRequest = 0;
	FRenderQueryPoolRHIRef ProfilePool;
	TArray<FRHIPooledRenderQuery> ProfileQueries;
	TArray<TPair<FRenderQueryRHIRef,FRenderQueryRHIRef>> EarlyProfileQueries;
	TArray<float> ProfileDeltas;
	TArray<float> ProfileFrameGpu;
	int32 ProfileRequest = 0;

#endif
};

void EnqueueChiffonEarlySolver(TSharedPtr<FChiffonRenderState> State, int32 LOD, float Delta, FChiffonFrame Frame);
void RegisterChiffonComputeSystem();
void UnregisterChiffonComputeSystem();
void EnqueueChiffonSkinning(FSceneInterface* Scene, FPrimitiveComponentId ComponentId,
	TSharedPtr<FChiffonRenderState, ESPMode::ThreadSafe> State, float DeltaSeconds, FChiffonFrame Frame, FSimpleDelegate Fallback);
