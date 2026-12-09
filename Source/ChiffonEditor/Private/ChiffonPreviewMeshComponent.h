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
		// Evaluate once more after clearing the last manual morph in reference pose.
		return (bForceRefpose && (GetMeshDeformerInstance() || !ActiveMorphTargets.IsEmpty())) ||
			Super::ShouldUpdateTransform(bLODHasChanged);
	}
};
