#include "ChiffonDeformerInstance.h"
#include "ChiffonRender.h"
#include "ChiffonCpuSolver.h"
#include "ChiffonFrameBindings.h"
#if WITH_EDITOR
#include "ChiffonFrameProbe.h"
#endif
#include "Misc/ScopeLock.h"
#include "RenderingThread.h"
#include "ChiffonSimulation.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/World.h"
#include "SceneInterface.h"
#include "ChiffonDeformer.h"
#include "ChiffonSetting.h"
#include "ChiffonCookCache.h"
#include "Engine/SkeletalMesh.h"

void UChiffonDeformerInstance::Initialize(USkinnedMeshComponent* Component, UChiffonDeformer* Deformer)
{
	FrameBindings = MakeShared<FChiffonFrameBindings>();
	ComponentId = Component->GetPrimitiveSceneId();
	SourceComponent = Component;
	SourceDeformer = Deformer;
	SimulationInput = BuildChiffonInstanceData(Deformer, Component);
	LevelWindHandle = FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates.AddUObject(this, &UChiffonDeformerInstance::RefreshLevelWind);
	RefreshLevelWind(Component->GetWorld());
	EarlyPoseHandle = Component->RegisterOnBoneTransformsFinalizedDelegate(
		FOnBoneTransformsFinalizedMultiCast::FDelegate::CreateUObject(this, &UChiffonDeformerInstance::OnBonesFinalized));
#if WITH_EDITOR
	bValidateEarly = Component->ComponentHasTag(TEXT("ChiffonValidateEarly"));
	if (Component->ComponentHasTag(TEXT("ChiffonFrameProbe")) && FParse::Param(FCommandLine::Get(), TEXT("ChiffonFrameProbe")))
	{
		FrameProbeHandle = Component->RegisterOnBoneTransformsFinalizedDelegate(FOnBoneTransformsFinalizedMultiCast::FDelegate::CreateUObject(this, &UChiffonDeformerInstance::OnProbeBonesFinalized));
	}
#endif
}

void UChiffonDeformerInstance::ResetSimulation(int32 WarmupTicks)
{
	check(IsInGameThread());
	++ResetSerial;
	ResetWarmupTicks = FMath::Clamp(WarmupTicks, 0, ChiffonMaxWarmupTicks);
}

bool UChiffonDeformerInstance::ResetChiffonSimulation(USkinnedMeshComponent* Component, int32 WarmupTicks)
{
	bool bFound = false;
	if (Component)
	{
		// One instance per deformer slot: LODs with their own deformer have their own history.
		for (UMeshDeformerInstance* Instance : Component->GetMeshDeformerInstances().DeformerInstances)
		{
			if (auto* Chiffon = Cast<UChiffonDeformerInstance>(Instance ? Instance->GetInstanceForSourceDeformer() : nullptr))
			{
				Chiffon->ResetSimulation(WarmupTicks);
				bFound = true;
			}
		}
	}
	return bFound;
}

void UChiffonDeformerInstance::StampControls(FChiffonFrame& Frame) const
{
	Frame.ResetSerial = ResetSerial;
	Frame.WarmupTicks = ResetWarmupTicks;
	Frame.SimulationBlend = GetSimulationBlend();
}

double UChiffonDeformerInstance::GetBlendClock() const
{
	const USkinnedMeshComponent* Component = SourceComponent.Get();
	const UWorld* World = Component ? Component->GetWorld() : nullptr;
	return World ? World->GetTimeSeconds() : 0.0;
}

void UChiffonDeformerInstance::SetSimulationBlend(float Alpha, float BlendTimeSeconds)
{
	check(IsInGameThread());
	BlendFrom = GetSimulationBlend();
	BlendTo = FMath::IsNaN(Alpha) ? 1.f : FMath::Clamp(Alpha, 0.f, 1.f);
	BlendDuration = FMath::IsNaN(BlendTimeSeconds) ? 0.f : FMath::Max(0.f, BlendTimeSeconds);
	BlendStartTime = GetBlendClock();
}

