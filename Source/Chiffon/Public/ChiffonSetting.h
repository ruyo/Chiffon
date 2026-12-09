#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "ChiffonSetting.generated.h"

class USkeletalMesh;
class UPhysicsAsset;

UENUM(BlueprintType)
enum class EChiffonCardMode : uint8
{
	Simulate UMETA(DisplayName="Cloth"),
	Follow UMETA(DisplayName="Follow"),
	SoftBody UMETA(DisplayName="Soft Body")
};

UENUM(BlueprintType)
enum class EChiffonSoftBacking : uint8
{
	RootPlane UMETA(DisplayName="Root Plane", ToolTip="Project the backing onto the base plane of each connected piece (for example the rib cage behind the chest). Thicker at the center so the whole volume swings together."),
	BoneAxis UMETA(DisplayName="Bone Axis", ToolTip="Project the backing radially inward toward the central bone segment (for example upper arms, thighs, tails)."),
	SurfaceDepth UMETA(DisplayName="Uniform Depth", ToolTip="Place the backing at a uniform Soft Body Depth behind every surface vertex.")
};

UENUM(BlueprintType)
enum class EChiffonSelection : uint8
{
	MaterialSections UMETA(DisplayName="Material Sections", ToolTip="Simulate every vertex of the listed material slots (all slots when the list is empty)."),
	MaskConnectedComponent UMETA(DisplayName="Painted Region", ToolTip="Simulate vertices whose vertex color channel is above the threshold, optionally one connected island only."),
	ManualVertices UMETA(DisplayName="Manual Vertex List", ToolTip="Simulate an explicit list of render vertex indices of the target mesh and LOD.")
};

UENUM(BlueprintType)
enum class EChiffonMaskSource : uint8
{
	Height UMETA(DisplayName="Height", ToolTip="Reference-pose height (Z) in centimeters."),
	BoundaryDistance UMETA(DisplayName="Distance From Edge", ToolTip="Distance along the surface from the open edge of the simulated region, in centimeters."),
	BoneDistance UMETA(DisplayName="Distance From Bones", ToolTip="Straight-line distance to the nearest listed bone in the reference pose, in centimeters."),
	SkinWeight UMETA(DisplayName="Skin Weight", ToolTip="Sum of the skin weights of the listed bones (0 to 1)."),
	BodyDistance UMETA(DisplayName="Distance From Body", ToolTip="Distance to the body mesh surface of the cook cache, in centimeters."),
	Section UMETA(DisplayName="Material Slot", ToolTip="1 inside the listed material slots, 0 elsewhere."),
	PieceRoot UMETA(DisplayName="Distance From Piece Root", ToolTip="Distance from the root of each connected piece (stitched pieces count as one), in centimeters. Pins every piece where it is attached."),
	VertexColor UMETA(DisplayName="Painted", ToolTip="Hand-painted value, stored in this layer.")
};

/** How Distance From Piece Root layers find the root of each piece. */
UENUM(BlueprintType)
enum class EChiffonPieceRoot : uint8
{
	RootBone UMETA(DisplayName="Root Bone", ToolTip="The open edge of the piece where its bone closest to the skeleton root weighs most (the waist edge of a skirt, the edges at the knot of a ribbon). Works in any direction."),
	Top UMETA(DisplayName="Top", ToolTip="The highest point of the piece. Measured as height below it."),
	MostPinned UMETA(DisplayName="Most Pinned", ToolTip="Where the other layers already give the piece its smallest value.")
};

/** How Reduction builds the simulated mesh. */
UENUM(BlueprintType)
enum class EChiffonReductionMethod : uint8
{
	Collapse UMETA(DisplayName="Collapse Edges", ToolTip="Remove vertices of the mesh by collapsing edges. The remaining particles sit on render vertices."),
	Remesh UMETA(DisplayName="Remesh", ToolTip="Collapse edges, then rebuild each piece that gains from it as an even, coarser triangle mesh on the same surface. Reaches lower particle counts; detail smaller than the new triangles follows them, turning with them.")
};

UENUM(BlueprintType)
enum class EChiffonMaskBlend : uint8
{
	Multiply UMETA(DisplayName="Multiply", ToolTip="Result = current x layer."),
	Minimum UMETA(DisplayName="Minimum", ToolTip="Result = the smaller of current and layer (can only pin more)."),
	Maximum UMETA(DisplayName="Maximum", ToolTip="Result = the larger of current and layer (can only free more)."),
	Override UMETA(DisplayName="Replace", ToolTip="Result = layer.")
};

UENUM(BlueprintType)
enum class EChiffonColorChannel : uint8 { Red, Green, Blue, Alpha };

UENUM(BlueprintType)
enum class EChiffonWeldMask : uint8
{
	Minimum UMETA(DisplayName="Most Pinned", ToolTip="Welded vertices (UV seams) use the smallest value."),
	Maximum UMETA(DisplayName="Most Free", ToolTip="Welded vertices (UV seams) use the largest value."),
	Average UMETA(DisplayName="Average", ToolTip="Welded vertices (UV seams) use the average value.")
};

