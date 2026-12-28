#include "ChiffonCooker.h"
#include "ChiffonBodyTree.h"
#include "ChiffonSoftBodyCook.h"
#include "ChiffonCookGeometry.h"
#include "ChiffonProxy.h"
#include "ChiffonRemesh.h"

#include "ChiffonDeformer.h"
#include "Engine/SkeletalMesh.h"
#include "Animation/MorphTarget.h"
#include "AssetCompilingManager.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "ReferenceSkeleton.h"
#include "UObject/UnrealType.h"
#include "Async/ParallelFor.h"
#include <atomic>
#include <queue>

using namespace ChiffonCook;

DEFINE_LOG_CATEGORY_STATIC(LogChiffonCook, Log, All);

namespace
{

float ColorValue(FColor Color, EChiffonColorChannel Channel)
{
	switch (Channel)
	{
	case EChiffonColorChannel::Red: return Color.R / 255.0f;
	case EChiffonColorChannel::Green: return Color.G / 255.0f;
	case EChiffonColorChannel::Blue: return Color.B / 255.0f;
	default: return Color.A / 255.0f;
	}
}

bool Matches(FName Slot, const TArray<FName>& Slots) { return Slots.IsEmpty() || Slots.Contains(Slot); }

void BindFollowers(const FChiffonCookMesh& Mesh, const TArray<UChiffonSetting*>& Settings, TArray<int32>& Groups,
	FChiffonCookedData& Out, FChiffonMaskPreview* Preview)
{
	TMap<int32, TUniquePtr<FBodyTree>> Trees;
	for (int32 Vertex = 0; Vertex < Groups.Num(); ++Vertex)
	{
		const int32 Group = Groups[Vertex];
		if (Group == INDEX_NONE || !Settings[Group]->IsFollower()) continue;
		const UChiffonSetting& Card = *Settings[Group];
		const int32 Target = Card.FollowTarget;
		FChiffonFollowBinding Binding;
		Binding.Vertices.X = Vertex;
		if (Settings.IsValidIndex(Target) && Settings[Target]->bEnabled && !Settings[Target]->IsFollower())
		{
			auto& Tree = Trees.FindOrAdd(Target);
			if (!Tree) Tree = MakeUnique<FBodyTree>(Mesh, &Groups, Target);
			float Best = Card.MaxFollowDistance > 0 ? FMath::Square(Card.MaxFollowDistance) : FLT_MAX;
			int32 Face = INDEX_NONE;
			if (!Tree->Nodes.IsEmpty()) Tree->Query(0, Mesh.Vertices[Vertex].Position, Best, Face);
			if (Face != INDEX_NONE)
			{
				const FIntVector T = Mesh.Triangles[Face];
				const FVector A(Mesh.Vertices[T.X].Position), B(Mesh.Vertices[T.Y].Position), C(Mesh.Vertices[T.Z].Position);
				const FVector N = FVector::CrossProduct(B - A, C - A).GetSafeNormal();
				const FVector P(Mesh.Vertices[Vertex].Position);
				const FVector Closest = FMath::ClosestPointOnTriangleToPoint(P, A, B, C);
				const FVector Bary = FMath::ComputeBaryCentric2D(Closest, A, B, C);
				const FVector X = (B - A).GetSafeNormal();
				const FVector Offset = P - Closest;
				Binding.Vertices = FIntVector4(Vertex, T.X, T.Y, T.Z);
				Binding.Coordinates = FVector4f(Bary.Y, Bary.Z, FVector::DotProduct(Offset, X), FVector::DotProduct(Offset, FVector::CrossProduct(N, X)));
				Binding.NormalOffset = FVector::DotProduct(Offset, N);
				if (Card.MinimumFollowClearance > 0 || Card.bFollowAnimatedFit)
				{
					// Render triangle winding can be opposite to the exterior vertex normals.
					const FVector3f SurfaceNormal = Mesh.Vertices[T.X].Normal * float(Bary.X)
						+ Mesh.Vertices[T.Y].Normal * float(Bary.Y) + Mesh.Vertices[T.Z].Normal * float(Bary.Z);
					const float Alignment = FVector3f::DotProduct(FVector3f(N), SurfaceNormal);
					if (FMath::Abs(Alignment) > KINDA_SMALL_NUMBER)
					{
						const float Sign = FMath::Sign(Alignment);
						if (Card.MinimumFollowClearance > 0)
							Binding.NormalOffset = Sign * FMath::Max(Sign * Binding.NormalOffset, Card.MinimumFollowClearance);
						if (Card.bFollowAnimatedFit)
						{
							Binding.AnimatedOutwardSign = Sign;
							Binding.AnimatedClearance = Card.MinimumFollowClearance;
						}
					}
				}
			}
		}
		Out.Followers.Add(Binding);
		if (Preview && Preview->FollowCard == &Card) Preview->FollowBindings.Add(Binding);
		Groups[Vertex] = INDEX_NONE;
	}
}

template<typename TConstraint, typename TIndices>
void ColorConstraints(TArray<TConstraint>& Constraints, int32 ParticleCount, TArray<int32>& Offsets, TIndices Indices)
{
	// Colors already taken around each particle, 64 per word.
	TArray<TArray<uint64, TInlineAllocator<1>>> Used;
	Used.SetNum(ParticleCount);
	int32 NumColors = 0;
	for (TConstraint& C : Constraints)
	{
		const auto Vertices = Indices(C);
		int32 Word = 0;
		uint64 Taken = 0;
		for (;; ++Word)
		{
			Taken = 0;
			for (int32 V : Vertices) if (Used[V].IsValidIndex(Word)) Taken |= Used[V][Word];
			if (Taken != MAX_uint64) break;
		}
		const int32 Bit = int32(FMath::CountTrailingZeros64(~Taken));
		C.Color = Word * 64 + Bit;
		NumColors = FMath::Max(NumColors, C.Color + 1);
		for (int32 V : Vertices)
		{
			if (Used[V].Num() <= Word) Used[V].SetNumZeroed(Word + 1);
			Used[V][Word] |= uint64(1) << Bit;
		}
	}
	Constraints.StableSort([](const TConstraint& A, const TConstraint& B) { return A.Color < B.Color; });
	Offsets.Init(0, NumColors + 1);
	for (const TConstraint& C : Constraints) ++Offsets[C.Color + 1];
	for (int32 I = 1; I < Offsets.Num(); ++I) Offsets[I] += Offsets[I - 1];
}
}

bool FChiffonCooker::ReadMesh(USkeletalMesh* Mesh, int32 LODIndex, FChiffonCookMesh& Out, FString& Error)
{
	if (!Mesh) { Error = TEXT("Missing skeletal mesh"); return false; }
	FAssetCompilingManager::Get().FinishAllCompilation();
	const FSkeletalMeshRenderData* Render = Mesh->GetResourceForRendering();
	if (!Render || !Render->LODRenderData.IsValidIndex(LODIndex)) { Error = TEXT("LOD render data unavailable"); return false; }
	const FSkeletalMeshLODRenderData& LOD = Render->LODRenderData[LODIndex];
	const auto& Positions = LOD.StaticVertexBuffers.PositionVertexBuffer;
	const auto& Colors = LOD.StaticVertexBuffers.ColorVertexBuffer;
	if (!Positions.GetVertexData() || LOD.SkinWeightVertexBuffer.GetNumVertices() != Positions.GetNumVertices())
	{ Error = TEXT("CPU source render buffers unavailable; cook in the editor before stripping CPU data"); return false; }
	Out = {}; Out.Identity = Mesh; Out.LOD = LODIndex;
	Out.bHasColors = Colors.GetNumVertices() == Positions.GetNumVertices();
	Out.Vertices.SetNum(Positions.GetNumVertices());
	for (int32 I = 0; I < Out.Vertices.Num(); ++I)
	{
		if (LOD.StaticVertexBuffers.StaticMeshVertexBuffer.GetNumTexCoords())
			Out.Vertices[I].UV = LOD.StaticVertexBuffers.StaticMeshVertexBuffer.GetVertexUV(I, 0);
		Out.Vertices[I].Position = Positions.VertexPosition(I);
		Out.Vertices[I].Normal = FVector3f(LOD.StaticVertexBuffers.StaticMeshVertexBuffer.VertexTangentZ(I));
		Out.Vertices[I].bEnabled = false;
		if (Out.bHasColors) Out.Vertices[I].Color = Colors.VertexColor(I);
	}
	TArray<uint32> Indices; LOD.MultiSizeIndexContainer.GetIndexBuffer(Indices);
	for (const FSkelMeshRenderSection& Section : LOD.RenderSections)
	{
		if (Section.bDisabled) continue;
		if (!Mesh->GetMaterials().IsValidIndex(Section.MaterialIndex)) { Error = TEXT("Invalid section material"); return false; }
		const FName Slot = Mesh->GetMaterials()[Section.MaterialIndex].MaterialSlotName;
		for (uint32 I = Section.BaseVertexIndex; I < Section.BaseVertexIndex + Section.NumVertices; ++I)
		{
			if (!Out.Vertices.IsValidIndex(I)) { Error = TEXT("Invalid section vertex range"); return false; }
			auto& V = Out.Vertices[I]; V.bEnabled = true; V.MaterialSlot = Slot;
			for (uint32 J = 0; J < LOD.SkinWeightVertexBuffer.GetMaxBoneInfluences(); ++J)
			{
				const uint16 Weight = LOD.SkinWeightVertexBuffer.GetBoneWeight(I, J);
				if (!Weight) continue;
				const int32 LocalBone = LOD.SkinWeightVertexBuffer.GetBoneIndex(I, J);
				const auto BoneMap = LOD.HasUnifiedBoneMap() ? LOD.GetUnifiedBoneMap() : TConstArrayView<FBoneIndexType>(Section.BoneMap);
				if (!BoneMap.IsValidIndex(LocalBone)) { Error = TEXT("Invalid bone map index"); return false; }
				V.Weights.Emplace(BoneMap[LocalBone], Weight / 65535.0f);
			}
		}
		for (uint32 I = 0; I < Section.NumTriangles; ++I)
		{
			const uint32 Base = Section.BaseIndex + I * 3;
			if (Base + 2 >= uint32(Indices.Num())) { Error = TEXT("Invalid triangle range"); return false; }
			Out.Triangles.Emplace(Indices[Base], Indices[Base + 1], Indices[Base + 2]);
		}
	}
	const FReferenceSkeleton& Skeleton = Mesh->GetRefSkeleton();
	TArray<FTransform> ComponentPose = Skeleton.GetRefBonePose();
	for (int32 I = 0; I < ComponentPose.Num(); ++I)
	{
		const int32 Parent = Skeleton.GetParentIndex(I);
		if (Parent != INDEX_NONE) ComponentPose[I] *= ComponentPose[Parent];
		Out.BoneNames.Add(Skeleton.GetBoneName(I));
		Out.BonePositions.Add(FVector3f(ComponentPose[I].GetTranslation()));
		Out.BoneParents.Add(Parent);
	}
	return true;
}

