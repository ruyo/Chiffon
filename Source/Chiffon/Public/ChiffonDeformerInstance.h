#pragma once

#include "CoreMinimal.h"
#include "Animation/MeshDeformerInstance.h"
#include "PrimitiveComponentId.h"
#include "ChiffonPreviewGrabPoint.h"
#include "ChiffonDeformerInstance.generated.h"

/** Most recent half-second window of this preview character's complete Chiffon GPU work. */
struct FChiffonPreviewPerformance
{
	double AverageMs = 0;
	double PeakMs = 0;
	double UpdatedAt = 0;
	uint32 Particles = 0;
	uint32 OriginalParticles = 0;
	uint32 Samples = 0;
	bool bSupported = true;
	double GraphicsBusyMs = 0, ComputeBusyMs = 0;
	double GraphicsWaitMs = 0, ComputeWaitMs = 0;
	double CpuSolveMs = 0, RenderWaitMs = 0;
	FName Solver;
	bool bAsync = false;
};

#if WITH_EDITOR
struct FChiffonPreviewFrame
{
	uint64 Frame = 0;
	int32 ComparisonStep = INDEX_NONE;
	uint64 ComparisonRun = 0;
	double ClothMs = -1, GraphicsWait = -1, ComputeWait = -1, CpuMs = -1, RenderWait = -1;
	FName Solver;
	bool bAsync = false, bReplayed = false;
};

// A measured live sequence and two replays of the exact same rendered positions and tangents.
inline constexpr int32 ChiffonComparisonMaxFrames = 64;
inline constexpr uint64 ChiffonComparisonBudget = 192ull * 1024 * 1024;
#endif

struct FChiffonFrameBindings;
struct FChiffonRenderState;
struct FChiffonInstanceData;
class USkinnedMeshComponent;
class UChiffonDeformer;

UCLASS()
class CHIFFON_API UChiffonDeformerInstanceSettings : public UMeshDeformerInstanceSettings
{
	GENERATED_BODY()
};

UCLASS(Transient, BlueprintType)
class CHIFFON_API UChiffonDeformerInstance : public UMeshDeformerInstance
{
	GENERATED_BODY()

public:
	void Initialize(USkinnedMeshComponent* Component, UChiffonDeformer* Deformer);
	/** Override level wind in world space (m/s). Zero keeps this instance in still air. */
	UFUNCTION(BlueprintCallable, Category="Chiffon")
	void SetWindVelocity(FVector WorldVelocityMetersPerSecond);

	/** Resume sampling the level's wind sources at this mesh. This is the default for new instances. */
	UFUNCTION(BlueprintCallable, Category="Chiffon")
	void UseLevelWind();

	/** The latest world-space wind input in m/s, before character and card multipliers. */
	UFUNCTION(BlueprintPure, Category="Chiffon")
	FVector GetWindVelocity() const;

	/**
	 * Restart the simulation at the current pose on the next update, e.g. after a camera cut or a spawn.
	 * Warmup Ticks (0-32, 1/60 s each) are then solved at that pose in the same frame, so the cloth starts
	 * hanging instead of falling from the skin. Each costs about as much as a normal tick, all in that frame.
	 */
	UFUNCTION(BlueprintCallable, Category="Chiffon", meta=(UIMin="0", UIMax="32", ClampMin="0", ClampMax="32"))
	void ResetSimulation(int32 WarmupTicks = 0);

	/** Reset Simulation on every Chiffon instance of the component. Returns false when it has none. */
	UFUNCTION(BlueprintCallable, Category="Chiffon", meta=(DisplayName="Reset Chiffon Simulation", UIMin="0", UIMax="32", ClampMin="0", ClampMax="32"))
	static bool ResetChiffonSimulation(USkinnedMeshComponent* Component, int32 WarmupTicks = 0);

	/**
	 * Blend the displayed cloth between the skinned pose (0) and the simulation (1), over Blend Time in world
	 * seconds from the current value. At 0 the solver pauses; raising the blend again restarts it at the current pose.
	 */
	UFUNCTION(BlueprintCallable, Category="Chiffon", meta=(UIMin="0", UIMax="1", ClampMin="0", ClampMax="1"))
	void SetSimulationBlend(float Alpha, float BlendTimeSeconds = 0.f);

	/** The blend shown this frame: 0 the skinned pose, 1 the simulated cloth. New instances start at 1. */
	UFUNCTION(BlueprintPure, Category="Chiffon")
	float GetSimulationBlend() const;

