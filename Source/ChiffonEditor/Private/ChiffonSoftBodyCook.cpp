#include "ChiffonSoftBodyCook.h"

namespace
{
FVector3f RestNode(const FChiffonCookedData& Data, int32 Node)
{
	const int32 Count = Data.Particles.Num();
	const int32 P = Node % Count;
	return Data.Particles[P].Position + FVector3f(Data.SoftBacking[P]) * (0.5f * (Node / Count));
}
using FPrism = TStaticArray<TStaticArray<int32,4>,6>;

FPrism SplitPrism(FIntVector Face, int32 Count)
{
	if (Face.X > Face.Y) Swap(Face.X,Face.Y);
	if (Face.Y > Face.Z) Swap(Face.Y,Face.Z);
	if (Face.X > Face.Y) Swap(Face.X,Face.Y);
	FPrism Result;
	for (int32 Layer=0; Layer<2; ++Layer)
	{
		const int32 A=Face.X+Layer*Count, B=Face.Y+Layer*Count, C=Face.Z+Layer*Count;
		Result[3*Layer]   = {A,B,C,C+Count};
		Result[3*Layer+1] = {A,B,C+Count,B+Count};
		Result[3*Layer+2] = {A,A+Count,B+Count,C+Count};
	}
	return Result;
}

// Concave skin can fold an inward extrusion across itself at full depth. Shorten
// shared columns only where a prism changes orientation, then recheck their neighbors.
bool FitBacking(const TArray<UChiffonSetting*>& Cards, FChiffonCookedData& Data, FString& Error, int32& FailedGroup)
{
	const int32 Count = Data.Particles.Num();
	for (int32 Iteration=0; Iteration<=12; ++Iteration)
	{
		TSet<int32> Shorten;
		for (const FIntVector& Face : Data.Triangles)
		{
			const auto& Card = *Cards[Data.Particles[Face.X].Group];
			if (Card.Mode != EChiffonCardMode::SoftBody) continue;
			float Orientation=0;
			for (const auto& Nodes : SplitPrism(Face,Count))
			{
				const FVector3f A=RestNode(Data,Nodes[0]);
				const float Det=(RestNode(Data,Nodes[1])-A) | ((RestNode(Data,Nodes[2])-A) ^ (RestNode(Data,Nodes[3])-A));
				if (Orientation == 0) Orientation=FMath::Sign(Det);
				if (FMath::IsFinite(Det) && Det*Orientation > 1.e-8f) continue;
				if (Iteration == 12)
				{
					FailedGroup = Data.Particles[Face.X].Group;
					Data.SoftErrorVertices = FIntVector(Data.Particles[Face.X].RenderVertex, Data.Particles[Face.Y].RenderVertex, Data.Particles[Face.Z].RenderVertex);
					Error=FString::Printf(TEXT("Cannot construct a positive-volume layer for %s at render vertices %d/%d/%d (determinant %.8g). Adjust Backing Direction towards the underlying bone or increase proxy resolution."),*Card.SwingName,Data.Particles[Face.X].RenderVertex,Data.Particles[Face.Y].RenderVertex,Data.Particles[Face.Z].RenderVertex,Det);
					return false;
				}
				Shorten.Add(Face.X); Shorten.Add(Face.Y); Shorten.Add(Face.Z);
				break;
			}
		}
		if (Shorten.IsEmpty()) return true;
		for (int32 P : Shorten)
		{
			auto& V = Data.SoftBacking[P];
			V.X *= .5f; V.Y *= .5f; V.Z *= .5f;
		}
	}
	return false;
}
}