namespace
{
void BuildRenderGeometry(const FChiffonCookMesh& Mesh, FChiffonCookedData& Out)
{
	Out.RenderTriangles = Mesh.Triangles;
	Out.RenderUV.Reserve(Mesh.Vertices.Num());
	for (const auto& Vertex : Mesh.Vertices) Out.RenderUV.Add(Vertex.UV);
	const int32 N = Mesh.Vertices.Num();
	// Which side of the triangle winding the mesh normals are on, per vertex (the backstop's outside).
	TArray<FVector3f> Sums;
	Sums.Init(FVector3f::ZeroVector, N);
	for (const FIntVector& T : Mesh.Triangles)
	{
		const FVector3f A = Mesh.Vertices[T.X].Position, B = Mesh.Vertices[T.Y].Position, C = Mesh.Vertices[T.Z].Position;
		const FVector3f Cross = (B - A) ^ (C - A);
		for (int32 K = 0; K < 3; ++K) Sums[T[K]] += Cross;
	}
	Out.RenderNormalSigns.SetNumUninitialized(N);
	for (int32 V = 0; V < N; ++V)
		Out.RenderNormalSigns[V] = Sums[V].IsNearlyZero(1.e-12f) ? 0 : ((Sums[V] | Mesh.Vertices[V].Normal) < 0.f ? -1 : 1);
}
}

bool FChiffonCooker::Cook(const FChiffonCookMesh& Mesh, const FChiffonCookMesh* Body,
	const TArray<UChiffonSetting*>& Settings, float WeldTolerance, FChiffonCookedData& Out, FString& Error, bool bPreview, FChiffonMaskPreview* Preview, bool bIncludeDisabledInPreview)
{
	TArray<int32> Roots;
	if (!BuildWeldMap(Mesh, WeldTolerance, Roots, Error))
	{
		Out = {};
		return false;
	}
	return CookWithRoots(Mesh, Body, Settings, Roots, Out, Error, bPreview, Preview, bIncludeDisabledInPreview);
}

