#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "ChiffonCookCache.generated.h"

class USkeletalMesh;
class UChiffonSetting;

USTRUCT(BlueprintType)
struct CHIFFON_API FChiffonParticle
{
	GENERATED_BODY()
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") FVector3f Position = FVector3f::ZeroVector;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 Group = INDEX_NONE;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 RenderVertex = INDEX_NONE;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") float Mask = 1;
	UPROPERTY() float PresetMask = 1;
	/** Tether (long range attachment) anchor particle, or INDEX_NONE when this particle has no tether. */
	UPROPERTY() int32 TetherAnchor = INDEX_NONE;
	/** Reference-pose distance along the surface to the tether anchor (cm). */
	UPROPERTY() float TetherLength = 0;
	/** Surface distance to a strictly pinned vertex; tapers contact margins near attachments. */
	UPROPERTY() float PinDistance = 1.e20f;
};

USTRUCT(BlueprintType)
struct CHIFFON_API FChiffonDistanceConstraint
{
	GENERATED_BODY()
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 A = 0;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 B = 0;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") float RestLength = 0;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 Color = 0;
};

/** Oriented hinge (edge A,B and opposite vertices C,D), angle in radians. */
USTRUCT(BlueprintType)
struct CHIFFON_API FChiffonBendConstraint
{
	GENERATED_BODY()
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 A = 0;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 B = 0;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 C = 0;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 D = 0;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") float RestAngle = 0;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 Color = 0;
	/** Multiplier for the extra bend during local stretch limiting. The XPBD rest angle is unchanged. */
	UPROPERTY() float LocalBendScale = 1.f;
};

USTRUCT()
struct FChiffonMorphPositions
{
	GENERATED_BODY()
	UPROPERTY() TArray<uint32> Vertices;
	UPROPERTY() TArray<FVector3f> Deltas;
};

USTRUCT()
struct FChiffonCpuSkinData
{
	GENERATED_BODY()
	UPROPERTY() TArray<FVector3f> Positions;
	UPROPERTY() TArray<FIntPoint> Ranges;
	/** Reference-skeleton index in the high half and normalized weight in the low half. */
	UPROPERTY() TArray<uint32> Influences;
	UPROPERTY() TMap<FName, FChiffonMorphPositions> Morphs;
};

/** Immutable solver and render lookup tables. Written after proxy reduction and body selection. */
USTRUCT()
struct FChiffonCookTopology
{
	GENERATED_BODY()
	UPROPERTY() uint32 Signature = 0;
	UPROPERTY() TArray<FUintVector4> Faces;
	UPROPERTY() TArray<uint32> FaceEdges;
	UPROPERTY() TArray<FIntPoint> Corners;
	UPROPERTY() TArray<FIntPoint> CornerRanges;
	UPROPERTY() TArray<uint32> Members;
	UPROPERTY() TArray<FIntPoint> MemberRanges;
	UPROPERTY() TArray<FUintVector4> AdjacencyRanges;
	UPROPERTY() TArray<uint32> Adjacency;
	UPROPERTY() TArray<FIntPoint> ShapeRanges;
	/** One row per original particle per coarse level. XY index parent/weight pairs, ZW index neighbor/rest pairs. */
	UPROPERTY() TArray<FUintVector4> CoarseRanges;
	UPROPERTY() TArray<uint32> CoarseAdjacency;

	static constexpr int32 MaxStretchLevels = 3;
	int32 StretchLevelsForBudget(int32 Budget, int32 Particles) const
	{
		if (Budget < 2 || Particles <= 0) return 0;
		const int32 Available = CoarseRanges.Num() / Particles;
		return FMath::Min(Available, Budget >= 8 ? 3 : Budget >= 4 ? 2 : 1);
	}

	// Append distance-only strain and shape neighbors to the general adjacency stream.
	void PackDistanceNeighbors(TFunctionRef<bool(uint32, uint32&, float&)> GetDistance);
};

