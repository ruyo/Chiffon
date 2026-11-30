#include "ChiffonCookGeometry.h"

namespace ChiffonCook
{
FVector3f ClosestWeights(const FVector3f& P, const FVector3f& A, const FVector3f& B, const FVector3f& C)
{
	const FVector3f AB = B - A, AC = C - A, AP = P - A;
	const float D1 = FVector3f::DotProduct(AB, AP), D2 = FVector3f::DotProduct(AC, AP);
	if (D1 <= 0 && D2 <= 0) return FVector3f(1, 0, 0);
	const FVector3f BP = P - B;
	const float D3 = FVector3f::DotProduct(AB, BP), D4 = FVector3f::DotProduct(AC, BP);
	if (D3 >= 0 && D4 <= D3) return FVector3f(0, 1, 0);
	const float VC = D1 * D4 - D3 * D2;
	if (VC <= 0 && D1 >= 0 && D3 <= 0)
	{
		const float V = D1 / (D1 - D3);
		return FVector3f(1 - V, V, 0);
	}
	const FVector3f CP = P - C;
	const float D5 = FVector3f::DotProduct(AB, CP), D6 = FVector3f::DotProduct(AC, CP);
	if (D6 >= 0 && D5 <= D6) return FVector3f(0, 0, 1);
	const float VB = D5 * D2 - D1 * D6;
	if (VB <= 0 && D2 >= 0 && D6 <= 0)
	{
		const float W = D2 / (D2 - D6);
		return FVector3f(1 - W, 0, W);
	}
	const float VA = D3 * D6 - D5 * D4;
	if (VA <= 0 && D4 - D3 >= 0 && D5 - D6 >= 0)
	{
		const float W = (D4 - D3) / ((D4 - D3) + (D5 - D6));
		return FVector3f(0, 1 - W, W);
	}
	const float Den = 1.f / FMath::Max(VA + VB + VC, 1.e-20f);
	return FVector3f(1 - (VB + VC) * Den, VB * Den, VC * Den);
}

float BendRestAngle(const FVector3f& A, const FVector3f& B, const FVector3f& C, const FVector3f& D)
{
	const FVector3f N0 = FVector3f::CrossProduct(B - A, C - A).GetSafeNormal();
	const FVector3f N1 = FVector3f::CrossProduct(D - A, B - A).GetSafeNormal();
	return FMath::Atan2(FVector3f::DotProduct((B - A).GetSafeNormal(), FVector3f::CrossProduct(N0, N1)),
		FMath::Clamp(FVector3f::DotProduct(N0, N1), -1.0f, 1.0f));
}

void FHingeBuilder::Add(const FIntVector& Triangle)
{
	for (int32 K = 0; K < 3; ++K)
	{
		const int32 A = Triangle[K], B = Triangle[(K + 1) % 3];
		FHinge& Hinge = Hinges.FindOrAdd(EdgeKey(A, B));
		Hinge.A = FMath::Min(A, B);
		Hinge.B = FMath::Max(A, B);
		Hinge.Opposite.Add(Triangle[(K + 2) % 3]);
		Hinge.Forward.Add(A == Hinge.A);
	}
}

void FHingeBuilder::AppendBends(const TArray<FChiffonParticle>& Particles, TArray<FChiffonBendConstraint>& Out) const
{
	TArray<uint64> Keys;
	Hinges.GetKeys(Keys);
	Keys.Sort();
	for (const uint64 Key : Keys)
	{
		const FHinge& Hinge = Hinges[Key];
		if (Hinge.Opposite.Num() != 2 || Hinge.Forward[0] == Hinge.Forward[1]) continue;
		FChiffonBendConstraint Bend;
		Bend.A = Hinge.A;
		Bend.B = Hinge.B;
		Bend.C = Hinge.Opposite[Hinge.Forward[0] ? 0 : 1];
		Bend.D = Hinge.Opposite[Hinge.Forward[0] ? 1 : 0];
		Bend.RestAngle = BendRestAngle(Particles[Bend.A].Position, Particles[Bend.B].Position, Particles[Bend.C].Position, Particles[Bend.D].Position);
		Out.Add(Bend);
	}
}

FTriangleTree::FTriangleTree(const TArray<FChiffonParticle>& InParticles, const TArray<FIntVector>& InTriangles, TArray<int32> Members)
	: Particles(InParticles), Triangles(InTriangles), Order(MoveTemp(Members))
{
	if (!Order.IsEmpty()) Build(0, Order.Num());
}

int32 FTriangleTree::Build(int32 First, int32 Count)
{
	const int32 Index = Nodes.AddDefaulted();
	FVector3f Min(FLT_MAX), Max(-FLT_MAX);
	for (int32 I = First; I < First + Count; ++I)
	{
		for (int32 K = 0; K < 3; ++K)
		{
			const FVector3f& P = Particles[Triangles[Order[I]][K]].Position;
			Min = Min.ComponentMin(P);
			Max = Max.ComponentMax(P);
		}
	}
	Nodes[Index].Min = Min;
	Nodes[Index].Max = Max;
	Nodes[Index].First = First;
	Nodes[Index].Count = Count;
	if (Count <= 8) return Index;
	const FVector3f Extent = Max - Min;
	int32 Axis = Extent.X > Extent.Y ? 0 : 1;
	if (Extent.Z > Extent[Axis]) Axis = 2;
	auto Center = [&](int32 Triangle)
	{
		const FIntVector& T = Triangles[Triangle];
		return Particles[T.X].Position[Axis] + Particles[T.Y].Position[Axis] + Particles[T.Z].Position[Axis];
	};
	TArrayView<int32>(Order.GetData() + First, Count).Sort([&](int32 A, int32 B)
	{
		const float CA = Center(A), CB = Center(B);
		return CA == CB ? A < B : CA < CB;
	});
	const int32 Half = Count / 2;
	const int32 Left = Build(First, Half);
	const int32 Right = Build(First + Half, Count - Half);
	Nodes[Index].Left = Left;
	Nodes[Index].Right = Right;
	return Index;
}

float FTriangleTree::BoxDistanceSquared(const FNode& Node, const FVector3f& P)
{
	float Distance = 0;
	for (int32 K = 0; K < 3; ++K) Distance += FMath::Square(P[K] - FMath::Clamp(P[K], Node.Min[K], Node.Max[K]));
	return Distance;
}

void FTriangleTree::Visit(int32 Index, FQuery& Query) const
{
	const FNode& Node = Nodes[Index];
	if (Node.Left == INDEX_NONE)
	{
		for (int32 I = Node.First; I < Node.First + Node.Count; ++I)
		{
			const int32 Triangle = Order[I];
			const FIntVector& T = Triangles[Triangle];
			const FVector3f A = Particles[T.X].Position, B = Particles[T.Y].Position, C = Particles[T.Z].Position;
			const FVector3f W = ClosestWeights(Query.P, A, B, C);
			const float Distance = FVector3f::DistSquared(Query.P, A * W.X + B * W.Y + C * W.Z);
			if (Distance < Query.Best || (Distance == Query.Best && Triangle < Query.Triangle))
			{
				Query.Best = Distance;
				Query.Reach = FMath::Square(FMath::Sqrt(Distance) + 0.01f);
				Query.Triangle = Triangle;
				Query.Weights = W;
			}
		}
		return;
	}
	const float Left = BoxDistanceSquared(Nodes[Node.Left], Query.P);
	const float Right = BoxDistanceSquared(Nodes[Node.Right], Query.P);
	const bool bLeftFirst = Left <= Right;
	if ((bLeftFirst ? Left : Right) <= Query.Reach) Visit(bLeftFirst ? Node.Left : Node.Right, Query);
	if ((bLeftFirst ? Right : Left) <= Query.Reach) Visit(bLeftFirst ? Node.Right : Node.Left, Query);
}

int32 FTriangleTree::Nearest(const FVector3f& P, FVector3f& OutWeights) const
{
	FQuery Query;
	Query.P = P;
	if (!Nodes.IsEmpty()) Visit(0, Query);
	OutWeights = Query.Weights;
	return Query.Triangle;
}
}