bool FChiffonCooker::CookWithRoots(const FChiffonCookMesh& Mesh, const FChiffonCookMesh* Body,
	const TArray<UChiffonSetting*>& Settings, TConstArrayView<int32> WeldRoots, FChiffonCookedData& Out, FString& Error,
	bool bPreview, FChiffonMaskPreview* Preview, bool bIncludeDisabledInPreview)
{
	Error.Reset(); Out = {};
	const int32 N = Mesh.Vertices.Num();
	if (!N || Settings.IsEmpty()) { Error = TEXT("Mesh and settings must not be empty"); return false; }
	if (Mesh.BoneNames.Num() != Mesh.BonePositions.Num()) { Error = TEXT("Bone name/position count mismatch"); return false; }
	// BuildWeldMap already checked every triangle and resolved each root to its final vertex.
	if (WeldRoots.Num() != N) { Error = TEXT("Missing mesh weld map"); return false; }
	TArray<int32> Groups; Groups.Init(INDEX_NONE, N);
	Out.GroupVertexCounts.Init(0, Settings.Num()); Out.GroupParticleCounts.Init(0, Settings.Num());
	TUniquePtr<FBodyTree> BodyTree;
	for (int32 G = 0; G < Settings.Num(); ++G)
	{
		const UChiffonSetting* S = Settings[G];
		if (!S) { Error = FString::Printf(TEXT("Null setting at group %d"), G); return false; }
		// A swing that is turned off keeps its group index but claims no vertices. Its own preview still shows its range.
		if (!S->bEnabled && (!bPreview || !bIncludeDisabledInPreview || (Preview && Preview->FollowCard && Preview->FollowCard != S))) continue;
		if (S->IsFollower() && (!FMath::IsFinite(S->MaxFollowDistance) || S->MaxFollowDistance < 0))
		{ Error = TEXT("Invalid maximum follow distance"); return false; }
		if (S->IsFollower() && (!FMath::IsFinite(S->MinimumFollowClearance) || S->MinimumFollowClearance < 0))
		{ Error = TEXT("Invalid minimum follow clearance"); return false; }
		if (!FMath::IsFinite(S->InitialMask) || S->InitialMask < 0 || S->InitialMask > 1 || S->ConnectedComponent < -1 ||
			!FMath::IsFinite(S->SelectionThreshold) || S->SelectionThreshold < 0 || S->SelectionThreshold > 1)
		{ Error = TEXT("Invalid selection/mask parameters"); return false; }
		for (FName Slot : S->MaterialSlots)
			if (!Mesh.Vertices.ContainsByPredicate([&](const auto& V) { return V.MaterialSlot == Slot && V.bEnabled; }))
			{ Error = FString::Printf(TEXT("Missing material slot: %s"), *Slot.ToString()); return false; }
		if (!S->IsFollower()) for (const auto& Layer : S->MaskLayers)
		{
			if (!FMath::IsFinite(Layer.Strength) || Layer.Strength < 0 || Layer.Strength > 1)
			{ Error = TEXT("Invalid mask layer strength"); return false; }
			const bool bWeightRange = Layer.Source == EChiffonMaskSource::SkinWeight;
			const bool bDistanceRange = Layer.Source != EChiffonMaskSource::Section && Layer.Source != EChiffonMaskSource::VertexColor && !bWeightRange;
			if (bWeightRange && (!FMath::IsFinite(Layer.WeightMin) || !FMath::IsFinite(Layer.WeightMax) || Layer.WeightMax == Layer.WeightMin))
			{ Error = TEXT("Skin Weight layer: Pinned At Weight and Free At Weight must differ"); return false; }
			if (bDistanceRange && (!FMath::IsFinite(Layer.RangeMin) || !FMath::IsFinite(Layer.RangeMax) || Layer.RangeMax == Layer.RangeMin))
			{ Error = TEXT("Mask layer: Pinned At and Free At must differ"); return false; }
			if (Layer.Source == EChiffonMaskSource::Section)
				for (FName Slot : Layer.MaterialSlots)
					if (!Mesh.Vertices.ContainsByPredicate([&](const auto& V) { return V.MaterialSlot == Slot && V.bEnabled; }))
					{ Error = TEXT("Mask material slot not found: ") + Slot.ToString(); return false; }
			if (Layer.Source == EChiffonMaskSource::BoneDistance || Layer.Source == EChiffonMaskSource::SkinWeight)
			{
				if (Layer.BoneNames.IsEmpty()) { Error = TEXT("Bone mask requires bone names"); return false; }
				for (FName Bone : Layer.BoneNames) if (!Mesh.BoneNames.Contains(Bone)) { Error = TEXT("Mask bone not found: ") + Bone.ToString(); return false; }
			}
			if (Layer.Source == EChiffonMaskSource::BodyDistance && !BodyTree)
			{
				if (!Body) { Error = TEXT("Body distance mask requires a body mesh"); return false; }
				for (const auto& T : Body->Triangles) for (int32 K = 0; K < 3; ++K)
					if (!Body->Vertices.IsValidIndex(T[K])) { Error = TEXT("Invalid body triangle"); return false; }
				for (const auto& V : Body->Vertices) if (V.Position.ContainsNaN()) { Error = TEXT("Invalid body position"); return false; }
				BodyTree = MakeUnique<FBodyTree>(*Body);
				if (BodyTree->Nodes.IsEmpty()) { Error = TEXT("Body mesh has no valid triangles"); return false; }
			}
		}
		TArray<bool> Selected; Selected.Init(false, N);
		if (S->Selection == EChiffonSelection::ManualVertices)
		{
			for (int32 I : S->SelectedVertices)
			{
				if (!Selected.IsValidIndex(I)) { Error = TEXT("Manual vertex index outside mesh"); return false; }
				Selected[I] = Mesh.Vertices[I].bEnabled && Matches(Mesh.Vertices[I].MaterialSlot, S->MaterialSlots);
			}
		}
		else
		{
			if (S->Selection == EChiffonSelection::MaskConnectedComponent && !Mesh.bHasColors)
			{ Error = TEXT("Connected-component selection requires vertex colors"); return false; }
			for (int32 I = 0; I < N; ++I) Selected[I] = Mesh.Vertices[I].bEnabled && Matches(Mesh.Vertices[I].MaterialSlot, S->MaterialSlots)
				&& (S->Selection != EChiffonSelection::MaskConnectedComponent || ColorValue(Mesh.Vertices[I].Color, S->SelectionChannel) > S->SelectionThreshold);
			if (S->Selection == EChiffonSelection::MaskConnectedComponent)
			{
				FUnionFind Components(N); TMap<int32, int32> Seam;
				for (int32 I = 0; I < N; ++I) if (Selected[I])
				{
					const int32 Root = WeldRoots[I];
					if (const int32* First = Seam.Find(Root)) Components.Join(I, *First); else Seam.Add(Root, I);
				}
				for (const FIntVector& T : Mesh.Triangles) for (int32 K = 0; K < 3; ++K)
					if (Selected[T[K]] && Selected[T[(K + 1) % 3]]) Components.Join(T[K], T[(K + 1) % 3]);
				TArray<int32> Roots; for (int32 I = 0; I < N; ++I) if (Selected[I]) Roots.AddUnique(Components.Find(I));
				Roots.Sort();
				if (S->ConnectedComponent != INDEX_NONE)
				{
					if (!Roots.IsValidIndex(S->ConnectedComponent)) { Error = TEXT("Connected component not found"); return false; }
					for (int32 I = 0; I < N; ++I) Selected[I] = Selected[I] && Components.Find(I) == Roots[S->ConnectedComponent];
				}
			}
		}
		if (!S->SelectionBones.IsEmpty())
		{
			for (int32 I=0; I<N; ++I)
			{
				if (!Selected[I]) continue;
				float Total=0;
				for (const auto& Weight : Mesh.Vertices[I].Weights)
					if (Mesh.BoneNames.IsValidIndex(Weight.Key) && S->SelectionBones.Contains(Mesh.BoneNames[Weight.Key])) Total+=Weight.Value;
				Selected[I]=Total>0 && Total>=S->MinSelectionWeight;
			}
		}
		if (S->Mode == EChiffonCardMode::SoftBody)
		{
			if (S->bLimitSoftRegion)
			{
				if (S->SoftRegionCenter.ContainsNaN() || (S->bSoftCapsuleRegion
					? S->SoftCapsuleHalfAxis.ContainsNaN() || !FMath::IsFinite(S->SoftCapsuleRadius) || S->SoftCapsuleRadius <= 0
					: S->SoftRegionRadii.ContainsNaN() || S->SoftRegionRadii.GetMin() <= 0))
				{ Error = TEXT("The soft body region needs finite coordinates and positive radii."); return false; }
				for (int32 I = 0; I < N; ++I) if (Selected[I])
				{
					const FVector Local = FVector(Mesh.Vertices[I].Position) - S->SoftRegionCenter;
					if (S->bSoftCapsuleRegion)
					{
						const FVector Axis = S->SoftCapsuleHalfAxis;
						const double Along = FMath::Clamp((Local | Axis) / FMath::Max(Axis.SizeSquared(), UE_SMALL_NUMBER), -1., 1.);
						Selected[I] = (Local - Along * Axis).SizeSquared() <= FMath::Square(S->SoftCapsuleRadius);
					}
					else Selected[I] = (Local / S->SoftRegionRadii).SizeSquared() <= 1.;
				}
			}
			// At material seams an unused render duplicate may still share a selected weld.
			TBitArray<> UsedRoots(false, N);
			for (const FIntVector& T : Mesh.Triangles)
			{
				if (Selected[T.X] && Selected[T.Y] && Selected[T.Z] &&
					Groups[T.X] == INDEX_NONE && Groups[T.Y] == INDEX_NONE && Groups[T.Z] == INDEX_NONE)
					for (int32 K = 0; K < 3; ++K) UsedRoots[WeldRoots[T[K]]] = true;
			}
			for (int32 I = 0; I < N; ++I) if (Selected[I] && !UsedRoots[WeldRoots[I]]) Selected[I] = false;
		}
		for (int32 I = 0; I < N; ++I) if (Selected[I] && Groups[I] == INDEX_NONE) { Groups[I] = G; if (!S->IsFollower()) ++Out.GroupVertexCounts[G]; }
	}
	if (Settings.ContainsByPredicate([](const UChiffonSetting* Card) { return Card->IsFollower(); }))
		BindFollowers(Mesh, Settings, Groups, Out, Preview);
	if (bPreview && Preview && Preview->FollowCard) return true;
	Out.RenderToParticle.Init(INDEX_NONE, N);
	TMap<uint64, int32> ParticleMap;
	TArray<TArray<int32>> Members;
	for (int32 I = 0; I < N; ++I) if (Groups[I] != INDEX_NONE)
	{
		const uint64 Key = (uint64(uint32(Groups[I])) << 32) | uint32(WeldRoots[I]);
		int32* Found = ParticleMap.Find(Key);
		int32 P;
		if (Found) P = *Found;
		else
		{
			FChiffonParticle Particle; Particle.Position = Mesh.Vertices[I].Position; Particle.Group = Groups[I]; Particle.RenderVertex = I;
			P = Out.Particles.Add(Particle); Members.AddDefaulted(); ParticleMap.Add(Key, P); ++Out.GroupParticleCounts[Groups[I]];
		}
		Out.RenderToParticle[I] = P; Members[P].Add(I);
	}
	struct FEdge { int32 A, B; TArray<int32> Opposite; TArray<bool> Forward; };
	TMap<uint64, FEdge> Edges;
	TSet<FIntVector> UniqueFaces;
	for (const FIntVector& RenderT : Mesh.Triangles)
	{
		const FIntVector T(Out.RenderToParticle[RenderT.X], Out.RenderToParticle[RenderT.Y], Out.RenderToParticle[RenderT.Z]);
		// A selected edge remains valid even when the third vertex is outside the selection.
		for (int32 K = 0; K < 3; ++K)
		{
			const int32 A = T[K], B = T[(K + 1) % 3];
			if (A < 0 || B < 0 || A == B || Out.Particles[A].Group != Out.Particles[B].Group) continue;
			if ((Out.Particles[A].Position - Out.Particles[B].Position).SizeSquared() <= SMALL_NUMBER) continue;
			FEdge& E = Edges.FindOrAdd(EdgeKey(A, B)); E.A = FMath::Min(A, B); E.B = FMath::Max(A, B);
		}
		if (T.X < 0 || T.Y < 0 || T.Z < 0) continue;
		if (Out.Particles[T.X].Group != Out.Particles[T.Y].Group || Out.Particles[T.X].Group != Out.Particles[T.Z].Group) continue;
		if (T.X == T.Y || T.Y == T.Z || T.Z == T.X || FVector3f::CrossProduct(Out.Particles[T.Y].Position - Out.Particles[T.X].Position, Out.Particles[T.Z].Position - Out.Particles[T.X].Position).SizeSquared() <= SMALL_NUMBER)
		{ ++Out.DegenerateTriangles; continue; }
		const FIntVector UniqueKey = FaceKey(T);
		if (UniqueFaces.Contains(UniqueKey)) { ++Out.DegenerateTriangles; continue; }
		UniqueFaces.Add(UniqueKey); Out.Triangles.Add(T);
		for (int32 K = 0; K < 3; ++K)
		{
			const int32 A = T[K], B = T[(K + 1) % 3]; const uint64 Key = EdgeKey(A, B);
			FEdge& E = Edges.FindOrAdd(Key); E.A = FMath::Min(A, B); E.B = FMath::Max(A, B);
			E.Opposite.Add(T[(K + 2) % 3]); E.Forward.Add(A == E.A);
		}
	}
	TArray<uint64> EdgeKeys; Edges.GetKeys(EdgeKeys); EdgeKeys.Sort();
	TArray<TArray<TPair<int32, float>>> Neighbors; Neighbors.SetNum(Out.Particles.Num());
	TArray<float> Boundary; Boundary.Init(FLT_MAX, Out.Particles.Num());
	using FQueueEntry = std::pair<float, int32>;
	std::priority_queue<FQueueEntry, std::vector<FQueueEntry>, std::greater<FQueueEntry>> Queue;
	int32 InconsistentWindingEdges = 0;
	// Welded render vertices of a particle with their material slots, so a reported edge can be found in the mesh.
	auto Describe = [&](int32 P)
	{
		FString Vertices;
		for (int32 V : Members[P]) Vertices += FString::Printf(TEXT("%s%d(%s)"), Vertices.IsEmpty() ? TEXT("") : TEXT(","), V, *Mesh.Vertices[V].MaterialSlot.ToString());
		return Vertices;
	};
	for (uint64 Key : EdgeKeys)
	{
		const FEdge& E = Edges[Key];
		FChiffonDistanceConstraint D; D.A = E.A; D.B = E.B; D.RestLength = (Out.Particles[E.A].Position - Out.Particles[E.B].Position).Size(); Out.Distances.Add(D);
		Neighbors[E.A].Emplace(E.B, D.RestLength); Neighbors[E.B].Emplace(E.A, D.RestLength);
		if (E.Opposite.Num() <= 1) { Boundary[E.A] = Boundary[E.B] = 0; Queue.emplace(0, E.A); Queue.emplace(0, E.B); }
		else if (E.Opposite.Num() == 2)
		{
			if (E.Forward[0] == E.Forward[1])
			{
				// A face flipped in the source mesh: the edge keeps its distance constraint but gets no bend, since the two
				// faces disagree on which side is out. Name the first ones (position, material slots, welded render vertices)
				// so the faces can be found and fixed in the mesh.
				if (!bPreview && ++InconsistentWindingEdges <= 20)
				{
					const FVector3f PA = Out.Particles[E.A].Position, PB = Out.Particles[E.B].Position;
					UE_LOG(LogChiffonCook, Warning, TEXT("Inconsistent winding %d: edge (%.3f, %.3f, %.3f)-(%.3f, %.3f, %.3f) gets no bend; ends render %s | %s; opposite render %s | %s"),
						InconsistentWindingEdges, PA.X, PA.Y, PA.Z, PB.X, PB.Y, PB.Z, *Describe(E.A), *Describe(E.B), *Describe(E.Opposite[0]), *Describe(E.Opposite[1]));
				}
				continue;
			}
			FChiffonBendConstraint B; B.A = E.A; B.B = E.B; B.C = E.Opposite[E.Forward[0] ? 0 : 1]; B.D = E.Opposite[E.Forward[0] ? 1 : 0];
			B.RestAngle = BendRestAngle(Out.Particles[B.A].Position, Out.Particles[B.B].Position, Out.Particles[B.C].Position, Out.Particles[B.D].Position);
			Out.Bends.Add(B);
		}
		else
		{
			// Three or more faces on one edge: every face keeps its distance constraints, but there is no single hinge to bend
			// around, so the edge gets no bend. The proxy never moves its ends.
			if (++Out.NonManifoldEdges <= 20 && !bPreview)
			{
				FString Opposite;
				for (int32 P : E.Opposite) Opposite += (Opposite.IsEmpty() ? TEXT("") : TEXT(" | ")) + Describe(P);
				const FVector3f PA = Out.Particles[E.A].Position, PB = Out.Particles[E.B].Position;
				UE_LOG(LogChiffonCook, Warning, TEXT("Non-manifold %d: edge (%.3f, %.3f, %.3f)-(%.3f, %.3f, %.3f) has %d faces and gets no bend; ends render %s | %s; opposite render %s"),
					Out.NonManifoldEdges, PA.X, PA.Y, PA.Z, PB.X, PB.Y, PB.Z, E.Opposite.Num(), *Describe(E.A), *Describe(E.B), *Opposite);
			}
		}
	}
	if (InconsistentWindingEdges)
		UE_LOG(LogChiffonCook, Warning, TEXT("%d edges join faces with inconsistent winding (flipped faces in the mesh); they bend freely. Fix the face orientation in the mesh for a stiffer result."), InconsistentWindingEdges);
	if (Out.NonManifoldEdges && !bPreview)
		UE_LOG(LogChiffonCook, Warning, TEXT("%d non-manifold edges (three or more faces on one edge); they get no bend. Split or repair the mesh there for a cleaner result."), Out.NonManifoldEdges);
	while (!Queue.empty())
	{
		const auto [Distance, I] = Queue.top(); Queue.pop(); if (Distance > Boundary[I]) continue;
		for (const auto& Neighbor : Neighbors[I]) if (Distance + Neighbor.Value < Boundary[Neighbor.Key])
		{ Boundary[Neighbor.Key] = Distance + Neighbor.Value; Queue.emplace(Boundary[Neighbor.Key], Neighbor.Key); }
	}
	// Stitches: separate pieces of one group (frills sewn onto a skirt, layered panels) share no vertices, so nothing
	// but the pin mask keeps them together. Tie each particle to the nearest particle of another piece within the
	// group's stitch distance, at its reference-pose distance. Added after the open-edge distances on purpose: a sewn
	// seam still counts as an edge for Distance From Edge layers.
	{
		FUnionFind Pieces(Out.Particles.Num());
		for (const FChiffonDistanceConstraint& D : Out.Distances) Pieces.Join(D.A, D.B);
		auto CountPieces = [&Out](FUnionFind& Sets) { TSet<int32> Roots; for (int32 P = 0; P < Out.Particles.Num(); ++P) Roots.Add(Sets.Find(P)); return Roots.Num(); };
		const int32 PiecesBefore = CountPieces(Pieces);
		float MaxStitch = 0;
		for (const UChiffonSetting* S : Settings) MaxStitch = FMath::Max(MaxStitch, S ? S->StitchDistance : 0.0f);
		int32 Stitches = 0;
		FUnionFind Joined = Pieces;
		if (MaxStitch > 0)
		{
			const float Cell = MaxStitch;
			auto CellOf = [Cell](const FVector3f& P) { return FIntVector(FMath::FloorToInt(P.X / Cell), FMath::FloorToInt(P.Y / Cell), FMath::FloorToInt(P.Z / Cell)); };
			TMap<FIntVector, TArray<int32>> Grid;
			for (int32 P = 0; P < Out.Particles.Num(); ++P) Grid.FindOrAdd(CellOf(Out.Particles[P].Position)).Add(P);
			TSet<uint64> Added;
			for (int32 P = 0; P < Out.Particles.Num(); ++P)
			{
				const int32 Group = Out.Particles[P].Group;
				const float Limit = Settings[Group]->StitchDistance;
				if (Limit <= 0) continue;
				const FVector3f Position = Out.Particles[P].Position;
				const FIntVector Center = CellOf(Position);
				const int32 Piece = Pieces.Find(P);
				int32 Best = INDEX_NONE; float BestDistance2 = Limit * Limit;
				for (int32 X = -1; X <= 1; ++X) for (int32 Y = -1; Y <= 1; ++Y) for (int32 Z = -1; Z <= 1; ++Z)
				{
					const TArray<int32>* Candidates = Grid.Find(Center + FIntVector(X, Y, Z));
					if (!Candidates) continue;
					for (int32 Q : *Candidates)
					{
						if (Q == P || Out.Particles[Q].Group != Group || Pieces.Find(Q) == Piece) continue;
						const float Distance2 = (Out.Particles[Q].Position - Position).SizeSquared();
						if (Distance2 <= BestDistance2) { BestDistance2 = Distance2; Best = Q; }
					}
				}
				if (Best == INDEX_NONE) continue;
				const uint64 Key = EdgeKey(P, Best);
				if (Added.Contains(Key)) continue;
				Added.Add(Key);
				FChiffonDistanceConstraint D; D.A = FMath::Min(P, Best); D.B = FMath::Max(P, Best);
				D.RestLength = FMath::Max(FMath::Sqrt(BestDistance2), 0.01f);
				Out.Distances.Add(D);
				Joined.Join(P, Best);
				++Stitches;
			}
		}
		UE_LOG(LogChiffonCook, Display, TEXT("Stitches total=%d pieces=%d->%d"), Stitches, PiecesBefore, CountPieces(Joined));
	}
	// Pieces: particles connected by distance constraints, stitches included. Used by Distance From Piece Root
	// layers, the check for pieces without a pinned particle and the tethers.
	const int32 NumParticles = Out.Particles.Num();
	FUnionFind PieceSets(NumParticles);
	TArray<TArray<TPair<int32, float>>> PieceLinks;
	PieceLinks.SetNum(NumParticles);
	for (const FChiffonDistanceConstraint& D : Out.Distances)
	{
		PieceSets.Join(D.A, D.B);
		PieceLinks[D.A].Emplace(D.B, D.RestLength);
		PieceLinks[D.B].Emplace(D.A, D.RestLength);
	}
	TArray<int32> PieceOf;
	PieceOf.SetNum(NumParticles);
	TMap<int32, TArray<int32>> PieceParticles;
	for (int32 P = 0; P < NumParticles; ++P)
	{
		PieceOf[P] = PieceSets.Find(P);
		PieceParticles.FindOrAdd(PieceOf[P]).Add(P);
	}
	// Painted layers: values for the vertices of this mesh (painted layers without values are skipped).
	TMap<const FChiffonMaskLayer*, TArray<float>> Painted;
	for (const UChiffonSetting* S : Settings) if (!S->IsFollower()) for (const FChiffonMaskLayer& Layer : S->MaskLayers)
	{
		TArray<float> Values; int32 Unmatched = 0;
		const bool bPreviewLayer = Preview && S == Settings.Last();
		if (Layer.Source == EChiffonMaskSource::VertexColor && (Layer.bEnabled || bPreviewLayer) && ResolvePaint(Mesh, Layer, Values, Unmatched))
		{
			if (Unmatched > 0 && !bPreview) UE_LOG(LogChiffonCook, Warning, TEXT("%s: %d painted vertices have no vertex of %s nearby and count as free"), *S->GetName(), Unmatched, *GetNameSafe(Mesh.Identity));
			if (bPreviewLayer) Preview->UnmatchedPaint += Unmatched;
			if (Layer.bEnabled) Painted.Add(&Layer, MoveTemp(Values));
		}
	}
	// Per particle value of Distance From Piece Root layers, by EChiffonPieceRoot.
	TArray<float> RootValues[3];
	// Mask of one particle: every layer for each welded render vertex, then the UV seam merge. bSkipPieceRoot leaves out
	// Distance From Piece Root layers (used to find the most pinned part of each piece).
	auto EvaluateMask = [&](int32 P, bool bSkipPieceRoot, float& OutMask, float& OutPreset)
	{
		const auto* S = Settings[Out.Particles[P].Group]; float Combined = 0, CombinedPreset = 0;
		for (int32 M = 0; M < Members[P].Num(); ++M)
		{
			const int32 VertexIndex = Members[P][M];
			const auto& V = Mesh.Vertices[VertexIndex]; float Mask = S->InitialMask, Preset = Mask;
			for (int32 PaintPass = 0; PaintPass < 2; ++PaintPass) for (const auto& Layer : S->MaskLayers)
			{
				const bool bPaint = Layer.Source == EChiffonMaskSource::VertexColor;
				const TArray<float>* PaintedValues = bPaint ? Painted.Find(&Layer) : nullptr;
				if (bPaint != (PaintPass == 1) || (bPaint && !PaintedValues) || Layer.Strength == 0 || !Layer.bEnabled) continue;
				if (bSkipPieceRoot && Layer.Source == EChiffonMaskSource::PieceRoot) continue;
				float Value = 0; bool bNormalize = true;
				switch (Layer.Source)
				{
				case EChiffonMaskSource::Height: Value = V.Position.Z; break;
				case EChiffonMaskSource::BoundaryDistance: Value = Boundary[P]; break;
				case EChiffonMaskSource::BodyDistance: Value = BodyTree->Distance(V.Position); break;
				case EChiffonMaskSource::BoneDistance:
					Value = FLT_MAX; for (FName Bone : Layer.BoneNames) Value = FMath::Min(Value, (V.Position - Mesh.BonePositions[Mesh.BoneNames.IndexOfByKey(Bone)]).Size()); break;
				case EChiffonMaskSource::SkinWeight:
					for (const auto& Weight : V.Weights) if (Mesh.BoneNames.IsValidIndex(Weight.Key) && Layer.BoneNames.Contains(Mesh.BoneNames[Weight.Key])) Value += Weight.Value; break;
				case EChiffonMaskSource::Section: Value = Matches(V.MaterialSlot, Layer.MaterialSlots) ? 1 : 0; bNormalize = false; break;
				case EChiffonMaskSource::VertexColor: Value = (*PaintedValues)[VertexIndex]; bNormalize = false; break;
				case EChiffonMaskSource::PieceRoot: Value = RootValues[int32(Layer.PieceRoot)][P]; break;
				}
				if (Layer.Source == EChiffonMaskSource::SkinWeight)
				{
					Value = FMath::Clamp((Value - Layer.WeightMin) / (Layer.WeightMax - Layer.WeightMin), 0.0f, 1.0f);
				}
				else if (bNormalize)
				{
					Value = FMath::Clamp((Value - Layer.RangeMin) / (Layer.RangeMax - Layer.RangeMin), 0.0f, 1.0f);
				}
				if (Layer.bInvert) Value = 1 - Value;
				float Blended = Value;
				switch (Layer.Blend)
				{
				case EChiffonMaskBlend::Multiply: Blended = Mask * Value; break;
				case EChiffonMaskBlend::Minimum: Blended = FMath::Min(Mask, Value); break;
				case EChiffonMaskBlend::Maximum: Blended = FMath::Max(Mask, Value); break;
				default: break;
				}
				Mask = FMath::Lerp(Mask, Blended, Layer.Strength);
				if (!bPaint) Preset = Mask;
			}
			if (M == 0) CombinedPreset = Preset;
			else if (S->WeldMask == EChiffonWeldMask::Minimum) CombinedPreset = FMath::Min(CombinedPreset, Preset);
			else if (S->WeldMask == EChiffonWeldMask::Maximum) CombinedPreset = FMath::Max(CombinedPreset, Preset);
			else CombinedPreset += Preset;
			if (M == 0) Combined = Mask;
			else if (S->WeldMask == EChiffonWeldMask::Minimum) Combined = FMath::Min(Combined, Mask);
			else if (S->WeldMask == EChiffonWeldMask::Maximum) Combined = FMath::Max(Combined, Mask);
			else Combined += Mask;
		}
		OutPreset = S->WeldMask == EChiffonWeldMask::Average ? CombinedPreset / Members[P].Num() : CombinedPreset;
		OutMask = S->WeldMask == EChiffonWeldMask::Average ? Combined / Members[P].Num() : Combined;
	};
	// Roots of the pieces, only for the root modes in use.
	{
		bool bUsed[3] = {};
		for (const UChiffonSetting* S : Settings)
			for (const FChiffonMaskLayer& Layer : S->MaskLayers)
				if (Layer.Source == EChiffonMaskSource::PieceRoot && Layer.Strength > 0) bUsed[int32(Layer.PieceRoot)] = true;
		auto SurfaceDistance = [&](const TArray<int32>& Seeds, TArray<float>& Distance)
		{
			Distance.Init(TNumericLimits<float>::Max(), NumParticles);
			std::priority_queue<FQueueEntry, std::vector<FQueueEntry>, std::greater<FQueueEntry>> Front;
			for (int32 P : Seeds) { Distance[P] = 0.0f; Front.emplace(0.0f, P); }
			while (!Front.empty())
			{
				const auto [Current, I] = Front.top();
				Front.pop();
				if (Current > Distance[I]) continue;
				for (const auto& Link : PieceLinks[I])
				{
					if (Current + Link.Value < Distance[Link.Key])
					{
						Distance[Link.Key] = Current + Link.Value;
						Front.emplace(Distance[Link.Key], Link.Key);
					}
				}
			}
		};
		auto AddTopSeeds = [&](const TArray<int32>& Piece, TArray<int32>& Seeds)
		{
			float Top = -TNumericLimits<float>::Max();
			for (int32 P : Piece) Top = FMath::Max(Top, Out.Particles[P].Position.Z);
			for (int32 P : Piece) if (Out.Particles[P].Position.Z >= Top - 0.5f) Seeds.Add(P);
		};
		if (bUsed[int32(EChiffonPieceRoot::Top)])
		{
			TArray<float>& Values = RootValues[int32(EChiffonPieceRoot::Top)];
			Values.SetNum(NumParticles);
			for (const auto& Pair : PieceParticles)
			{
				float Top = -TNumericLimits<float>::Max();
				for (int32 P : Pair.Value) Top = FMath::Max(Top, Out.Particles[P].Position.Z);
				for (int32 P : Pair.Value) Values[P] = Top - Out.Particles[P].Position.Z;
			}
		}
		if (bUsed[int32(EChiffonPieceRoot::RootBone)])
		{
			TArray<int32> BoneDepth;
			BoneDepth.Init(0, Mesh.BoneNames.Num());
			if (Mesh.BoneParents.Num() == Mesh.BoneNames.Num())
			{
				// Parents come before their children in a reference skeleton.
				for (int32 Bone = 0; Bone < BoneDepth.Num(); ++Bone)
				{
					const int32 Parent = Mesh.BoneParents[Bone];
					BoneDepth[Bone] = Parent >= 0 && Parent < Bone ? BoneDepth[Parent] + 1 : 0;
				}
			}
			TArray<int32> Seeds;
			for (const auto& Pair : PieceParticles)
			{
				const TArray<int32>& Piece = Pair.Value;
				// The root is the bone closest to the skeleton root that carries a real weight (ties: more total weight).
				TMap<int32, FVector2f> Bones; // X = largest weight, Y = summed weight
				for (int32 P : Piece)
				{
					for (const auto& Weight : Mesh.Vertices[Out.Particles[P].RenderVertex].Weights)
					{
						if (!Mesh.BoneNames.IsValidIndex(Weight.Key)) continue;
						FVector2f& Entry = Bones.FindOrAdd(Weight.Key, FVector2f::ZeroVector);
						Entry.X = FMath::Max(Entry.X, Weight.Value);
						Entry.Y += Weight.Value;
					}
				}
				int32 Root = INDEX_NONE;
				for (const auto& Bone : Bones)
				{
					if (Bone.Value.X < 0.2f) continue;
					if (Root == INDEX_NONE) { Root = Bone.Key; continue; }
					const FVector2f Best = Bones[Root];
					if (BoneDepth[Bone.Key] < BoneDepth[Root] || (BoneDepth[Bone.Key] == BoneDepth[Root]
						&& (Bone.Value.Y > Best.Y || (Bone.Value.Y == Best.Y && Bone.Key < Root))))
					{
						Root = Bone.Key;
					}
				}
				if (Root == INDEX_NONE)
				{
					AddTopSeeds(Piece, Seeds);
					continue;
				}
				auto RootWeight = [&Mesh, &Out, Root](int32 P)
				{
					float Sum = 0.0f;
					for (const auto& Weight : Mesh.Vertices[Out.Particles[P].RenderVertex].Weights) if (Weight.Key == Root) Sum += Weight.Value;
					return Sum;
				};
				const int32 First = Seeds.Num();
				// The root is a line: the open edge of the piece where the root bone weighs most (the waist edge of a
				// skirt, the edges at a ribbon's knot). Measuring against the edge's own largest weight keeps the hem out.
				float EdgeLargest = 0.0f;
				int32 EdgeCount = 0;
				for (int32 P : Piece) if (Boundary[P] == 0.0f) { EdgeLargest = FMath::Max(EdgeLargest, RootWeight(P)); ++EdgeCount; }
				for (int32 P : Piece) if (EdgeLargest > 0.0f && Boundary[P] == 0.0f && RootWeight(P) >= 0.5f * EdgeLargest) Seeds.Add(P);
				// Nearly the whole edge qualifies when the piece hangs from its root bone alone: handled below.
				if ((Seeds.Num() - First) * 4 > EdgeCount * 3) Seeds.SetNum(First);
				if (Seeds.Num() > First)
				{
					continue;
				}
				// No open edge carries the root bone (a closed piece): the part of the piece where it weighs most.
				const float Largest = Bones[Root].X;
				for (int32 P : Piece) if (RootWeight(P) >= 0.5f * Largest) Seeds.Add(P);
				// A piece skinned mostly to its root bone: use the vertices nearest to that bone instead.
				if ((Seeds.Num() - First) * 2 > Piece.Num())
				{
					Seeds.SetNum(First);
					const FVector3f BonePosition = Mesh.BonePositions[Root];
					float Nearest = TNumericLimits<float>::Max();
					for (int32 P : Piece) Nearest = FMath::Min(Nearest, (Out.Particles[P].Position - BonePosition).Size());
					for (int32 P : Piece) if ((Out.Particles[P].Position - BonePosition).Size() <= Nearest + 0.5f) Seeds.Add(P);
				}
			}
			SurfaceDistance(Seeds, RootValues[int32(EChiffonPieceRoot::RootBone)]);
		}
		if (bUsed[int32(EChiffonPieceRoot::MostPinned)])
		{
			TArray<float> Base;
			Base.SetNum(NumParticles);
			for (int32 P = 0; P < NumParticles; ++P)
			{
				float Preset;
				EvaluateMask(P, true, Base[P], Preset);
			}
			TArray<int32> Seeds;
			for (const auto& Pair : PieceParticles)
			{
				float Min = TNumericLimits<float>::Max();
				for (int32 P : Pair.Value) Min = FMath::Min(Min, Base[P]);
				const int32 First = Seeds.Num();
				for (int32 P : Pair.Value) if (Base[P] <= Min + 0.02f) Seeds.Add(P);
				// A piece with about one value everywhere has no most pinned part: use its top.
				if ((Seeds.Num() - First) * 2 > Pair.Value.Num())
				{
					Seeds.SetNum(First);
					AddTopSeeds(Pair.Value, Seeds);
				}
			}
			SurfaceDistance(Seeds, RootValues[int32(EChiffonPieceRoot::MostPinned)]);
		}
	}
	for (int32 P = 0; P < NumParticles; ++P)
	{
		EvaluateMask(P, false, Out.Particles[P].Mask, Out.Particles[P].PresetMask);
	}
	// Only particles with mask 0 are fixed in the solver. A piece without one hangs from its pin spheres alone, so it
	// sinks and stretches when Max Swing Distance is large, and its tether anchors move.
	{
		TArray<int32> GroupPieces, GroupUnpinned;
		GroupPieces.Init(0, Settings.Num());
		GroupUnpinned.Init(0, Settings.Num());
		if (Preview) Preview->Unpinned.Init(false, N);
		for (const auto& Pair : PieceParticles)
		{
			float Min = TNumericLimits<float>::Max();
			for (int32 P : Pair.Value) Min = FMath::Min(Min, Out.Particles[P].Mask);
			const int32 Group = Out.Particles[Pair.Value[0]].Group;
			++GroupPieces[Group];
			++Out.Pieces;
			if (Min > 0.0f)
			{
				++GroupUnpinned[Group];
				++Out.UnpinnedPieces;
				Out.UnpinnedParticles += Pair.Value.Num();
				if (Preview && Group == Settings.Num() - 1)
				{
					for (int32 Particle : Pair.Value)
						for (int32 Vertex : Members[Particle]) Preview->Unpinned[Vertex] = true;
				}
			}
		}
		if (Preview)
		{
			Preview->Pieces = GroupPieces.Last();
			Preview->UnpinnedPieces = GroupUnpinned.Last();
		}
		for (int32 G = 0; G < Settings.Num() && !bPreview; ++G)
		{
			if (GroupUnpinned[G])
			{
				UE_LOG(LogChiffonCook, Warning, TEXT("Group %d (%s): %d of %d pieces have no pinned vertex (mask 0). They hang only from Max Swing Distance; pin them with a Distance From Piece Root layer."),
					G, *GetNameSafe(Settings[G]), GroupUnpinned[G], GroupPieces[G]);
			}
			else
			{
				UE_LOG(LogChiffonCook, Display, TEXT("Group %d: all %d pieces have a pinned vertex"), G, GroupPieces[G]);
			}
		}
	}
	if (bPreview)
	{
		// The preview only needs selection and masks; skip tethers, coloring and validation.
		return true;
	}
	BuildRenderGeometry(Mesh, Out);
	// Contact clearance tapers over the surface near exact pins, independently of soft tether anchors.
	{
		std::priority_queue<FQueueEntry,std::vector<FQueueEntry>,std::greater<FQueueEntry>> Front;
		for (int32 P=0; P<Out.Particles.Num(); ++P) if (Out.Particles[P].Mask==0)
		{ Out.Particles[P].PinDistance=0; Front.emplace(0.f,P); }
		while (!Front.empty())
		{
			const auto [Distance,I]=Front.top(); Front.pop();
			if (Distance>Out.Particles[I].PinDistance) continue;
			for (const auto& Neighbor:Neighbors[I]) if (Distance+Neighbor.Value<Out.Particles[Neighbor.Key].PinDistance)
			{
				Out.Particles[Neighbor.Key].PinDistance=Distance+Neighbor.Value;
				Front.emplace(Distance+Neighbor.Value,Neighbor.Key);
			}
		}
	}
	// Tethers (long range attachments): every particle may not get farther from its nearest anchor than
	// the reference-pose surface distance. Anchors are the most pinned particles of each connected island
	// (separate pieces such as frills get their own anchors).
	{
		TMap<int32, float> MinMask;
		for (int32 P = 0; P < Out.Particles.Num(); ++P)
		{
			float& Min = MinMask.FindOrAdd(PieceOf[P], TNumericLimits<float>::Max());
			Min = FMath::Min(Min, Out.Particles[P].Mask);
		}
		TArray<float> Surface;
		Surface.Init(TNumericLimits<float>::Max(), Out.Particles.Num());
		TArray<int32> Source;
		Source.Init(INDEX_NONE, Out.Particles.Num());
		std::priority_queue<FQueueEntry, std::vector<FQueueEntry>, std::greater<FQueueEntry>> Front;
		TArray<int32> Anchors;
		Anchors.Init(0, Settings.Num());
		for (int32 P = 0; P < Out.Particles.Num(); ++P)
		{
			const FChiffonParticle& Particle = Out.Particles[P];
			const float IslandMin = MinMask[PieceOf[P]];
			const float Threshold = FMath::Max(Settings[Particle.Group]->TetherAnchorMask, IslandMin + 0.02f);
			// An island that is free everywhere has nothing to hang from; volumetric tissue solves elasticity instead of cloth tethers.
			if (Settings[Particle.Group]->Mode != EChiffonCardMode::SoftBody && IslandMin < 1.0f && Particle.Mask <= Threshold)
			{
				Surface[P] = 0.0f;
				Source[P] = P;
				Front.emplace(0.0f, P);
				++Anchors[Particle.Group];
			}
		}
		while (!Front.empty())
		{
			const auto [Distance, I] = Front.top();
			Front.pop();
			if (Distance > Surface[I]) continue;
			for (const auto& Neighbor : Neighbors[I])
			{
				if (Distance + Neighbor.Value < Surface[Neighbor.Key])
				{
					Surface[Neighbor.Key] = Distance + Neighbor.Value;
					Source[Neighbor.Key] = Source[I];
					Front.emplace(Surface[Neighbor.Key], Neighbor.Key);
				}
			}
		}
		int32 Tethers = 0;
		for (int32 P = 0; P < Out.Particles.Num(); ++P)
		{
			if (Source[P] != INDEX_NONE && Source[P] != P)
			{
				Out.Particles[P].TetherAnchor = Source[P];
				Out.Particles[P].TetherLength = Surface[P];
				++Tethers;
			}
		}
		for (int32 G = 0; G < Settings.Num(); ++G)
		{
			UE_LOG(LogChiffonCook, Display, TEXT("Tethers group=%d anchors=%d"), G, Anchors[G]);
		}
		UE_LOG(LogChiffonCook, Display, TEXT("Tethers total=%d"), Tethers);
	}
	ColorConstraints(Out.Distances, Out.Particles.Num(), Out.DistanceColorOffsets, [](const auto& C) { return TArray<int32, TInlineAllocator<4>>{C.A, C.B}; });
	ColorConstraints(Out.Bends, Out.Particles.Num(), Out.BendColorOffsets, [](const auto& C) { return TArray<int32, TInlineAllocator<4>>{C.A, C.B, C.C, C.D}; });
	// Independent seam invariant: each positional component/group must map to one particle.
	for (int32 I = 0; I < N; ++I) if (Groups[I] != INDEX_NONE)
		if (Out.RenderToParticle[I] != ParticleMap[(uint64(uint32(Groups[I])) << 32) | uint32(WeldRoots[I])])
		{ Error = TEXT("Weld mapping invariant failed"); return false; }
	// Remesh starts from the collapsed mesh and replaces the pieces it can rebuild, so it needs the mesh before the collapse.
	const bool bRemesh = Settings.ContainsByPredicate([](const UChiffonSetting* S) { return S && S->RemeshesMesh(); });
	const FChiffonCookedData Unreduced = bRemesh ? Out : FChiffonCookedData();
	if (!BuildChiffonProxy(Out, Settings, Error)) return false;
	if (bRemesh && !BuildChiffonRemesh(Out, Unreduced, Settings, Error)) return false;
	ColorConstraints(Out.Distances, Out.Particles.Num(), Out.DistanceColorOffsets, [](const auto& C) { return TArray<int32, TInlineAllocator<4>>{C.A, C.B}; });
	ColorConstraints(Out.Bends, Out.Particles.Num(), Out.BendColorOffsets, [](const auto& C) { return TArray<int32, TInlineAllocator<4>>{C.A, C.B, C.C, C.D}; });
	if (!BuildChiffonSoftBody(Mesh, Settings, Out, Error)) return false;

	// Use the final particle masks after reduction and remeshing. A single free corner
	// absorbs the entire hinge correction. Keep the original response inside the fade.
	for (FChiffonBendConstraint& Bend : Out.Bends)
	{
		int32 Pinned = 0;
		bool bHasFreeCorner = false;
		for (int32 Index : {Bend.A, Bend.B, Bend.C, Bend.D})
		{
			const float Mask = Out.Particles[Index].Mask;
			Pinned += Mask == 0.f;
			bHasFreeCorner |= Mask == 1.f;
		}
		Bend.LocalBendScale = Pinned == 3 && bHasFreeCorner ? 0.25f : 1.f;
	}
	if (!Validate(Out, Error)) return false;
	UE_LOG(LogChiffonCook, Display, TEXT("M2 cook: render=%d particles=%d triangles=%d distances=%d bends=%d distanceColors=%d bendColors=%d degenerate=%d weldMisses=0"),
		N, Out.Particles.Num(), Out.Triangles.Num(), Out.Distances.Num(), Out.Bends.Num(), Out.DistanceColorOffsets.Num() - 1, Out.BendColorOffsets.Num() - 1, Out.DegenerateTriangles);
	for (int32 G = 0; G < Settings.Num(); ++G)
	{
		float Min = Out.GroupParticleCounts[G] ? 1 : 0, Max = 0; for (const auto& P : Out.Particles) if (P.Group == G) { Min = FMath::Min(Min, P.Mask); Max = FMath::Max(Max, P.Mask); }
		UE_LOG(LogChiffonCook, Display, TEXT("M2 group=%d vertices=%d particles=%d mask=[%.6f,%.6f]"), G, Out.GroupVertexCounts[G], Out.GroupParticleCounts[G], Min, Max);
	}
	return true;
}

