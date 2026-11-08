#pragma once

#include "CoreMinimal.h"
#include "Animation/MeshDeformerInstance.h"
#include "PrimitiveComponentId.h"
#include "ChiffonDeformerInstance.generated.h"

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
	FPrimitiveComponentId ComponentId;
	TWeakObjectPtr<USkinnedMeshComponent> SourceComponent;
	TWeakObjectPtr<UChiffonDeformer> SourceDeformer;
	TSharedPtr<const FChiffonInstanceData, ESPMode::ThreadSafe> SimulationInput;
	TSharedPtr<FChiffonRenderState, ESPMode::ThreadSafe> RenderState;
	/** World time and frame of the previous update, so frames that skip EnqueueWork still advance the simulation. */
	double LastUpdateTime = -1.0;
	uint64 LastUpdateFrame = 0;
};
