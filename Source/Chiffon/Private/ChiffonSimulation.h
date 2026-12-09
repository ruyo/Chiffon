#pragma once

#include "CoreMinimal.h"
#include "RenderGraphResources.h"
#include "ChiffonExecution.h"
#include "ChiffonPreviewGrabPoint.h"
#include "ChiffonCookCache.h"
#include "ChiffonStepClock.h"
#include "RHIGPUReadback.h"
#include "UObject/ObjectKey.h"

class UChiffonDeformer;
struct FChiffonMorphPositions;
class USkinnedMeshComponent;
class FRDGBuilder;

using FChiffonUInt4 = FUintVector4;
static_assert(sizeof(FChiffonUInt4) == 4 * sizeof(uint32));
struct FChiffonGPUConstraint
{
	FChiffonUInt4 Indices = FChiffonUInt4(0, 0, 0, 0);
	FVector4f Rest = FVector4f(0, 0, 0, 0);
};

struct FChiffonStaticBuffers
{
	TRefCountPtr<FRDGPooledBuffer> SoftTets, SoftPrismTets, SoftBacking, SoftInvMass, SoftParticles, SoftNodeRanges, SoftNodeCorners, SoftBoneRanges, SoftBoneWeights;
	TRefCountPtr<FRDGPooledBuffer> SoftGroupParticles, SoftGroupRanges;
	TRefCountPtr<FRDGPooledBuffer> ShapeRanges, DistanceOnlyRanges, CoarseRanges, CoarseAdjacency;
	TRefCountPtr<FRDGPooledBuffer> EdgeLeaves;
	/** Per constraint: 1 = a border or fold edge (queries when its group uses Borders and Folds Only). */
	TRefCountPtr<FRDGPooledBuffer> EdgeQueryFlags;
	uint32 EdgeLeafCount = 0, EdgeLeafBase = 1;
	TRefCountPtr<FRDGPooledBuffer> BodyRest, BodyRanges, BodyWeights, RestPositions;
	TRefCountPtr<FRDGPooledBuffer> Meta, Mapping, Constraints, Ranges, Adjacency, Faces, FaceEdges, UV, Corners, CornerRanges;
	TRefCountPtr<FRDGPooledBuffer> Followers;
	TRefCountPtr<FRDGPooledBuffer> Members, MemberRanges, Tethers, NormalMapping, BindingParticles, BindingWeights, PinDistances;
	TRefCountPtr<FRDGPooledBuffer> BindingOffsets, ParticleSkinVertices, ParticleSkinWeights;
	/** Per render vertex: +1 or -1 (FChiffonSimulationData::NormalSigns), all +1 when the cache has none. */
	TRefCountPtr<FRDGPooledBuffer> NormalSigns;
};

struct FChiffonSimulationData;