/** A switch in a motion preset: Keep leaves the swing's own value when the preset is applied. */
UENUM(BlueprintType)
enum class EChiffonPresetSwitch : uint8
{
	Keep UMETA(ToolTip="Leave the swing's own value."),
	Off,
	On
};

/** One layer of the pin mask. Values are 0 = pinned to the skin, 1 = free to swing. */
USTRUCT(BlueprintType)
struct CHIFFON_API FChiffonMaskLayer
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", meta=(DisplayName="Source", ToolTip="What this layer measures for every vertex."))
	EChiffonMaskSource Source = EChiffonMaskSource::Height;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", meta=(DisplayName="Enabled", ToolTip="Off = this layer is skipped."))
	bool bEnabled = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", meta=(DisplayName="Combine", ToolTip="How this layer combines with the result of the layers above it."))
	EChiffonMaskBlend Blend = EChiffonMaskBlend::Multiply;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", meta=(DisplayName="Strength", ClampMin="0", ClampMax="1", ToolTip="0 = this layer has no effect, 1 = full effect."))
	float Strength = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", meta=(DisplayName="Pinned At (cm)", ToolTip="Measured value that maps to 0 (pinned). Values in between blend linearly.",
		EditCondition="Source == EChiffonMaskSource::Height || Source == EChiffonMaskSource::BoundaryDistance || Source == EChiffonMaskSource::BoneDistance || Source == EChiffonMaskSource::BodyDistance || Source == EChiffonMaskSource::PieceRoot", EditConditionHides))
	float RangeMin = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", meta=(DisplayName="Free At (cm)", ToolTip="Measured value that maps to 1 (free). Values in between blend linearly.",
		EditCondition="Source == EChiffonMaskSource::Height || Source == EChiffonMaskSource::BoundaryDistance || Source == EChiffonMaskSource::BoneDistance || Source == EChiffonMaskSource::BodyDistance || Source == EChiffonMaskSource::PieceRoot", EditConditionHides))
	float RangeMax = 100;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", meta=(DisplayName="Pinned At Weight", ClampMin="0", ClampMax="1", ToolTip="Skin weight sum that maps to 0 (pinned).",
		EditCondition="Source == EChiffonMaskSource::SkinWeight", EditConditionHides))
	float WeightMin = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", meta=(DisplayName="Free At Weight", ClampMin="0", ClampMax="1", ToolTip="Skin weight sum that maps to 1 (free).",
		EditCondition="Source == EChiffonMaskSource::SkinWeight", EditConditionHides))
	float WeightMax = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", meta=(DisplayName="Invert", ToolTip="Swap pinned and free for this layer before combining."))
	bool bInvert = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", meta=(DisplayName="Bones", ToolTip="Bones measured by this layer.",
		EditCondition="Source == EChiffonMaskSource::SkinWeight || Source == EChiffonMaskSource::BoneDistance", EditConditionHides))
	TArray<FName> BoneNames;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", meta=(DisplayName="Material Slots", ToolTip="Material slots that get the value 1.",
		EditCondition="Source == EChiffonMaskSource::Section", EditConditionHides))
	TArray<FName> MaterialSlots;

	/** Vertex color channel that Import From Vertex Colors reads (black = pinned, white = free). */
	UPROPERTY(BlueprintReadWrite, Category="Mask")
	EChiffonColorChannel Channel = EChiffonColorChannel::Red;

	/** Painted layers: one value per render vertex of the mesh they were painted on (0 = pinned, 1 = free). Empty = not painted, the layer has no effect. */
	UPROPERTY(BlueprintReadWrite, Category="Mask")
	TArray<float> PaintValues;

	/** Reference-pose position of each painted vertex. When the mesh changes, values move to the nearest new vertex. */
	UPROPERTY(BlueprintReadWrite, Category="Mask")
	TArray<FVector3f> PaintPositions;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", meta=(DisplayName="Root", ToolTip="How the root of each piece is found.",
		EditCondition="Source == EChiffonMaskSource::PieceRoot", EditConditionHides))
	EChiffonPieceRoot PieceRoot = EChiffonPieceRoot::RootBone;
};

/**
 * A named set of the main motion values. Each field copies to the UChiffonSetting property of the same name (or PresetTarget).
 * Metadata read when a preset is applied, saved or matched: PresetKeepBelow (values below it leave the swing's own value),
 * PresetMode (SoftBody or Cloth: only swings of that kind). Ranges come from the swing's property.
 */
