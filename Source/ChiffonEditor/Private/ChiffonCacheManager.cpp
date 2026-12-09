#include "ChiffonCooker.h"
#include "ChiffonBodyTree.h"
#include "ChiffonCookGeometry.h"
#include "ChiffonProxy.h"
#include "ChiffonRemesh.h"
#include "ChiffonSettingEditor.h"
#include "Editor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "ChiffonDeformer.h"
#include "ChiffonMotionPreset.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Misc/PackageName.h"
#include "Engine/SkeletalMesh.h"
#include "Animation/MorphTarget.h"
#include "Misc/SecureHash.h"
#include "UObject/UnrealType.h"
#include "ChiffonDeformerInstance.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/World.h"
#include "UObject/UObjectIterator.h"
#include "Async/ParallelFor.h"

using namespace ChiffonCook;

DEFINE_LOG_CATEGORY_STATIC(LogChiffonCache, Log, All);

namespace
{
constexpr int32 CookVersion = UChiffonCookCache::CurrentFormatVersion;

bool Prepare(UChiffonDeformer* Deformer, UChiffonCookCache* Cache, FChiffonCookMesh& Mesh,
	FChiffonCookMesh& Body, TArray<UChiffonSetting*>& Settings, FString& Fingerprint, FString& Error)
{
	Error.Reset();
	if (!Deformer || !Cache) { Error = TEXT("Missing deformer/cache"); return false; }
	if (!FChiffonCooker::ReadMesh(Cache->Mesh, Cache->LOD, Mesh, Error)) return false;
	bool bHasBody = false;
	if (!FChiffonCooker::ReadBody(*Cache, Body, bHasBody, Error)) return false;
	FSHA1 Hash;
	auto HashBytes = [&](const void* P, uint32 Size) { Hash.Update(static_cast<const uint8*>(P), Size); };
	auto HashString = [&](const FString& S) { FTCHARToUTF8 UTF8(*S); const int32 Length = UTF8.Length(); HashBytes(&Length, sizeof(Length)); HashBytes(UTF8.Get(), Length); };
	for (const UMorphTarget* Morph : Cache->Mesh->GetMorphTargets())
	{
		if (!Morph || !Morph->HasDataForLOD(Cache->LOD)) continue;
		HashString(Morph->GetName());
		for (const FMorphTargetDelta& D : Morph->GetMorphTargetDeltas(Cache->LOD))
		{
			HashBytes(&D.SourceIdx, sizeof(D.SourceIdx));
			HashBytes(&D.PositionDelta, sizeof(D.PositionDelta));
		}
	}
	for (FName Slot : Cache->BodyMaterialSlots) HashString(Slot.ToString());
	HashBytes(&CookVersion, sizeof(CookVersion)); HashBytes(&Cache->WeldTolerance, sizeof(float));
	for (const auto* Input : { &Mesh, &Body })
	{
		HashString(GetPathNameSafe(Input->Identity)); HashBytes(&Input->LOD, sizeof(int32)); HashBytes(&Input->bHasColors, sizeof(bool));
		const int32 NumVertices = Input->Vertices.Num(), NumTriangles = Input->Triangles.Num(); HashBytes(&NumVertices, sizeof(int32)); HashBytes(&NumTriangles, sizeof(int32));
		for (const auto& V : Input->Vertices)
		{
			HashBytes(&V.Normal, sizeof(FVector3f)); HashBytes(&V.UV, sizeof(FVector2f)); HashBytes(&V.Position, sizeof(FVector3f)); HashBytes(&V.Color, sizeof(FColor)); HashBytes(&V.bEnabled, sizeof(bool)); HashString(V.MaterialSlot.ToString());
			const int32 Count = V.Weights.Num(); HashBytes(&Count, sizeof(int32));
			for (const auto& W : V.Weights) { HashBytes(&W.Key, sizeof(int32)); HashBytes(&W.Value, sizeof(float)); }
		}
		for (const auto& T : Input->Triangles) HashBytes(&T, sizeof(FIntVector));
		for (int32 I = 0; I < Input->BoneNames.Num(); ++I) { HashString(Input->BoneNames[I].ToString()); HashBytes(&Input->BonePositions[I], sizeof(FVector3f)); }
		for (const int32 Parent : Input->BoneParents) HashBytes(&Parent, sizeof(int32));
	}
	for (UChiffonSetting* S : Deformer->Settings)
	{
		if (!S) { Error = TEXT("Null setting"); return false; }
		Settings.Add(S); HashString(S->GetPathName());
		for (TFieldIterator<FProperty> It(UChiffonSetting::StaticClass(), EFieldIteratorFlags::ExcludeSuper); It; ++It)
		{
			if (!FChiffonCooker::IsCookInput(*It)) continue;
			FString Value; It->ExportTextItem_Direct(Value, It->ContainerPtrToValuePtr<void>(S), nullptr, S, PPF_None); HashString(It->GetName()); HashString(Value);
		}
	}
	Hash.Final(); uint8 Digest[20]; Hash.GetHash(Digest); Fingerprint = BytesToHex(Digest, UE_ARRAY_COUNT(Digest));
	return true;
}
}