float UChiffonDeformerInstance::GetSimulationBlend() const
{
	if (BlendDuration <= 0.f) return BlendTo;
	const double Fraction = (GetBlendClock() - BlendStartTime) / BlendDuration;
	return FMath::Lerp(BlendFrom, BlendTo, float(FMath::Clamp(Fraction, 0.0, 1.0)));
}

bool UChiffonDeformerInstance::SetChiffonSimulationBlend(USkinnedMeshComponent* Component, float Alpha, float BlendTimeSeconds)
{
	bool bFound = false;
	if (Component)
	{
		for (UMeshDeformerInstance* Instance : Component->GetMeshDeformerInstances().DeformerInstances)
		{
			if (auto* Chiffon = Cast<UChiffonDeformerInstance>(Instance ? Instance->GetInstanceForSourceDeformer() : nullptr))
			{
				Chiffon->SetSimulationBlend(Alpha, BlendTimeSeconds);
				bFound = true;
			}
		}
	}
	return bFound;
}

void UChiffonDeformerInstance::SetWindVelocity(FVector WorldVelocityMetersPerSecond)
{
	FScopeLock Lock(&WindMutex);
	bOverrideLevelWind = true;
	WorldWindVelocity = WorldVelocityMetersPerSecond.ContainsNaN() ? FVector::ZeroVector : WorldVelocityMetersPerSecond;
}

void UChiffonDeformerInstance::UseLevelWind()
{
	{
		FScopeLock Lock(&WindMutex);
		bOverrideLevelWind = false;
		LevelWindFrame = MAX_uint64;
		WorldWindVelocity = FVector::ZeroVector;
	}
	if (const USkinnedMeshComponent* Component = SourceComponent.Get()) RefreshLevelWind(Component->GetWorld());
}

FVector UChiffonDeformerInstance::GetWindVelocity() const
{
	FScopeLock Lock(&WindMutex);
	return WorldWindVelocity;
}

void UChiffonDeformerInstance::RefreshLevelWind(UWorld* World)
{
	if (!IsInGameThread() || !World) return;
	const USkinnedMeshComponent* Component = SourceComponent.Get();
	if (!Component || Component->GetWorld() != World) return;

	// Early pose and parallel end-of-frame work consume the same game-thread sample.
	FScopeLock Lock(&WindMutex);
	if (bOverrideLevelWind || LevelWindFrame == GFrameCounter) return;
	LevelWindFrame = GFrameCounter;
	WorldWindVelocity = FVector::ZeroVector;
	if (World->Scene)
	{
		FVector Direction = FVector::ZeroVector;
		float Speed = 0.f, MinGust = 0.f, MaxGust = 0.f;
		World->Scene->GetWindParameters_GameThread(Component->GetComponentLocation(), Direction, Speed, MinGust, MaxGust);
		// At the exact center of a point source UE can return an undefined direction.
		const FVector Velocity = Direction * Speed;
		if (!Velocity.ContainsNaN()) WorldWindVelocity = Velocity;
	}
}

float UChiffonDeformerInstance::GetUpdateDelta(const UWorld* World) const
{
	if (!World || LastUpdateTime < 0) return 0;
	if (LastUpdateFrame == GFrameCounter) return LastUpdateDelta;
	const double Now = World->GetTimeSeconds();
	return GFrameCounter == LastUpdateFrame + 1 || Now <= LastUpdateTime ? World->GetDeltaSeconds() : float(Now - LastUpdateTime);
}

