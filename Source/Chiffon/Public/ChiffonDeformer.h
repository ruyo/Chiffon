#pragma once

#include "CoreMinimal.h"
#include "Animation/MeshDeformer.h"
#include "ChiffonDeformer.generated.h"

/** GPU cloth deformer: skins the mesh, then simulates the groups of its settings (XPBD) and writes positions and tangents. */
UCLASS(BlueprintType, Blueprintable)
class CHIFFON_API UChiffonDeformer : public UMeshDeformer
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Groups", meta=(DisplayName="Settings",
		ToolTip="One entry per swinging group. The order is the group index; a vertex claimed by several settings belongs to the first one."))
	TArray<TObjectPtr<class UChiffonSetting>> Settings;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Groups", meta=(DisplayName="Cook Caches", ToolTip="One cache per mesh and LOD. Rebuild after changing settings or meshes."))
	TArray<TObjectPtr<class UChiffonCookCache>> CookCaches;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", meta=(DisplayName="Iterations", ClampMin="1", ClampMax="32", ToolTip="Constraint iterations per substep, for all groups. More = stiffer, slower. Substeps are set per group in each setting (Motion)."))
	int32 SolverIterations = 4;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Solver", AdvancedDisplay, meta=(DisplayName="Use Colored Solver", ToolTip="Gauss-Seidel by constraint colors (converges faster) instead of Jacobi (fewer dispatches)."))
	bool bUseColoredSolver = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Reset", meta=(DisplayName="Teleport Distance (cm)", ClampMin="0",
		ToolTip="If the component moves farther than this in one frame, the cloth resets to the skin. 0 = never."))
	float TeleportDistance = 100;

	virtual UMeshDeformerInstanceSettings* CreateSettingsInstance(UMeshComponent* InMeshComponent) override;
	virtual UMeshDeformerInstance* CreateInstance(UMeshComponent* InMeshComponent, UMeshDeformerInstanceSettings* InSettings) override;
};
