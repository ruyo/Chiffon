#include "ChiffonCooker.h"

namespace
{
struct FUnionFind
{
	TArray<int32> Parent;
	explicit FUnionFind(int32 Num) { for (int32 I = 0; I < Num; ++I) Parent.Add(I); }
	int32 Find(int32 I) { while (Parent[I] != I) { Parent[I] = Parent[Parent[I]]; I = Parent[I]; } return I; }
	void Join(int32 A, int32 B) { A = Find(A); B = Find(B); Parent[FMath::Max(A, B)] = FMath::Min(A, B); }
};

uint64 EdgeKey(int32 A, int32 B)
{
	return (uint64(uint32(FMath::Min(A, B))) << 32) | uint32(FMath::Max(A, B));
}

// Position buckets propose seam partners only; they are never used directly as the weld map.
bool FindWeldCandidates(const FChiffonCookMesh& Mesh, float Tolerance, FUnionFind& Sets, FString& Error)
{
	if (!FMath::IsFinite(Tolerance) || Tolerance < 0) { Error = TEXT("Invalid weld tolerance"); return false; }
	if (Tolerance == 0)
	{
		TMap<FVector3f, int32> First;
		for (int32 I = 0; I < Mesh.Vertices.Num(); ++I)
		{
			FVector3f P = Mesh.Vertices[I].Position;
			// IEEE -0 compares equal to +0 but may hash differently.
			for (int32 Axis = 0; Axis < 3; ++Axis) if (P[Axis] == 0) P[Axis] = 0.0f;
			if (P.ContainsNaN()) { Error = TEXT("Non-finite vertex"); return false; }
			if (const int32* Previous = First.Find(P)) Sets.Join(I, *Previous);
			else First.Add(P, I);
		}
		return true;
	}
	TMap<FIntVector, TArray<int32>> Cells;
	for (int32 I = 0; I < Mesh.Vertices.Num(); ++I)
	{
		const FVector3f P = Mesh.Vertices[I].Position;
		const FVector3d Scaled = FVector3d(P) / double(Tolerance);
		if (P.ContainsNaN() || Scaled.GetAbsMax() > double(MAX_int32 - 2))
		{ Error = TEXT("Weld tolerance too small for coordinate range"); return false; }
		const FIntVector Cell(FMath::FloorToInt(Scaled.X), FMath::FloorToInt(Scaled.Y), FMath::FloorToInt(Scaled.Z));
		for (int32 X = -1; X <= 1; ++X) for (int32 Y = -1; Y <= 1; ++Y) for (int32 Z = -1; Z <= 1; ++Z)
		{
			if (const TArray<int32>* Neighbors = Cells.Find(Cell + FIntVector(X, Y, Z)))
				for (int32 J : *Neighbors) if ((FVector3d(P) - FVector3d(Mesh.Vertices[J].Position)).SizeSquared() <= double(Tolerance) * Tolerance) Sets.Join(I, J);
		}
		Cells.FindOrAdd(Cell).Add(I);
	}
	return true;
}

FIntVector FaceKey(FIntVector T)
{
	if (T.X > T.Y) Swap(T.X, T.Y);
	if (T.Y > T.Z) Swap(T.Y, T.Z);
	if (T.X > T.Y) Swap(T.X, T.Y);
	return T;
}

bool IsDegenerate(const FChiffonCookMesh& Mesh, const FIntVector& T)
{
	return T.X == T.Y || T.Y == T.Z || T.Z == T.X || FVector3f::CrossProduct(
		Mesh.Vertices[T.Y].Position - Mesh.Vertices[T.X].Position,
		Mesh.Vertices[T.Z].Position - Mesh.Vertices[T.X].Position).SizeSquared() <= SMALL_NUMBER;
}

// Sew only unambiguous, oppositely directed boundary edges. Position alone cannot
// distinguish a UV seam from overlapping shells, a double-sided surface or a junction.
// Both ends are joined as one transaction, checked against the topology accumulated so far.
bool Weld(const FChiffonCookMesh& Mesh, float Tolerance, FUnionFind& Sets, FString& Error)
{
	FUnionFind Positions(Mesh.Vertices.Num());
	if (!FindWeldCandidates(Mesh, Tolerance, Positions, Error)) return false;
	struct FSide { int32 A, B, Opposite; };
	struct FEdgeCount { int32 Forward = 0, Reverse = 0; };
	TMap<uint64, TArray<FSide>> Candidates;
	TMap<uint64, FEdgeCount> EdgeCounts;
	TMap<FIntVector, int32> FaceCounts;
	TArray<FIntVector> Triangles;
	TArray<TArray<int32>> Incident;
	Incident.SetNum(Mesh.Vertices.Num());
	auto AdjustTopology = [&](const FIntVector& T, int32 Delta)
	{
		const FIntVector Key = FaceKey(T);
		int32& Count = FaceCounts.FindOrAdd(Key);
		Count += Delta;
		if (Count == 0) FaceCounts.Remove(Key);
		for (int32 K = 0; K < 3; ++K)
		{
			const int32 A = T[K], B = T[(K + 1) % 3];
			const uint64 Edge = EdgeKey(A, B);
			FEdgeCount& Counts = EdgeCounts.FindOrAdd(Edge);
			(A < B ? Counts.Forward : Counts.Reverse) += Delta;
			if (Counts.Forward + Counts.Reverse == 0) EdgeCounts.Remove(Edge);
		}
	};
	for (const FIntVector& T : Mesh.Triangles)
	{
		for (int32 K = 0; K < 3; ++K)
			if (!Mesh.Vertices.IsValidIndex(T[K])) { Error = TEXT("Triangle vertex outside mesh"); return false; }
		// Match the cooker's treatment of pre-existing degenerate and repeated faces.
		if (IsDegenerate(Mesh, T) || FaceCounts.Contains(FaceKey(T))) continue;
		const int32 Index = Triangles.Add(T);
		AdjustTopology(T, 1);
		for (int32 K = 0; K < 3; ++K)
		{
			Incident[T[K]].Add(Index);
			const int32 A = Positions.Find(T[K]), B = Positions.Find(T[(K + 1) % 3]);
			if (A != B) Candidates.FindOrAdd(EdgeKey(A, B)).Add({T[K], T[(K + 1) % 3], T[(K + 2) % 3]});
		}
	}
	TArray<uint64> Keys;
	Candidates.GetKeys(Keys);
	Keys.Sort();
	for (uint64 Key : Keys)
	{
		const TArray<FSide>& Sides = Candidates[Key];
		// More than two sides has no unique seam partner. Existing shared edges need no weld.
		if (Sides.Num() != 2) continue;
		const FSide& S = Sides[0];
		const FSide& T = Sides[1];
		if (Positions.Find(S.A) != Positions.Find(T.B) || Positions.Find(S.B) != Positions.Find(T.A)
			|| Positions.Find(S.Opposite) == Positions.Find(T.Opposite)) continue;
		if ((FVector3d(Mesh.Vertices[S.A].Position) - FVector3d(Mesh.Vertices[T.B].Position)).SizeSquared() > double(Tolerance) * Tolerance
			|| (FVector3d(Mesh.Vertices[S.B].Position) - FVector3d(Mesh.Vertices[T.A].Position)).SizeSquared() > double(Tolerance) * Tolerance) continue;
		const int32 A = Sets.Find(S.A), B = Sets.Find(T.B), C = Sets.Find(S.B), D = Sets.Find(T.A);
		if (A == B && C == D) continue;
		const int32 Low0 = FMath::Min(A, B), High0 = FMath::Max(A, B);
		const int32 Low1 = FMath::Min(C, D), High1 = FMath::Max(C, D);
		auto Proposed = [&](int32 I) { return I == High0 ? Low0 : I == High1 ? Low1 : I; };
		TArray<int32> Affected;
		for (int32 Root : {A, B, C, D})
			for (int32 Index : Incident[Root]) Affected.AddUnique(Index);
		Affected.Sort();
		TArray<FIntVector> Replacement;
		bool bSafe = true;
		for (int32 Index : Affected)
		{
			const FIntVector& Old = Triangles[Index];
			const FIntVector Next(Proposed(Old.X), Proposed(Old.Y), Proposed(Old.Z));
			if (IsDegenerate(Mesh, Next)) { bSafe = false; break; }
			Replacement.Add(Next);
		}
		if (!bSafe) continue;
		for (int32 Index : Affected) AdjustTopology(Triangles[Index], -1);
		for (const FIntVector& Next : Replacement) AdjustTopology(Next, 1);
		for (const FIntVector& Next : Replacement)
		{
			if (FaceCounts[FaceKey(Next)] != 1) bSafe = false;
			for (int32 K = 0; K < 3; ++K)
			{
				const FEdgeCount& Counts = EdgeCounts[EdgeKey(Next[K], Next[(K + 1) % 3])];
				if (Counts.Forward > 1 || Counts.Reverse > 1) bSafe = false;
			}
		}
		if (!bSafe)
		{
			for (const FIntVector& Next : Replacement) AdjustTopology(Next, -1);
			for (int32 Index : Affected) AdjustTopology(Triangles[Index], 1);
			continue;
		}
		Sets.Join(A, B);
		Sets.Join(C, D);
		for (int32 K = 0; K < Affected.Num(); ++K) Triangles[Affected[K]] = Replacement[K];
		for (const FIntPoint Pair : {FIntPoint(Low0, High0), FIntPoint(Low1, High1)})
		{
			if (Pair.X == Pair.Y) continue;
			for (int32 Index : Incident[Pair.Y]) Incident[Pair.X].AddUnique(Index);
			Incident[Pair.Y].Reset();
		}
	}
	return true;
}

}

bool FChiffonCooker::BuildWeldMap(const FChiffonCookMesh& Mesh, float Tolerance, TArray<int32>& Roots, FString& Error)
{
	Roots.Reset();
	Error.Reset();
	FUnionFind Sets(Mesh.Vertices.Num());
	if (!Weld(Mesh, Tolerance, Sets, Error)) return false;
	Roots.Reserve(Mesh.Vertices.Num());
	for (int32 I = 0; I < Mesh.Vertices.Num(); ++I) Roots.Add(Sets.Find(I));
	return true;
}
