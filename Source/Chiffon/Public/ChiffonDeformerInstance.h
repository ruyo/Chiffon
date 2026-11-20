#pragma once

#include "CoreMinimal.h"
#include "Animation/MeshDeformerInstance.h"
#include "PrimitiveComponentId.h"
#include "ChiffonDeformerInstance.generated.h"

/** Most recent half-second window of this preview character's complete Chiffon GPU work. */
struct FChiffonPreviewPerformance
{
	double AverageMs = 0;
	double PeakMs = 0;
	double UpdatedAt = 0;
	uint32 Particles = 0;
	uint32 OriginalParticles = 0;
	uint32 Samples = 0;
	bool bSupported = true;
};

struct FChiffonFrameBindings;
struct FChiffonRenderState;
struct FChiffonInstanceData;
class USkinnedMeshComponent;
class UChiffonDeformer;

UCLASS()
class CHIFFON_API UChiffonDeformerInstanceSettings : public UMeshDeformerInstanceSettings
{
	GENERATED_BODY()
};

UCLASS(Transient)
class CHIFFON_API UChiffonDeformerInstance : public UMeshDeformerInstance
{
	GENERATED_BODY()

public:
	void Initialize(USkinnedMeshComponent* Component, UChiffonDeformer* Deformer);
#if WITH_EDITOR
	void SetCollectPreviewPerformance(bool bEnabled) { bCollectPreviewPerformance = bEnabled; }
	FChiffonPreviewPerformance GetPreviewPerformance() const;
#endif
	UChiffonDeformer* GetSourceDeformer() const;
	virtual void AllocateResources() override;
	virtual void ReleaseResources() override;
	virtual void BeginDestroy() override;
	virtual void EnqueueWork(const FEnqueueWorkDesc& InDesc) override;
	virtual EMeshDeformerOutputBuffer GetOutputBuffers() const override;
	virtual UMeshDeformerInstance* GetInstanceForSourceDeformer() override { return this; }

#if WITH_EDITORONLY_DATA
	virtual bool RequestReadbackDeformerGeometry(TUniquePtr<FMeshDeformerGeometryReadbackRequest> InRequest) override { return false; }
#endif

private:
#if WITH_EDITOR
	bool bCollectPreviewPerformance = false;
#endif
	TSharedPtr<FChiffonFrameBindings> FrameBindings;
	FPrimitiveComponentId ComponentId;
	TWeakObjectPtr<USkinnedMeshComponent> SourceComponent;
	TWeakObjectPtr<UChiffonDeformer> SourceDeformer;
	TSharedPtr<const FChiffonInstanceData, ESPMode::ThreadSafe> SimulationInput;
	TSharedPtr<FChiffonRenderState, ESPMode::ThreadSafe> RenderState;
	/** World time and frame of the previous update, so frames that skip EnqueueWork still advance the simulation. */
	double LastUpdateTime = -1.0;
	uint64 LastUpdateFrame = 0;
};