/** Immutable CPU snapshot: no UObject access by the render thread. */
struct FChiffonSimulationData : FChiffonCookTopology
{
	TSharedPtr<const struct FChiffonCpuSkinData> CpuSkin;
	uint32 OriginalParticleCount = 0;
	TArray<FChiffonUInt4> Particles;
	TArray<FChiffonFollowBinding> Followers;
	TArray<int32> RenderToParticle;
	TArray<int32> NormalMapping;
	TArray<FChiffonUInt4> BindingParticles;
	TArray<FVector4f> BindingWeights;
	/** Remesh: per render vertex, its offset in the bound triangle's reference frame (empty = no turning). */
	TArray<FVector4f> BindingOffsets;
	/** Remesh: per particle, the render vertices (w unused) and weights its skin target blends (empty = Particles[].X). */
	TArray<FChiffonUInt4> ParticleSkinVertices;
	TArray<FVector4f> ParticleSkinWeights;
	TArray<FVector3f> RestPositions;
	TMap<FString, TArray<int32>> TransferFrom;
	TArray<FChiffonTet> SoftTets;
	TArray<int32> SoftColorOffsets;
	TArray<uint32> SoftPrismTets;
	TArray<int32> SoftPrismColorOffsets;
	TArray<uint32> SoftParticles;
	/** SoftParticles ordered by group, and each group's (start, count) in it: the whole-body swing sums a group in one workgroup. */
	TArray<uint32> SoftGroupParticles;
	TArray<FUintVector2> SoftGroupRanges;
	TArray<FUintVector2> SoftNodeRanges;
	TArray<uint32> SoftNodeCorners;
	TArray<FUintVector2> SoftBoneRanges;
	TArray<uint32> SoftBoneWeights;
	TArray<FVector4f> SoftBacking;
	TArray<float> SoftInvMass;
	TArray<FChiffonGPUConstraint> Constraints;
	int32 NumGroups = 0;
	/** Conflict-free ranges of Constraints: the distance colors first, then the bend colors. */
	TArray<FIntPoint> ColorRanges;
	int32 NumDistanceColors = 0;
	int32 NumDistanceConstraints() const
	{
		if (NumDistanceColors == 0) return 0;
		const FIntPoint& Last = ColorRanges[NumDistanceColors - 1];
		return Last.X + Last.Y;
	}
	TArray<FVector2f> UV;
	TArray<FVector4f> BodyRest;
	TArray<FIntPoint> BodyRanges;
	TArray<FIntPoint> BodyWeights;
	/** Per particle: tether anchor particle (-1 = none) and float bits of the rest surface distance. */
	TArray<FIntPoint> Tethers;
	TArray<float> PinDistances;
	/** Per render vertex: +1 or -1 so that its triangles' summed cross products point along the mesh normal. Empty = unknown (no backstop). */
	TArray<float> NormalSigns;
	/** The backstop needs the skin normal: triangles around every render vertex and their signs. */
	bool HasSkinNormals() const { return !CornerRanges.IsEmpty() && CornerRanges.Num() == RenderToParticle.Num() && NormalSigns.Num() == RenderToParticle.Num(); }
	FString Name;
	// Render-thread only, shared by instances using this cooked topology.
	mutable TWeakPtr<FChiffonStaticBuffers, ESPMode::ThreadSafe> GPU;
};

/** Number of solver pass types (the CJ_PASS permutation range in ChiffonSimulation.cpp). */
constexpr int32 ChiffonPassCount = 56;
/** float4 per group in FChiffonSimulationState::SoftLumpState; keep in sync with SOFT_LUMP_STRIDE in ChiffonSoftBody.ush. */
constexpr int32 ChiffonSoftLumpStride = 5;

#if WITH_DEV_AUTOMATION_TESTS
/** Optional per-dispatch timestamps; the diagnostic owns these until the GPU completes. */
struct FChiffonPassTiming
{
	FRenderQueryPoolRHIRef Pool;
	TArray<FRHIPooledRenderQuery> Queries;
	TArray<int32> Types;
};
#endif

/** Live inputs shared by the CPU and GPU solvers. Missing groups keep rotation, friction and backstop off. */
struct FChiffonGroupMotionLimits
{
	float AngularInertia = 0.f;
	float MaxAngularSpeedRadPerSec = 0.f; // Zero means unlimited.
	float CollisionFriction = 0.f;
	float BackstopClearanceCm = -1.f; // Negative means disabled.
	float BackstopRadiusCm = 0.f;

	float GetResistedAngle(float Angle, float DeltaSeconds) const
	{
		const float Capped = MaxAngularSpeedRadPerSec > 0.f ? FMath::Min(Angle, MaxAngularSpeedRadPerSec * DeltaSeconds) : Angle;
		return Capped * FMath::Clamp(AngularInertia, 0.f, 1.f);
	}

	bool operator==(const FChiffonGroupMotionLimits&) const = default;
};