bool FChiffonCooker::Validate(const FChiffonCookedData& Data, FString& Error)
{
	Error.Reset();
	if (!Data.ValidateSoftBody()) { Error = TEXT("Invalid soft body tetrahedra or attachments"); return false; }
	if (!Data.ValidateFollowers()) { Error = TEXT("Invalid follower surface binding"); return false; }
	for (int32 P : Data.RenderToParticle) if (P != INDEX_NONE && !Data.Particles.IsValidIndex(P)) { Error = TEXT("Invalid weld map"); return false; }
	if (!Data.RenderBindingParticles.IsEmpty())
	{
		if (Data.RenderBindingParticles.Num()!=Data.RenderToParticle.Num() || Data.RenderBindingWeights.Num()!=Data.RenderToParticle.Num() || Data.RenderNormalGroups.Num()!=Data.RenderToParticle.Num())
		{ Error=TEXT("Invalid proxy binding size"); return false; }
		for (int32 V=0; V<Data.RenderToParticle.Num(); ++V) if (Data.RenderToParticle[V]>=0)
		{
			const auto& B=Data.RenderBindingParticles[V]; const auto& W=Data.RenderBindingWeights[V];
			if (Data.RenderNormalGroups[V]<0 || Data.RenderNormalGroups[V]>=Data.OriginalParticleCount || W.ContainsNaN() || W.W<0 || W.W>1 || !FMath::IsNearlyEqual(W.X+W.Y+W.Z,1.f,1.e-4f))
			{ Error=TEXT("Invalid proxy binding weights"); return false; }
			for (int32 K=0; K<3; ++K) if (!Data.Particles.IsValidIndex(B[K]) || W[K]<0 || Data.Particles[B[K]].Group!=Data.Particles[Data.RenderToParticle[V]].Group)
			{ Error=TEXT("Invalid proxy binding particle/group"); return false; }
		}
	}
	for (const auto& P : Data.Particles) if (P.Position.ContainsNaN() || !FMath::IsFinite(P.PinDistance) || P.PinDistance<0 || !FMath::IsFinite(P.Mask) || P.Mask < 0 || P.Mask > 1 || !Data.GroupParticleCounts.IsValidIndex(P.Group))
	{ Error = TEXT("Invalid particle/mask/group"); return false; }
	for (const auto& P : Data.Particles)
	{
		if (P.TetherAnchor != INDEX_NONE && (!Data.Particles.IsValidIndex(P.TetherAnchor) || Data.Particles[P.TetherAnchor].Group != P.Group
			|| !FMath::IsFinite(P.TetherLength) || P.TetherLength < 0))
		{
			Error = TEXT("Invalid tether"); return false;
		}
	}
	TArray<int32> VertexCounts, ParticleCounts;
	VertexCounts.Init(0, Data.GroupParticleCounts.Num()); ParticleCounts.Init(0, Data.GroupParticleCounts.Num());
	for (int32 P : Data.RenderToParticle) if (P != INDEX_NONE) ++VertexCounts[Data.Particles[P].Group];
	for (int32 I = 0; I < Data.Particles.Num(); ++I)
	{
		const auto& P = Data.Particles[I]; ++ParticleCounts[P.Group];
		if (!Data.RenderToParticle.IsValidIndex(P.RenderVertex) || Data.RenderToParticle[P.RenderVertex] != I)
		{ Error = TEXT("Particle representative does not map back to particle"); return false; }
	}
	if (VertexCounts != Data.GroupVertexCounts || ParticleCounts != Data.GroupParticleCounts)
	{ Error = TEXT("Group counts disagree with particle/weld map"); return false; }
	for (const FIntVector& T : Data.Triangles)
	{
		if (!Data.Particles.IsValidIndex(T.X) || !Data.Particles.IsValidIndex(T.Y) || !Data.Particles.IsValidIndex(T.Z) ||
			T.X == T.Y || T.Y == T.Z || T.Z == T.X || Data.Particles[T.X].Group != Data.Particles[T.Y].Group || Data.Particles[T.X].Group != Data.Particles[T.Z].Group)
		{ Error = TEXT("Invalid cooked triangle"); return false; }
	}
	auto CheckColors = [&](const auto& Constraints, const TArray<int32>& Offsets, auto Indices)
	{
		if (Offsets.IsEmpty() || Offsets[0] != 0 || Offsets.Last() != Constraints.Num()) return false;
		for (int32 C = 0; C + 1 < Offsets.Num(); ++C)
		{
			TSet<int32> Used;
			if (Offsets[C] > Offsets[C + 1]) return false;
			for (int32 I = Offsets[C]; I < Offsets[C + 1]; ++I)
			{
				if (!Constraints.IsValidIndex(I) || Constraints[I].Color != C) return false;
				int32 Group = INDEX_NONE;
				for (int32 P : Indices(Constraints[I]))
				{
					if (!Data.Particles.IsValidIndex(P) || Used.Contains(P)) return false;
					if (Group != INDEX_NONE && Group != Data.Particles[P].Group) return false;
					Group = Data.Particles[P].Group; Used.Add(P);
				}
			}
		}
		return true;
	};
	if (!CheckColors(Data.Distances, Data.DistanceColorOffsets, [](const auto& C) { return TArray<int32, TInlineAllocator<4>>{C.A, C.B}; }) ||
		!CheckColors(Data.Bends, Data.BendColorOffsets, [](const auto& C) { return TArray<int32, TInlineAllocator<4>>{C.A, C.B, C.C, C.D}; }))
	{ Error = TEXT("Constraint coloring/index validation failed"); return false; }
	for (const auto& C : Data.Distances) if (!FMath::IsFinite(C.RestLength) || C.RestLength <= 0) { Error = TEXT("Invalid rest length"); return false; }
	for (const auto& C : Data.Bends)
	{
		if (!FMath::IsFinite(C.RestAngle)) { Error = TEXT("Invalid rest angle"); return false; }
		if (!FMath::IsFinite(C.LocalBendScale) || C.LocalBendScale < 0.f || C.LocalBendScale > 1.f)
		{ Error = TEXT("Invalid local bend scale"); return false; }
	}
	return true;
}

