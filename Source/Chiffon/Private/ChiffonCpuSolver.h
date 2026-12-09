#pragma once

#include "ChiffonSimulation.h"
#include "Tasks/Task.h"

struct FChiffonCpuResult
{
	TArray<FVector3f> Positions, Previous, Targets, FrameTargets, PreviousOffsets;
	TArray<FVector4f> ParticleOffsets;
	FTransform Transform;
	FChiffonStepClock Clock;
	bool bReset = false, bUsedMorphTargets = false;
	/** FChiffonFrame::ResetSerial this history was solved with. */
	uint32 ResetSerial = 0;
#if WITH_EDITOR
	double SolveMs = 0;
	int32 MorphCheckVertex = INDEX_NONE;
	FVector3f MorphCheckTarget = FVector3f::ZeroVector;
	float MorphCheckDelta = 0;
#endif
};

struct FChiffonCpuJob
{
	int32 LOD = INDEX_NONE;
	TSharedPtr<const FChiffonSimulationData> Data;
	UE::Tasks::TTask<TSharedPtr<const FChiffonCpuResult>> Task;
};

struct FChiffonCpuContext;
void PrepareChiffonCpu(TSharedPtr<FChiffonCpuContext>& Context, const USkinnedMeshComponent& Component,
	const FChiffonInstanceData& Input, FChiffonFrame& Frame, float Delta, bool bPublish);
bool ChiffonSameSolverInputs(const FChiffonFrame& A, const FChiffonFrame& B);

class FSkeletalMeshLODRenderData;
class FSkinWeightVertexBuffer;
TSharedPtr<const FChiffonCpuSkinData> ReadChiffonSkinData(const FSkeletalMeshLODRenderData& LOD, const FSkinWeightVertexBuffer& Weights, const FChiffonSimulationData& Data);

struct FChiffonContactEdge
{
	uint32 A, B, Group;
	bool bQuery;
	FVector3f Low, High;
};

struct FChiffonCpuScratch
{
	TArray<FVector3f> Surface;
	TArray<FVector3f> MorphDeltas;
	TArray<int32> ActiveVertices;
	TArray<FVector3f> SkinNormals;
	TArray<float> Mass, Radius, SkinStrengths;
	TArray<float> Lambdas;
	TArray<FVector3f> EdgeLambdas, PoseLambdas, Anchor, CoarseDisplacement;
	TArray<FChiffonContactEdge> Edges;
	TArray<FVector3f> Push;
	TBitArray<> FromSkin;
	TMultiMap<FIntVector, int32> Grid;
};

TSharedPtr<const FChiffonCpuResult> SolveChiffonCpu(const FChiffonSimulationData& Data, const FChiffonCpuSkinData& Source,
	const TArray<uint32>& Border, const FChiffonFrame& Frame, float Delta, const FChiffonCpuResult* Last,
	bool bSimulate, bool bCollide, bool bAllowParallel, FChiffonCpuScratch* Scratch = nullptr);
