#include "ChiffonSimulation.h"
#include "ChiffonDeformer.h"
#include "ChiffonSetting.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/ScopeLock.h"

DEFINE_LOG_CATEGORY_STATIC(LogChiffonInstanceData, Log, All);

namespace
{
uint32 PackClothFloat(float Value) { uint32 Bits; FMemory::Memcpy(&Bits, &Value, sizeof(Bits)); return Bits; }
TSharedPtr<FChiffonSimulationData, ESPMode::ThreadSafe> Snapshot(const UChiffonDeformer& Deformer, const UChiffonCookCache& Cache)
{
	const FChiffonCookedData& Cook = Cache.Data;
	if (Cache.FormatVersion != UChiffonCookCache::CurrentFormatVersion || Cache.Fingerprint.IsEmpty() || Cache.BuiltSettings != Deformer.Settings || Cook.Particles.IsEmpty()) return nullptr;
	auto Out = MakeShared<FChiffonSimulationData, ESPMode::ThreadSafe>();
	if (Cook.CpuSkin.Positions.Num() == Cook.RenderToParticle.Num() && Cook.CpuSkin.Ranges.Num() == Cook.RenderToParticle.Num())
		Out->CpuSkin = MakeShared<FChiffonCpuSkinData>(Cook.CpuSkin);
	Out->OriginalParticleCount = FMath::Max(Cook.OriginalParticleCount, Cook.Particles.Num());
	Out->Name = Cache.GetName(); Out->RenderToParticle = Cook.RenderToParticle;
	Out->NormalMapping = Cook.RenderNormalGroups.IsEmpty() ? Cook.RenderToParticle : Cook.RenderNormalGroups;
	if (!Cook.ValidateFollowers()) return nullptr;
	for (const auto& Binding : Cook.Followers)
		if (Binding.Vertices.Y != INDEX_NONE) Out->Followers.Add(Binding);
	Out->BindingWeights = Cook.RenderBindingWeights;
	for (const auto& B : Cook.RenderBindingParticles) Out->BindingParticles.Add({uint32(B.X),uint32(B.Y),uint32(B.Z),0});
	if (!Out->BindingParticles.IsEmpty() && (Out->BindingParticles.Num()!=Out->RenderToParticle.Num() || Out->BindingWeights.Num()!=Out->RenderToParticle.Num())) return nullptr;
	Out->NumGroups = Deformer.Settings.Num();
	for (const UChiffonSetting* Setting : Deformer.Settings)
	{
		if (!Setting || Setting->Gravity.ContainsNaN() || !FMath::IsFinite(Setting->Stiffness) || !FMath::IsFinite(Setting->BendStiffness) ||
			!FMath::IsFinite(Setting->SkinPositionStiffness) || !FMath::IsFinite(Setting->SkinPositionTipMultiplier) ||
			!FMath::IsFinite(Setting->Damping) || !FMath::IsFinite(Setting->MaxDistance)) return nullptr;
	}
	for (int32 P : Cook.RenderToParticle) if (P != INDEX_NONE && !Cook.Particles.IsValidIndex(P)) return nullptr;
	if (!Cook.RenderBindingParticles.IsEmpty())
	{
		if (Cook.RenderNormalGroups.Num()!=Cook.RenderToParticle.Num() || Cook.OriginalParticleCount<Cook.Particles.Num()) return nullptr;
		for (int32 V=0; V<Cook.RenderToParticle.Num(); ++V)
		{
			const int32 P=Cook.RenderToParticle[V];
			if (P==INDEX_NONE) { if (Cook.RenderNormalGroups[V]!=INDEX_NONE) return nullptr; continue; }
			const auto& B=Cook.RenderBindingParticles[V]; const auto& W=Cook.RenderBindingWeights[V];
			if (Cook.RenderNormalGroups[V]<0 || Cook.RenderNormalGroups[V]>=Cook.OriginalParticleCount || W.ContainsNaN() || W.W<0 || W.W>1 || !FMath::IsNearlyEqual(W.X+W.Y+W.Z,1.f,1.e-4f)) return nullptr;
			for (int32 K=0; K<3; ++K) if (!Cook.Particles.IsValidIndex(B[K]) || W[K]<0 || Cook.Particles[B[K]].Group!=Cook.Particles[P].Group) return nullptr;
		}
	}
	else if (!Cook.RenderBindingWeights.IsEmpty() || !Cook.RenderNormalGroups.IsEmpty()) return nullptr;
	// Remesh: offsets that turn render detail with its triangle, and particles whose skin target blends render vertices.
	if (!Cook.RenderBindingOffsets.IsEmpty())
	{
		if (Cook.RenderBindingParticles.IsEmpty() || Cook.RenderBindingOffsets.Num()!=Cook.RenderToParticle.Num()) return nullptr;
		for (const FVector4f& Offset : Cook.RenderBindingOffsets) if (Offset.ContainsNaN()) return nullptr;
		Out->BindingOffsets = Cook.RenderBindingOffsets;
	}
	if (!Cook.ParticleSkinVertices.IsEmpty() || !Cook.ParticleSkinWeights.IsEmpty())
	{
		if (Cook.ParticleSkinVertices.Num()!=Cook.Particles.Num() || Cook.ParticleSkinWeights.Num()!=Cook.Particles.Num()) return nullptr;
		for (int32 I=0; I<Cook.Particles.Num(); ++I)
		{
			const FIntVector& V=Cook.ParticleSkinVertices[I]; const FVector3f& W=Cook.ParticleSkinWeights[I];
			if (W.ContainsNaN() || !FMath::IsNearlyEqual(W.X+W.Y+W.Z,1.f,1.e-4f)) return nullptr;
			for (int32 K=0; K<3; ++K) if (!Cook.RenderToParticle.IsValidIndex(V[K]) || W[K]<0) return nullptr;
			Out->ParticleSkinVertices.Add({uint32(V.X),uint32(V.Y),uint32(V.Z),0});
			Out->ParticleSkinWeights.Emplace(W,0);
		}
	}
	for (const auto& T:Cook.Triangles) for (int32 K=0; K<3; ++K) if (!Cook.Particles.IsValidIndex(T[K])) return nullptr;

	for (int32 I = 0; I < Cook.Particles.Num(); ++I)
	{
		const auto& P = Cook.Particles[I];
		if (!Deformer.Settings.IsValidIndex(P.Group) || !Cook.RenderToParticle.IsValidIndex(P.RenderVertex) || Cook.RenderToParticle[P.RenderVertex] != I ||
			!FMath::IsFinite(P.Mask) || P.Mask < 0 || P.Mask > 1) return nullptr;
		if (!FMath::IsFinite(P.PinDistance) || P.PinDistance<0) return nullptr;
		Out->PinDistances.Add(P.PinDistance);
		Out->RestPositions.Add(P.Position);
		Out->Particles.Add({uint32(P.RenderVertex), uint32(P.Group), PackClothFloat(P.Mask), PackClothFloat(P.PresetMask)});
		if (P.TetherAnchor != INDEX_NONE && (!Cook.Particles.IsValidIndex(P.TetherAnchor) || Cook.Particles[P.TetherAnchor].Group != P.Group || !FMath::IsFinite(P.TetherLength))) return nullptr;
		Out->Tethers.Emplace(P.TetherAnchor, int32(PackClothFloat(P.TetherLength)));
	}
	if (Cook.RenderUV.Num() != Cook.RenderToParticle.Num() && !Cook.RenderTriangles.IsEmpty()) return nullptr;
	if (!Cook.HasRuntimeTopology(Deformer.Settings.Num()))
	{
		if (!Cook.BuildTopology(Deformer.Settings.Num(), *Out)) return nullptr;
	}
	else
	{
		static_cast<FChiffonCookTopology&>(*Out) = Cook.Topology;
	}
	if (!Cook.RenderTriangles.IsEmpty()) Out->UV = Cook.RenderUV;
	if (!Cook.BodyPositions.IsEmpty())
	{
		if (Cook.BodyWeightRanges.Num()!=Cook.BodyPositions.Num() || Cook.BodyWeights.Num()!=Cook.BodyBones.Num()) return nullptr;
		Out->BodyRanges=Cook.BodyWeightRanges;
		for (const auto& P : Cook.BodyPositions) Out->BodyRest.Emplace(P,1);
		for (int32 I=0; I<Cook.BodyBones.Num(); ++I) Out->BodyWeights.Emplace(Cook.BodyBones[I],PackClothFloat(Cook.BodyWeights[I]));
	}
	for (const auto& C : Cook.Distances) Out->Constraints.Add({{uint32(C.A), uint32(C.B), 0, 0}, FVector4f(C.RestLength, 0, 0, 0)});
	for (const auto& C : Cook.Bends) Out->Constraints.Add({{uint32(C.A), uint32(C.B), uint32(C.C), uint32(C.D)}, FVector4f(C.RestAngle, 1, 0, 0)});
	TArray<int32> LastColor;
	LastColor.Init(INDEX_NONE, Out->Particles.Num());
	auto AddColors = [&](const TArray<int32>& Offsets, int32 Base, int32 Count)
	{
		if (Offsets.IsEmpty() || Offsets[0] != 0 || Offsets.Last() != Count) return false;
		for (int32 Color = 0; Color + 1 < Offsets.Num(); ++Color)
		{
			if (Offsets[Color] > Offsets[Color + 1]) return false;
			const int32 ColorId = Out->ColorRanges.Num();
			for (int32 I = Base + Offsets[Color]; I < Base + Offsets[Color + 1]; ++I)
			{
				if (!Out->Constraints.IsValidIndex(I)) return false;
				const auto& C = Out->Constraints[I]; const uint32 Ids[4] = {C.Indices.X, C.Indices.Y, C.Indices.Z, C.Indices.W};
				if (!FMath::IsFinite(C.Rest.X)) return false;
				for (int32 K = 0; K < (C.Rest.Y > 0 ? 4 : 2); ++K)
				{
					const uint32 Particle = Ids[K];
					if (!Out->Particles.IsValidIndex(Particle) || LastColor[Particle] == ColorId ||
						Out->Particles[Particle].Y != Out->Particles[Ids[0]].Y) return false;
					LastColor[Particle] = ColorId;
				}
			}
			Out->ColorRanges.Emplace(Base + Offsets[Color], Offsets[Color + 1] - Offsets[Color]);
		}
		return true;
	};
	if (!AddColors(Cook.DistanceColorOffsets, 0, Cook.Distances.Num())) return nullptr;
	Out->NumDistanceColors = Out->ColorRanges.Num();
	if (!AddColors(Cook.BendColorOffsets, Cook.Distances.Num(), Cook.Bends.Num())) return nullptr;
	return Out;
}
}