bool FChiffonCooker::ResolvePaint(const FChiffonCookMesh& Mesh, const FChiffonMaskLayer& Layer, TArray<float>& Out, int32& OutUnmatched, float MaxDistance)
{
	OutUnmatched = 0;
	const int32 N = Mesh.Vertices.Num(), Count = Layer.PaintValues.Num();
	if (Count == 0 || Layer.PaintPositions.Num() != Count) return false;
	bool bSame = Count == N;
	for (int32 I = 0; bSame && I < N; ++I) bSame = Layer.PaintPositions[I] == Mesh.Vertices[I].Position;
	if (bSame) { Out = Layer.PaintValues; return true; }
	// The mesh changed since it was painted: take the value of the nearest painted vertex.
	const float Cell = FMath::Max(MaxDistance, 0.01f);
	auto CellOf = [Cell](const FVector3f& P) { return FIntVector(FMath::FloorToInt(P.X / Cell), FMath::FloorToInt(P.Y / Cell), FMath::FloorToInt(P.Z / Cell)); };
	TMap<FIntVector, TArray<int32>> Cells;
	for (int32 I = 0; I < Count; ++I) Cells.FindOrAdd(CellOf(Layer.PaintPositions[I])).Add(I);
	Out.Init(1.0f, N);
	std::atomic<int32> Unmatched = 0;
	ParallelFor(N, [&](int32 I)
	{
		const FVector3f P = Mesh.Vertices[I].Position; const FIntVector Center = CellOf(P);
		float Best = MaxDistance * MaxDistance; int32 Nearest = INDEX_NONE;
		for (int32 X = -1; X <= 1; ++X) for (int32 Y = -1; Y <= 1; ++Y) for (int32 Z = -1; Z <= 1; ++Z)
			if (const TArray<int32>* Found = Cells.Find(Center + FIntVector(X, Y, Z)))
				for (int32 J : *Found)
				{
					const float Distance = FVector3f::DistSquared(P, Layer.PaintPositions[J]);
					if (Distance <= Best) { Best = Distance; Nearest = J; }
				}
		if (Nearest != INDEX_NONE) Out[I] = Layer.PaintValues[Nearest];
		else if (Mesh.Vertices[I].bEnabled) ++Unmatched;
	});
	OutUnmatched = Unmatched;
	return true;
}

