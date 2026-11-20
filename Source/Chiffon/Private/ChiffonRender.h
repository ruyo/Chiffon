#pragma once

#include "CoreMinimal.h"
#include "PrimitiveComponentId.h"
#include "RenderGraphResources.h"
#include "RHIGPUReadback.h"
#include "ChiffonSimulation.h"
#include "ChiffonDeformerInstance.h"
#include "HAL/CriticalSection.h"

class FSceneInterface;

// Owned by one deformer instance. Render commands retain it until their work completes.
// All fields below are accessed only on the render thread.
struct FChiffonRenderState
{
	TSharedPtr<const FChiffonInstanceData, ESPMode::ThreadSafe> Input;
	FChiffonSimulationState Simulation;
	TRefCountPtr<FRDGPooledBuffer> ParticlePositions;
	TRefCountPtr<FRDGPooledBuffer> PreviousParticlePositions;
	uint32 VertexCount = 0;
	int32 LODIndex = INDEX_NONE;
	const void* MeshIdentity = nullptr;
	uint64 LastFrame = MAX_uint64;
	bool bReleased = false;
#if WITH_EDITOR
	// Only this mailbox crosses threads; render resources below stay render-thread owned.
	mutable FCriticalSection PreviewPerformanceMutex;
	FChiffonPreviewPerformance PreviewPerformance;
	struct FPreviewQuery
	{
		FRHIPooledRenderQuery Begin, End;
		bool bPending = false;
		uint32 Particles = 0, OriginalParticles = 0;
	};
	FRenderQueryPoolRHIRef PreviewQueryPool;
	FPreviewQuery PreviewQueries[8];
	double PreviewWindowStart = 0, PreviewSumMs = 0, PreviewPeakMs = 0;
	uint32 PreviewSamples = 0, PreviewParticleCount = 0, PreviewOriginalParticleCount = 0;
#endif
#if !UE_BUILD_SHIPPING
	TUniquePtr<FRHIGPUBufferReadback> PositionReadback;
	TUniquePtr<FRHIGPUBufferReadback> PreviousReadback;
	uint32 ReadbackVertexCount = 0;
	int32 ValidationRequest = 0;
	FRenderQueryPoolRHIRef ProfilePool;
	TArray<FRHIPooledRenderQuery> ProfileQueries;
	TArray<float> ProfileDeltas;
	TArray<float> ProfileFrameGpu;
	int32 ProfileRequest = 0;

#endif
};

void RegisterChiffonComputeSystem();
void UnregisterChiffonComputeSystem();
void EnqueueChiffonSkinning(FSceneInterface* Scene, FPrimitiveComponentId ComponentId,
	TSharedPtr<FChiffonRenderState, ESPMode::ThreadSafe> State, float DeltaSeconds, FChiffonFrame Frame, FSimpleDelegate Fallback);