USTRUCT(BlueprintType)
struct FChiffonTuningPreset
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Name"))
	FString Name;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Max Swing Distance (cm)", PresetKeepBelow="0", ToolTip="Negative = keep the current value when the preset is applied."))
	float MaxDistance = -1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(ClampMin="-1", ClampMax="1", PresetKeepBelow="0", PresetMode="SoftBody", ToolTip="Negative keeps the current soft body softness."))
	float SoftBodySoftness = -1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(ClampMin="-1", ClampMax="1", PresetKeepBelow="0", PresetMode="SoftBody", ToolTip="Negative keeps the current soft body volume preservation."))
	float VolumePreservation = -1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(ClampMin="-2", ClampMax="32", PresetKeepBelow="-1", PresetMode="SoftBody", ToolTip="-2 keeps the card setting, -1 inherits the solver count, and 0 to 32 override it."))
	int32 LocalVolumeIterations = -2;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(ClampMin="-1", ClampMax="1", PresetKeepBelow="0", PresetMode="SoftBody", ToolTip="Negative keeps the current soft body cohesion."))
	float SoftBodyViscosity = -1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Stretch Stiffness", ClampMin="0", ClampMax="1", PresetMode="Cloth"))
	float Stiffness = 0.9f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Bend Stiffness", ClampMin="0", ClampMax="1", PresetMode="Cloth"))
	float BendStiffness = 0.35f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Shape Stiffness", ClampMin="0", ClampMax="1", PresetMode="Cloth"))
	float ShapeStiffness = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(ClampMin="-1", ClampMax="32", PresetMode="Cloth", ToolTip="Per-card override of Solver > Shape Iterations. -1 inherits the solver value; 0 disables this correction."))
	int32 ShapeIterations = -1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(ClampMin="0", ClampMax="1", ToolTip="Spring strength toward the animated skin position. 0 disables this spring; 1 follows the skin exactly at full strength."))
	float SkinPositionStiffness = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(ClampMin="0", ClampMax="1", ToolTip="Strength multiplier at mask 1 (free tip). Interpolates from full strength at mask 0."))
	float SkinPositionTipMultiplier = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Tip Variation", ToolTip="Vary the free-tip skin position multiplier smoothly over rest position and time."))
	bool bEnableTipVariation = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Variation Amplitude", ToolTip="Maximum additive change to the tip multiplier. The resulting multiplier stays between 0 and 1.", EditCondition="bEnableTipVariation", ClampMin="0", ClampMax="1"))
	float TipVariationAmplitude = 0.08f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Time Scale", ToolTip="Characteristic cycle duration. Larger values make the response change more slowly.", EditCondition="bEnableTipVariation", ClampMin="0.01", Units="s"))
	float TipVariationTimeScale = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Spatial Scale", ToolTip="Characteristic wavelength in reference-mesh space. Larger values make broader areas respond together.", EditCondition="bEnableTipVariation", ClampMin="0.1", Units="cm"))
	float TipVariationSpatialScale = 20.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(ClampMin="-1", ClampMax="32", ToolTip="Per-card override of Solver > Skin Position Iterations. -1 inherits the solver value; 0 disables this correction."))
	int32 SkinPositionIterations = -1;


	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Damping", ClampMin="0", ClampMax="1"))
	float Damping = 0.02f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Substeps", ClampMin="0", ClampMax="16", ToolTip="0 inherits Solver > Substeps. Values from 1 to 16 override it."))
	int32 Substeps = 2;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Gravity (cm/s^2)"))
	FVector Gravity = FVector(0, 0, -980);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Wind Response", ClampMin="0", UIMax="4", ToolTip="Scales wind on this swing. 0 ignores wind, 1 uses normal strength."))
	float WindResponse = 1.f;

	// Added after the first release: the defaults keep the swing's value, so older presets apply as before.

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Limit Stretch", PresetTarget="bUseTethers", PresetMode="Cloth"))
	EChiffonPresetSwitch UseTethers = EChiffonPresetSwitch::Keep;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Allowed Stretch", ClampMin="-1", ClampMax="1", PresetKeepBelow="0", PresetMode="Cloth", ToolTip="Negative keeps the current value."))
	float MaxStretch = -1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Movement Inertia", ClampMin="-1", PresetKeepBelow="0", ToolTip="Negative keeps the current value."))
	float Inertia = -1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Max Speed (cm/s)", ClampMin="-1", PresetKeepBelow="0", ToolTip="Negative keeps the current value. 0 = unlimited."))
	float MaxSpeed = -1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Rotation Inertia", ClampMin="-1", ClampMax="1", PresetKeepBelow="0", ToolTip="Negative keeps the current value."))
	float AngularInertia = -1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Max Rotation Speed (deg/s)", ClampMin="-1", PresetKeepBelow="0", ToolTip="Negative keeps the current value. 0 = unlimited."))
	float MaxAngularSpeed = -1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Backstop", PresetTarget="bUseBackstop"))
	EChiffonPresetSwitch UseBackstop = EChiffonPresetSwitch::Keep;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Backstop Clearance (cm)", ClampMin="-1", PresetKeepBelow="0", ToolTip="Negative keeps the current value."))
	float BackstopDistance = -1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Backstop Sphere Radius (cm)", ClampMin="-1", PresetKeepBelow="0", ToolTip="Negative keeps the current value."))
	float BackstopRadius = -1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Whole-Body Swing", PresetTarget="bSoftBodyLump", PresetMode="SoftBody"))
	EChiffonPresetSwitch SoftBodyLump = EChiffonPresetSwitch::Keep;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Swing Strength", ClampMin="-1", ClampMax="1", PresetKeepBelow="0", PresetMode="SoftBody", ToolTip="Negative keeps the current value."))
	float SoftLumpStrength = -1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Swing Frequency", ClampMin="-1", ClampMax="10", Units="Hz", PresetKeepBelow="0", PresetMode="SoftBody", ToolTip="Negative keeps the current value."))
	float SoftLumpFrequency = -1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Swing Damping", ClampMin="-1", ClampMax="1", PresetKeepBelow="0", PresetMode="SoftBody", ToolTip="Negative keeps the current value."))
	float SoftLumpDamping = -1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Swing Limit (cm)", ClampMin="-1", PresetKeepBelow="0", PresetMode="SoftBody", ToolTip="Negative keeps the current value."))
	float SoftLumpMaxDistance = -1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Tuning", meta=(DisplayName="Deformation Feedback", ClampMin="-1", ClampMax="1", PresetKeepBelow="0", PresetMode="SoftBody", ToolTip="Negative keeps the current value."))
	float SoftLumpFeedback = -1.f;
};

