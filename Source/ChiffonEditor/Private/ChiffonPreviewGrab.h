#pragma once

#include "CoreMinimal.h"

class UChiffonDeformer;
struct FChiffonCookedData;

// Returns the movable particle and displayed contact point in component space.
int32 PickChiffonGrabParticle(const UChiffonDeformer& Asset, const FChiffonCookedData& Data,
	const TArray<FIntVector>& Triangles, const TArray<FVector3f>& Positions, const FRay3d& Ray,
	bool bPressSoftBodies, FVector& OutPoint);