bool UChiffonCookLibrary::BuildCache(UChiffonDeformer* Deformer, UChiffonCookCache* Cache, FString& Error)
{
	FChiffonCookMesh Mesh, Body; TArray<UChiffonSetting*> Settings; FString Fingerprint;
	if (!Prepare(Deformer, Cache, Mesh, Body, Settings, Fingerprint, Error)) return false;
	FChiffonCookedData Data;
	Cache->Data.SoftErrorVertices = FIntVector(INDEX_NONE);
	if (!FChiffonCooker::Cook(Mesh, Cache->BodyMesh ? &Body : nullptr, Settings, Cache->WeldTolerance, Data, Error))
	{
		Cache->Data.SoftErrorVertices = Data.SoftErrorVertices;
		return false;
	}
	for (const auto& Vertex : Mesh.Vertices)
	{
		Data.CpuSkin.Positions.Add(Vertex.Position);
		Data.CpuSkin.Ranges.Emplace(Data.CpuSkin.Influences.Num(), Vertex.Weights.Num());
		for (const auto& Weight : Vertex.Weights)
			Data.CpuSkin.Influences.Add((uint32(Weight.Key) << 16) | uint32(FMath::RoundToInt(Weight.Value * 65535.f)));
	}
	for (const UMorphTarget* Morph : Cache->Mesh->GetMorphTargets())
	{
		if (!Morph || !Morph->HasDataForLOD(Cache->LOD)) continue;
		auto& Positions = Data.CpuSkin.Morphs.Add(Morph->GetFName());
		for (const FMorphTargetDelta& D : Morph->GetMorphTargetDeltas(Cache->LOD))
		{
			if (D.PositionDelta.IsZero()) continue;
			Positions.Vertices.Add(D.SourceIdx);
			Positions.Deltas.Add(D.PositionDelta);
		}
	}
	if (Cache->BodyMesh)
	{
		TMap<int32,int32> Used;
		TArray<int32> BodyVertices;
		TBitArray<> OnSoftSurface(false, Body.Vertices.Num());
		TUniquePtr<FBodyTree> SoftSurface;
		const float OverlapTolerance = FMath::Clamp(Cache->WeldTolerance, 0.001f, 0.05f);
		if (!Data.SoftTets.IsEmpty())
		{
			TArray<int32> SoftGroups;
			SoftGroups.Reserve(Data.RenderToParticle.Num());
			for (int32 P : Data.RenderToParticle)
				SoftGroups.Add(Data.Particles.IsValidIndex(P) && Data.SoftInvMass[P] > 0 ? Data.Particles[P].Group : INDEX_NONE);
			SoftSurface = MakeUnique<FBodyTree>(Mesh, &SoftGroups);
			if (SoftSurface->Nodes.IsEmpty()) SoftSurface.Reset();
			if (SoftSurface)
				for (int32 V=0; V<Body.Vertices.Num(); ++V)
					OnSoftSurface[V] = SoftSurface->Distance(Body.Vertices[V].Position) <= OverlapTolerance;
		}
		bool bReplacedBodyFaces = false;
		for (const auto& T : Body.Triangles)
		{
			if (!Cache->BodyMaterialSlots.IsEmpty() && !Cache->BodyMaterialSlots.Contains(Body.Vertices[T.X].MaterialSlot)) continue;
			if (OnSoftSurface[T.X] && OnSoftSurface[T.Y] && OnSoftSurface[T.Z] &&
				SoftSurface->Distance((Body.Vertices[T.X].Position + Body.Vertices[T.Y].Position + Body.Vertices[T.Z].Position) / 3.f) <= OverlapTolerance)
			{
				bReplacedBodyFaces = true;
				continue;
			}
			FIntVector Compact;
			for (int32 K=0; K<3; ++K)
			{
				int32* Found=Used.Find(T[K]);
				if (!Found) { const int32 New=BodyVertices.Add(T[K]); Found=&Used.Add(T[K],New); }
				Compact[K]=*Found;
			}
			Data.BodyTriangles.Add(Compact);
		}
		if (Data.BodyTriangles.IsEmpty() && !bReplacedBodyFaces) { Error=TEXT("Body material selection is empty"); return false; }
		for (int32 Index : BodyVertices)
		{
			const auto& Vertex=Body.Vertices[Index];
			Data.BodyPositions.Add(Vertex.Position);
			Data.BodyWeightRanges.Emplace(Data.BodyBones.Num(), Vertex.Weights.Num());
			for (const auto& Weight : Vertex.Weights)
			{
				const int32 Bone = Mesh.BoneNames.IndexOfByKey(Body.BoneNames[Weight.Key]);
				if (Bone == INDEX_NONE) { Error = TEXT("Body mesh requires matching weighted bone names"); return false; }
				Data.BodyBones.Add(Bone);
				Data.BodyWeights.Add(Weight.Value);
			}
		}
	}
	if (!Data.BuildTopology(Settings.Num(), Data.Topology))
	{
		Error = TEXT("Invalid cloth topology after building the simulation mesh");
		return false;
	}
	Cache->Modify(); Cache->Data = MoveTemp(Data); Cache->Fingerprint = Fingerprint; Cache->FormatVersion = CookVersion; Cache->BuiltSettings = Deformer->Settings; Cache->MarkPackageDirty();
	return true;
}

