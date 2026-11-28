#pragma once

#include "Components/SkeletalMeshComponent.h"
#include "ChiffonPreviewMeshComponent.generated.h"

UCLASS(Transient)
class UChiffonPreviewMeshComponent : public USkeletalMeshComponent
{
	GENERATED_BODY()

public:
	virtual bool ShouldUpdateTransform(bool bLODHasChanged) const override
	{
		// Cloth also uses component motion. Finalize the pose each tick even when
		// the bones stay in the reference pose during a sway-only preview.
		return (bForceRefpose && GetMeshDeformerInstance()) || Super::ShouldUpdateTransform(bLODHasChanged);
	}
};