/**
 * One swing of a character (a skirt, a ribbon, ...): which vertices move, where they are pinned, how they move and what they collide with.
 * Owned by a UChiffonDeformer and edited in its editor. Pin mask values: 0 = pinned to the skin, 1 = free (up to Max Swing Distance).
 */
UCLASS(BlueprintType, EditInlineNew, DefaultToInstanced)
class CHIFFON_API UChiffonSetting : public UObject
{
	GENERATED_BODY()
public:
	int32 GetEffectiveSubsteps() const;
	void AppendSolverParameters(TArray<FVector4f>& Out) const;
	void AppendSolverParameters(TArray<FVector4f>& Out, int32 EffectiveSubsteps) const;
	void GetSolverParameters(FVector4f& Acceleration, FVector4f& Constraints, int32 EffectiveSubsteps) const;

	virtual void Serialize(FArchive& Ar) override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Swing", meta=(DisplayName="Name", ToolTip="Name of this swing in the list (Skirt, Ribbon, ...)."))
	FString SwingName;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Swing", meta=(DisplayName="Mode", CookInput))
	EChiffonCardMode Mode = EChiffonCardMode::Simulate;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Limit to Region", EditCondition="Mode == EChiffonCardMode::SoftBody", EditConditionHides))
	bool bLimitSoftRegion = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Region Center (cm)", EditCondition="Mode == EChiffonCardMode::SoftBody && bLimitSoftRegion", EditConditionHides))
	FVector SoftRegionCenter = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Use Capsule Region", EditCondition="Mode == EChiffonCardMode::SoftBody && bLimitSoftRegion", EditConditionHides))
	bool bSoftCapsuleRegion = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Capsule Half Axis (cm)", EditCondition="Mode == EChiffonCardMode::SoftBody && bLimitSoftRegion && bSoftCapsuleRegion", EditConditionHides))
	FVector SoftCapsuleHalfAxis = FVector(0, 0, 10);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Capsule Radius (cm)", ClampMin="0.01", EditCondition="Mode == EChiffonCardMode::SoftBody && bLimitSoftRegion && bSoftCapsuleRegion", EditConditionHides))
	float SoftCapsuleRadius = 5.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Region Radii (cm)", ClampMin="0.01", EditCondition="Mode == EChiffonCardMode::SoftBody && bLimitSoftRegion && !bSoftCapsuleRegion", EditConditionHides))
	FVector SoftRegionRadii = FVector(10);

