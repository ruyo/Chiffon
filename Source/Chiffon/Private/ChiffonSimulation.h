#pragma once

#include "CoreMinimal.h"
#include "ChiffonSolverMath.h"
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
	TRefCountPtr<FRDGPooledBuffer> Meta, Mapping, Constraints, Ranges, Adjacency, Faces, ParticleFaces, FaceEdges, UV, Corners, CornerRanges;
	TRefCountPtr<FRDGPooledBuffer> Followers;
	TRefCountPtr<FRDGPooledBuffer> Members, MemberRanges, Tethers, NormalMapping, BindingParticles, BindingWeights, FadePairs, PinDistances;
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
	TArray<FChiffonUInt4> FadePairs;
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
constexpr int32 ChiffonPassCount = 59;
/** float4 per group in FChiffonSimulationState::SoftLumpState; keep in sync with SOFT_LUMP_STRIDE in ChiffonSoftBody.ush. */
constexpr int32 ChiffonSoftLumpStride = 5;

#if WITH_DEV_AUTOMATION_TESTS
/** Optional per-dispatch timestamps; the diagnostic owns these until the GPU completes. */
struct FChiffonPassTiming
{
	FRenderQueryPoolRHIRef Pool;
	TArray<FRHIPooledRenderQuery> Queries;
	TArray<int32> Types;
	uint64 HashFaces = 0;
};
#endif

/** Live inputs shared by the CPU and GPU solvers. Default limits leave rotation, friction and backstop off. */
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

/** One slot per authored card, including disabled and follow cards. No GPU ABI dependencies. */
struct FChiffonGroupFrame
{
	FVector4f Motion{0, 0, 0, 0}; // inertia, speed limit, capsule start and count
	FVector4f Acceleration{0, 0, 0, 0}; // gravity xyz and damping
	FVector4f WindAcceleration{0, 0, 0, 0}; // steady wind before the particle pin mask
	FVector4f WindWave{0, 0, 0, 0}; // peak acceleration xyz, radians per cm (zero disables)
	FVector4f Constraints{0, 0, 0, 1}; // stretch, bend, pin distance, substeps
	FChiffonGroupMotionLimits MotionLimits;
	FObjectKey CapsuleAsset;
	float Thickness = 0.f;
	float TetherSlack = -1.f;
	uint32 EdgeContacts = 0; // 1 = all, 2 = borders and folds
	uint32 ContinuousContacts = 1;
	float ShapeStiffness = 0.f;
	FVector2f SkinPositionRange{0, 0};
	FIntPoint SpringIterations{-1, -1}; // negative inherits the solver count
	FVector4f TipVariation{0, 0, 0, 0};
	FVector4f SoftMaterial{0, 0, 0, 0};
	FVector4f SoftVolume{0, 0, 0, 0};
	FVector4f SoftLump{0, 0, 0, 0};
	FVector4f SoftLimit{0, 0, 0, 0};