UObject* UChiffonCookLibrary::CreateChiffonAsset(const FString& PackageName, UClass* AssetClass)
{
	const bool bSupported = AssetClass && (AssetClass->IsChildOf(UChiffonDeformer::StaticClass()) || AssetClass->IsChildOf(UChiffonMotionPreset::StaticClass()));
	if (!bSupported || AssetClass->HasAnyClassFlags(CLASS_Abstract) || !FPackageName::IsValidLongPackageName(PackageName)
		|| FPackageName::DoesPackageExist(PackageName) || FindPackage(nullptr, *PackageName))
	{
		return nullptr;
	}
	UPackage* Package = CreatePackage(*PackageName);
	UObject* Asset = NewObject<UObject>(Package, AssetClass, *FPackageName::GetLongPackageAssetName(PackageName), RF_Public | RF_Standalone | RF_Transactional);
	FAssetRegistryModule::AssetCreated(Asset);
	Asset->MarkPackageDirty();
	return Asset;
}

bool FChiffonCooker::IsCookInput(const FProperty* Property)
{
	if (!Property) return false;
	const FString& Category = Property->GetMetaData(TEXT("Category"));
	return Category == TEXT("Target") || Category == TEXT("Selection") || Category == TEXT("Mask") || Property->HasMetaData(TEXT("CookInput"));
}

bool UChiffonCookLibrary::IsCacheCurrent(UChiffonDeformer* Deformer, UChiffonCookCache* Cache, FString& Error)
{
	FChiffonCookMesh Mesh, Body; TArray<UChiffonSetting*> Settings; FString Fingerprint;
	if (!Prepare(Deformer, Cache, Mesh, Body, Settings, Fingerprint, Error)) return false;
	if (Deformer->SolverMode == EChiffonSolverMode::CPUAsync && Cache->Data.CpuSkin.Ranges.Num() != Mesh.Vertices.Num())
	{
		Error = TEXT("Rebuild the cook cache to store CPU skin weights for packaged games");
		return false;
	}
	if (Cache->FormatVersion != CookVersion || Cache->Fingerprint != Fingerprint) { Error = TEXT("Cook cache is stale; rebuild before use"); return false; }
	return FChiffonCooker::Validate(Cache->Data, Error);
}

namespace
{
/** Deformers whose cooked data was checked since the last edit of any mesh, swing or deformer. */
TSet<TWeakObjectPtr<UChiffonDeformer>> CheckedDeformers;
bool bCheckingDeformer = false;
}

UChiffonCookCache* UChiffonCookLibrary::FindCache(const UChiffonDeformer* Deformer, int32 LOD)
{
	if (Deformer && Deformer->Mesh)
	{
		for (UChiffonCookCache* Cache : Deformer->CookCaches)
		{
			if (Cache && Cache->GetOuter() == Deformer && Cache->Mesh == Deformer->Mesh && Cache->LOD == LOD) return Cache;
		}
	}
	return nullptr;
}

