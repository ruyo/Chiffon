#pragma once

#include "ChiffonSimulation.h"

DECLARE_LOG_CATEGORY_EXTERN(LogChiffonSolver, Log, All);

#if !UE_BUILD_SHIPPING
/**
 * Optional solver diagnostics behind the chiffon.* debug console variables: GPU readback checks, debug drawing,
 * edge pass timing and vertex tracking. They only read solver results; nothing here changes the simulation.
 */
namespace ChiffonDiagnostics
{
/** Solver modes that the readback report prints or depends on. */
struct FModes
{
	int32 ContactSolver, ClothContacts, Collision, Iterations, SolverMode, Tethers;
};
/** True when chiffon.ValidateSolver asks for a sample that this state has not produced yet. */
bool WantsReadback(const FChiffonSimulationState& State);
void ConsumeReadback(FChiffonSimulationState& State, const FModes& Modes);
void EnqueueReadback(FRDGBuilder& GraphBuilder, FChiffonSimulationState& State, const TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe>& Data,
	const FChiffonFrame& Frame, FRDGBufferRef Totals, FRDGBufferRef SkinPositions, FRDGBufferRef Position, FRDGBufferRef Targets,
	FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents);
void LogTiming(const FChiffonSimulationData& Data, const FChiffonStepPlan& Plan, bool bNewFrame, float DeltaSeconds, double Move, int32 MaxUpdates);
/** chiffon.LogTiming 2: logs the rendered positions of a free, a half-pinned and a pinned vertex. */
void TrackVertices(FRDGBuilder& GraphBuilder, FChiffonSimulationState& State, const FChiffonSimulationData& Data, const FChiffonFrame& Frame, FRDGBufferRef OutputPositions);
void ConsumeEdgeProfile(FChiffonSimulationState& State);
/** Returns whether the edge passes of this frame are timed. */
bool BeginEdgeProfile(FChiffonSimulationState& State, uint32 Ticks, uint32 NumSubsteps, uint32 SolvesPerSubstep, uint32 EdgeLeafBase);
}
#endif
