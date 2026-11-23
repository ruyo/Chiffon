#include "ChiffonDeformerInstance.h"
#include "ChiffonRender.h"
#include "ChiffonCpuSolver.h"
#if WITH_EDITOR
#include "ChiffonFrameProbe.h"
#endif
#include "Misc/ScopeLock.h"
#include "RenderingThread.h"
#include "ChiffonSimulation.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/World.h"
#include "ChiffonDeformer.h"
#include "ChiffonSetting.h"
#include "ChiffonCookCache.h"
#include "Engine/SkeletalMesh.h"
#include "GameFramework/Actor.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "Rendering/SkeletalMeshRenderData.h"

// Game-thread cache. Body geometry and the component's current pose are read live.
struct FChiffonFrameBindings
{
	struct FGroup
	{
		TArray<FName> BoneFilter;
		TArray<int32> BodyIndices;
		TArray<int32> CollisionGroups;
		TArray<uint32> Rules;
	};
	TArray<FName> BodyNames;
	TArray<int32> BoneIndices;
	TArray<FGroup> Groups;
	uint64 BudgetFrame = MAX_uint64;
	TSharedPtr<FChiffonFrameUpdateBudget> UpdateBudget;
};

namespace
{
FChiffonFrame CaptureFrame(const USkinnedMeshComponent& Component, const UChiffonDeformer& Deformer, FChiffonFrameBindings& Bindings)
{
	FChiffonFrame Frame;
	if (Deformer.Settings.Contains(nullptr)) return Frame;
	Frame.SolverMode = Deformer.SolverMode;
	Frame.AsyncCompute = Deformer.AsyncCompute;
	Frame.bUseMorphTargets = Deformer.bUseMorphTargetsForSimulation;
#if WITH_EDITOR
	static const FName ValidationTag(TEXT("ChiffonValidateEarly"));
	Frame.bValidateEarly = Component.ComponentHasTag(ValidationTag);
	static const FName ExecutionTag(TEXT("ChiffonValidateExecution"));
	Frame.bValidateExecution = Component.ComponentHasTag(ExecutionTag);
#endif
	Frame.World = Component.GetWorld();
	Frame.Transform = Component.GetComponentTransform();
	Frame.TeleportDistance = Deformer.TeleportDistance;
	if (Bindings.BudgetFrame != GFrameCounter)
	{
		Bindings.UpdateBudget = MakeShared<FChiffonFrameUpdateBudget>();
		Bindings.BudgetFrame = GFrameCounter;
	}
	Frame.UpdateBudget = Bindings.UpdateBudget;
	Frame.MaxUpdatesPerFrame = ClampChiffonMaxUpdatesPerFrame(Deformer.MaxUpdatesPerFrame);
	Frame.Iterations = FMath::Clamp(Deformer.SolverIterations, 1, 32);
	Frame.bColored = Deformer.bUseColoredSolver;
	Frame.bLargeEdgeCandidateLists = Deformer.bLargeEdgeCandidateLists;
	const USkeletalMesh* BodyMesh = nullptr;
	for (const UChiffonCookCache* Cache : Deformer.CookCaches)
	{
		if (Cache && Cache->Mesh == Component.GetSkinnedAsset() && !Cache->Data.BodyPositions.IsEmpty())
		{
			BodyMesh = Cache->BodyMesh;
			break;
		}
	}
	// Use the same ref-to-local matrices the renderer builds (UpdateRefToLocalMatrices): this follows a
	// Leader Pose component through its bone map, where this component's own space transforms are empty.
	const USkinnedAsset* Asset = Component.GetSkinnedAsset();
	const FSkeletalMeshRenderData* RenderData = Asset ? Asset->GetResourceForRendering() : nullptr;
	TArray<FMatrix44f> RefToLocals;
	if (RenderData && RenderData->LODRenderData.IsValidIndex(Component.GetPredictedLODLevel()))
	{
		Component.GetCurrentRefToLocalMatrices(RefToLocals, Component.GetPredictedLODLevel());
	}
	const TArray<FMatrix44f>* RefBasesInv = Asset ? &Asset->GetRefBasesInvMatrix() : nullptr;
	if (!RefBasesInv || RefToLocals.Num() != RefBasesInv->Num())
	{
		RefToLocals.Reset();
	}
	Frame.BoneRows.Reserve(3 * RefToLocals.Num());
	for (const FMatrix44f& M : RefToLocals)
	{
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			Frame.BoneRows.Emplace(M.M[0][Axis], M.M[1][Axis], M.M[2][Axis], M.M[3][Axis]);
		}
	}
	// Component-space bone transform = reference bone pose * ref-to-local.
	auto BoneTransform = [&](int32 Index, FTransform& Out)
	{
		if (!RefToLocals.IsValidIndex(Index))
		{
			return false;
		}
		Out = FTransform(FMatrix((*RefBasesInv)[Index].Inverse() * RefToLocals[Index]));
		return true;
	};
	const bool bNeedsPhysics = Deformer.Settings.ContainsByPredicate([](const UChiffonSetting* Setting)
	{
		return Setting && Setting->bPhysicsAssetCollision;
	});
	const UPhysicsAsset* Physics = bNeedsPhysics ? (Deformer.PhysicsAsset ? Deformer.PhysicsAsset.Get() : Component.GetPhysicsAsset()) : nullptr;
	const int32 BodyCount = Physics ? Physics->SkeletalBodySetups.Num() : 0;
	bool bBodiesChanged = Bindings.BodyNames.Num() != BodyCount;
	Bindings.BodyNames.SetNum(BodyCount);
	Bindings.BoneIndices.SetNum(BodyCount);
	for (int32 Index = 0; Index < BodyCount; ++Index)
	{
		const auto* Body = Physics->SkeletalBodySetups[Index].Get();
		const FName Name = Body ? Body->BoneName : NAME_None;
		bBodiesChanged |= Bindings.BodyNames[Index] != Name;
		Bindings.BodyNames[Index] = Name;
		// A skeletal mesh can be reimported in place with a different bone order.
		int32& Bone = Bindings.BoneIndices[Index];
		if (bBodiesChanged || Bone == INDEX_NONE || Component.GetBoneName(Bone) != Name)
			Bone = Name.IsNone() ? INDEX_NONE : Component.GetBoneIndex(Name);
	}
	const int32 GroupCount = Deformer.Settings.Num();
	Bindings.Groups.SetNum(GroupCount);
	Frame.CollisionRules.Reserve(GroupCount * (GroupCount + 2));
	TMap<FName, FTransform> PosedBones;
	for (const UChiffonSetting* Setting : Deformer.Settings)
	{
		const int32 Group = Frame.MotionGroups.Num();
		auto& Binding = Bindings.Groups[Group];
		if (bBodiesChanged || Binding.Rules.Num() == 0 || Binding.BoneFilter != Setting->CollisionBones)
		{
			Binding.BoneFilter = Setting->CollisionBones;
			Binding.BodyIndices.Reset();
			for (int32 Index = 0; Index < BodyCount; ++Index)
			{
				const FName Name = Bindings.BodyNames[Index];
				if (!Name.IsNone() && (Binding.BoneFilter.IsEmpty() || Binding.BoneFilter.Contains(Name)))
					Binding.BodyIndices.Add(Index);
			}
		}
		const int32 Start = Frame.Capsules.Num() / 2;
		if (Physics && Setting->bPhysicsAssetCollision)
		{
			for (int32 Index : Binding.BodyIndices)
			{
				const USkeletalBodySetup* Body = Physics->SkeletalBodySetups[Index];
				FTransform* Cached = PosedBones.Find(Body->BoneName);
				if (!Cached)
				{
					FTransform Pose;
					if (!BoneTransform(Bindings.BoneIndices[Index], Pose)) continue;
					Cached = &PosedBones.Add(Body->BoneName, Pose);
				}
				const FTransform& Bone = *Cached;
				auto Add = [&](FVector A, FVector B, float Radius)
				{
					Frame.Capsules.Emplace(FVector3f(A), Radius + Setting->CollisionThickness);
					Frame.Capsules.Emplace(FVector3f(B), 0);
				};
				for (const auto& Sphere : Body->AggGeom.SphereElems)
				{
					const FVector Center = Bone.TransformPosition(Sphere.Center);
					Add(Center, Center, Sphere.Radius * Bone.GetScale3D().GetAbsMin());
				}
				for (const auto& Capsule : Body->AggGeom.SphylElems)
				{
					const FTransform Pose = Capsule.GetTransform() * Bone;
					const FVector Axis = Pose.GetUnitAxis(EAxis::Z) * (0.5 * Capsule.GetScaledCylinderLength(Pose.GetScale3D()));
					Add(Pose.GetLocation() - Axis, Pose.GetLocation() + Axis, Capsule.GetScaledRadius(Pose.GetScale3D()));
				}
			}
		}
		Frame.Thickness.Add(FMath::Max(0.f, Setting->CollisionThickness));
		Frame.EdgeContacts.Add(Setting->bEdgeCollision ? (Setting->bEdgeContactsBordersOnly ? 2 : 1) : 0);
		Frame.ContinuousContacts.Add(Setting->bContinuousCollisionDetection ? 1 : 0);
		Frame.TetherSlack.Add(Setting->bUseTethers ? FMath::Max(0.f, Setting->MaxStretch) : -1.f);
		Frame.ShapeStiffness.Add(FMath::IsFinite(Setting->ShapeStiffness) ? FMath::Clamp(Setting->ShapeStiffness, 0.f, 1.f) : 0.f);
		if (Binding.Rules.Num() != GroupCount + 1 || Binding.CollisionGroups != Setting->CollisionGroups)
		{
			Binding.CollisionGroups = Setting->CollisionGroups;
			Binding.Rules.Init(0, GroupCount + 1);
			for (int32 Source : Binding.CollisionGroups)
				if (Source >= 0 && Source < GroupCount) Binding.Rules[Source + 1] = 1;
		}
		Binding.Rules[0] = Deformer.bAllowUnsimulatedMeshCollision && Setting->bCollideWithBodySections;
		Binding.Rules[Group + 1] = Setting->bSelfCollision;
		Frame.CollisionRules.Append(Binding.Rules);
		Frame.bTriangleCollision |= Binding.Rules.Contains(1u);
		const auto* Tagged = !Setting->BodyComponentTag.IsNone() && Component.GetOwner() ?
			Component.GetOwner()->FindComponentByTag<USkinnedMeshComponent>(Setting->BodyComponentTag) : nullptr;
		const bool bBody = Deformer.bAllowUnsimulatedMeshCollision && BodyMesh && (Setting->BodyComponentTag.IsNone() || (Tagged && Tagged->GetSkinnedAsset()==BodyMesh));
		Frame.CollisionRules.Add(bBody);
		Frame.bTriangleCollision |= bBody;
		Frame.MotionGroups.Emplace(Setting->Inertia, Setting->MaxSpeed, Start, Frame.Capsules.Num() / 2 - Start);
		Frame.SolverGroups.Emplace(FVector3f(Setting->Gravity), FMath::Clamp(Setting->Damping, 0.f, 1.f));
		Frame.SolverGroups.Emplace(FMath::Clamp(Setting->Stiffness, 0.f, 1.f), FMath::Clamp(Setting->BendStiffness, 0.f, 1.f), FMath::Max(0.f, Setting->MaxDistance), FMath::Clamp(Setting->Substeps, 1, 16));
	}
	return Frame;
}
}