void FChiffonCooker::ImportPaintFromColors(const FChiffonCookMesh& Mesh, EChiffonColorChannel Channel, FChiffonMaskLayer& Layer)
{
	const int32 N = Mesh.Vertices.Num();
	Layer.Channel = Channel;
	Layer.PaintValues.SetNum(N); Layer.PaintPositions.SetNum(N);
	for (int32 I = 0; I < N; ++I)
	{
		Layer.PaintValues[I] = Mesh.bHasColors ? ColorValue(Mesh.Vertices[I].Color, Channel) : 1.0f;
		Layer.PaintPositions[I] = Mesh.Vertices[I].Position;
	}
}

bool FChiffonCooker::ReadBody(const UChiffonCookCache& Cache, FChiffonCookMesh& Body, bool& bHasBody, FString& Error)
{
	bHasBody = false;
	if (!Cache.BodyMesh)
	{
		return true;
	}
	if (!ReadMesh(Cache.BodyMesh, Cache.BodyLOD, Body, Error))
	{
		return false;
	}
	for (FChiffonCookVertex& Vertex : Body.Vertices)
	{
		Vertex.Position = FVector3f(Cache.BodyToCloth.TransformPosition(FVector(Vertex.Position)));
	}
	bHasBody = true;
	return true;
}