	/** Set Simulation Blend on every Chiffon instance of the component. Returns false when it has none. */
	UFUNCTION(BlueprintCallable, Category="Chiffon", meta=(DisplayName="Set Chiffon Simulation Blend", UIMin="0", UIMax="1", ClampMin="0", ClampMax="1"))
	static bool SetChiffonSimulationBlend(USkinnedMeshComponent* Component, float Alpha, float BlendTimeSeconds = 0.f);

#if WITH_EDITOR
	/** Opt in to asynchronous snapshots of the displayed vertices for viewport hit testing. */
	void SetPreviewPress(int32 Group, const FVector4f& Sphere);
	void SetPreviewGrabPickingEnabled(bool bEnabled);
	bool GetPreviewGrabPositions(int32 LOD, TArray<FVector3f>& OutComponentRenderPositions) const;
	/** The transient grab is local to this preview instance. INDEX_NONE releases it. */
	void SetPreviewGrab(int32 ParticleIndex, const FVector3f& ComponentTarget,
		TSharedPtr<const TArray<FChiffonPreviewGrabPoint>> Neighbors = nullptr);
	void SetCollectPreviewPerformance(bool bEnabled) { bCollectPreviewPerformance = bEnabled; }
	FChiffonPreviewPerformance GetPreviewPerformance() const;
	void TakePreviewFrames(TArray<FChiffonPreviewFrame>& Out);
	void SetPreviewComparison(uint64 Run, int32 Step, int32 FramesPerLeg = ChiffonComparisonMaxFrames)
	{
		ComparisonRun = Run;
		ComparisonStep = Step;
		ComparisonCount = FramesPerLeg;
		ComparisonFrame = GFrameCounter;
	}
#endif
	UFUNCTION(BlueprintPure, Category="Chiffon")
	FString GetExecutionStatus() const;

	UChiffonDeformer* GetSourceDeformer() const;
	virtual void AllocateResources() override;
	virtual void ReleaseResources() override;
	virtual void BeginDestroy() override;
	virtual void EnqueueWork(const FEnqueueWorkDesc& InDesc) override;
	virtual EMeshDeformerOutputBuffer GetOutputBuffers() const override;
	virtual UMeshDeformerInstance* GetInstanceForSourceDeformer() override { return this; }

#if WITH_EDITORONLY_DATA
	virtual bool RequestReadbackDeformerGeometry(TUniquePtr<FMeshDeformerGeometryReadbackRequest> InRequest) override { return false; }
#endif

private:
	void RefreshLevelWind(UWorld* World);
	FDelegateHandle LevelWindHandle;
	bool bOverrideLevelWind = false;
	uint64 LevelWindFrame = MAX_uint64;
	mutable FCriticalSection WindMutex;
	FVector WorldWindVelocity = FVector::ZeroVector;
#if WITH_EDITOR
	TSharedPtr<struct FChiffonPreviewGrabSurface> PreviewGrabSurface;
	int32 GrabParticle = INDEX_NONE;
	FVector3f GrabTarget = FVector3f::ZeroVector;
	TSharedPtr<const TArray<FChiffonPreviewGrabPoint>> GrabNeighbors, SnapshotGrabNeighbors;
	uint64 GrabSnapshotFrame = MAX_uint64;
	int32 PressGroup = INDEX_NONE, SnapshotPressGroup = INDEX_NONE;
	FVector4f PressSphere = FVector4f(0,0,0,0), SnapshotPressSphere = FVector4f(0,0,0,0);
	int32 SnapshotGrabParticle = INDEX_NONE;
	FVector3f SnapshotGrabTarget = FVector3f::ZeroVector;
	void CapturePreviewGrab(struct FChiffonFrame& Frame);
	uint64 ComparisonRun = 0, ComparisonFrame = MAX_uint64;
	int32 ComparisonStep = INDEX_NONE, ComparisonCount = ChiffonComparisonMaxFrames;
	bool bCollectPreviewPerformance = false;
	bool bValidateEarly = false;
	uint64 ValidationPoseQpc = 0;
#endif
	TSharedPtr<struct FChiffonCpuContext> CpuContext;
	FDelegateHandle EarlyPoseHandle;
	uint64 EarlyPoseSerial = 0;
	void OnBonesFinalized();
	float GetUpdateDelta(const UWorld* World) const;
	TSharedPtr<FChiffonFrameBindings> FrameBindings;
	/** Bumped by ResetSimulation and copied into every captured frame; the solvers restart when it changes. */
	uint32 ResetSerial = 0;
	int32 ResetWarmupTicks = 0;
	/** Simulation blend ramp: from BlendFrom at BlendStartTime to BlendTo after BlendDuration (world seconds). */
	float BlendFrom = 1.f, BlendTo = 1.f, BlendDuration = 0.f;
	double BlendStartTime = 0.0;
	double GetBlendClock() const;
	/** Copies the game's reset and blend requests into a captured frame. */
	void StampControls(struct FChiffonFrame& Frame) const;
	FPrimitiveComponentId ComponentId;
	TWeakObjectPtr<USkinnedMeshComponent> SourceComponent;
	TWeakObjectPtr<UChiffonDeformer> SourceDeformer;
	TSharedPtr<const FChiffonInstanceData, ESPMode::ThreadSafe> SimulationInput;
	TSharedPtr<FChiffonRenderState, ESPMode::ThreadSafe> RenderState;
	/** World time and frame of the previous update, so frames that skip EnqueueWork still advance the simulation. */
	double LastUpdateTime = -1.0;
	float LastUpdateDelta = 0.f;
	uint64 LastUpdateFrame = 0;
};
