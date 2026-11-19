#include "ChiffonDeformerInstance.h"
#include "ChiffonRender.h"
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

namespace
{
FChiffonFrame CaptureFrame(const USkinnedMeshComponent& Component, const UChiffonDeformer& Deformer)
{
	FChiffonFrame Frame;
	Frame.World = Component.GetWorld();
	Frame.Transform = Component.GetComponentTransform();
	Frame.TeleportDistance = Deformer.TeleportDistance;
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
	const UPhysicsAsset* Physics = Deformer.PhysicsAsset ? Deformer.PhysicsAsset.Get() : Component.GetPhysicsAsset();
	for (const UChiffonSetting* Setting : Deformer.Settings)
	{
		if (!Setting) return {};
		const int32 Start = Frame.Capsules.Num() / 2;
		if (Physics && Setting->bPhysicsAssetCollision)
		{
			for (const USkeletalBodySetup* Body : Physics->SkeletalBodySetups)
			{
				if (!Body || (!Setting->CollisionBones.IsEmpty() && !Setting->CollisionBones.Contains(Body->BoneName))) continue;
				FTransform Bone;
				if (!BoneTransform(Component.GetBoneIndex(Body->BoneName), Bone)) continue;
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
		const int32 Group = Frame.MotionGroups.Num();
		for (int32 Source = INDEX_NONE; Source < Deformer.Settings.Num(); ++Source)
		{
			const bool bCollide = Source == INDEX_NONE ? Setting->bCollideWithBodySections :
				(Source == Group ? Setting->bSelfCollision : Setting->CollisionGroups.Contains(Source));
			Frame.CollisionRules.Add(bCollide);
			Frame.bTriangleCollision |= bCollide;
		}
		const auto* Tagged = !Setting->BodyComponentTag.IsNone() && Component.GetOwner() ?
			Component.GetOwner()->FindComponentByTag<USkinnedMeshComponent>(Setting->BodyComponentTag) : nullptr;
		const bool bBody = BodyMesh && (Setting->BodyComponentTag.IsNone() || (Tagged && Tagged->GetSkinnedAsset()==BodyMesh));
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
	ComponentId = Component->GetPrimitiveSceneId();
	SourceComponent = Component;
	SourceDeformer = Deformer;
	SimulationInput = BuildChiffonInstanceData(Deformer, Component);
}

UChiffonDeformer* UChiffonDeformerInstance::GetSourceDeformer() const
{
	return SourceDeformer.Get();
}

#if WITH_EDITOR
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
			Frame = CaptureFrame(*Component, *SourceDeformer.Get());
		}
#if WITH_EDITOR
		Frame.bCollectPreviewPerformance = bCollectPreviewPerformance;
#endif
		// Time since the previous update of this instance. The engine does not call EnqueueWork on every
		// frame (low frame rates, throttled viewports); using only this frame's delta would drop that time.
		float DeltaSeconds = 0.0f;
		if (World)
		{
			const double Now = World->GetTimeSeconds();
			const uint64 FrameNumber = GFrameCounter;
			if (LastUpdateTime >= 0.0 && FrameNumber != LastUpdateFrame)
			{
				DeltaSeconds = FrameNumber == LastUpdateFrame + 1 || Now <= LastUpdateTime
					? World->GetDeltaSeconds() : float(Now - LastUpdateTime);
			}
			LastUpdateTime = Now;
			LastUpdateFrame = FrameNumber;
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