/** Reference-pose attachment to three render vertices of a simulated card. */
USTRUCT()
struct FChiffonFollowBinding
{
	GENERATED_BODY()
	// Destination, then the three source render vertices. Y == INDEX_NONE means unbound.
	UPROPERTY() FIntVector4 Vertices = FIntVector4(INDEX_NONE, INDEX_NONE, INDEX_NONE, INDEX_NONE);
	// Barycentric B and C at the closest point, then offsets along unit AB and its in-plane perpendicular.
	UPROPERTY() FVector4f Coordinates = FVector4f(0, 0, 0, 0);
	UPROPERTY() float NormalOffset = 0;
	// Nonzero records the exterior normal direction for an animated-fit binding.
	UPROPERTY() float AnimatedOutwardSign = 0;
	UPROPERTY() float AnimatedClearance = 0;
	// Runtime only. Use the last word of the GPU record without changing serialized bindings.
	uint32 bSoftBodyTarget = 0;
};

/** Nodes index three layers of the same surface: skin, mobile interior, attached backing.
 * XYZ of each row is a reference shape-function gradient. Row0.W is the reference volume in cm^3. */
USTRUCT()
struct FChiffonTet
{
	GENERATED_BODY()
	UPROPERTY() FUintVector4 Nodes = FUintVector4(0, 0, 0, 0);
	UPROPERTY() FVector4f Row0 = FVector4f(0, 0, 0, 0);
	UPROPERTY() FVector4f Row1 = FVector4f(0, 0, 0, 0);
	UPROPERTY() FVector4f Row2 = FVector4f(0, 0, 0, 0);
};

USTRUCT(BlueprintType)
struct CHIFFON_API FChiffonCookedData
{
	GENERATED_BODY()
	// Version 10 caches without these optional tables can build them once on first use.
	UPROPERTY() FChiffonCookTopology Topology;
	bool HasRuntimeTopology(int32 NumGroups) const;
	bool BuildTopology(int32 NumGroups, FChiffonCookTopology& Out) const;

	UPROPERTY() FChiffonCpuSkinData CpuSkin;
	UPROPERTY() TArray<FChiffonFollowBinding> Followers;
	bool ValidateFollowers() const;
	UPROPERTY() TArray<FChiffonTet> SoftTets;
	UPROPERTY() TArray<int32> SoftColorOffsets;
	/** Local offset to the attached backing. W is the dominant reference bone index (-1 for an unbound mesh). */
	UPROPERTY() TArray<FVector4f> SoftBacking;
	/** Inverse lumped volume of each mobile node, outer layer followed by the interior. */
	UPROPERTY() TArray<float> SoftInvMass;
	bool ValidateSoftBody() const;
#if WITH_EDITOR
	/** Render vertices highlighted by the editor after a failed volume cook. Never serialized. */
	FIntVector SoftErrorVertices = FIntVector(INDEX_NONE);
#endif
	/** INDEX_NONE marks render vertices outside the selected simulation domain. */
	UPROPERTY(BlueprintReadOnly, Category="Cook") TArray<int32> RenderToParticle;
	/** Optional reduced simulation bindings; empty means original vertex simulation. */
	UPROPERTY() TArray<FIntVector> RenderBindingParticles;
	UPROPERTY() TArray<FVector4f> RenderBindingWeights;
	/** Remesh only: each render vertex's offset from its bound point, in the bound triangle's reference frame
	 * (along the first edge, across it, along the normal), so detail turns with the triangle. Empty = no turning. */
	UPROPERTY() TArray<FVector4f> RenderBindingOffsets;
	/** Remesh only: where each particle's skin target comes from (three render vertices and weights). Empty = the
	 * particle's own render vertex, as for every particle that sits on a render vertex. */
	UPROPERTY() TArray<FIntVector> ParticleSkinVertices;
	UPROPERTY() TArray<FVector3f> ParticleSkinWeights;
	/** Original weld IDs for normal gathering; never merge normals just because the proxy is coarse. */
	UPROPERTY() TArray<int32> RenderNormalGroups;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 OriginalParticleCount = 0;
	UPROPERTY() TArray<FIntVector> RenderTriangles;
	/** Reduced unsimulated surface, in render vertex indices. Empty uses the original eligible triangles. */
	UPROPERTY() TArray<FIntVector> SkinTriangles;
	UPROPERTY() int32 OriginalSkinTriangleCount = 0;
	UPROPERTY() int32 OriginalBodyTriangleCount = 0;
	bool GatherSkinTriangles(TArray<FIntVector>& Out) const;
	UPROPERTY() TArray<FVector2f> RenderUV;
	/** Per render vertex: +1 or -1, so the cross products of its triangles (in RenderTriangles order) point along
	 * the mesh normal. The backstop uses it to find the outside of the skin. 0 = no triangles. */
	UPROPERTY() TArray<int8> RenderNormalSigns;
	UPROPERTY() TArray<FVector3f> BodyPositions;
	UPROPERTY() TArray<FIntPoint> BodyWeightRanges;
	UPROPERTY() TArray<int32> BodyBones;
	UPROPERTY() TArray<float> BodyWeights;
	UPROPERTY() TArray<FIntVector> BodyTriangles;
	UPROPERTY(BlueprintReadOnly, Category="Cook") TArray<FChiffonParticle> Particles;
	UPROPERTY(BlueprintReadOnly, Category="Cook") TArray<FIntVector> Triangles;
	UPROPERTY(BlueprintReadOnly, Category="Cook") TArray<FChiffonDistanceConstraint> Distances;
	UPROPERTY(BlueprintReadOnly, Category="Cook") TArray<FChiffonBendConstraint> Bends;
	/** Prefix offsets, including a final sentinel. Each color is a conflict-free range. */
	UPROPERTY(BlueprintReadOnly, Category="Cook") TArray<int32> DistanceColorOffsets;
	UPROPERTY(BlueprintReadOnly, Category="Cook") TArray<int32> BendColorOffsets;
	UPROPERTY(BlueprintReadOnly, Category="Cook") TArray<int32> GroupVertexCounts;
	UPROPERTY(BlueprintReadOnly, Category="Cook") TArray<int32> GroupParticleCounts;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 DegenerateTriangles = 0;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 NonManifoldEdges = 0;
	/** Connected pieces (stitched pieces count as one), and those without a pinned particle (mask 0). */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 Pieces = 0;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 UnpinnedPieces = 0;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook") int32 UnpinnedParticles = 0;
};