struct FChiffonFrame
{
#if WITH_DEV_AUTOMATION_TESTS
	FChiffonPassTiming* PassTiming = nullptr;
#endif
#if WITH_EDITOR
	TSharedPtr<const TArray<FChiffonPreviewGrabPoint>> PreviewGrabNeighbors;
	int32 PreviewGrabParticle = INDEX_NONE;
	FVector3f PreviewGrabTarget = FVector3f::ZeroVector;
	TSharedPtr<struct FChiffonPreviewGrabSurface> PreviewGrabSurface;
	uint64 ComparisonRun = 0;
	int32 ComparisonStep = INDEX_NONE;
	bool bCollectPreviewPerformance = false;
	bool bEditorPreviewWorld = false;
	bool bValidateEarly = false;
	bool bValidateExecution = false;
	uint64 NotificationQpc = 0;
	uint64 ProbeGeneration = MAX_uint64;
	uint64 ProbeSerial = 0;
#endif
	TSharedPtr<struct FChiffonCpuJob> CpuJob;
	FName CpuUnavailable;
	struct FWeightedMorph
	{
		TSharedPtr<const struct FChiffonMorphPositions> Positions;
		float Weight;
		bool operator==(const FWeightedMorph& Other) const { return Positions == Other.Positions && Weight == Other.Weight; }
	};
	TArray<FWeightedMorph> CpuMorphs;
	uint64 PoseFrame = MAX_uint64;
	uint64 PoseSerial = 0;
	EChiffonSolverMode SolverMode = EChiffonSolverMode::GPUAuto;
	EChiffonAsyncCompute AsyncCompute = EChiffonAsyncCompute::Auto;
	ERDGPassFlags PassFlags = ERDGPassFlags::None;
	bool bUseMorphTargets = true;
	TWeakObjectPtr<UWorld> World;
	FTransform Transform = FTransform::Identity;
	float TeleportDistance = 0;
	/** Radians. A larger turn of the component in one frame resets like a teleport. 0 = never. */
	float TeleportAngle = 0;
	TArray<FChiffonGroupMotionLimits> GroupMotionLimits;
	const FChiffonGroupMotionLimits& GetGroupMotionLimits(int32 Group) const
	{
		static const FChiffonGroupMotionLimits Disabled;
		return GroupMotionLimits.IsValidIndex(Group) ? GroupMotionLimits[Group] : Disabled;
	}
	/** Bumped by UChiffonDeformerInstance::ResetSimulation. A solver whose history has another serial restarts at this pose. */
	uint32 ResetSerial = 0;
	/** Fixed 60 Hz ticks solved at the current pose right after a requested reset, before the frame is displayed. */
	int32 WarmupTicks = 0;
	/** UChiffonDeformerInstance::GetSimulationBlend: 0 shows the skinned pose and pauses the solver, 1 the simulated cloth. */
	float SimulationBlend = 1.f;
	float GetSimulationBlend() const { return FMath::IsNaN(SimulationBlend) ? 1.f : FMath::Clamp(SimulationBlend, 0.f, 1.f); }
	int32 MaxUpdatesPerFrame = 1;
	TSharedPtr<FChiffonFrameUpdateBudget> UpdateBudget;
	FChiffonStepPlan AdvanceClock(FChiffonStepClock& Clock, float Delta) const
	{
		return UpdateBudget ? UpdateBudget->Advance(Clock, Delta, MaxUpdatesPerFrame) : Clock.Advance(Delta, MaxUpdatesPerFrame);
	}
	int32 Iterations = 1;
	int32 MaxStretchIterations = -1;
	bool bCoarseToFineStretch = false;
	int32 CapsulePushOutIterations = -1;
	int32 MeshPushOutIterations = 1;
	/** Solve the cooked bend constraints. False skips them and their colors (Lightweight Mode or the deformer's Bend Constraints off), which also allows the parallel CPU solve. */
	bool bBendConstraints = true;
	bool bColored = false;
	bool bSoftColored = true;
	/** Edge contact candidate lists of 256 instead of 64 per edge (fewer edges fall back to the serial search). */
	bool bLargeEdgeCandidateLists = true;
	TArray<FVector4f> Capsules;
	TArray<FObjectKey> CapsuleAssets;
	TArray<FVector4f> SoftMaterials;
	/** Whole-body swing, two per group (strength, angular frequency, damping ratio, feedback), (limit cm, 0, 0, 0). Empty when no card uses it. */
	TArray<FVector4f> SoftLumps;
	TArray<FVector4f> MotionGroups;
	TArray<FVector4f> SolverGroups;
	TArray<float> Thickness;
	/** Per group: 0 = no edge contacts, 1 = every edge is tested against cloth edges, 2 = only border and fold edges. */
	TArray<uint32> EdgeContacts;
	/** Per group: enable continuous cloth contacts. Empty retains the default (enabled). */
	TArray<uint32> ContinuousContacts;
	/** Per group allowed stretch of the tethers; negative = tethers off. */
	TArray<float> TetherSlack;
	/** Per-group local edge shape spring. */
	TArray<float> ShapeStiffness;
	/** Per-group skin spring at mask 0 and 1. */
	TArray<FVector2f> SkinPositionRanges;
	/** Empty when all cards are off. Per card: stiffness excursion, inverse wavelength, two phases in cycles. */
	TArray<FVector4f> TipVariation;
	/** Local edge and skin position iterations, respectively. -1 inherits the effective solver iteration count. */
	TArray<FIntPoint> SpringIterations;
	FIntPoint ResolveSpringIterations(int32 Group, int32 SolverCount) const
	{
		const FIntPoint Counts = SpringIterations.IsValidIndex(Group) ? SpringIterations[Group] : FIntPoint(-1, -1);
		return FIntPoint(Counts.X < 0 ? SolverCount : FMath::Min(Counts.X, 32),
			Counts.Y < 0 ? SolverCount : FMath::Min(Counts.Y, 32));
	}
	// Extra spring-only rounds precede the regular rounds so collisions still finish the substep.
	static int32 SpringIterationIndex(int32 Round, int32 SolverCount)
	{
		return Round < 0 ? SolverCount - 1 - Round : Round;
	}
	float SkinStrength(int32 Group, float Mask) const
	{
		if (!SkinPositionRanges.IsValidIndex(Group) || (SpringIterations.IsValidIndex(Group) && SpringIterations[Group].Y == 0)) return 0.f;
		const FVector2f Range = SkinPositionRanges[Group];
		return FMath::Lerp(Range.X, Range.Y, Mask);
	}
	float MinimumTipStrength(int32 Group) const
	{
		const float Base = SkinStrength(Group, 1.f);
		return TipVariation.IsValidIndex(Group) ? FMath::Max(0.f, Base - TipVariation[Group].X) : Base;
	}
	float ParticleSkinStrength(int32 Group, float Mask, const FVector3f& Rest) const
	{
		if (!TipVariation.IsValidIndex(Group) || TipVariation[Group].X <= 0.f) return SkinStrength(Group, Mask);
		const FVector4f& V = TipVariation[Group];
		const FVector3f P = Rest * V.Y;
		// Keep these two smooth waves in sync with the TipVariation shader pass.
		const float Wave = 0.6f * FMath::Sin(UE_TWO_PI * (FVector3f::DotProduct(P, FVector3f(.8f,.48f,.36f)) + V.Z))
			+ 0.4f * FMath::Sin(UE_TWO_PI * (FVector3f::DotProduct(P, FVector3f(-.36f,.8f,-.48f)) + V.W + .23f));
		const FVector2f Range = SkinPositionRanges[Group];
		return FMath::Lerp(Range.X, FMath::Clamp(Range.Y + V.X * Wave, 0.f, Range.X), Mask);
	}
	FIntPoint MaxSpringIterations(int32 SolverCount) const
	{
		FIntPoint MaxCounts(0, 0);
		for (int32 G = 0; G < MotionGroups.Num(); ++G)
		{
			if (MinimumTipStrength(G) >= 1.f) continue;
			const FIntPoint Counts = ResolveSpringIterations(G, SolverCount);
			if (ShapeStiffness.IsValidIndex(G) && ShapeStiffness[G] > 0.f)
				MaxCounts.X = FMath::Max(MaxCounts.X, Counts.X);
			if (SkinStrength(G, 0.f) > 0.f)
				MaxCounts.Y = FMath::Max(MaxCounts.Y, Counts.Y);
		}
		return MaxCounts;
	}
	/** Render ref-to-local rows per reference bone (3 per bone). GPU section bone buffers overwrite skinned bones. */
	TArray<FVector4f> BoneRows;
	TArray<uint32> CollisionRules;
	bool bTriangleCollision = false;
	/** Add the preview sphere to this card's contiguous capsule range. */
	void AddPressSphere(int32 Group, FVector4f Sphere)
	{
		if (!MotionGroups.IsValidIndex(Group) || !Thickness.IsValidIndex(Group)) return;
		auto& Motion = MotionGroups[Group];
		const int32 Start = int32(Motion.Z) * 2, Count = int32(Motion.W) * 2;
		Motion.Z = Capsules.Num() / 2;
		Capsules.Reserve(Capsules.Num() + Count + 2);
		for (int32 I=0; I<Count; ++I)
		{
			const FVector4f Copy = Capsules[Start+I];
			Capsules.Add(Copy);
		}
		Sphere.W += Thickness[Group];
		Capsules.Add(Sphere);
		Capsules.Emplace(FVector3f(Sphere),0);
		Motion.W += 1;
	}
	/** True when any group collides with the separate body mesh (the last column of its collision rule row). */
	bool UsesBodyMesh() const
	{
		const int32 Groups = MotionGroups.Num();
		if (!bTriangleCollision || CollisionRules.Num() != Groups * (Groups + 2)) return false;
		for (int32 G = 0; G < Groups; ++G)
		{
			if (CollisionRules[G * (Groups + 2) + Groups + 1]) return true;
		}
		return false;
	}
};

