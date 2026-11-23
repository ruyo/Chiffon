#pragma once

#include "CoreMinimal.h"
#include "ChiffonExecution.generated.h"

UENUM(BlueprintType)
enum class EChiffonSolverMode : uint8
{
	GPUAuto UMETA(DisplayName="GPU Auto"),
	GPUNormal UMETA(DisplayName="GPU Normal"),
	GPUEarly UMETA(DisplayName="GPU Early"),
	CPUAsync UMETA(DisplayName="CPU Async")
};

UENUM(BlueprintType)
enum class EChiffonAsyncCompute : uint8 { Auto, On, Off };

inline int32 ClampChiffonMaxUpdatesPerFrame(int32 Value)
{
	return FMath::Clamp(Value, 1, 4);
}

// Resolve scheduling once from the requested mode and dependencies known to the game thread.
// The renderer can still publish GPU Normal if the finalized pose is superseded.
inline EChiffonSolverMode ResolveChiffonSolver(EChiffonSolverMode Requested, bool bPhysicsMorph)
{
	if (bPhysicsMorph && Requested != EChiffonSolverMode::CPUAsync) return EChiffonSolverMode::GPUNormal;
	return Requested == EChiffonSolverMode::GPUAuto ? EChiffonSolverMode::GPUEarly : Requested;
}
