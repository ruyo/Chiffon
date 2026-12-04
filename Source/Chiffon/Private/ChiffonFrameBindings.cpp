#include "ChiffonFrameBindings.h"
#include "ChiffonSimulation.h"
#include "ChiffonDeformer.h"
#include "ChiffonSetting.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "GameFramework/Actor.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "Rendering/SkeletalMeshRenderData.h"

FChiffonFrame FChiffonFrameBindings::Capture(const USkinnedMeshComponent& Component, const UChiffonDeformer& Deformer, const FVector& WorldWindVelocity)
{
	FChiffonFrame Frame;
	if (Deformer.Settings.Contains(nullptr)) return Frame;
	// Lightweight Mode only overrides settings here; the solvers never test it.
	const bool bLightweight = Deformer.bLightweightMode;
	Frame.bBendConstraints = !bLightweight && Deformer.bUseBendConstraints;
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
	// Directional wind pressure grows with speed squared. At 1 m/s the reference acceleration is 50 cm/s².
	const FVector3f WindAcceleration(Frame.Transform.InverseTransformVector(WorldWindVelocity) *
		(50.0 * WorldWindVelocity.Size() * FMath::Max(0.f, Deformer.WindMultiplier)));
	Frame.TeleportDistance = Deformer.TeleportDistance;
	if (BudgetFrame != GFrameCounter)
	{
		UpdateBudget = MakeShared<FChiffonFrameUpdateBudget>();
		BudgetFrame = GFrameCounter;
	}
	Frame.UpdateBudget = UpdateBudget;
	Frame.MaxUpdatesPerFrame = ClampChiffonMaxUpdatesPerFrame(Deformer.MaxUpdatesPerFrame);
	Frame.Iterations = FMath::Clamp(Deformer.SolverIterations, 1, 32);
	Frame.MaxStretchIterations = FMath::Clamp(Deformer.MaxStretchIterations, -1, 32);
	Frame.CapsulePushOutIterations = FMath::Clamp(Deformer.CapsulePushOutIterations, -1, 32);
	Frame.MeshPushOutIterations = FMath::Clamp(Deformer.MeshPushOutIterations, 0, 32);
	Frame.bCoarseToFineStretch = Deformer.bCoarseToFineStretch;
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
	const UPhysicsAsset* DefaultPhysics = Deformer.PhysicsAsset ? Deformer.PhysicsAsset.Get() : Component.GetPhysicsAsset();
	const int32 GroupCount = Deformer.Settings.Num();
	Groups.SetNum(GroupCount);
	Frame.CollisionRules.Reserve(GroupCount * (GroupCount + 2));
	TMap<FName, FTransform> PosedBones;
	for (const UChiffonSetting* Setting : Deformer.Settings)
	{
		const int32 Group = Frame.MotionGroups.Num();
		if (!Setting->IsSimulated())
		{
			// Keep card indices stable without scheduling any work for this slot: a card that is off must not
			// raise the substep count or turn on contact passes for the others.
			Frame.CollisionRules.AddZeroed(GroupCount + 2);
			Frame.MotionGroups.Emplace(0, 0, 0, 0);
			Frame.SolverGroups.Emplace(0, 0, 0, 0);
			Frame.SolverGroups.Emplace(0, 0, 0, 1);
			Frame.EdgeContacts.Add(0);
			Frame.ContinuousContacts.Add(0);
			Frame.ShapeStiffness.Add(0);
			Frame.SkinPositionRanges.Emplace(1.f, 1.f);
			Frame.SpringIterations.Emplace(0, 1);
			Frame.CapsuleAssets.AddDefaulted();
			Frame.TetherSlack.Add(-1);
			Frame.Thickness.Add(0);
			continue;
		}
		const FChiffonCardSolverCounts Counts = Deformer.ResolveSolverCounts(*Setting);
		Frame.SpringIterations.Emplace(Counts.ShapeIterations, Counts.SkinPositionIterations);
		Setting->AppendSolverParameters(Frame.SolverGroups, Counts.Substeps);
		const FVector3f Acceleration = WindAcceleration * FMath::Max(0.f, Setting->WindResponse);
		Frame.SolverGroups[2 * Group] += FVector4f(Acceleration, 0.f);
		auto& Binding = Groups[Group];
		const UPhysicsAsset* Physics = Setting->PhysicsAssetOverride ? Setting->PhysicsAssetOverride.Get() : DefaultPhysics;
		Frame.CapsuleAssets.Emplace(Setting->bPhysicsAssetCollision ? Physics : nullptr);
		const int32 BodyCount = Physics && Setting->bPhysicsAssetCollision ? Physics->SkeletalBodySetups.Num() : 0;
		bool bBodiesChanged = Binding.BodyNames.Num() != BodyCount;
		Binding.BodyNames.SetNum(BodyCount);
		for (int32 Index = 0; Index < BodyCount; ++Index)
		{
			const auto* Body = Physics->SkeletalBodySetups[Index].Get();
			const FName Name = Body ? Body->BoneName : NAME_None;
			bBodiesChanged |= Binding.BodyNames[Index] != Name;
			Binding.BodyNames[Index] = Name;
		}
		if (bBodiesChanged || Binding.BoneFilter != Setting->CollisionBones)
		{
			Binding.BoneFilter = Setting->CollisionBones;
			Binding.BodyIndices.Reset();
			for (int32 Index = 0; Index < BodyCount; ++Index)
			{
				const FName Name = Binding.BodyNames[Index];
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
					if (!BoneTransform(Component.GetBoneIndex(Body->BoneName), Pose)) continue;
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
		const bool bSelf = Setting->UsesSelfCollision(bLightweight);
		Frame.EdgeContacts.Add(!bLightweight && Setting->bEdgeCollision ? (Setting->bEdgeContactsBordersOnly ? 2 : 1) : 0);
		Frame.ContinuousContacts.Add(!bLightweight && Setting->bContinuousCollisionDetection ? 1 : 0);
		Frame.TetherSlack.Add(Setting->bUseTethers ? FMath::Max(0.f, Setting->MaxStretch) : -1.f);
		const float Skin = FMath::Clamp(Setting->SkinPositionStiffness, 0.f, 1.f);
		Frame.SkinPositionRanges.Emplace(Skin, Skin * FMath::Clamp(Setting->SkinPositionTipMultiplier, 0.f, 1.f));
		Frame.ShapeStiffness.Add(FMath::IsFinite(Setting->ShapeStiffness) ? FMath::Clamp(Setting->ShapeStiffness, 0.f, 1.f) : 0.f);
		Frame.MotionGroups.Emplace(Setting->Inertia, Setting->MaxSpeed, Start, Frame.Capsules.Num() / 2 - Start);
		// Both modes use the card's targets; Lightweight Mode only limits self collision (opt-in) and turns off CCD and Edge Contacts.
		const bool bUnsimulated = Deformer.bAllowUnsimulatedMeshCollision;
		if (Binding.Rules.Num() != GroupCount + 1 || Binding.CollisionGroups != Setting->CollisionGroups)
		{
			Binding.CollisionGroups = Setting->CollisionGroups;
			Binding.Rules.Init(0, GroupCount + 1);
			for (int32 Source : Binding.CollisionGroups)
				if (Source >= 0 && Source < GroupCount) Binding.Rules[Source + 1] = 1;
		}
		Binding.Rules[0] = bUnsimulated && Setting->bCollideWithBodySections;
		Binding.Rules[Group + 1] = bSelf;
		for (int32 Target : Setting->CollisionGroups)
			if (Target != Group && Deformer.Settings.IsValidIndex(Target)) Binding.Rules[Target + 1] = Deformer.Settings[Target]->IsSimulated();
		Frame.CollisionRules.Append(Binding.Rules);
		Frame.bTriangleCollision |= Binding.Rules.Contains(1u);
		// Look the tagged component up only when the body can be a target.
		const auto* Tagged = bUnsimulated && BodyMesh && !Setting->BodyComponentTag.IsNone() && Component.GetOwner() ?
			Component.GetOwner()->FindComponentByTag<USkinnedMeshComponent>(Setting->BodyComponentTag) : nullptr;
		const bool bBody = bUnsimulated && BodyMesh && (Setting->BodyComponentTag.IsNone() || (Tagged && Tagged->GetSkinnedAsset()==BodyMesh));
		Frame.CollisionRules.Add(bBody);
		Frame.bTriangleCollision |= bBody;
	}
	return Frame;
}