void UChiffonDeformerInstance::OnBonesFinalized()
{
	if (!IsInGameThread()) return;
#if WITH_EDITOR
	if (ComparisonFrame == GFrameCounter && ComparisonStep >= ChiffonComparisonLength) return;
	if (bValidateEarly) ValidationPoseQpc = FPlatformTime::Cycles64();
#endif
	auto* Deformer = SourceDeformer.Get();
	auto* Component = SourceComponent.Get();
	if (!Deformer || !Component || !RenderState || !SimulationInput ||
		Component->GetMeshDeformerInstance() != this || !SimulationInput->LODs.Contains(Component->GetPredictedLODLevel())) return;
	RefreshLevelWind(Component->GetWorld());
	if (ResolveChiffonSolver(Deformer->SolverMode, Deformer->bUseMorphTargetsForSimulation) == EChiffonSolverMode::GPUNormal) return;
	FChiffonFrame Frame = FrameBindings->Capture(*Component, *Deformer, GetWindVelocity());
	if (Frame.SolverMode == EChiffonSolverMode::GPUNormal) return;
	StampControls(Frame);
	Frame.PoseFrame = GFrameCounter;
	Frame.PoseSerial = ++EarlyPoseSerial;
#if WITH_EDITOR
	CapturePreviewGrab(Frame);
	const UWorld* World = Component->GetWorld();
	Frame.bEditorPreviewWorld = World && World->WorldType == EWorldType::EditorPreview;
	Frame.NotificationQpc = ValidationPoseQpc;
	Frame.bCollectPreviewPerformance = bCollectPreviewPerformance;
#endif
	if (Frame.SolverMode == EChiffonSolverMode::CPUAsync)
	{
		PrepareChiffonCpu(CpuContext, *Component, *SimulationInput, Frame, GetUpdateDelta(Component->GetWorld()), false);
		return;
	}
	EnqueueChiffonEarlySolver(RenderState, Component->GetPredictedLODLevel(), GetUpdateDelta(Component->GetWorld()), MoveTemp(Frame));
}

#if WITH_EDITOR
void UChiffonDeformerInstance::OnProbeBonesFinalized()
{
	USkinnedMeshComponent* Component = SourceComponent.Get();
	if (Component && Component->GetMeshDeformerInstance() == this && RenderState && SourceDeformer.IsValid() && SimulationInput && IsInGameThread())
	{
		const uint64 NotificationTime = FPlatformTime::Cycles64();
		FChiffonFrame Frame;
		if (ChiffonProbeNeedsPose()) Frame = FrameBindings->Capture(*Component, *SourceDeformer.Get(), GetWindVelocity());
		StampControls(Frame);
		Frame.ProbeSerial = ++ProbePoseSerial;
		CaptureChiffonFrameProbe(*Component, RenderState, MoveTemp(Frame), NotificationTime, ProbeSkinCache);
	}
}
#endif

FString UChiffonDeformerInstance::GetExecutionStatus() const
{
	if (!RenderState) return TEXT("Waiting for simulation");
	FChiffonRenderState::FExecution Status;
	{
		FScopeLock Lock(&RenderState->ExecutionMutex);
		Status = RenderState->Execution;
	}
	if (Status.Actual.IsNone()) return TEXT("Waiting for simulation");
	const TCHAR* Modes[] = { TEXT("GPU Auto"), TEXT("GPU Normal"), TEXT("GPU Early"), TEXT("CPU Async") };
	const TCHAR* Queues[] = { TEXT("Auto"), TEXT("ON"), TEXT("OFF") };
	const FString Reason = Status.Reason.IsNone() ? FString() : FString::Printf(TEXT(" (%s)"), *Status.Reason.ToString());
	const FString QueueReason = Status.QueueReason.IsNone() ? FString() : FString::Printf(TEXT(" (%s)"), *Status.QueueReason.ToString());
	return FString::Printf(TEXT("Solver: %s -> %s%s\nAsync Compute: %s -> %s%s"), Modes[uint8(Status.Requested)],
		*Status.Actual.ToString(), *Reason, Queues[uint8(Status.Queue)], Status.bAsync ? TEXT("ON") : TEXT("OFF"), *QueueReason);
}

UChiffonDeformer* UChiffonDeformerInstance::GetSourceDeformer() const
{
	return SourceDeformer.Get();
}