void UChiffonCookLibrary::SyncCaches(UChiffonDeformer* Deformer)
{
	if (!Deformer) return;
	TArray<int32> LODs;
	for (const int32 LOD : Deformer->LODs) if (LOD >= 0) LODs.AddUnique(LOD);
	if (LODs.IsEmpty()) LODs.Add(0);
	TArray<TObjectPtr<UChiffonCookCache>> Caches;
	if (Deformer->Mesh && !Deformer->Settings.IsEmpty())
	{
		for (const int32 LOD : LODs)
		{
			UChiffonCookCache* Cache = FindCache(Deformer, LOD);
			if (!Cache)
			{
				Cache = NewObject<UChiffonCookCache>(Deformer, NAME_None, RF_Transactional);
				Cache->Mesh = Deformer->Mesh; Cache->LOD = LOD;
			}
			// The build inputs live on the deformer; the cache keeps the copy it was built with.
			Cache->BodyMesh = Deformer->BodyMesh; Cache->BodyLOD = Deformer->BodyLOD; Cache->BodyMaterialSlots = Deformer->BodyMaterialSlots;
			Cache->BodyToCloth = Deformer->BodyToCloth; Cache->WeldTolerance = Deformer->WeldTolerance;
			Caches.Add(Cache);
		}
	}
	if (Caches != Deformer->CookCaches)
	{
		Deformer->Modify();
		Deformer->CookCaches = MoveTemp(Caches);
	}
}

bool UChiffonCookLibrary::BuildDeformer(UChiffonDeformer* Deformer, bool bOnlyIfStale, FString& Error)
{
	Error.Reset();
	if (!Deformer) { Error = TEXT("Missing deformer"); return false; }
	SyncCaches(Deformer);
	if (Deformer->Settings.IsEmpty()) return true;
	if (!Deformer->Mesh) { Error = TEXT("Set the character's mesh."); return false; }
	bool bAll = true;
	for (UChiffonCookCache* Cache : Deformer->CookCaches)
	{
		FString CacheError;
		if (bOnlyIfStale && IsCacheCurrent(Deformer, Cache, CacheError)) continue;
		if (!BuildCache(Deformer, Cache, CacheError))
		{
			bAll = false;
			Error += FString::Printf(TEXT("LOD %d: %s. "), Cache->LOD, *CacheError);
		}
	}
	if (bAll) CheckedDeformers.Add(Deformer);
	return bAll;
}

FString UChiffonCookLibrary::CookDeformer(UChiffonDeformer* Deformer)
{
	if (!Deformer || !Deformer->Mesh || Deformer->Settings.IsEmpty()) return FString();
	TGuardValue<bool> Guard(bCheckingDeformer, true);
	// The rebuilt data goes into the package being cooked; the source asset stays as the user saved it.
	UPackage* Package = Deformer->GetPackage();
	const bool bWasDirty = Package->IsDirty();
	FString Error;
	const bool bBuilt = BuildDeformer(Deformer, true, Error);
	Package->SetDirtyFlag(bWasDirty);
	return bBuilt ? FString() : Error;
}

FString UChiffonCookLibrary::CheckDeformer(UChiffonDeformer* Deformer, bool bBuild)
{
	if (!Deformer || !Deformer->Mesh || Deformer->Settings.IsEmpty() || bCheckingDeformer || Deformer->HasAnyFlags(RF_ClassDefaultObject)) return FString();
	FString Error;
	if (bBuild)
	{
		// Called whenever a character with this deformer appears: check once, until something is edited.
		if (CheckedDeformers.Contains(Deformer) || Deformer->Mesh->IsCompiling()) return FString();
		TGuardValue<bool> Guard(bCheckingDeformer, true);
		if (!BuildDeformer(Deformer, true, Error))
		{
			UE_LOG(LogChiffonCache, Warning, TEXT("%s: the cloth cannot be simulated. %s"), *Deformer->GetName(), *Error);
			// Do not try again on every frame; an edit clears this.
			CheckedDeformers.Add(Deformer);
		}
		return Error;
	}
	TArray<int32> LODs;
	for (const int32 LOD : Deformer->LODs) if (LOD >= 0) LODs.AddUnique(LOD);
	if (LODs.IsEmpty()) LODs.Add(0);
	for (const int32 LOD : LODs)
	{
		UChiffonCookCache* Cache = FindCache(Deformer, LOD);
		if (!Cache) return FString::Printf(TEXT("LOD %d has no cooked cloth data."), LOD);
		if (!IsCacheCurrent(Deformer, Cache, Error)) return FString::Printf(TEXT("LOD %d: %s."), LOD, *Error);
	}
	return FString();
}

