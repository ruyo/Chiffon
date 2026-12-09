#include "ChiffonCooker.h"
#include "PhysicsAssetUtils.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Misc/PackageName.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "Engine/SkeletalMesh.h"
#include "ReferenceSkeleton.h"

UPhysicsAsset* UChiffonCookLibrary::GenerateCapsules(const FString& PackageName, USkeletalMesh* Mesh, const TArray<FName>& StartBones, const TArray<FName>& EndBones, const TArray<float>& Radii)
{
	if (!Mesh || !FPackageName::IsValidLongPackageName(PackageName) || FPackageName::DoesPackageExist(PackageName) || FindPackage(nullptr, *PackageName)) return nullptr;
	if (StartBones.IsEmpty() || StartBones.Num()!=EndBones.Num() || StartBones.Num()!=Radii.Num()) return nullptr;
	const auto& Skeleton=Mesh->GetRefSkeleton();
	TArray<FTransform> Pose=Skeleton.GetRefBonePose();
	for(int32 I=1;I<Pose.Num();++I) Pose[I]*=Pose[Skeleton.GetParentIndex(I)];
	for(int32 I=0; I<StartBones.Num(); ++I)
	{
		if (Skeleton.FindBoneIndex(StartBones[I])==INDEX_NONE || Skeleton.FindBoneIndex(EndBones[I])==INDEX_NONE || !(Radii[I]>0)) return nullptr;
	}
	UPackage* Package = CreatePackage(*PackageName);
	UPhysicsAsset* Asset = NewObject<UPhysicsAsset>(Package, *FPackageName::GetLongPackageAssetName(PackageName), RF_Public | RF_Standalone | RF_Transactional);
	FPhysAssetCreateParams Params;
	Asset->PreviewSkeletalMesh = Mesh;
	for(int32 I=0; I<StartBones.Num(); ++I)
	{
		const FTransform& Start=Pose[Skeleton.FindBoneIndex(StartBones[I])];
		const FVector End=Start.InverseTransformPosition(Pose[Skeleton.FindBoneIndex(EndBones[I])].GetLocation());
		const int32 Body=FPhysicsAssetUtils::CreateNewBody(Asset,StartBones[I],Params);
		FKSphylElem Capsule;
		Capsule.Center=End*0.5;
		Capsule.Rotation=FQuat::FindBetweenNormals(FVector::UpVector,End.GetSafeNormal()).Rotator();
		Capsule.Radius=Radii[I];
		Capsule.Length=FMath::Max(0.0,End.Size()-2.0*Radii[I]);
		Asset->SkeletalBodySetups[Body]->AggGeom.SphylElems.Add(Capsule);
	}
	Asset->UpdateBodySetupIndexMap();
	Asset->UpdateBoundsBodiesArray();
	FAssetRegistryModule::AssetCreated(Asset);
	Asset->MarkPackageDirty();
	return Asset;
}