#if WITH_EDITOR
void UChiffonDeformerInstance::SetPreviewGrabPickingEnabled(bool bEnabled)
{
	if (bEnabled == PreviewGrabSurface.IsValid()) return;
	if (bEnabled)
	{
		PreviewGrabSurface = MakeShared<FChiffonPreviewGrabSurface>();
	}
	else
	{
		PreviewGrabSurface.Reset();
		SetPreviewGrab(INDEX_NONE, FVector3f::ZeroVector);
	}
}

bool UChiffonDeformerInstance::GetPreviewGrabPositions(int32 LOD, TArray<FVector3f>& OutComponentRenderPositions) const
{
	if (!PreviewGrabSurface) return false;
	FScopeLock Lock(&PreviewGrabSurface->Mutex);
	if (LOD != PreviewGrabSurface->LOD || PreviewGrabSurface->Positions.IsEmpty()) return false;
	OutComponentRenderPositions = PreviewGrabSurface->Positions;
	return true;
}

void UChiffonDeformerInstance::SetPreviewGrab(int32 ParticleIndex, const FVector3f& ComponentTarget,
	TSharedPtr<const TArray<FChiffonPreviewGrabPoint>> Neighbors)
{
	PressGroup = INDEX_NONE;
	GrabParticle = PreviewGrabSurface && !ComponentTarget.ContainsNaN() ? ParticleIndex : INDEX_NONE;
	GrabNeighbors = GrabParticle != INDEX_NONE ? MoveTemp(Neighbors) : nullptr;
	GrabTarget = GrabParticle != INDEX_NONE ? ComponentTarget : FVector3f::ZeroVector;
}

void UChiffonDeformerInstance::SetPreviewPress(int32 Group, const FVector4f& Sphere)
{
	SetPreviewGrab(INDEX_NONE, FVector3f::ZeroVector);
	if (PreviewGrabSurface && !Sphere.ContainsNaN() && Sphere.W > 0)
	{
		PressGroup = Group;
		PressSphere = Sphere;
	}
}

void UChiffonDeformerInstance::CapturePreviewGrab(FChiffonFrame& Frame)
{
	// Early solve and final publication must consume the same input even if a mouse event falls between them.
	if (GrabSnapshotFrame != GFrameCounter)
	{
		GrabSnapshotFrame = GFrameCounter;
		SnapshotPressGroup = PressGroup;
		SnapshotPressSphere = PressSphere;
		SnapshotGrabParticle = GrabParticle;
		SnapshotGrabTarget = GrabTarget;
		SnapshotGrabNeighbors = GrabNeighbors;
	}
	Frame.PreviewGrabParticle = SnapshotGrabParticle;
	Frame.PreviewGrabTarget = SnapshotGrabTarget;
	Frame.PreviewGrabNeighbors = SnapshotGrabNeighbors;
	Frame.PreviewGrabSurface = PreviewGrabSurface;
	Frame.AddPressSphere(SnapshotPressGroup, SnapshotPressSphere);
}

void UChiffonDeformerInstance::TakePreviewFrames(TArray<FChiffonPreviewFrame>& Out)
{
	if (!RenderState) return;
	FScopeLock Lock(&RenderState->PreviewPerformanceMutex);
	Swap(Out, RenderState->ReadyFrames);
	RenderState->ReadyFrames.Reset();
}

FChiffonPreviewPerformance UChiffonDeformerInstance::GetPreviewPerformance() const
{
	if (!RenderState) return {};
	FScopeLock Lock(&RenderState->PreviewPerformanceMutex);
	return RenderState->PreviewPerformance;
}
#endif

void UChiffonDeformerInstance::AllocateResources()
{
	if (!RenderState)
	{
		RenderState = MakeShared<FChiffonRenderState, ESPMode::ThreadSafe>();
		RenderState->Input = SimulationInput;
		UE_LOG(LogTemp, Display, TEXT("Chiffon M1 instance allocated: %s"), *GetPathName());
	}
}

