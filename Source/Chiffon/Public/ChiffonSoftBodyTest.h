#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS
class UChiffonDeformer;
class USkinnedMeshComponent;

struct FChiffonSoftTestStep
{
	TArray<FVector4f> Skin;
	TArray<FVector4f> BoneRows;
	FVector ComponentLocation = FVector::ZeroVector;
	float DeltaSeconds = 1.f / 60;
	int32 PressGroup = INDEX_NONE;
	FVector4f Sphere = FVector4f(0,0,0,0);
	bool bReset = false;
};

struct FChiffonSoftTestReadback
{
	TArray<FVector3f> Surface;
	/** Strength-scaled spring translation per card, before applying the particle mask. */
	TArray<FVector3f> SwingOffsets;
	float MinJacobian = 1, MaxVolumeError = 0;
	double GpuMilliseconds = 0;
};

/** Exercise cooked LOD 0 through the normal snapshot, frame bindings and RDG solver. */
CHIFFON_API bool RunChiffonSoftBodyFixture(const UChiffonDeformer& Asset, const USkinnedMeshComponent& Component,
	const TArray<FChiffonSoftTestStep>& Steps, TArray<FChiffonSoftTestReadback>& Result);
CHIFFON_API bool RunChiffonSoftQueueFixture(const UChiffonDeformer& Asset, const USkinnedMeshComponent& Component,
	const TArray<FChiffonSoftTestStep>& Steps, TArray<FVector3f>& Surface);
#endif