	/** How the attached backing surface is constructed behind the visible skin. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Backing Shape", EditCondition="Mode == EChiffonCardMode::SoftBody", EditConditionHides, CookInput))
	EChiffonSoftBacking SoftBackingMode = EChiffonSoftBacking::RootPlane;

	/** Depth from the visible surface (or minimum embed depth at the base rim for Root Plane) to the bone-driven backing. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Soft Body Depth (cm)", ClampMin="0.05", EditCondition="Mode == EChiffonCardMode::SoftBody", EditConditionHides, CookInput))
	float SoftBodyDepth = 2.f;

	/** Component-space inward direction. Zero follows local surface normals (or the piece average for Root Plane). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Backing Direction", EditCondition="Mode == EChiffonCardMode::SoftBody", EditConditionHides, CookInput))
	FVector SoftBackingDirection = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(ClampMin="0", ClampMax="1", EditCondition="Mode == EChiffonCardMode::SoftBody", EditConditionHides,
		ToolTip="Logarithmic softness from firm muscle (0) to very soft tissue (1). Higher values lower the natural frequency for slower, larger swings."))
	float SoftBodySoftness = 0.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(ClampMin="0", ClampMax="1", EditCondition="Mode == EChiffonCardMode::SoftBody", EditConditionHides))
	float VolumePreservation = 0.9f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Local Volume Iterations", ClampMin="-1", ClampMax="32", EditCondition="Mode == EChiffonCardMode::SoftBody", EditConditionHides, ToolTip="Inherit Solver > Local Volume Iterations, or override it for this soft body. 0 disables local volume correction."))
	int32 LocalVolumeIterations = -1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Soft Body Cohesion", ClampMin="0", ClampMax="1", EditCondition="Mode == EChiffonCardMode::SoftBody", EditConditionHides,
		ToolTip="Damps relative velocity between neighboring tissue nodes so fine surface ripples disappear while whole-part swings continue freely."))
	float SoftBodyViscosity = 0.4f;

	/** Swing the whole soft body as one mass on a damped spring (a virtual jiggle bone). Off keeps the per-element motion only. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Whole-Body Swing", EditCondition="Mode == EChiffonCardMode::SoftBody", EditConditionHides,
		ToolTip="Moves the skin target of the whole region by one damped spring, weighted by the pin mask. The region then swings as one mass; local denting still comes from the soft body."))
	bool bSoftBodyLump = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Swing Strength", ClampMin="0", ClampMax="1", EditCondition="Mode == EChiffonCardMode::SoftBody && bSoftBodyLump", EditConditionHides,
		ToolTip="How much of the swing reaches the particles. 0 behaves as Whole-Body Swing off. Changes are eased in over a quarter second."))
	float SoftLumpStrength = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Swing Frequency", ClampMin="0.2", ClampMax="10", Units="Hz", EditCondition="Mode == EChiffonCardMode::SoftBody && bSoftBodyLump", EditConditionHides,
		ToolTip="Natural frequency of the swing. Lower values swing slower and farther."))
	float SoftLumpFrequency = 2.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Swing Damping", ClampMin="0", ClampMax="1", EditCondition="Mode == EChiffonCardMode::SoftBody && bSoftBodyLump", EditConditionHides,
		ToolTip="Damping ratio. 0 keeps bouncing, 1 settles without overshoot."))
	float SoftLumpDamping = 0.2f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Swing Limit (cm)", ClampMin="0", EditCondition="Mode == EChiffonCardMode::SoftBody && bSoftBodyLump", EditConditionHides,
		ToolTip="Largest distance the mass moves from the animated pose."))
	float SoftLumpMaxDistance = 4.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Deformation Feedback", ClampMin="0", ClampMax="1", EditCondition="Mode == EChiffonCardMode::SoftBody && bSoftBodyLump", EditConditionHides,
		ToolTip="How much the average soft body deformation pushes the mass. 0 = one-way (contacts dent only locally); higher values let contacts move the whole region."))
	float SoftLumpFeedback = 0.f;

	bool IsFollower() const { return Mode == EChiffonCardMode::Follow; }
	/** False for cards that own no particles: turned off, or following another card. */
	bool IsSimulated() const { return bEnabled && !IsFollower(); }
	/** Reduction on, by collapsing edges or by remeshing. */
	bool CollapsesMesh() const { return bEnableReduction && ReductionMethod == EChiffonReductionMethod::Collapse; }
	bool RemeshesMesh() const { return bEnableReduction && ReductionMethod == EChiffonReductionMethod::Remesh; }