	static FChiffonGroupFrame Disabled()
	{
		FChiffonGroupFrame Slot;
		Slot.ContinuousContacts = 0;
		Slot.SkinPositionRange = FVector2f(1, 1);
		Slot.SpringIterations = FIntPoint(0, 1);
		return Slot;
	}
	bool operator==(const FChiffonGroupFrame&) const = default;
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
	int32 ComparisonStep = INDEX_NONE, ComparisonCount = 0;
	bool bCollectPreviewPerformance = false;
	bool bEditorPreviewWorld = false;
	bool bValidateEarly = false;
	bool bValidateExecution = false;
	uint64 NotificationQpc = 0;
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
	TArray<FChiffonGroupFrame> Groups;
	bool HasSoftBody() const { return Groups.ContainsByPredicate([](const auto& G) { return G.SoftMaterial.X > 0.f; }); }
	bool HasSoftLumps() const { return Groups.ContainsByPredicate([](const auto& G) { return G.SoftLump.X > 0.f; }); }
	bool HasTipVariation() const { return Groups.ContainsByPredicate([](const auto& G) { return G.TipVariation.X > 0.f; }); }
	bool HasEdgeContacts() const { return Groups.ContainsByPredicate([](const auto& G) { return G.EdgeContacts != 0; }); }
	// Each column is a source of triangles. Include every receiver's radius,
	// including directed rules, even when the source itself is pinned.
	float SourceThickness(int32 Source) const
	{
		const int32 Stride = Groups.Num() + 2;
		if (CollisionRules.Num() != Groups.Num() * Stride) return MaxThickness();
		float Max = 0.001f;
		for (int32 G = 0; G < Groups.Num(); ++G)
			if (CollisionRules[G * Stride + Source] != 0)
				Max = FMath::Max(Max, Groups[G].Thickness);
		return Max;
	}
	float MaxThickness() const
	{
		float Max = 0.f;
		for (const auto& G : Groups) Max = FMath::Max(Max, G.Thickness);
		return Max;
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
	FVector4f WindTravel{0, 0, 0, 0}; // downwind projection xyz, radians per second
	FChiffonStepPlan AdvanceClock(FChiffonStepClock& Clock, float Delta) const
	{
		auto Plan = UpdateBudget ? UpdateBudget->Advance(Clock, Delta, MaxUpdatesPerFrame) : Clock.Advance(Delta, MaxUpdatesPerFrame);
		// Only solved time advances the wave. Extra settling ticks hold the current phase.
		Plan.WindStartPhase = float(Clock.WindPhase);
		if (WindTravel.W > 0.f && Plan.Count > 0)
		{
			Clock.WindPhase = FMath::Fmod(Clock.WindPhase + double(WindTravel.W) * Plan.Count * Plan.Step, UE_DOUBLE_TWO_PI);
		}
		return Plan;
	}
	int32 Iterations = 1;
	int32 MaxStretchIterations = -1;
	bool bCoarseToFineStretch = false;
	int32 CapsulePushOutIterations = -1;
	int32 MeshPushOutIterations = 1;
	/** True when at least one active cloth card requests bending. Both solver modes use the same card stiffnesses. */
	bool bBendConstraints = true;
	bool bColored = false;
	bool bSoftColored = true;
	/** Edge contact candidate lists of 256 instead of 64 per edge (fewer edges fall back to the serial search). */
	bool bLargeEdgeCandidateLists = true;
	TArray<FVector4f> Capsules;
	FIntPoint ResolveSpringIterations(int32 Group, int32 SolverCount) const
	{
		const FIntPoint Counts = Groups[Group].SpringIterations;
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
		if (Groups[Group].SpringIterations.Y == 0) return 0.f;
		const FVector2f Range = Groups[Group].SkinPositionRange;
		return FMath::Lerp(Range.X, Range.Y, Mask);
	}
	float MinimumTipStrength(int32 Group) const
	{
		const float Base = SkinStrength(Group, 1.f);
		return FMath::Max(0.f, Base - Groups[Group].TipVariation.X);
	}
	float ParticleSkinStrength(int32 Group, float Mask, const FVector3f& Rest) const
	{
		if (Groups[Group].TipVariation.X <= 0.f) return SkinStrength(Group, Mask);
		const FVector4f& V = Groups[Group].TipVariation;
		const FVector3f P = Rest * V.Y;
		const float Wave = ChiffonSolverMath::TipVariationWave(P, FVector2f(V.Z, V.W));
		const FVector2f Range = Groups[Group].SkinPositionRange;
		return FMath::Lerp(Range.X, FMath::Clamp(Range.Y + V.X * Wave, 0.f, Range.X), Mask);
	}
	FIntPoint MaxSpringIterations(int32 SolverCount) const
	{
		FIntPoint MaxCounts(0, 0);
		for (int32 G = 0; G < Groups.Num(); ++G)
		{
			if (MinimumTipStrength(G) >= 1.f) continue;
			const FIntPoint Counts = ResolveSpringIterations(G, SolverCount);
			if (Groups[G].ShapeStiffness > 0.f)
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
		if (!Groups.IsValidIndex(Group)) return;
		auto& Motion = Groups[Group].Motion;
		const int32 Start = int32(Motion.Z) * 2, Count = int32(Motion.W) * 2;
		Motion.Z = Capsules.Num() / 2;
		Capsules.Reserve(Capsules.Num() + Count + 2);
		for (int32 I=0; I<Count; ++I)
		{
			const FVector4f Copy = Capsules[Start+I];
			Capsules.Add(Copy);
		}
		Sphere.W += Groups[Group].Thickness;
		Capsules.Add(Sphere);
		Capsules.Emplace(FVector3f(Sphere),0);
		Motion.W += 1;
	}
	// Per receiver, from the same rules used by both contact solvers. Column zero is
	// this mesh's skin, the last column is the external body, and the rest are cloth.
	static constexpr uint32 SkinnedTarget = 1u;
	static constexpr uint32 ClothTarget = 2u;
	uint32 TriangleTargets(int32 Group) const
	{
		const int32 Count = Groups.Num();
		if (!bTriangleCollision || CollisionRules.Num() != Count * (Count + 2)) return 0;
		const int32 Row = Group * (Count + 2);
		const uint32 Skin = CollisionRules[Row] || CollisionRules[Row + Count + 1] ? SkinnedTarget : 0u;
		for (int32 Source = 1; Source <= Count; ++Source)
			if (CollisionRules[Row + Source]) return Skin | ClothTarget;
		return Skin;
	}

	/** True when any group collides with the separate body mesh (the last column of its collision rule row). */
	bool UsesBodyMesh() const
	{
		const int32 Count = Groups.Num();
		if (!bTriangleCollision || CollisionRules.Num() != Count * (Count + 2)) return false;
		for (int32 G = 0; G < Count; ++G)
		{
			if (CollisionRules[G * (Count + 2) + Count + 1]) return true;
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
	// HashFaces is the concatenation of SkinnedFaces and MovingFaces, with no duplicate indices.
	FIntPoint HashFaces = FIntPoint::ZeroValue, SkinnedFaces = FIntPoint::ZeroValue;
	FIntPoint MovingFaces = FIntPoint::ZeroValue, Particles = FIntPoint::ZeroValue;
	// Movable receivers with at least one cloth target. May alias Particles.
	FIntPoint ClothParticles = FIntPoint::ZeroValue;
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
	FRenderQueryPoolRHIRef PassProfilePool;
	TArray<FRHIPooledRenderQuery> PassProfileQueries;
	TArray<int32> PassProfileTypes;
	int32 EdgeProfileRequest = 0, CollisionProfileRequest = 0;
	bool bTimingCollision = false, bTimingEdges = false;
	FString ProfileMesh;
	uint32 PassProfileTicks = 0;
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
bool NeedsChiffonPassProfile(const FChiffonSimulationState& State);
bool NeedsChiffonRenderDiagnostics(const FChiffonSimulationState& State);
#endif

TSharedPtr<FChiffonStaticBuffers> GetChiffonStaticBuffers(FRDGBuilder& GraphBuilder, const TSharedPtr<const FChiffonSimulationData>& Data);

TArray<uint32> GetChiffonBorderEdgeFlags(const FChiffonSimulationData& Data);
void AddChiffonPublishedTangents(FRDGBuilder& Graph, ERHIFeatureLevel::Type FeatureLevel,
	const FChiffonSimulationState& State, const FChiffonFrame& Frame, FRDGBufferRef Skin, FRDGBufferRef Position, FRDGBufferRef Tangent);