/** Cooked cloth data of one mesh LOD, owned by a UChiffonDeformer. The editor builds it; the build inputs are copies of the deformer's. */
UCLASS(BlueprintType)
class CHIFFON_API UChiffonCookCache : public UObject
{
	GENERATED_BODY()
public:
	/** Caches built with any other version are rejected and must be rebuilt. */
	static constexpr int32 CurrentFormatVersion = 23;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Cloth", meta=(DisplayName="Cloth Mesh", ToolTip="Skeletal mesh this cache is built for."))
	TObjectPtr<USkeletalMesh> Mesh;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Cloth", meta=(DisplayName="Cloth LOD", ClampMin="0", ToolTip="LOD of the cloth mesh this cache is used for."))
	int32 LOD = 0;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Body", meta=(DisplayName="Body Mesh", ToolTip="Optional separate body mesh used as a collision surface and by Distance From Body layers."))
	TObjectPtr<USkeletalMesh> BodyMesh;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Body", meta=(DisplayName="Body LOD", ClampMin="0", ToolTip="LOD of the body mesh."))
	int32 BodyLOD = 0;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Body", meta=(DisplayName="Body Material Slots", ToolTip="Body material slots used for collision. Empty = all slots."))
	TArray<FName> BodyMaterialSlots;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Body", meta=(DisplayName="Body To Cloth", ToolTip="Transform from the body reference pose to the cloth reference pose."))
	FTransform BodyToCloth = FTransform::Identity;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Cloth", meta=(DisplayName="Weld Tolerance (cm)", ClampMin="0", ToolTip="Maximum gap between matching seam endpoints. 0 = exact positions. Ambiguous or invalid connections stay separate."))
	float WeldTolerance = 0;
	UPROPERTY(BlueprintReadOnly, Category="Cook") FChiffonCookedData Data;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook", AdvancedDisplay, meta=(DisplayName="Fingerprint"))
	FString Fingerprint;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Cook", AdvancedDisplay, meta=(DisplayName="Format Version"))
	int32 FormatVersion = 0;
	UPROPERTY(BlueprintReadOnly, Category="Cook") TArray<TObjectPtr<UChiffonSetting>> BuiltSettings;
};