struct FChiffonInstanceData
{
	TMap<int32, TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe>> LODs;
};


/** Cached dispatch indices. IDs and color ordering of the original topology stay intact. */
struct FChiffonCollisionWork
{
	TArray<uint32> Rules, Indices;
	TArray<uint32, TInlineAllocator<16>> GroupModes;
	FIntPoint HashFaces = FIntPoint::ZeroValue, MovingFaces = FIntPoint::ZeroValue, Particles = FIntPoint::ZeroValue;
	TRefCountPtr<FRDGPooledBuffer> Buffer;
	uint32 Rebuilds = 0;
	bool bValid = false;
};

/** Call again after a collision/mobility change; invalidate bValid when topology changes. */
bool UpdateChiffonCollisionWork(const FChiffonSimulationData& Data, const FChiffonFrame& Frame, FChiffonCollisionWork& Work);

struct FChiffonQueueState;
struct FChiffonSimulationState
{
	TSharedPtr<FChiffonQueueState> DedicatedQueue;
	bool bSolverOnAsyncPipe = false;
	TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe> Data;
	FChiffonCollisionWork CollisionWork;
	int32 CollisionWorkStatsRequest = 0;
	int32 DispatchLogRequest = 0;
	/** Faces per face group (Faces[].W) of Data, for sizing the self-collision hash by the faces it inserts. */
	TArray<uint32> FaceGroupCounts;
	const FChiffonSimulationData* FaceGroupCountsData = nullptr;
	TRefCountPtr<FRDGPooledBuffer> SoftInterior, SoftPrevious, PreviousSoftOffsets;
	/** Whole-body swing state, ChiffonSoftLumpStride float4 per group. Released when no card has used it for a while. */
	TRefCountPtr<FRDGPooledBuffer> SoftLumpState;
	/** Last swing parameters and the simulated seconds left to ease the swing out after every card turned it off. */
	TArray<FVector4f> LastSoftLumps;
	float SoftLumpFade = 0.f;
	TRefCountPtr<FRDGPooledBuffer> Positions, PreviousPositions, LastTargets;
	/** Particle offset from its skin target one physics tick before the latest one, for render interpolation. */
	TRefCountPtr<FRDGPooledBuffer> PreviousOffsets;
	/** Skin targets of the previous render frame; physics ticks interpolate the pose between it and this frame. */
	TRefCountPtr<FRDGPooledBuffer> FrameTargets;
	/** Collision surface vertices (unsimulated cloth skin, then body) of the previous frame, for per-tick interpolation. */
	TRefCountPtr<FRDGPooledBuffer> FrameSkin;
	/** Capsules of the previous frame, for per-tick interpolation. */
	TArray<FVector4f> PreviousCapsules;
	TArray<FObjectKey> PreviousCapsuleAssets;
	TSharedPtr<FChiffonStaticBuffers, ESPMode::ThreadSafe> Static;
	FVector LastLocation = FVector::ZeroVector;
	FQuat LastRotation = FQuat::Identity;
	FChiffonStepClock Clock;
	uint64 LastFrame = MAX_uint64;
	uint64 TickCount = 0;
	/** FChiffonFrame::ResetSerial of the last requested reset this history has taken. */
	uint32 ResetSerial = 0;
#if !UE_BUILD_SHIPPING
	FRenderQueryPoolRHIRef EdgeProfilePool;
	TArray<FRHIPooledRenderQuery> EdgeProfileQueries;
	TArray<int32> EdgeProfileTypes;
	int32 EdgeProfileRequest = 0;
	uint32 EdgeProfileTicks = 0;
	TUniquePtr<FRHIGPUBufferReadback> PositionReadback, TargetReadback, SkinReadback, RenderReadback, ContactReadback, TangentReadback;
	/** chiffon.LogTiming 2: rendered positions of a few vertices per frame (ring of readbacks). */
	static constexpr int32 NumTrackSlots = 8;
	TUniquePtr<FRHIGPUBufferReadback> TrackReadback[NumTrackSlots];
	uint64 TrackFrame[NumTrackSlots] = {};
	double TrackTime[NumTrackSlots] = {};
	FVector TrackLocation[NumTrackSlots];
	int32 TrackVertexCount[NumTrackSlots] = {};
	TArray<int32> TrackVertices;
	const void* TrackData = nullptr;
	int32 Request = 0;
	FChiffonFrame ValidationFrame;
	TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe> ReadbackData;
#endif
};

