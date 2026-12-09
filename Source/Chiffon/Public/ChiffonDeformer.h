#pragma once

#include "CoreMinimal.h"
#include "Animation/MeshDeformer.h"
#include "ChiffonExecution.h"
#include "ChiffonDeformer.generated.h"

class UChiffonCookCache;
class UChiffonSetting;
class UPhysicsAsset;
class USkeletalMesh;

/** Effective counts for one simulated card, after applying solver defaults and card overrides. */
struct FChiffonCardSolverCounts
{
	int32 Substeps;
	int32 ShapeIterations;
	int32 SkinPositionIterations;
	int32 LocalVolumeIterations;
};

/**
 * Cloth of one character: the mesh, its swings (skirt, ribbon, ...) and the cooked data, all in this one asset.
 * Edit it in the Chiffon editor (double-click the asset).
 */
UCLASS(BlueprintType, Blueprintable)
class CHIFFON_API UChiffonDeformer : public UMeshDeformer
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Character", meta=(DisplayName="Mesh", ToolTip="Skeletal mesh this cloth is made for."))
	TObjectPtr<USkeletalMesh> Mesh;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Character", meta=(DisplayName="LODs", ToolTip="LODs of the mesh that are simulated. Other LODs are shown with plain skinning."))
	TArray<int32> LODs = { 0 };

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Character", meta=(DisplayName="Overall Wind Multiplier", ClampMin="0", UIMax="4", ToolTip="Scales wind for all swings. 0 stops wind while preserving each swing's response."))
	float WindMultiplier = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Character", meta=(DisplayName="Physics Asset",
		ToolTip="Capsules and spheres the cloth collides with. None = the physics asset of the character's mesh component."))
	TObjectPtr<UPhysicsAsset> PhysicsAsset;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Character", AdvancedDisplay, meta=(DisplayName="Weld Tolerance (cm)", ClampMin="0",
		ToolTip="Maximum gap between matching seam endpoints. 0 = exact positions. Ambiguous or invalid connections stay separate."))
	float WeldTolerance = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Body", meta=(DisplayName="Body Mesh", ToolTip="Optional separate body mesh used as a collision surface and by Distance From Body layers."))
	TObjectPtr<USkeletalMesh> BodyMesh;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Body", meta=(DisplayName="Body LOD", ClampMin="0", ToolTip="LOD of the body mesh."))
	int32 BodyLOD = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Body", meta=(DisplayName="Body Material Slots", ToolTip="Body material slots used for collision. Empty = all slots."))
	TArray<FName> BodyMaterialSlots;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Body", AdvancedDisplay, meta=(DisplayName="Body To Cloth", ToolTip="Transform from the body reference pose to the cloth reference pose."))
	FTransform BodyToCloth = FTransform::Identity;

	/** One entry per swing, owned by this asset. The order is the group index; a vertex claimed by several swings belongs to the first one. */
	UPROPERTY(Instanced, BlueprintReadWrite, Category="Swings")
	TArray<TObjectPtr<UChiffonSetting>> Settings;

	/** Cooked data, one per LOD, owned by this asset. Built by the editor; never edited by hand. */
	UPROPERTY(Instanced, BlueprintReadOnly, Category="Swings")
	TArray<TObjectPtr<UChiffonCookCache>> CookCaches;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(DisplayName="Lightweight Mode", ToolTip="Skip bend constraints, Cloth CCD and Edge Contacts. Self collision needs each card's Self Collision in Lightweight Mode. Unsimulated parts, the Body Mesh and Collide With Groups follow the card settings, with discrete contacts. Distance, shape, skin position, stretch limits and Physics Asset collisions use their authored settings."))
	bool bLightweightMode = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(DisplayName="Bend Constraints", EditCondition="!bLightweightMode",
		ToolTip="Solve bend constraints for all swings. Off skips them entirely (each swing's Bend Stiffness is then unused), like Lightweight Mode, which always skips them."))
	bool bUseBendConstraints = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(DisplayName="Substeps", ClampMin="1", ClampMax="16", ToolTip="Default subdivisions of each physics tick. Individual motion cards can override this count."))
	int32 Substeps = 2;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(DisplayName="Iterations", ClampMin="1", ClampMax="32", ToolTip="Constraint iterations per substep, for all swings. More = stiffer, slower."))
	int32 SolverIterations = 2;

	/** Local tetrahedral volume correction sweeps per soft body substep. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(DisplayName="Local Volume Iterations", ClampMin="0", ClampMax="32", ToolTip="Default local volume correction sweeps per soft body substep. 0 disables these sweeps. Soft body cards can override this count."))
	int32 LocalVolumeIterations = 2;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(ClampMin="0", ClampMax="32", ToolTip="Default local edge direction corrections per substep. Individual motion cards can override this count."))
	int32 ShapeIterations = 2;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(ClampMin="0", ClampMax="32", ToolTip="Default skin position corrections per substep. Individual motion cards can override this count."))
	int32 SkinPositionIterations = 2;

	FChiffonCardSolverCounts ResolveSolverCounts(const UChiffonSetting& Card) const;
	FIntPoint GetSpringIterations(const UChiffonSetting& Card) const;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(ClampMin="-1", ClampMax="32", ToolTip="Maximum edge-shortening sweeps per solver iteration, using each swing's Allowed Stretch. -1 preserves the solver default, 0 skips edge-shortening. Positive limits stop correcting once no movable edge exceeds its allowance."))
	int32 MaxStretchIterations = 2;

	/** Use the first available stretch sweep for unilateral constraints spanning several surface edges. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(DisplayName="Coarse-to-Fine Stretch", ToolTip="Budgets of 2, 4 and 8 unlock one, two and three coarse mesh levels. Solve each once, coarsest first, distributing displacements over the surface. Remaining sweeps solve adjacent edges using the same stretch allowance."))
	bool bCoarseToFineStretch = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(ClampMin="-1", ClampMax="32", DisplayName="Physics Asset Push-Out Iterations", ToolTip="-1 checks spheres and capsules during pin, stretch and contact correction as before. 0 disables their push-out. A positive value runs up to this many sweeps after stretch per solver iteration; the final render surface still gets one contact check."))
	int32 CapsulePushOutIterations = -1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(ClampMin="0", ClampMax="32", DisplayName="Mesh Contact Push-Out Iterations", ToolTip="Correction passes for enabled body triangles and cloth contacts per solver iteration (per substep on CPU). 0 disables mesh contacts. Does not multiply the CCD time search."))
	int32 MeshPushOutIterations = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(DisplayName="Max Updates Per Frame", ClampMin="1", ClampMax="4", ToolTip="Maximum physics ticks per frame. Each tick targets 60 Hz and can stretch to 20 ms. Excess elapsed time is discarded; substeps and iterations apply within each tick."))
	int32 MaxUpdatesPerFrame = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(ToolTip="GPU Auto uses the finalized pose when available. GPU Normal always solves at end of frame. CPU Async runs cloth on a worker. Deformers with active soft bodies use GPU Normal when CPU Async is selected."))
	EChiffonSolverMode SolverMode = EChiffonSolverMode::GPUAuto;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(ToolTip="Auto requests the async compute queue only for early GPU simulation. Availability also depends on the active render graph."))
	EChiffonAsyncCompute AsyncCompute = EChiffonAsyncCompute::Auto;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(DisplayName="Use Morph Targets for Simulation",
		ToolTip="Include morph deformation in cloth targets and same-mesh collision surfaces. GPU Auto and GPU Early use GPU Normal when enabled. CPU Async uses weighted morph deltas on the CPU. Rendered morph targets stay active."))
	bool bUseMorphTargetsForSimulation = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(DisplayName="Allow Unsimulated Mesh Collision",
		ToolTip="Allow the unsimulated triangles selected in each swing and the optional separate Body Mesh to act as colliders. Switch off to skip both for this character."))
	bool bAllowUnsimulatedMeshCollision = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", AdvancedDisplay, meta=(DisplayName="Use Colored Solver", ToolTip="Gauss-Seidel by constraint colors (converges faster) instead of Jacobi (fewer dispatches)."))
	bool bUseColoredSolver = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", AdvancedDisplay, meta=(DisplayName="Use Colored Soft Body Solver", ToolTip="Solve soft-body prisms by conflict-free colors (Gauss-Seidel across each column and across the surface) so forces cross the part in fewer iterations, even when cloth uses Jacobi."))
	bool bUseColoredSoftBodySolver = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", AdvancedDisplay, meta=(DisplayName="Large Edge Candidate Lists",
		ToolTip="Edge Contacts: an edge with more than 64 nearby edges borrows a list of up to 256 from a shared pool, instead of falling back to the slow complete search. Same result, faster in crowded places (skirts, folds). Uses a little more GPU memory (under 1 MB for 1,000 particles)."))
	bool bLargeEdgeCandidateLists = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(DisplayName="Teleport Distance (cm)", ClampMin="0",
		ToolTip="If the component moves farther than this in one frame, the cloth resets to the skin. 0 = never."))
	float TeleportDistance = 100;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(DisplayName="Teleport Angle (deg)", ClampMin="0", ClampMax="180",
		ToolTip="If the component turns more than this in one frame, the cloth resets to the skin. 0 = never."))
	float TeleportAngle = 0.f;

	virtual void Serialize(FArchive& Ar) override;

	virtual UMeshDeformerInstanceSettings* CreateSettingsInstance(UMeshComponent* InMeshComponent) override;
	virtual UMeshDeformerInstance* CreateInstance(UMeshComponent* InMeshComponent, UMeshDeformerInstanceSettings* InSettings) override;

#if WITH_EDITOR
	/**
	 * Set by the editor module. Checks the cooked data of a deformer and, with bBuild, rebuilds what is out of date.
	 * Returns what is wrong, or an empty string.
	 */
	DECLARE_DELEGATE_RetVal_TwoParams(FString, FOnCheckCaches, UChiffonDeformer*, bool);
	static FOnCheckCaches OnCheckCaches;

	/** Set by the editor module. Brings the cooked data up to date for a packaged game. Returns what is wrong, or an empty string. */
	DECLARE_DELEGATE_RetVal_OneParam(FString, FOnCookCaches, UChiffonDeformer*);
	static FOnCookCaches OnCookCaches;

	virtual void BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform) override;
	virtual void OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext) override;

	virtual EDataValidationResult IsDataValid(FDataValidationContext& Context) const override;
#endif
};
