#pragma once

#include "CoreMinimal.h"

#if WITH_EDITOR
/** Component-space offset from the grab center when this particle joined the grip. Also uploaded to the GPU. */
struct FChiffonPreviewGrabPoint
{
	FVector3f Offset = FVector3f::ZeroVector;
	int32 Particle = INDEX_NONE;
	float Weight = 0.f;
};
static_assert(sizeof(FChiffonPreviewGrabPoint) == 20);
#endif