bool FChiffonCooker::ComputePreview(const FChiffonCookMesh& Mesh, const FChiffonCookMesh* Body, UChiffonSetting* Setting,
	float WeldTolerance, FChiffonMaskPreview& Out, FString& Error, int32 SoloLayer, TConstArrayView<TObjectPtr<UChiffonSetting>> OrderedSettings)
{
	TArray<int32> Roots;
	if (!Setting || !BuildWeldMap(Mesh, WeldTolerance, Roots, Error))
	{
		Out = {};
		return false;
	}
	return ComputePreviewWithRoots(Mesh, Body, Setting, Roots, Out, Error, SoloLayer, OrderedSettings);
}

bool FChiffonCooker::ComputePreviewWithRoots(const FChiffonCookMesh& Mesh, const FChiffonCookMesh* Body, UChiffonSetting* Setting,
	TConstArrayView<int32> Roots, FChiffonMaskPreview& Out, FString& Error, int32 SoloLayer,
	TConstArrayView<TObjectPtr<UChiffonSetting>> OrderedSettings)
{
	Out = {};
	FChiffonCookedData Data;
	if (!Setting) return false;
	TArray<UChiffonSetting*> Settings;
	if (Setting->IsFollower())
	{
		for (UChiffonSetting* Card : OrderedSettings) Settings.Add(Card);
		if (Settings.IsEmpty()) Settings.Add(Setting);
		Out.FollowCard = Setting;
		if (!CookWithRoots(Mesh, Body, Settings, Roots, Data, Error, true, &Out, true)) return false;
		const int32 Count = Mesh.Vertices.Num();
		Out.Selected.Init(false, Count);
		Out.Final.Init(1.f, Count);
		Out.Preset.Init(1.f, Count);
		Out.SkinWeight.Init(-1.f, Count);
		Out.Unpinned.Init(false, Count);
		for (const auto& Binding : Out.FollowBindings)
		{
			Out.Selected[Binding.Vertices.X] = true;
			Out.Unpinned[Binding.Vertices.X] = Binding.Vertices.Y == INDEX_NONE;
		}
		return true;
	}
	for (UChiffonSetting* Earlier : OrderedSettings)
	{
		if (Earlier == Setting) break;
		if (Earlier && Earlier->bEnabled) Settings.Add(Earlier);
	}
	const int32 PreviewGroup = Settings.Add(Setting);
	if (!CookWithRoots(Mesh, Body, Settings, Roots, Data, Error, true, &Out, true))
	{
		return false;
	}
	const int32 NumVertices = Mesh.Vertices.Num();
	if (Setting->MaskLayers.IsValidIndex(SoloLayer))
	{
		// The layer alone: start at 1 and replace with the layer's value, on a copy of the setting.
		UChiffonSetting* Alone = DuplicateObject<UChiffonSetting>(Setting, GetTransientPackage());
		FChiffonMaskLayer Layer = Setting->MaskLayers[SoloLayer];
		Layer.bEnabled = true; Layer.Strength = 1.0f; Layer.Blend = EChiffonMaskBlend::Override;
		// Most Pinned needs the other layers; they stay, switched to have no effect on the result after it.
		Alone->MaskLayers.RemoveAll([](const FChiffonMaskLayer& Other) { return Other.Source == EChiffonMaskSource::VertexColor; });
		if (Layer.Source != EChiffonMaskSource::PieceRoot || Layer.PieceRoot != EChiffonPieceRoot::MostPinned) Alone->MaskLayers.Reset();
		else Alone->MaskLayers.RemoveAll([](const FChiffonMaskLayer& Other) { return Other.Source == EChiffonMaskSource::PieceRoot; });
		Alone->MaskLayers.Add(Layer);
		Alone->InitialMask = Alone->MaskLayers.Num() > 1 ? Setting->InitialMask : 1.0f;
		FChiffonCookedData SoloData; FString SoloError;
		Settings[PreviewGroup] = Alone;
		if (CookWithRoots(Mesh, Body, Settings, Roots, SoloData, SoloError, true, nullptr, true) && SoloData.RenderToParticle.Num() == NumVertices)
		{
			Out.Solo.Init(1.0f, NumVertices);
			for (int32 Vertex = 0; Vertex < NumVertices; ++Vertex)
			{
				const int32 Particle = SoloData.RenderToParticle[Vertex];
				if (Particle != INDEX_NONE && SoloData.Particles[Particle].Group == PreviewGroup) Out.Solo[Vertex] = SoloData.Particles[Particle].Mask;
			}
		}
	}
	Out.Selected.Init(false, NumVertices);
	Out.Final.Init(1.0f, NumVertices);
	Out.Preset.Init(1.0f, NumVertices);
	Out.SkinWeight.Init(-1.0f, NumVertices);
	for (int32 Vertex = 0; Vertex < NumVertices; ++Vertex)
	{
		const int32 Particle = Data.RenderToParticle[Vertex];
		if (Particle != INDEX_NONE && Data.Particles[Particle].Group == PreviewGroup)
		{
			Out.Selected[Vertex] = true;
			Out.Final[Vertex] = Data.Particles[Particle].Mask;
			Out.Preset[Vertex] = Data.Particles[Particle].PresetMask;
		}
	}
	const TArray<FName>* Bones = nullptr;
	for (const FChiffonMaskLayer& Layer : Setting->MaskLayers)
	{
		if (Layer.Source == EChiffonMaskSource::SkinWeight && !Layer.BoneNames.IsEmpty())
		{
			Bones = &Layer.BoneNames;
			break;
		}
	}
	if (!Bones && !Setting->SelectionBones.IsEmpty())
	{
		Bones = &Setting->SelectionBones;
	}
	if (Bones)
	{
		for (FName Bone : *Bones)
		{
			Out.SkinWeightBones += (Out.SkinWeightBones.IsEmpty() ? TEXT("") : TEXT(", ")) + Bone.ToString();
		}
		for (int32 Vertex = 0; Vertex < NumVertices; ++Vertex)
		{
			float Sum = 0.0f;
			for (const TPair<int32, float>& Weight : Mesh.Vertices[Vertex].Weights)
			{
				if (Mesh.BoneNames.IsValidIndex(Weight.Key) && Bones->Contains(Mesh.BoneNames[Weight.Key]))
				{
					Sum += Weight.Value;
				}
			}
			Out.SkinWeight[Vertex] = Sum;
		}
	}
	return true;
}