void UChiffonDeformerInstance::Initialize(USkinnedMeshComponent* Component, UChiffonDeformer* Deformer)
{
	FrameBindings = MakeShared<FChiffonFrameBindings>();
	ComponentId = Component->GetPrimitiveSceneId();
	SourceComponent = Component;
	SourceDeformer = Deformer;
	SimulationInput = BuildChiffonInstanceData(Deformer, Component);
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
	if (!Deformer || ResolveChiffonSolver(Deformer->SolverMode, Deformer->bUseMorphTargetsForSimulation) == EChiffonSolverMode::GPUNormal || !Component || !RenderState || !SimulationInput ||
		Component->GetMeshDeformerInstance() != this || !SimulationInput->LODs.Contains(Component->GetPredictedLODLevel())) return;
	FChiffonFrame Frame = CaptureFrame(*Component, *Deformer, *FrameBindings);
	Frame.PoseFrame = GFrameCounter;
	Frame.PoseSerial = ++EarlyPoseSerial;
#if WITH_EDITOR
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
		if (ChiffonProbeNeedsPose()) Frame = CaptureFrame(*Component, *SourceDeformer.Get(), *FrameBindings);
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
				State->PreviousParticlePositions.SafeRelease();
			});
	}
}

void UChiffonDeformerInstance::BeginDestroy()
{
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
			Frame = CaptureFrame(*Component, *SourceDeformer.Get(), *FrameBindings);
		}
#if WITH_EDITOR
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