bool BuildChiffonSoftBody(const FChiffonCookMesh& Mesh, const TArray<UChiffonSetting*>& Settings,
	FChiffonCookedData& Data, FString& Error)
{
	if (!Settings.ContainsByPredicate([](const UChiffonSetting* S)
		{ return S && S->IsSimulated() && S->Mode == EChiffonCardMode::SoftBody; })) return true;

	const int32 Count = Data.Particles.Num();
	if (Count == 0) return true;
	auto ClampOutwardHalfSpace = [](FVector3f OutDir, const TArray<FVector3f>& IncidentNormals)
	{
		for (int32 Iteration = 0; Iteration < 32; ++Iteration)
		{
			bool bAdjusted = false;
			for (const FVector3f& FaceNormal : IncidentNormals)
			{
				const float Correction = 0.1f - (OutDir | FaceNormal);
				if (Correction <= UE_KINDA_SMALL_NUMBER) continue;
				OutDir += Correction * FaceNormal;
				bAdjusted = true;
			}
			if (!bAdjusted) break;
		}
		return OutDir.GetSafeNormal();
	};
	TArray<int32> PieceParent;
	PieceParent.SetNumUninitialized(Count);
	for (int32 P = 0; P < Count; ++P) PieceParent[P] = P;
	auto FindPiece = [&](int32 P)
	{
		int32 Root = P;
		while (PieceParent[Root] != Root) Root = PieceParent[Root];
		while (PieceParent[P] != Root) { const int32 Next = PieceParent[P]; PieceParent[P] = Root; P = Next; }
		return Root;
	};
	auto JoinPiece = [&](int32 A, int32 B)
	{
		A = FindPiece(A);
		B = FindPiece(B);
		if (A != B) PieceParent[B] = A;
	};
	auto EdgeKey = [](int32 A, int32 B)
	{
		if (A > B) Swap(A, B);
		return (uint64(uint32(A)) << 32) | uint32(B);
	};
	TMap<uint64, int32> EdgeCounts;
	TArray<TPair<int32, FVector3f>> SoftFaceNormals;
	TArray<TArray<FVector3f>> FaceNormals;
	FaceNormals.SetNum(Count);
	TArray<FVector3f> Normals;
	Normals.Init(FVector3f::ZeroVector, Count);
	for (const FIntVector& T : Data.Triangles)
	{
		if (Settings[Data.Particles[T.X].Group]->Mode != EChiffonCardMode::SoftBody) continue;
		JoinPiece(T.X, T.Y);
		JoinPiece(T.Y, T.Z);
		++EdgeCounts.FindOrAdd(EdgeKey(T.X, T.Y));
		++EdgeCounts.FindOrAdd(EdgeKey(T.Y, T.Z));
		++EdgeCounts.FindOrAdd(EdgeKey(T.Z, T.X));
		FVector3f Normal = (Data.Particles[T.Y].Position - Data.Particles[T.X].Position)
			^ (Data.Particles[T.Z].Position - Data.Particles[T.X].Position);
		FVector3f Authored = FVector3f::ZeroVector;
		for (int32 K = 0; K < 3; ++K) Authored += Mesh.Vertices[Data.Particles[T[K]].RenderVertex].Normal;
		if ((Normal | Authored) < 0) Normal *= -1;
		SoftFaceNormals.Emplace(T.X, Normal);
		for (int32 K = 0; K < 3; ++K)
		{
			Normals[T[K]] += Normal;
			FaceNormals[T[K]].Add(Normal.GetSafeNormal());
		}
	}
	TArray<bool> IsBoundary;
	IsBoundary.Init(false, Count);
	for (const auto& Edge : EdgeCounts)
	{
		if (Edge.Value != 1) continue;
		IsBoundary[int32(Edge.Key >> 32)] = true;
		IsBoundary[int32(uint32(Edge.Key))] = true;
	}
	for (int32 P = 0; P < Count; ++P)
	{
		if (Settings[Data.Particles[P].Group]->Mode == EChiffonCardMode::SoftBody && Data.Particles[P].Mask <= 0.05f)
			IsBoundary[P] = true;
	}
	struct FSoftPiecePlane
	{
		FVector3f AreaNormal = FVector3f::ZeroVector;
		float DoubleArea = 0.f;
		FVector3f InwardDir = FVector3f::ZeroVector;
		float BaseProj = -FLT_MAX;
		float FallbackProj = -FLT_MAX;
		bool bValidPlane = false;
	};
	TMap<int32, FSoftPiecePlane> PiecePlanes;
	for (const auto& Face : SoftFaceNormals)
	{
		FSoftPiecePlane& Plane = PiecePlanes.FindOrAdd(FindPiece(Face.Key));
		Plane.AreaNormal += Face.Value;
		Plane.DoubleArea += Face.Value.Size();
	}
	for (auto& Pair : PiecePlanes)
	{
		const UChiffonSetting& Card = *Settings[Data.Particles[Pair.Key].Group];
		FSoftPiecePlane& Plane = Pair.Value;
		if (!Card.SoftBackingDirection.IsNearlyZero())
		{
			Plane.InwardDir = FVector3f(Card.SoftBackingDirection.GetSafeNormal());
			Plane.bValidPlane = !Plane.InwardDir.IsNearlyZero();
		}
		else if (Plane.DoubleArea > 1.e-6f && (Plane.AreaNormal.Size() / Plane.DoubleArea) >= 0.3f)
		{
			Plane.InwardDir = -Plane.AreaNormal.GetSafeNormal();
			Plane.bValidPlane = !Plane.InwardDir.IsNearlyZero();
		}
	}
	for (int32 P = 0; P < Count; ++P)
	{
		if (Settings[Data.Particles[P].Group]->Mode != EChiffonCardMode::SoftBody) continue;
		if (FSoftPiecePlane* Plane = PiecePlanes.Find(FindPiece(P)); Plane && Plane->bValidPlane)
		{
			const float Proj = Data.Particles[P].Position | Plane->InwardDir;
			Plane->FallbackProj = FMath::Max(Plane->FallbackProj, Proj);
			if (IsBoundary[P]) Plane->BaseProj = FMath::Max(Plane->BaseProj, Proj);
		}
	}
	for (auto& Pair : PiecePlanes)
	{
		if (Pair.Value.BaseProj == -FLT_MAX) Pair.Value.BaseProj = Pair.Value.FallbackProj;
	}

	const bool bAnyBoneAxis = Settings.ContainsByPredicate([](const UChiffonSetting* S)
		{ return S && S->IsSimulated() && S->Mode == EChiffonCardMode::SoftBody && S->SoftBackingMode == EChiffonSoftBacking::BoneAxis; });
	TArray<TArray<TPair<FVector3f, FVector3f>>> BoneSegments;
	if (bAnyBoneAxis && !Mesh.BonePositions.IsEmpty())
	{
		const int32 NumBones = Mesh.BonePositions.Num();
		TArray<TArray<int32>> BoneChildren;
		BoneChildren.SetNum(NumBones);
		for (int32 B = 0; B < NumBones; ++B)
		{
			const int32 Parent = Mesh.BoneParents.IsValidIndex(B) ? Mesh.BoneParents[B] : INDEX_NONE;
			if (Mesh.BonePositions.IsValidIndex(Parent)) BoneChildren[Parent].Add(B);
		}
		BoneSegments.SetNum(NumBones);
		for (int32 B = 0; B < NumBones; ++B)
		{
			for (int32 Child : BoneChildren[B])
			{
				if ((Mesh.BonePositions[Child] - Mesh.BonePositions[B]).SizeSquared() > 1.e-4f)
					BoneSegments[B].Emplace(Mesh.BonePositions[B], Mesh.BonePositions[Child]);
			}
			if (BoneSegments[B].IsEmpty())
			{
				const int32 Parent = Mesh.BoneParents.IsValidIndex(B) ? Mesh.BoneParents[B] : INDEX_NONE;
				if (Mesh.BonePositions.IsValidIndex(Parent) && (Mesh.BonePositions[B] - Mesh.BonePositions[Parent]).SizeSquared() > 1.e-4f)
					BoneSegments[B].Emplace(Mesh.BonePositions[Parent], Mesh.BonePositions[B]);
				else
					BoneSegments[B].Emplace(Mesh.BonePositions[B], Mesh.BonePositions[B]);
			}
		}
	}
	auto ClosestOnSegment = [](const FVector3f& Point, const FVector3f& SegA, const FVector3f& SegB)
	{
		const FVector3f AB = SegB - SegA;
		const float Denom = AB.SizeSquared();
		const float T = Denom > 1.e-10f ? FMath::Clamp(((Point - SegA) | AB) / Denom, 0.f, 1.f) : 0.f;
		return SegA + AB * T;
	};

	Data.SoftBacking.Init(FVector4f(0, 0, 0, -1), Count);
	Data.SoftInvMass.Init(0.f, Count * 2);
	for (int32 P = 0; P < Count; ++P)
	{
		const FChiffonParticle& Particle = Data.Particles[P];
		const UChiffonSetting& Card = *Settings[Particle.Group];
		if (Card.Mode != EChiffonCardMode::SoftBody) continue;
		const auto& Vertex = Mesh.Vertices[Particle.RenderVertex];
		// Keep each inward extrusion inside every incident face's half-space, including skinny proxy faces.
		const FVector3f SurfaceNormal = ClampOutwardHalfSpace(Normals[P].GetSafeNormal(UE_SMALL_NUMBER, Vertex.Normal), FaceNormals[P]);
		FVector3f OutDir = !Card.SoftBackingDirection.IsNearlyZero() ? -FVector3f(Card.SoftBackingDirection.GetSafeNormal()) : SurfaceNormal;
		if (OutDir.ContainsNaN() || OutDir.IsNearlyZero() || !FMath::IsFinite(Card.SoftBodyDepth) || Card.SoftBodyDepth <= 0)
		{
			Error = FString::Printf(TEXT("Soft body %s: invalid depth or missing surface at vertex %d"), *Card.SwingName, Particle.RenderVertex);
			return false;
		}
		int32 Bone = INDEX_NONE;
		float Weight = 0;
		for (const auto& Influence : Vertex.Weights)
		{
			if (Influence.Value > Weight) { Weight = Influence.Value; Bone = Influence.Key; }
		}
		FVector3f BackingVec = -OutDir * Card.SoftBodyDepth;
		if (Card.SoftBackingMode == EChiffonSoftBacking::RootPlane)
		{
			if (const FSoftPiecePlane* Plane = PiecePlanes.Find(FindPiece(P)); Plane && Plane->bValidPlane)
			{
				const float Protrusion = FMath::Clamp(Plane->BaseProj - (Particle.Position | Plane->InwardDir), 0.f, Card.SoftBodyDepth * 8.f);
				FVector3f PlaneOut = -Plane->InwardDir;
				if (Card.SoftBackingDirection.IsNearlyZero()) PlaneOut = ClampOutwardHalfSpace(PlaneOut, FaceNormals[P]);
				if (!PlaneOut.IsNearlyZero()) BackingVec = -PlaneOut * (Protrusion + Card.SoftBodyDepth);
			}
		}
		else if (Card.SoftBackingMode == EChiffonSoftBacking::BoneAxis && Card.SoftBackingDirection.IsNearlyZero() && !BoneSegments.IsEmpty())
		{
			TArray<int32, TInlineAllocator<8>> CandidateBones;
			for (const auto& Influence : Vertex.Weights)
			{
				if (Influence.Value > 0.05f && BoneSegments.IsValidIndex(Influence.Key)) CandidateBones.AddUnique(Influence.Key);
			}
			if (BoneSegments.IsValidIndex(Bone)) CandidateBones.AddUnique(Bone);
			for (const FName& SelectedBone : Card.SelectionBones)
			{
				const int32 Found = Mesh.BoneNames.IndexOfByKey(SelectedBone);
				if (BoneSegments.IsValidIndex(Found)) CandidateBones.AddUnique(Found);
			}
			float BestDist2 = FLT_MAX;
			FVector3f BestPt = Particle.Position;
			auto SearchBone = [&](int32 BoneIndex)
			{
				for (const auto& Seg : BoneSegments[BoneIndex])
				{
					const FVector3f CandidatePt = ClosestOnSegment(Particle.Position, Seg.Key, Seg.Value);
					const float Dist2 = (CandidatePt - Particle.Position).SizeSquared();
					if (Dist2 < BestDist2) { BestDist2 = Dist2; BestPt = CandidatePt; }
				}
			};
			if (!CandidateBones.IsEmpty())
			{
				for (int32 BoneIndex : CandidateBones) SearchBone(BoneIndex);
			}
			else
			{
				for (int32 BoneIndex = 0; BoneIndex < BoneSegments.Num(); ++BoneIndex) SearchBone(BoneIndex);
			}
			const FVector3f ToAxis = BestPt - Particle.Position;
			const float Dist = FMath::Sqrt(BestDist2);
			if (BestDist2 < FLT_MAX && Dist > 1.e-3f && (ToAxis | (-SurfaceNormal)) > 0.f)
			{
				const FVector3f RadialOut = ClampOutwardHalfSpace(-ToAxis / Dist, FaceNormals[P]);
				const float Depth = FMath::Clamp(FMath::Max(Card.SoftBodyDepth, 0.8f * Dist), 0.1f * Dist, 0.85f * Dist);
				if (!RadialOut.IsNearlyZero()) BackingVec = -RadialOut * Depth;
			}
		}
		Data.SoftBacking[P] = FVector4f(BackingVec, float(Bone));
	}

	// At folds a shared normal may point to opposite sides of adjacent faces at any depth.
	// Contract the affected region uniformly towards its interior. Corresponding
	// triangles then remain parallel and each prism can retain its orientation.
	TArray<FVector4f> Candidate = Data.SoftBacking;
	TSet<int32> Contracted;
	int32 FailedGroup = INDEX_NONE;
	while (!FitBacking(Settings, Data, Error, FailedGroup))
	{
		if (!Settings.IsValidIndex(FailedGroup) || Contracted.Contains(FailedGroup) ||
			!Settings[FailedGroup]->SoftBackingDirection.IsNearlyZero()) return false;
		Contracted.Add(FailedGroup);
		FVector Center = FVector::ZeroVector, Inward = FVector::ZeroVector;
		int32 Members = 0;
		for (int32 P = 0; P < Count; ++P) if (Data.Particles[P].Group == FailedGroup)
		{
			Center += FVector(Data.Particles[P].Position);
			Inward += FVector(FVector3f(Candidate[P]));
			++Members;
		}
		Center = (Center + 0.25 * Inward) / Members;
		double Radius = 0;
		for (const auto& P : Data.Particles) if (P.Group == FailedGroup)
			Radius = FMath::Max(Radius, FVector::Distance(FVector(P.Position), Center));
		const double Fraction = FMath::Min(0.45, Settings[FailedGroup]->SoftBodyDepth / FMath::Max(0.001, Radius));
		for (int32 P = 0; P < Count; ++P) if (Data.Particles[P].Group == FailedGroup)
			Candidate[P] = FVector4f(FVector3f((Center - FVector(Data.Particles[P].Position)) * Fraction), Candidate[P].W);
		Data.SoftBacking = Candidate;
		Error.Reset();
	}
	Data.SoftErrorVertices = FIntVector(INDEX_NONE);
	TArray<TArray<FChiffonTet>> Colors;
	TArray<TArray<int32>> NodeColors;
	NodeColors.SetNum(2 * Count);
	for (const FIntVector& T : Data.Triangles)
	{
		const auto& Card = *Settings[Data.Particles[T.X].Group];
		if (Card.Mode != EChiffonCardMode::SoftBody) continue;
		// Adjacent prism diagonals depend only on the shared particle IDs.
		for (const auto& Nodes : SplitPrism(T, Count))
		{
			const FVector3f Origin = RestNode(Data, Nodes[0]);
			const FVector3f E1 = RestNode(Data, Nodes[1]) - Origin;
			const FVector3f E2 = RestNode(Data, Nodes[2]) - Origin;
			const FVector3f E3 = RestNode(Data, Nodes[3]) - Origin;
			const float Det = E1 | (E2 ^ E3);
			const float Volume = FMath::Abs(Det) / 6.f;
			FChiffonTet Tet;
			Tet.Nodes = FUintVector4(Nodes[0], Nodes[1], Nodes[2], Nodes[3]);
			Tet.Row0 = FVector4f((E2 ^ E3) / Det, Volume);
			Tet.Row1 = FVector4f((E3 ^ E1) / Det, 0);
			Tet.Row2 = FVector4f((E1 ^ E2) / Det, 0);
			int32 Color = 0;
			for (;; ++Color)
			{
				bool bConflict = false;
				for (int32 Node : Nodes) bConflict |= Node < 2 * Count && NodeColors[Node].Contains(Color);
				if (!bConflict) break;
			}
			if (Color == Colors.Num()) Colors.AddDefaulted();
			Colors[Color].Add(Tet);
			for (int32 Node : Nodes) if (Node < 2 * Count)
			{
				NodeColors[Node].Add(Color);
				Data.SoftInvMass[Node] += Volume * 0.25f;
			}
		}
	}
	if (Colors.IsEmpty())
	{
		Data.SoftBacking.Reset();
		Data.SoftInvMass.Reset();
		return !Data.Particles.ContainsByPredicate([&](const FChiffonParticle& P)
		{
			if (Settings[P.Group]->Mode != EChiffonCardMode::SoftBody) return false;
			Error = TEXT("The soft body selection must contain at least one complete triangle.");
			return true;
		});
	}
	for (int32 P = 0; P < Count; ++P)
	{
		if (Settings[Data.Particles[P].Group]->Mode == EChiffonCardMode::SoftBody && Data.SoftInvMass[P] == 0)
		{
			Data.SoftErrorVertices = FIntVector(Data.Particles[P].RenderVertex);
			Error = FString::Printf(TEXT("Soft body vertex %d has no incident volume."), Data.Particles[P].RenderVertex);
			return false;
		}
	}
	for (float& Mass : Data.SoftInvMass) if (Mass > 0) Mass = 1.f / Mass;
	for (const auto& Color : Colors)
	{
		Data.SoftColorOffsets.Add(Data.SoftTets.Num());
		Data.SoftTets.Append(Color);
	}
	Data.SoftColorOffsets.Add(Data.SoftTets.Num());
	return true;
}