void UChiffonCookLibrary::InvalidateChecks()
{
	CheckedDeformers.Reset();
}

void UChiffonCookLibrary::RefreshComponents(const UChiffonDeformer* Deformer, const UObject* Except, const UObject* AlsoExcept)
{
	TArray<USkinnedMeshComponent*> Components;
	for (TObjectIterator<USkinnedMeshComponent> It; It; ++It)
	{
		if (!It->IsRegistered() || *It == Except || *It == AlsoExcept) continue;
		for (UMeshDeformerInstance* Instance : It->GetMeshDeformerInstances().DeformerInstances)
		{
			const UChiffonDeformerInstance* ChiffonInstance = Cast<UChiffonDeformerInstance>(Instance);
			if (ChiffonInstance && ChiffonInstance->GetSourceDeformer() == Deformer) { Components.Add(*It); break; }
		}
	}
	// The simulation reads the cooked data when its deformer instance is created.
	for (USkinnedMeshComponent* Component : Components) Component->ReregisterComponent();
}

bool UChiffonCookLibrary::ConvertLegacyDeformer(UChiffonDeformer* Deformer, FString& Report)
{
	Report.Reset();
	if (!Deformer) return false;
	Deformer->Modify();
	// The former cook cache assets carry the mesh and the body inputs.
	TArray<UChiffonCookCache*> Old;
	for (UChiffonCookCache* Cache : Deformer->CookCaches) if (Cache && Cache->GetOuter() != Deformer && Cache->Mesh) Old.Add(Cache);
	if (!Deformer->Mesh && !Old.IsEmpty())
	{
		Old.Sort([](const UChiffonCookCache& A, const UChiffonCookCache& B) { return A.LOD < B.LOD; });
		Deformer->Mesh = Old[0]->Mesh; Deformer->BodyMesh = Old[0]->BodyMesh; Deformer->BodyLOD = Old[0]->BodyLOD;
		Deformer->BodyMaterialSlots = Old[0]->BodyMaterialSlots; Deformer->BodyToCloth = Old[0]->BodyToCloth; Deformer->WeldTolerance = Old[0]->WeldTolerance;
		Deformer->LODs.Reset();
		for (const UChiffonCookCache* Cache : Old) if (Cache->Mesh == Deformer->Mesh) Deformer->LODs.AddUnique(Cache->LOD);
	}
	int32 Copied = 0, Painted = 0;
	for (TObjectPtr<UChiffonSetting>& Setting : Deformer->Settings)
	{
		if (Setting && Setting->GetOuter() != Deformer)
		{
			UChiffonSetting* Copy = DuplicateObject<UChiffonSetting>(Setting, Deformer);
			Copy->ClearFlags(RF_Public | RF_Standalone);
			Copy->SetFlags(RF_Transactional);
			if (Copy->SwingName.IsEmpty()) Copy->SwingName = Setting->GetName();
			Setting = Copy;
			++Copied;
		}
	}
	// Painted layers used to read a vertex color channel of the mesh.
	FChiffonCookMesh Mesh; FString Error;
	if (Deformer->Mesh && FChiffonCooker::ReadMesh(Deformer->Mesh, Deformer->LODs.IsEmpty() ? 0 : Deformer->LODs[0], Mesh, Error) && Mesh.bHasColors)
	{
		for (UChiffonSetting* Setting : Deformer->Settings) if (Setting) for (FChiffonMaskLayer& Layer : Setting->MaskLayers)
		{
			if (Layer.Source == EChiffonMaskSource::VertexColor && Layer.PaintValues.IsEmpty())
			{
				FChiffonCooker::ImportPaintFromColors(Mesh, Layer.Channel, Layer);
				++Painted;
			}
		}
	}
	Deformer->CookCaches.Reset();
	const bool bBuilt = BuildDeformer(Deformer, false, Error);
	Deformer->MarkPackageDirty();
	Report = FString::Printf(TEXT("%d swings copied into the asset, %d painted layers imported from vertex colors, %d LODs cooked. %s"), Copied, Painted, Deformer->CookCaches.Num(), *Error);
	return bBuilt;
}
