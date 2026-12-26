#pragma once

#include "ChiffonSimulation.h"
#include "ChiffonSimulationShader.h"

/**
 * Records one frame of the GPU solver: history and clock, the frame's buffers, collision setup, then
 * ticks > substeps > iterations of dispatches, and finally the render output. Each stage reads the
 * choices made before it from the members; the dispatches go to RDG or to the dedicated D3D12 queue.
 */
class FChiffonSolverRecorder
{
public:
	FChiffonSolverRecorder(FRDGBuilder& InGraphBuilder, ERHIFeatureLevel::Type InFeatureLevel, FChiffonSimulationState& InState,
		TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe> InData, const FChiffonFrame& InFrame, FChiffonSkinStages* InSkinStages)
		: GraphBuilder(InGraphBuilder), FeatureLevel(InFeatureLevel), State(InState), Data(MoveTemp(InData)), Frame(InFrame), SkinStages(InSkinStages)
	{
	}

	bool Record(FRDGBufferRef SkinPositions, FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents, FRDGBufferRef BoneRows,
		float DeltaSeconds, bool bReset, FRDGBufferRef* OutContactCounters, FRDGBufferRef DisplaySkin);

private:
	static constexpr uint32 ThreadGroupSize = FChiffonSimulationCS::ThreadGroupSize;
	static constexpr uint32 MaxEdgeCandidates = FChiffonSimulationCS::MaxEdgeCandidates;
	static int32 ClothContactMode();
	void PrepareHistory(bool& bReset);
	void AdvanceClock(float DeltaSeconds);
	FRDGBufferSRVRef UploadFrame(const TArray<FVector4f>& Array, const TCHAR* Name);
	void BindSoftBody(FRDGBufferRef BoneRows);
	void BindSoftLump();
	void BindFrame(FRDGBufferRef SkinPositions, FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents, FRDGBufferRef DisplaySkin, bool bReset);
	void ChooseCollision();
	void BindCollision(FRDGBufferRef BoneRows, bool bReset);
	void ChooseSolver();
	void Pass(int32 Type, uint32 Count, uint32 Start = 0);
	void StartFrame();
	void TransferLODHistory();
	struct FTriangleHash
	{
		FIntPoint Faces = FIntPoint::ZeroValue;
		FRDGBufferUAVRef Heads = nullptr, Links = nullptr, Cells = nullptr;
		uint32 Mask = 0, Capacity = 0;
	};
	void BindHash(const FTriangleHash& Hash);
	void BuildHash(const FTriangleHash& Hash);
	void BuildClothContacts();
	void SolveClothContacts();
	void ApplyInertia(float FrameFraction);
	void RunTick(uint32 Tick);
	void RunWarmup();
	void RunSubstep(uint32 Tick, int32 Sub);
	void RunIteration(int32 Iteration, int32 Sub);
	void RunMeshContacts(int32 Iteration);
	void RunStrainLimit();
	void ApplyCoarseStretchLevel(int32 Level);
	void RunSoftVolume(int32 Sub);
	void LogFrame() const;
	void FinishFrame(FRDGBufferRef SkinPositions, FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents);
#if WITH_EDITOR
	void PrepareGrab();
	void ApplyGrab(bool bDisplay, bool bIncludeNeighbors = false);
#endif

	FRDGBuilder& GraphBuilder;
	const ERHIFeatureLevel::Type FeatureLevel;
	FChiffonSimulationState& State;
	const TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe> Data;
	const FChiffonFrame& Frame;
	FChiffonSkinStages* const SkinStages;
	ERDGPassFlags PassFlags = ERDGPassFlags::None;
	FChiffonSimulationCS::FParameters Common;

	// Mesh sizes for this frame.
	uint32 ParticleCount = 0, DistanceCount = 0, ConstraintCount = 0;
	int32 NumConstraintColors = 0;

	// History and clock.
	FVector Displacement = FVector::ZeroVector;
	FVector3f FrameShift = FVector3f::ZeroVector;
	// This frame's turn of the component as a rotation vector in component space (new = Turn applied to old),
	// and whether any group takes part of it (Rotation Inertia).
	ChiffonSolverMath::FComponentTurn FrameTurn;
	float FrameDelta = 0.f;
	bool bTurn = false, bBackstop = false, bRunSolver = false;
	bool bTeleport = false, bEnabled = true, bRequestedReset = false;
	int32 WarmupTicks = 0;
	const TArray<int32>* Transfer = nullptr;
	FRDGBufferRef OldPosition = nullptr, OldPrevious = nullptr, OldTargets = nullptr;
	FRDGBufferRef OldSoftInterior = nullptr, OldSoftPrevious = nullptr, OldSoftOffsets = nullptr;
	FChiffonStepPlan Plan;
	uint32 Ticks = 0;

	// Frame buffers. Position is the current particle buffer: fused passes swap it with StrainScratch.
	FRDGBufferRef Targets = nullptr, Totals = nullptr, Position = nullptr, PersistentPosition = nullptr, StrainScratch = nullptr;
	FRDGBufferUAVRef ShapeCorrections = nullptr;

	// Soft bodies.
	bool bSoftBody = false, bHasSoftViscosity = false, bSoftLump = false, bFreshSoftLump = false;
	uint32 NumSoftParticles = 0;
	int32 MaxSubsteps = 1;
	TArray<int32, TInlineAllocator<16>> LocalVolumeIterationsBySubstep;
	FRDGBufferRef SoftOffsetsBuffer = nullptr, PrevSoftOffsetsBuffer = nullptr;

	// Collision.
	bool bCollisionEnabled = true, bTriangles = false, bMovingSurfaces = false, bSkinnedContacts = false;
	bool bClothContacts = false, bStableContacts = false, bClothEdges = false, bEdgeManifold = false;
	FIntPoint ClothQueries = FIntPoint::ZeroValue;
	bool bCandidateCache = false, bCompactCollision = false, bGroupBounds = false, bInitFrameSkin = false;
	FTriangleHash SurfaceHash, SkinHash;
	bool bSplitHash = false;
	int32 MeshSweeps = 0;
	uint32 BodyVertexCount = 0, SurfaceVertexCount = 0;
	int32 WorkStatsRequest = 0;
	bool bRecordCollisionWork = false, bProfileEdges = false, bProfileCollision = false;
	uint32 ContactDispatches = 0;
	uint64 ContactThreads = 0;

	// Solver.
	int32 NumIterations = 0, ShapeIterations = 0, PoseIterations = 0, FirstRound = 0, StretchSweeps = 0, CoarseLevels = 0;
	bool bStrainEnabled = false, bColored = false, bStrainByColors = false, bShapeByColors = false, bSoftColored = false, bEarlyStiffness = false, bFusedStrain = false;
	int32 FuseMask = 0;
	bool bFuseVerlet = false, bFusePasses = false, bFuseGather = false, bFuseContacts = false;
	uint32 DispatchCount = 0;

#if WITH_EDITOR
	bool bGrab = false;
	int32 NeighborCount = 0;
	FRDGBufferSRVRef GrabNeighbors = nullptr;
#endif
};