TSharedPtr<const FChiffonInstanceData, ESPMode::ThreadSafe> BuildChiffonInstanceData(
	const UChiffonDeformer* Deformer, const USkinnedMeshComponent* Component);

ERDGPassFlags ResolveChiffonQueue(const FRDGBuilder& Graph, EChiffonAsyncCompute Setting, bool bEarly, FName& Reason);

/** Returns whether a teleport reset occurred. Optional diagnostic output is 18 uint counters (contacts, legacy/edge work, then conservative cloth-cache work). */
struct FChiffonSkinStages
{
	TFunction<void()> BeforeVerlet;
	TFunction<void()> CompleteRenderSkin;
};

bool AddChiffonSimulationPasses(FRDGBuilder& GraphBuilder, ERHIFeatureLevel::Type FeatureLevel,
	FChiffonSimulationState& State, TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe> Data,
	FRDGBufferRef SkinPositions, FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents, FRDGBufferRef BoneRows,
	float DeltaSeconds, bool bReset, const FChiffonFrame& Frame, FRDGBufferRef* OutContactCounters = nullptr, FChiffonSkinStages* SkinStages = nullptr,
	FRDGBufferRef DisplaySkin = nullptr);

#if !UE_BUILD_SHIPPING
bool NeedsChiffonEdgeProfile(const FChiffonSimulationState& State);
bool NeedsChiffonRenderDiagnostics(const FChiffonSimulationState& State);
#endif

TSharedPtr<FChiffonStaticBuffers> GetChiffonStaticBuffers(FRDGBuilder& GraphBuilder, const TSharedPtr<const FChiffonSimulationData>& Data);

TArray<uint32> GetChiffonBorderEdgeFlags(const FChiffonSimulationData& Data);
void AddChiffonPublishedTangents(FRDGBuilder& Graph, ERHIFeatureLevel::Type FeatureLevel,
	const FChiffonSimulationState& State, const FChiffonFrame& Frame, FRDGBufferRef Skin, FRDGBufferRef Position, FRDGBufferRef Tangent);
