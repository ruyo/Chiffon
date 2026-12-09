#pragma once

#include "ChiffonCooker.h"

namespace ChiffonCook
{
// Closest-point regions for a nondegenerate triangle. Degenerates are filtered when building the BVH.
inline float TriangleDistanceSquared(const FVector3f& P, const FVector3f& A, const FVector3f& B, const FVector3f& C)
{
	const FVector3f AB = B - A, AC = C - A, AP = P - A;
	const float D1 = FVector3f::DotProduct(AB, AP), D2 = FVector3f::DotProduct(AC, AP);
	if (D1 <= 0 && D2 <= 0) return AP.SizeSquared();
	const FVector3f BP = P - B;
	const float D3 = FVector3f::DotProduct(AB, BP), D4 = FVector3f::DotProduct(AC, BP);
	if (D3 >= 0 && D4 <= D3) return BP.SizeSquared();
	const float VC = D1 * D4 - D3 * D2;
	if (VC <= 0 && D1 >= 0 && D3 <= 0) return (P - (A + AB * (D1 / (D1 - D3)))).SizeSquared();
	const FVector3f CP = P - C;
	const float D5 = FVector3f::DotProduct(AB, CP), D6 = FVector3f::DotProduct(AC, CP);
	if (D6 >= 0 && D5 <= D6) return CP.SizeSquared();
	const float VB = D5 * D2 - D1 * D6;
	if (VB <= 0 && D2 >= 0 && D6 <= 0) return (P - (A + AC * (D2 / (D2 - D6)))).SizeSquared();
	const float VA = D3 * D6 - D5 * D4;
	if (VA <= 0 && D4 >= D3 && D5 >= D6) return (P - (B + (C - B) * ((D4 - D3) / ((D4 - D3) + (D5 - D6))))).SizeSquared();
	const float Denom = 1.0f / (VA + VB + VC);
	return (P - (A + AB * (VB * Denom) + AC * (VC * Denom))).SizeSquared();
}

struct FBodyTree
{
	struct FNode { FVector3f Min, Max; int32 Left = INDEX_NONE, Right = INDEX_NONE; TArray<int32> Faces; };
	const FChiffonCookMesh& Mesh;
	TArray<FNode> Nodes;
	explicit FBodyTree(const FChiffonCookMesh& In, const TArray<int32>* Groups = nullptr, int32 Group = INDEX_NONE) : Mesh(In)
	{
		TArray<int32> Faces;
		for (int32 I = 0; I < Mesh.Triangles.Num(); ++I)
		{
			const FIntVector T = Mesh.Triangles[I];
			if (Groups)
			{
				const int32 FaceGroup = (*Groups)[T.X];
				if (FaceGroup == INDEX_NONE || (*Groups)[T.Y] != FaceGroup || (*Groups)[T.Z] != FaceGroup ||
					(Group != INDEX_NONE && FaceGroup != Group)) continue;
			}
			if (FVector3f::CrossProduct(Mesh.Vertices[T.Y].Position - Mesh.Vertices[T.X].Position, Mesh.Vertices[T.Z].Position - Mesh.Vertices[T.X].Position).SizeSquared() > SMALL_NUMBER) Faces.Add(I);
		}
		if (!Faces.IsEmpty()) Build(MoveTemp(Faces));
	}
	int32 Build(TArray<int32> Faces)
	{
		FNode Node; Node.Min = FVector3f(FLT_MAX); Node.Max = FVector3f(-FLT_MAX);
		for (int32 Face : Faces) for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			const FVector3f P = Mesh.Vertices[Mesh.Triangles[Face][Axis]].Position;
			for (int32 K = 0; K < 3; ++K) { Node.Min[K] = FMath::Min(Node.Min[K], P[K]); Node.Max[K] = FMath::Max(Node.Max[K], P[K]); }
		}
		const int32 Index = Nodes.Add(Node);
		if (Faces.Num() <= 8) { Nodes[Index].Faces = MoveTemp(Faces); return Index; }
		const FVector3f Extent = Node.Max - Node.Min;
		int32 Axis = Extent.X > Extent.Y ? 0 : 1; if (Extent.Z > Extent[Axis]) Axis = 2;
		Faces.Sort([&](int32 A, int32 B)
		{
			float CA = 0, CB = 0;
			for (int32 K = 0; K < 3; ++K) { CA += Mesh.Vertices[Mesh.Triangles[A][K]].Position[Axis]; CB += Mesh.Vertices[Mesh.Triangles[B][K]].Position[Axis]; }
			return CA == CB ? A < B : CA < CB;
		});
		TArray<int32> Left, Right;
		const int32 Half = Faces.Num() / 2;
		Left.Append(Faces.GetData(), Half); Right.Append(Faces.GetData() + Half, Faces.Num() - Half);
		const int32 L = Build(MoveTemp(Left)), R = Build(MoveTemp(Right));
		Nodes[Index].Left = L; Nodes[Index].Right = R;
		return Index;
	}
	void Query(int32 Index, const FVector3f& P, float& Best, int32& BestFace) const
	{
		const FNode& N = Nodes[Index]; float BoxDistance = 0;
		for (int32 K = 0; K < 3; ++K) BoxDistance += FMath::Square(P[K] - FMath::Clamp(P[K], N.Min[K], N.Max[K]));
		if (BoxDistance > Best) return;
		for (int32 Face : N.Faces)
		{
			const FIntVector T = Mesh.Triangles[Face];
			const float Distance = TriangleDistanceSquared(P, Mesh.Vertices[T.X].Position, Mesh.Vertices[T.Y].Position, Mesh.Vertices[T.Z].Position);
			if (Distance < Best || (Distance == Best && (BestFace == INDEX_NONE || Face < BestFace)))
			{
				Best = Distance;
				BestFace = Face;
			}
		}
		if (N.Left != INDEX_NONE) { Query(N.Left, P, Best, BestFace); Query(N.Right, P, Best, BestFace); }
	}
	float Distance(const FVector3f& P) const { float Best = FLT_MAX; int32 Face = INDEX_NONE; Query(0, P, Best, Face); return FMath::Sqrt(Best); }
};
}