	UPROPERTY(BlueprintReadWrite, Category="Swing", meta=(CookInput))
	int32 FollowTarget = INDEX_NONE;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category="Swing", meta=(DisplayName="Maximum Follow Distance (cm)", ClampMin="0", CookInput,
		EditCondition="Mode == EChiffonCardMode::Follow", EditConditionHides, ToolTip="Maximum reference-pose distance to the target surface. 0 searches the entire target. Unbound vertices follow their skin."))
	float MaxFollowDistance = 0;

	/** Optional exterior spacing from the driven triangle. Zero preserves the authored signed offset. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category="Swing", meta=(DisplayName="Minimum Outside Clearance (cm)", ToolTip="Keep this much space on the outside of the target surface. Zero keeps the original offset.", ClampMin="0", CookInput,
		EditCondition="Mode == EChiffonCardMode::Follow", EditConditionHides))
	float MinimumFollowClearance = 0;

	/** Transfer simulation relative to the currently skinned garment and target. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Swing", meta=(DisplayName="Follow Animated Fit", CookInput,
		EditCondition="Mode == EChiffonCardMode::Follow", EditConditionHides))
	bool bFollowAnimatedFit = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Swing", meta=(DisplayName="Enabled", ToolTip="Off = this swing is not simulated; its vertices follow the skin, or belong to a swing below that also claims them.", CookInput))
	bool bEnabled = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Select By", ToolTip="How the simulated vertices are chosen."))
	EChiffonSelection Selection = EChiffonSelection::MaterialSections;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Material Slots", ToolTip="Only vertices of these material slots are simulated. Empty = all slots."))
	TArray<FName> MaterialSlots;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Only Vertices Weighted To", ToolTip="If set, only vertices skinned to these bones are simulated (for example the skirt bones). In the editor, pick them in the preview or from the list of bones."))
	TArray<FName> SelectionBones;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", AdvancedDisplay, meta=(DisplayName="Minimum Bone Weight", ClampMin="0", ClampMax="1",
		ToolTip="A vertex is selected when the summed weight of the bones above is at least this value."))
	float MinSelectionWeight = 0.001f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Region Color Channel", ToolTip="Vertex color channel that marks the painted region.",
		EditCondition="Selection == EChiffonSelection::MaskConnectedComponent", EditConditionHides))
	EChiffonColorChannel SelectionChannel = EChiffonColorChannel::Red;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Region Threshold", ClampMin="0", ClampMax="1", ToolTip="Vertices whose channel value is above this are part of the region.",
		EditCondition="Selection == EChiffonSelection::MaskConnectedComponent", EditConditionHides))
	float SelectionThreshold = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", AdvancedDisplay, meta=(DisplayName="Region Island", ClampMin="-1",
		ToolTip="-1 = all islands. Otherwise the index of one connected island, ordered by lowest vertex index.",
		EditCondition="Selection == EChiffonSelection::MaskConnectedComponent", EditConditionHides))
	int32 ConnectedComponent = INDEX_NONE;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", AdvancedDisplay, meta=(DisplayName="Stitch Pieces Within (cm)", ClampMin="0", EditCondition="Mode == EChiffonCardMode::Simulate", EditConditionHides,
		ToolTip="Separate pieces of this group (for example frills sewn onto a skirt) are tied together where their vertices are closer than this. 0 = pieces move independently."))
	float StitchDistance = 0.5f;

	/** Render vertex indices of the character's mesh (its first simulated LOD), used by the manual vertex list. */
	UPROPERTY(BlueprintReadWrite, Category="Selection")
	TArray<int32> SelectedVertices;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", meta=(DisplayName="Start Value", ClampMin="0", ClampMax="1", ToolTip="Value before the first layer. 1 = everything free."))
	float InitialMask = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", meta=(DisplayName="Layers", TitleProperty="{Source} ({Blend}, {Strength})",
		ToolTip="Evaluated top to bottom. Painted Value layers are evaluated after all other layers."))
	TArray<FChiffonMaskLayer> MaskLayers;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(EditCondition="Mode == EChiffonCardMode::Simulate && bUseTethers", EditConditionHides, DisplayName="Tether Anchors At Or Below", ClampMin="0", ClampMax="1",
		ToolTip="Vertices whose final mask is at or below this value anchor the stretch limit. The most pinned vertices of each connected piece are always anchors. Changing it needs a cache rebuild.", CookInput))
	float TetherAnchorMask = 0.05f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Mask", AdvancedDisplay, meta=(DisplayName="UV Seam Merge", ToolTip="How vertices that share a position (UV seams) agree on one value."))
	EChiffonWeldMask WeldMask = EChiffonWeldMask::Minimum;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(EditCondition="Mode == EChiffonCardMode::Simulate", EditConditionHides, DisplayName="Stretch Stiffness", ClampMin="0", ClampMax="1", ToolTip="Resistance to stretching. 1 = inextensible."))
	float Stiffness = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(EditCondition="Mode == EChiffonCardMode::Simulate", EditConditionHides, DisplayName="Limit Stretch",
		ToolTip="Limits stretching to Allowed Stretch: every vertex stays within its rest surface distance of its anchor (tether), and every edge is shortened back to at most its rest length plus Allowed Stretch. Works even with few iterations."))
	bool bUseTethers = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(EditCondition="Mode == EChiffonCardMode::Simulate && bUseTethers", EditConditionHides, DisplayName="Allowed Stretch", ClampMin="0", ClampMax="1",
		ToolTip="How much longer than at rest edges and anchor distances may get. 0.05 = 5%."))
	float MaxStretch = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(EditCondition="Mode == EChiffonCardMode::Simulate", EditConditionHides, DisplayName="Bend Stiffness", ClampMin="0", ClampMax="1", ToolTip="Resistance to folding. 0 = folds freely."))
	float BendStiffness = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(EditCondition="Mode == EChiffonCardMode::Simulate", EditConditionHides, DisplayName="Shape Stiffness", ClampMin="0", ClampMax="1",
		ToolTip="Restores the local direction of connected edges relative to the animated shape. 0 disables the local shape constraint."))
	float ShapeStiffness = 0.6f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(EditCondition="Mode == EChiffonCardMode::Simulate", EditConditionHides, ClampMin="-1", ClampMax="32", ToolTip="Per-card override of Solver > Shape Iterations. -1 inherits the solver value; 0 disables this correction."))
	int32 ShapeIterations = -1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(ClampMin="0", ClampMax="1", ToolTip="Spring strength toward the animated skin position. 0 disables this spring; 1 follows the skin exactly at full strength."))
	float SkinPositionStiffness = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(ClampMin="0", ClampMax="1", ToolTip="Strength multiplier at mask 1 (free tip). Interpolates from full strength at mask 0."))
	float SkinPositionTipMultiplier = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Tip Variation", ToolTip="Vary the free-tip skin position multiplier smoothly over rest position and time."))
	bool bEnableTipVariation = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Variation Amplitude", ToolTip="Maximum additive change to the tip multiplier. The resulting multiplier stays between 0 and 1.", EditCondition="bEnableTipVariation", ClampMin="0", ClampMax="1"))
	float TipVariationAmplitude = 0.08f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Time Scale", ToolTip="Characteristic cycle duration. Larger values make the response change more slowly.", EditCondition="bEnableTipVariation", ClampMin="0.01", Units="s"))
	float TipVariationTimeScale = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Spatial Scale", ToolTip="Characteristic wavelength in reference-mesh space. Larger values make broader areas respond together.", EditCondition="bEnableTipVariation", ClampMin="0.1", Units="cm"))
	float TipVariationSpatialScale = 20.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(ClampMin="-1", ClampMax="32", ToolTip="Per-card override of Solver > Skin Position Iterations. -1 inherits the solver value; 0 disables this correction."))
	int32 SkinPositionIterations = -1;


	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Damping", ClampMin="0", ClampMax="1", ToolTip="Velocity lost per 1/60 s. Higher = settles faster."))
	float Damping = 0.2f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Gravity (cm/s^2)", ToolTip="Acceleration in component space."))
	FVector Gravity = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Wind Response", ClampMin="0", UIMax="4", ToolTip="Scales wind on this swing. 0 ignores wind, 1 uses normal strength."))
	float WindResponse = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Movement Inertia", ClampMin="0",
		ToolTip="How much the cloth lags behind when the character moves. 0 = moves with the character, 1 = full world inertia."))
	float Inertia = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Max Speed (cm/s)", ClampMin="0", ToolTip="Speed limit relative to the character. 0 = unlimited."))
	float MaxSpeed = 1200;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Rotation Inertia", ClampMin="0", ClampMax="1", UIMax="1",
		ToolTip="How much the cloth lags behind when the character turns. 0 = turns with the character, 1 = full world inertia."))
	float AngularInertia = 0.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Max Rotation Speed (deg/s)", ClampMin="0",
		ToolTip="Turning faster than this counts only up to this speed for Rotation Inertia, so a sudden about-turn does not throw the cloth. 0 = unlimited."))
	float MaxAngularSpeed = 540.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Backstop", EditCondition="Mode != EChiffonCardMode::Follow", EditConditionHides,
		ToolTip="Limit how far the cloth may move inward, below the skin surface, separately from Max Swing Distance."))
	bool bUseBackstop = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Backstop Clearance (cm)", ClampMin="0", EditCondition="bUseBackstop && Mode != EChiffonCardMode::Follow", EditConditionHides,
		ToolTip="How far a fully free vertex (mask 1) may go below the skin surface. Scales with the pin mask; 0 = never below the surface."))
	float BackstopDistance = 0.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Backstop Sphere Radius (cm)", ClampMin="0", EditCondition="bUseBackstop && Mode != EChiffonCardMode::Follow", EditConditionHides,
		ToolTip="0 = a flat limit along the skin surface. Larger values use a sphere of this radius behind the skin, so the cloth slides around rounded parts (head, chest, hips)."))
	float BackstopRadius = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Substeps", ClampMin="0", ClampMax="16", ToolTip="Inherit Solver > Substeps, or override the subdivisions per physics tick for this card (1 to 16)."))
	int32 Substeps = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Motion", meta=(DisplayName="Max Swing Distance (cm)", ClampMin="0",
		ToolTip="How far a fully free vertex (mask 1) may move away from its skinned position. Mask 0.5 allows half of it."))
	float MaxDistance = 50;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", meta=(DisplayName="Reduction", CookInput,
		ToolTip="Simulate a reduced mesh, set by the values below. Off simulates every welded vertex and keeps the values for later, so the two can be compared."))
	bool bEnableReduction = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", AdvancedDisplay, meta=(DisplayName="Method", CookInput,
		ToolTip="Collapse Edges removes vertices of the mesh. Remesh then rebuilds each piece it can as an even, coarser mesh on the same surface and keeps the collapsed mesh for the others (pieces too small or too narrow for the new triangles); the render mesh follows the new triangles, turning with them."))
	EChiffonReductionMethod ReductionMethod = EChiffonReductionMethod::Collapse;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", AdvancedDisplay, meta=(DisplayName="Simulation Reduction (%)", ClampMin="0", ClampMax="100", CookInput,
		ToolTip="Target percentage removed from this swing's original welded particles. 0 = no reduction, 50 = target half remaining, 100 = maximum safe reduction. Pinned vertices, narrow features and, unless the options below allow them, stitched vertices and open edges are protected, so the target may not be reached; see the actual particle count. Render detail is kept through cached surface bindings. With Remesh, the new mesh aims at exactly the remaining share (at most 95% removed)."))
	float SimulationReductionPercent = 25;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", AdvancedDisplay, meta=(DisplayName="Mask Difference Tolerance (%)", ClampMin="0", ClampMax="100", CookInput,
		ToolTip="Higher values allow more reduction across differences in the pin mask. 0 = original protection (maximum mask difference 0.05); 100 = no mask difference limit. Pins and tether anchors remain protected."))
	float SimulationMaskTolerancePercent = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", AdvancedDisplay, meta=(DisplayName="Reduce Stitched Vertices", CookInput,
		ToolTip="Let the reduction remove vertices that are stitched to another piece. The stitches move to the remaining vertices, so the pieces stay joined, with fewer stitches. Off keeps every stitched vertex."))
	bool bReduceStitchedVertices = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", AdvancedDisplay, meta=(DisplayName="Reduce Pinned Vertices", CookInput,
		ToolTip="Let the reduction remove pinned vertices (mask 0) whose neighbors are all pinned. Pinned render vertices still follow the skin exactly. The pinned vertices next to free ones, which the free cloth hangs from, always stay."))
	bool bReducePinnedVertices = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", AdvancedDisplay, meta=(DisplayName="Reduce Open Edges", CookInput,
		ToolTip="Let the reduction remove vertices along open edges (hems, cuts) where the edge is nearly straight. Off keeps every open-edge vertex."))
	bool bReduceOpenEdges = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Selection", AdvancedDisplay, meta=(DisplayName="Open Edge Max Turn (deg)", ClampMin="0", ClampMax="90", CookInput,
		EditCondition="bReduceOpenEdges",
		ToolTip="An open-edge vertex is removed only where the edge turns by this angle or less. Larger values remove more and round off corners."))
	float OpenEdgeMaxTurnAngle = 20;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Collision", meta=(DisplayName="Collide With Physics Asset", ToolTip="Push the cloth out of the spheres and capsules of the component's physics asset."))
	bool bPhysicsAssetCollision = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Collision", meta=(EditCondition="bPhysicsAssetCollision", ToolTip="Physics Asset for this card. Empty uses the deformer override or the component Physics Asset."))
	TObjectPtr<UPhysicsAsset> PhysicsAssetOverride;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Collision", AdvancedDisplay, meta=(DisplayName="Physics Bodies", ToolTip="Bones whose physics bodies are used. Empty = all bodies."))
	TArray<FName> CollisionBones;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Collision", AdvancedDisplay, meta=(DisplayName="Body Component Tag", ToolTip="Only collide with the cook cache body mesh when a component with this tag shows that mesh. None = always."))
	FName BodyComponentTag;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Collision", meta=(DisplayName="Collide With Groups", ToolTip="Indices (in the deformer's setting list) of other groups to collide with."))
	TArray<int32> CollisionGroups;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Collision", meta=(DisplayName="Thickness (cm)", ClampMin="0", ToolTip="Gap kept between the cloth and collision surfaces."))
	float CollisionThickness = 0.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Collision", meta=(DisplayName="Friction", ClampMin="0", ClampMax="1",
		ToolTip="Friction against capsules and unsimulated body surfaces. 0 = slides freely; 0.3 to 0.6 keeps hair on the shoulders and cloth on the lap. Contacts between swings stay frictionless."))
	float CollisionFriction = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Collision", meta=(DisplayName="Collide With Unsimulated Parts", ToolTip="Use the triangles of this mesh that are not simulated (for example the legs) as collision surfaces."))
	bool bCollideWithBodySections = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Collision", meta=(DisplayName="Self Collision", ToolTip="Collide this group with its own triangles. Costs extra GPU time."))
	bool bSelfCollision = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Collision", meta=(DisplayName="Self Collision in Lightweight Mode", EditCondition="bSelfCollision", ToolTip="Use discrete particle-triangle self collision for this card in Lightweight Mode. Cloth CCD and Edge Contacts are disabled in that mode."))
	bool bSelfCollisionInLightweightMode = false;

	bool UsesSelfCollision(bool bLightweight) const { return bSelfCollision && (!bLightweight || bSelfCollisionInLightweightMode); }

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Collision", meta=(DisplayName="Cloth CCD",
		ToolTip="Continuous collision detection for this swing against cloth triangles and, when Edge Contacts is enabled, cloth edges. On catches fast pass-through between substeps. Off uses cheaper discrete contacts. Does not affect Physics Asset capsules or unsimulated body surfaces. Changing this does not require rebuilding the cache."))
	bool bContinuousCollisionDetection = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Collision", meta=(DisplayName="Edge Contacts",
		ToolTip="Also keeps the edges of this swing from crossing the edges of the cloth it collides with (itself with Self Collision, and the checked swings). Helps coarse meshes that still pass through. Costs much more GPU time than Self Collision alone."))
	bool bEdgeCollision = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Collision", meta=(DisplayName="Borders and Folds Only", EditCondition="bEdgeCollision",
		ToolTip="Edge Contacts: only the border edges (hems, openings) and the edges of sharp folds look for crossing edges. Much cheaper; flat inner areas rely on the particle-triangle contacts. Changing this does not require rebuilding the cache."))
	bool bEdgeContactsBordersOnly = false;
};