TSharedPtr<const FChiffonInstanceData, ESPMode::ThreadSafe> BuildChiffonInstanceData(const UChiffonDeformer* Deformer, const USkinnedMeshComponent* Component)
{
	auto Result = MakeShared<FChiffonInstanceData, ESPMode::ThreadSafe>();
	if (!Deformer || !Component) return Result;
	FString Key = Deformer->GetPathName() + TEXT("|") + GetPathNameSafe(Component->GetSkinnedAsset());
	for (const UChiffonCookCache* Cache : Deformer->CookCaches)
	{
		if (!Cache || Cache->Mesh != Component->GetSkinnedAsset() || Cache->BuiltSettings != Deformer->Settings) continue;
		Key += TEXT("|") + Cache->GetPathName() + TEXT(":") + Cache->Fingerprint;
	}
	static FCriticalSection CacheLock;
	static TMap<FString, TWeakPtr<const FChiffonInstanceData, ESPMode::ThreadSafe>> Shared;
	FScopeLock Guard(&CacheLock);
	if (const auto* Existing = Shared.Find(Key)) if (auto Pinned = Existing->Pin()) return Pinned;
	for (auto It = Shared.CreateIterator(); It; ++It) if (!It.Value().IsValid()) It.RemoveCurrent();
	TArray<TSharedPtr<FChiffonSimulationData, ESPMode::ThreadSafe>> Built;
	for (const UChiffonCookCache* Cache : Deformer->CookCaches)
	{
		if (!Cache || Cache->Mesh != Component->GetSkinnedAsset()) continue;
		if (auto Data = Snapshot(*Deformer, *Cache))
		{
			Built.Add(Data);
			Result->LODs.Add(Cache->LOD, Data);
			UE_LOG(LogChiffonInstanceData, Display, TEXT("M3 snapshot: %s particles=%d constraints=%d groups=%d"),
				*Cache->GetName(), Data->Particles.Num(), Data->Constraints.Num(), Data->NumGroups);
		}
		else UE_LOG(LogChiffonInstanceData, Error, TEXT("M3 rejected invalid/stale cache: %s; rebuild before creating the instance"), *Cache->GetPathName());
	}
	// Map by reference-space proximity within the same group. Newly visible or distant areas start at skin.
	constexpr float CellSize = 4.f;
	auto Cell = [](FVector3f P) { return FIntVector(FMath::FloorToInt(P.X / CellSize), FMath::FloorToInt(P.Y / CellSize), FMath::FloorToInt(P.Z / CellSize)); };
	for (const auto& Source : Built)
	{
		if (Built.Num() < 2) break;
		TMap<FIntVector, TArray<int32>> Buckets;
		for (int32 P = 0; P < Source->Particles.Num(); ++P) Buckets.FindOrAdd(Cell(Source->RestPositions[P])).Add(P);
		for (const auto& Dest : Built)
		{
			if (Source == Dest) continue;
			auto& Map = Dest->TransferFrom.Add(Source->Name);
			for (int32 P = 0; P < Dest->Particles.Num(); ++P)
			{
				const FIntVector Center = Cell(Dest->RestPositions[P]);
				int32 Best = INDEX_NONE;
				float BestDist = CellSize * CellSize;
				for (int32 X = -1; X <= 1; ++X) for (int32 Y = -1; Y <= 1; ++Y) for (int32 Z = -1; Z <= 1; ++Z)
				{
					const auto* Candidates = Buckets.Find(Center + FIntVector(X,Y,Z));
					if (!Candidates) continue;
					for (int32 S : *Candidates)
					{
						if (Source->Particles[S].Y != Dest->Particles[P].Y) continue;
						const float Dist = FVector3f::DistSquared(Source->RestPositions[S], Dest->RestPositions[P]);
						if (Dist < BestDist) { Best = S; BestDist = Dist; }
					}
				}
				Map.Add(Best);
			}
		}
	}
	Shared.Add(Key, Result);
	return Result;
}
