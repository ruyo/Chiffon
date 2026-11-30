#pragma once

#include "CoreMinimal.h"
#include "ChiffonCookCache.h"

/** Topology and geometry helpers shared by the weld, cook, collapse and remesh steps. */
namespace ChiffonCook
{
/** Disjoint sets. The smallest index of a set is its root, so roots do not depend on the order of the joins. */
struct FUnionFind
{
	TArray<int32> Parent;
	explicit FUnionFind(int32 Num)
	{
		Parent.SetNumUninitialized(Num);
		for (int32 I = 0; I < Num; ++I) Parent[I] = I;
	}
	int32 Find(int32 I)
	{
		while (Parent[I] != I)
		{
			Parent[I] = Parent[Parent[I]];
			I = Parent[I];
		}
		return I;
	}
	void Join(int32 A, int32 B)
	{
		A = Find(A);
		B = Find(B);
		Parent[FMath::Max(A, B)] = FMath::Min(A, B);
	}
};

/** Key of an undirected edge. */
inline uint64 EdgeKey(int32 A, int32 B)
{
	return (uint64(uint32(FMath::Min(A, B))) << 32) | uint32(FMath::Max(A, B));
}

/** Key of a face regardless of its first corner and winding. */
inline FIntVector FaceKey(FIntVector T)
{
	if (T.X > T.Y) Swap(T.X, T.Y);
	if (T.Y > T.Z) Swap(T.Y, T.Z);
	if (T.X > T.Y) Swap(T.X, T.Y);
	return T;
}

/** Barycentric weights of the point of triangle ABC closest to P. */
FVector3f ClosestWeights(const FVector3f& P, const FVector3f& A, const FVector3f& B, const FVector3f& C);

/** Rest angle of the hinge AB between the faces with the opposite corners C and D. */
float BendRestAngle(const FVector3f& A, const FVector3f& B, const FVector3f& C, const FVector3f& D);

/** Collects the hinges of a triangle mesh and appends one bend per proper hinge, in a fixed order. */
struct FHingeBuilder
{
	void Add(const FIntVector& Triangle);
	/** Non-manifold edges and edges of faces flipped in the source mesh get no bend. */
	void AppendBends(const TArray<FChiffonParticle>& Particles, TArray<FChiffonBendConstraint>& Out) const;

private:
	struct FHinge
	{
		int32 A = 0, B = 0;
		TArray<int32, TInlineAllocator<2>> Opposite;
		TArray<bool, TInlineAllocator<2>> Forward;
	};
	TMap<uint64, FHinge> Hinges;
};

/** Nearest-triangle queries on particle triangles. Equal distances return the lowest triangle index, as a linear search does. */
class FTriangleTree
{
public:
	/** Keeps references to both arrays. Members are the triangles to search. */
	FTriangleTree(const TArray<FChiffonParticle>& InParticles, const TArray<FIntVector>& InTriangles, TArray<int32> Members);
	/** Index into the triangle array, or INDEX_NONE when the tree is empty. */
	int32 Nearest(const FVector3f& P, FVector3f& OutWeights) const;

private:
	struct FNode
	{
		FVector3f Min = FVector3f(FLT_MAX), Max = FVector3f(-FLT_MAX);
		int32 First = 0, Count = 0;
		int32 Left = INDEX_NONE, Right = INDEX_NONE;
	};
	struct FQuery
	{
		FVector3f P = FVector3f::ZeroVector;
		float Best = FLT_MAX;
		/** Boxes farther than this (squared) cannot improve Best, rounding of the exact distances included. */
		float Reach = FLT_MAX;
		int32 Triangle = INDEX_NONE;
		FVector3f Weights = FVector3f(1, 0, 0);
	};
	int32 Build(int32 First, int32 Count);
	static float BoxDistanceSquared(const FNode& Node, const FVector3f& P);
	void Visit(int32 Index, FQuery& Query) const;

	const TArray<FChiffonParticle>& Particles;
	const TArray<FIntVector>& Triangles;
	TArray<int32> Order;
	TArray<FNode> Nodes;
};
}