void UChiffonDeformerInstance::ReleaseResources()
{
	CpuContext.Reset();
	if (RenderState)
	{
		ENQUEUE_RENDER_COMMAND(ChiffonRelease)(
			[State = MoveTemp(RenderState)](FRHICommandListImmediate& RHICmdList)
			{
				UE_LOG(LogTemp, Display, TEXT("Chiffon M1 state released: vertices=%u"), State->VertexCount);
				State->bReleased = true;
				State->ParticlePositions.SafeRelease();
			});
	}
}

void UChiffonDeformerInstance::BeginDestroy()
{
	FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates.Remove(LevelWindHandle);
	if (EarlyPoseHandle.IsValid() && SourceComponent.IsValid())
		SourceComponent->UnregisterOnBoneTransformsFinalizedDelegate(EarlyPoseHandle);
#if WITH_EDITOR
	if (FrameProbeHandle.IsValid() && SourceComponent.IsValid())
	{
		SourceComponent->UnregisterOnBoneTransformsFinalizedDelegate(FrameProbeHandle);
	}
#endif
	ReleaseResources();
	Super::BeginDestroy();
}

void UChiffonDeformerInstance::EnqueueWork(const FEnqueueWorkDesc& InDesc)
{
	if (InDesc.WorkLoadType == WorkLoad_Update && InDesc.Scene)
	{
		AllocateResources();
		const USkinnedMeshComponent* Component = SourceComponent.Get();
		const UWorld* World = Component ? Component->GetWorld() : nullptr;
		FChiffonFrame Frame;
		if (Component && SourceDeformer.IsValid() && SimulationInput && !SimulationInput->LODs.IsEmpty())
		{
			Frame = FrameBindings->Capture(*Component, *SourceDeformer.Get(), GetWindVelocity());
		}
		StampControls(Frame);
#if WITH_EDITOR
		CapturePreviewGrab(Frame);
		if (ComparisonFrame == GFrameCounter)
		{
			Frame.ComparisonStep = ComparisonStep;
			Frame.ComparisonRun = ComparisonRun;
		}
		Frame.bCollectPreviewPerformance = bCollectPreviewPerformance;
		Frame.NotificationQpc = ValidationPoseQpc;
		Frame.ProbeGeneration = GFrameCounter;
		Frame.ProbeSerial = ProbePoseSerial;
#endif
		// Time since the previous update of this instance. The engine does not call EnqueueWork on every
		// frame (low frame rates, throttled viewports); using only this frame's delta would drop that time.
		Frame.PoseFrame = GFrameCounter;
		Frame.PoseSerial = EarlyPoseSerial;
		const float DeltaSeconds = GetUpdateDelta(World);
		bool bPrepareCpu = ResolveChiffonSolver(Frame.SolverMode, Frame.bUseMorphTargets) == EChiffonSolverMode::CPUAsync;
#if WITH_EDITOR
		bPrepareCpu &= Frame.ComparisonStep < ChiffonComparisonLength;
#endif
		if (bPrepareCpu && Component && SimulationInput)
			PrepareChiffonCpu(CpuContext, *Component, *SimulationInput, Frame, DeltaSeconds, true);
		else CpuContext.Reset();
		if (World)
		{
			LastUpdateDelta = DeltaSeconds;
			LastUpdateTime = World->GetTimeSeconds();
			LastUpdateFrame = GFrameCounter;
		}
		EnqueueChiffonSkinning(InDesc.Scene, ComponentId, RenderState, DeltaSeconds, MoveTemp(Frame), InDesc.FallbackDelegate);
	}
	else if (InDesc.WorkLoadType == WorkLoad_Update)
	{
		ENQUEUE_RENDER_COMMAND(ChiffonNoSceneFallback)([Fallback = InDesc.FallbackDelegate](FRHICommandListImmediate& RHICmdList)
		{
			Fallback.ExecuteIfBound();
		});
	}
}

EMeshDeformerOutputBuffer UChiffonDeformerInstance::GetOutputBuffers() const
{
	return EMeshDeformerOutputBuffer::SkinnedMeshPosition | EMeshDeformerOutputBuffer::SkinnedMeshTangents;
}
