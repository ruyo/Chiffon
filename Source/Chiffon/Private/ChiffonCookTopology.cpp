#include "ChiffonCookCache.h"
#include "Async/ParallelFor.h"
#include "Misc/Crc.h"

namespace
{
// Level vertices are a nested subset of original particles. All lengths follow connected
// surface edges. A coarse edge caps extension only; it never straightens a folded panel.
using FStretchGraph = TArray<TMap<int32, float>>;

void AddSurfaceEdge(FStretchGraph& Graph, int32 A, int32 B, float Length)
{
	if (A == B) return;
	if (float* Existing = Graph[A].Find(B))
	{
		if (*Existing <= Length) return;
	}
	Graph[A].Add(B, Length);
	Graph[B].Add(A, Length);
}

// Measure neighboring coarse vertices on the original rest surface. Repeated
// aggregation can otherwise accumulate detours and make upper bounds too loose.
void MeasureSurfacePaths(const FStretchGraph& Surface, FStretchGraph& Coarse)
{
	struct FVisit { int32 Particle; float Length; };
	auto Nearer = [](const FVisit& A, const FVisit& B) { return A.Length < B.Length; };
	struct FScratch
	{
		TArray<int32> VisitSource;
		TArray<float> Best;
		TArray<FVisit> Queue;
	};
	// Every source measures the pairs it is the lower end of, and writes only those existing entries,
	// so the sources are independent and the result does not depend on the scheduling.
	TArray<FScratch> Scratches;
	ParallelForWithTaskContext(Scratches, Coarse.Num(), [&](FScratch& Scratch, int32 Source)
	{
		if (Scratch.VisitSource.IsEmpty())
		{
			Scratch.VisitSource.Init(INDEX_NONE, Surface.Num());
			Scratch.Best.SetNumUninitialized(Surface.Num());
		}
		auto& VisitSource = Scratch.VisitSource;
		auto& Best = Scratch.Best;
		auto& Queue = Scratch.Queue;
		int32 Remaining = 0;
		for (const auto& Edge : Coarse[Source]) Remaining += Edge.Key > Source;
		if (Remaining == 0) return;
		VisitSource[Source] = Source;
		Best[Source] = 0;
		Queue.Reset();
		Queue.HeapPush({Source, 0.f}, Nearer);
		while (Remaining > 0 && !Queue.IsEmpty())
		{
			FVisit Visit;
			Queue.HeapPop(Visit, Nearer, EAllowShrinking::No);
			const int32 I = Visit.Particle;
			if (Visit.Length > Best[I]) continue;
			if (I > Source)
			{
				if (float* Length = Coarse[Source].Find(I))
				{
					*Length = Visit.Length;
					*Coarse[I].Find(Source) = Visit.Length;
					if (--Remaining == 0) break;
				}
			}
			for (const auto& Step : Surface[I])
			{
				const float Next = Visit.Length + Step.Value;
				if (VisitSource[Step.Key] == Source && Next >= Best[Step.Key]) continue;
				VisitSource[Step.Key] = Source;
				Best[Step.Key] = Next;
				Queue.HeapPush({Step.Key, Next}, Nearer);
			}
		}
	});
}

// Include straight runs on the coarse surface in the same Jacobi solve. Sparse
// one-ring constraints alone miss tension passing between the coarse vertices.
FStretchGraph StretchStencil(const FStretchGraph& Coarse, const TArray<FChiffonParticle>& Particles)
{
	FStretchGraph Stencil = Coarse;
	for (int32 A = 0; A < Coarse.Num(); ++A)
	for (const auto& First : Coarse[A])
	{
		int32 End = First.Key;
		const FVector3f Heading = (Particles[End].Position - Particles[A].Position).GetSafeNormal();
		for (int32 Hop = 1; Hop < 4; ++Hop)
		{
			int32 Next = INDEX_NONE;
			float BestAlignment = 0.5f;
			for (const auto& Edge : Coarse[End])
			{
				const FVector3f Direction = (Particles[Edge.Key].Position - Particles[End].Position).GetSafeNormal();
				const float Alignment = Direction | Heading;
				if (Alignment > BestAlignment) { BestAlignment = Alignment; Next = Edge.Key; }
			}
			if (Next == INDEX_NONE) break;
			End = Next;
		}
		if (End != First.Key) AddSurfaceEdge(Stencil, A, End, 0.f);
	}
	return Stencil;
}

void AppendWeightedIndex(TArray<uint32>& Stream, uint32 Index, float Value)
{
	Stream.Add(Index);
	Stream.Add(FMath::AsUInt(Value));
}

void BuildCoarseStretch(const FChiffonCookedData& Cook, FChiffonCookTopology& Tables)
{
	const auto& Particles = Cook.Particles;
	const int32 N = Particles.Num();
	FStretchGraph Graph;
	Graph.SetNum(N);
	for (const FIntVector& Tri : Cook.Triangles)
	{
		for (int32 K = 0; K < 3; ++K)
		{
			const int32 A = Tri[K], B = Tri[(K+1)%3];
			if (Particles.IsValidIndex(A) && Particles.IsValidIndex(B) && Particles[A].Group == Particles[B].Group)
				AddSurfaceEdge(Graph, A, B, FVector3f::Distance(Particles[A].Position, Particles[B].Position));
		}
	}

	// Fine-to-level interpolation weights. Compose adjacent levels at cook time so
	// each coarse solve needs just one GPU pass to distribute the displacements.
	FStretchGraph FineParents;
	FineParents.SetNum(N);
	for (int32 I = 0; I < N; ++I)
		if (!Graph[I].IsEmpty()) FineParents[I].Add(I, 1.f);

	const FStretchGraph Surface = Graph;
	for (int32 Level = 0; Level < FChiffonCookTopology::MaxStretchLevels; ++Level)
	{
		TArray<int32> Owner;
		Owner.Init(INDEX_NONE, N);
		// Remove an independent set, keeping its one-ring as interpolation parents.
		// Keeping all exact anchors also preserves narrow pinned panel boundaries.
		TBitArray<> Protected(false, N), Removed(false, N);
		bool bReduced = false;
		for (int32 I = 0; I < N; ++I)
		{
			if (Protected[I] || Graph[I].IsEmpty() || Particles[I].Mask == 0.f) continue;
			Removed[I] = true;
			bReduced = true;
			for (const auto& Edge : Graph[I]) Protected[Edge.Key] = true;
		}
		if (!bReduced) break;
		for (int32 I = 0; I < N; ++I)
			if (!Removed[I] && !Graph[I].IsEmpty()) Owner[I] = I;
		FStretchGraph Parents, Coarse;
		Parents.SetNum(N);
		Coarse.SetNum(N);
		for (int32 I = 0; I < N; ++I)
		{
			if (Graph[I].IsEmpty()) continue;
			if (Owner[I] == I)
			{
				Parents[I].Add(I, 1.f);
				continue;
			}
			float Sum = 0, Nearest = MAX_flt;
			for (const auto& Edge : Graph[I])
			{
				const int32 P = Edge.Key;
				if (Owner[P] != P) continue;
				const float Weight = 1.f / FMath::Max(Edge.Value, UE_SMALL_NUMBER);
				Sum += Weight;
				Parents[I].Add(P, Weight);
				if (Edge.Value < Nearest) { Nearest = Edge.Value; Owner[I] = P; }
			}
			for (auto& Parent : Parents[I]) Parent.Value /= Sum;
		}

		bool bHasEdge = false;
		for (int32 I = 0; I < N; ++I)
		for (const auto& Edge : Graph[I])
		{
			const int32 J = Edge.Key, A = Owner[I], B = Owner[J];
			if (I >= J || A == B) continue;
			AddSurfaceEdge(Coarse, A, B, 0.f); // Measured below once the neighbors are known.
			bHasEdge = true;
		}
		if (!bHasEdge) break;
		FStretchGraph Stencil = StretchStencil(Coarse, Particles);
		MeasureSurfacePaths(Surface, Stencil);

		for (int32 I = 0; I < N; ++I)
		{
			TMap<int32, float> Weights;
			for (const auto& Child : FineParents[I])
			for (const auto& Parent : Parents[Child.Key])
				Weights.FindOrAdd(Parent.Key) += Child.Value * Parent.Value;
			FineParents[I] = MoveTemp(Weights);
			FUintVector4 Range(Tables.CoarseAdjacency.Num(), FineParents[I].Num(), 0, Stencil[I].Num());
			for (const auto& Parent : FineParents[I])
				AppendWeightedIndex(Tables.CoarseAdjacency, Parent.Key, Parent.Value);
			Range.Z = Tables.CoarseAdjacency.Num();
			for (const auto& Edge : Stencil[I])
				AppendWeightedIndex(Tables.CoarseAdjacency, Edge.Key, Edge.Value);
			Tables.CoarseRanges.Add(Range);
		}
		for (int32 I = 0; I < N; ++I)
			for (auto& Edge : Coarse[I]) Edge.Value = Stencil[I][Edge.Key];
		Graph = MoveTemp(Coarse);
	}
}

// Optional derived data may be absent in old assets or stale after an in-memory topology edit.
// Hash only fields that select or index these tables. Live tuning and vertex motion are independent.
uint32 TopologySignature(const FChiffonCookedData& Cook, const FChiffonCookTopology& Tables, int32 NumGroups)
{
	uint32 Hash = FCrc::TypeCrc32(uint32(2), uint32(NumGroups)); // Level-major stretch topology.
	auto HashArray = [&Hash](const auto& Values)
	{
		const int32 Count = Values.Num();
		Hash = FCrc::TypeCrc32(Count, Hash);
		if (Count > 0) Hash = FCrc::MemCrc32(Values.GetData(), Count * sizeof(Values[0]), Hash);
	};
	HashArray(Cook.RenderToParticle);
	HashArray(Cook.RenderNormalGroups);
	for (const auto& Binding : Cook.Followers) Hash = FCrc::TypeCrc32(Binding.Vertices.X, Hash);
	HashArray(Cook.RenderTriangles);
	HashArray(Cook.SkinTriangles);
	HashArray(Cook.Triangles);
	HashArray(Cook.BodyTriangles);
	// Both reflected constraint records consist entirely of 32-bit fields.
	static_assert(sizeof(FChiffonDistanceConstraint) == 16 && sizeof(FChiffonBendConstraint) == 28);
	HashArray(Cook.Distances);
	HashArray(Cook.Bends);
	for (const FChiffonParticle& Particle : Cook.Particles)
	{
		const int32 Binding[] = {Particle.Group, Particle.RenderVertex};
		Hash = FCrc::MemCrc32(Binding, sizeof(Binding), Hash);
		Hash = FCrc::TypeCrc32(Particle.Position, Hash);
		Hash = FCrc::TypeCrc32(Particle.Mask == 0.f, Hash);
	}
	Hash = FCrc::TypeCrc32(Cook.BodyPositions.Num(), Hash);
	HashArray(Tables.Faces);
	HashArray(Tables.FaceEdges);
	HashArray(Tables.Corners);
	HashArray(Tables.CornerRanges);
	HashArray(Tables.Members);
	HashArray(Tables.MemberRanges);
	HashArray(Tables.AdjacencyRanges);
	HashArray(Tables.Adjacency);
	HashArray(Tables.ShapeRanges);
	HashArray(Tables.CoarseRanges);
	HashArray(Tables.CoarseAdjacency);
	return Hash;
}
}

bool FChiffonCookedData::ValidateFollowers() const
{
	int32 Previous = INDEX_NONE;
	for (const auto& Binding : Followers)
	{
		const auto& V = Binding.Vertices;
		if (V.X <= Previous || !RenderToParticle.IsValidIndex(V.X) || RenderToParticle[V.X] != INDEX_NONE) return false;
		Previous = V.X;
		if (V.Y == INDEX_NONE && V.Z == INDEX_NONE && V.W == INDEX_NONE) continue;
		if ((Binding.AnimatedOutwardSign != 0 && FMath::Abs(Binding.AnimatedOutwardSign) != 1) ||
			!FMath::IsFinite(Binding.AnimatedClearance) || Binding.AnimatedClearance < 0) return false;
		if (Binding.Coordinates.ContainsNaN() || !FMath::IsFinite(Binding.NormalOffset) || V.Y == V.Z || V.Y == V.W || V.Z == V.W) return false;
		int32 Group = INDEX_NONE;
		for (int32 Source : {V.Y, V.Z, V.W})
		{
			if (!RenderToParticle.IsValidIndex(Source) || !Particles.IsValidIndex(RenderToParticle[Source])) return false;
			const int32 SourceGroup = Particles[RenderToParticle[Source]].Group;
			if (Group != INDEX_NONE && SourceGroup != Group) return false;
			Group = SourceGroup;
		}
	}
	return true;
}

bool FChiffonCookedData::HasRuntimeTopology(int32 NumGroups) const
{
	const int64 ExpectedCorners = int64(RenderTriangles.Num()) * 3;
	const int32 ExpectedNormalGroups = RenderTriangles.IsEmpty() ? 0 :
		(RenderNormalGroups.IsEmpty() ? Particles.Num() : OriginalParticleCount);
	return !Particles.IsEmpty() && Topology.AdjacencyRanges.Num() == Particles.Num() &&
		Topology.ShapeRanges.Num() == Particles.Num() &&
		Topology.CoarseRanges.Num() % Particles.Num() == 0 &&
		Topology.CoarseRanges.Num() <= int64(Particles.Num()) * FChiffonCookTopology::MaxStretchLevels &&
		Topology.Adjacency.Num() == int64(Distances.Num()) * 8 + int64(Bends.Num()) * 4 &&
		Topology.Corners.Num() == ExpectedCorners &&
		Topology.CornerRanges.Num() == (RenderTriangles.IsEmpty() ? 0 : RenderToParticle.Num()) &&
		Topology.MemberRanges.Num() == ExpectedNormalGroups &&
		Topology.Faces.Num() == Topology.FaceEdges.Num() &&
		Topology.Signature == TopologySignature(*this, Topology, NumGroups);
}

bool FChiffonCookedData::GatherSkinTriangles(TArray<FIntVector>& Out) const
{
	Out.Reset();
	TSet<int32> FollowVertices;
	for (const auto& Binding : Followers) FollowVertices.Add(Binding.Vertices.X);
	for (const FIntVector& Triangle : RenderTriangles)
	{
		bool bUnsimulated = true;
		for (int32 K = 0; K < 3; ++K)
		{
			const int32 V = Triangle[K];
			if (!RenderToParticle.IsValidIndex(V)) return false;
			bUnsimulated &= RenderToParticle[V] == INDEX_NONE && !FollowVertices.Contains(V);
		}
		if (bUnsimulated) Out.Add(Triangle);
	}
	return true;
}

bool FChiffonCookedData::BuildTopology(int32 NumGroups, FChiffonCookTopology& Out) const
{
	FChiffonCookTopology Built;
	const TArray<int32>& NormalGroups = RenderNormalGroups.IsEmpty() ? RenderToParticle : RenderNormalGroups;
	if (NormalGroups.Num() != RenderToParticle.Num()) return false;

	if (!RenderTriangles.IsEmpty())
	{
		if (RenderUV.Num() != RenderToParticle.Num()) return false;
		TArray<FIntVector> Original;
		if (SkinTriangles.IsEmpty() && !GatherSkinTriangles(Original)) return false;
		for (const FIntVector& T : SkinTriangles.IsEmpty() ? Original : SkinTriangles)
		{
			for (int32 K = 0; K < 3; ++K)
				if (!RenderToParticle.IsValidIndex(T[K]) || RenderToParticle[T[K]] != INDEX_NONE) return false;
			Built.Faces.Emplace(T.X, T.Y, T.Z, 0);
		}
		Built.CornerRanges.Init(FIntPoint(0, 0), RenderUV.Num());
		for (const FIntVector& Triangle : RenderTriangles)
		{
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				const int32 Vertex = Triangle[Corner];
				if (!RenderToParticle.IsValidIndex(Vertex)) return false;
				++Built.CornerRanges[Vertex].Y;
			}
		}
		// Use each range as its own write cursor, then restore its starting offset.
		int32 NumCorners = 0;
		for (FIntPoint& Range : Built.CornerRanges)
		{
			Range.X = NumCorners;
			NumCorners += Range.Y;
		}
		Built.Corners.SetNumUninitialized(NumCorners);
		for (const FIntVector& Triangle : RenderTriangles)
		{
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				Built.Corners[Built.CornerRanges[Triangle[Corner]].X++] =
					FIntPoint(Triangle[(Corner + 1) % 3], Triangle[(Corner + 2) % 3]);
			}
		}
		for (FIntPoint& Range : Built.CornerRanges) Range.X -= Range.Y;

		const int32 NumNormalGroups = RenderNormalGroups.IsEmpty() ? Particles.Num() : OriginalParticleCount;
		if (NumNormalGroups < 0 || NumNormalGroups > RenderToParticle.Num()) return false;
		Built.MemberRanges.Init(FIntPoint(0, 0), NumNormalGroups);
		for (int32 Group : NormalGroups)
		{
			if (Group == INDEX_NONE) continue;
			if (!Built.MemberRanges.IsValidIndex(Group)) return false;
			++Built.MemberRanges[Group].Y;
		}
		int32 NumMembers = 0;
		for (FIntPoint& Range : Built.MemberRanges)
		{
			Range.X = NumMembers;
			NumMembers += Range.Y;
		}
		Built.Members.SetNumUninitialized(NumMembers);
		for (int32 Vertex = 0; Vertex < NormalGroups.Num(); ++Vertex)
		{
			const int32 Group = NormalGroups[Vertex];
			if (Group != INDEX_NONE) Built.Members[Built.MemberRanges[Group].X++] = Vertex;
		}
		for (FIntPoint& Range : Built.MemberRanges) Range.X -= Range.Y;

		Built.FaceEdges.AddZeroed(Built.Faces.Num());
		TSet<uint64> OwnedEdges;
		for (const FIntVector& Triangle : Triangles)
		{
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				if (!Particles.IsValidIndex(Triangle[Corner])) return false;
				const FChiffonParticle& Particle = Particles[Triangle[Corner]];
				if (!RenderToParticle.IsValidIndex(Particle.RenderVertex) ||
					RenderToParticle[Particle.RenderVertex] != Triangle[Corner]) return false;
			}
			const FChiffonParticle& First = Particles[Triangle.X];
			if (First.Group < 0 || First.Group >= NumGroups) return false;
			Built.Faces.Emplace(First.RenderVertex, Particles[Triangle.Y].RenderVertex,
				Particles[Triangle.Z].RenderVertex, First.Group + 1);
			uint32 EdgeMask = 0;
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				const uint32 A = Triangle[Corner], B = Triangle[(Corner + 1) % 3];
				bool bAlreadyOwned = false;
				OwnedEdges.Add((uint64(FMath::Min(A, B)) << 32) | FMath::Max(A, B), &bAlreadyOwned);
				if (!bAlreadyOwned) EdgeMask |= 1u << Corner;
			}
			Built.FaceEdges.Add(EdgeMask);
		}
	}
	const uint32 BodyBase = RenderToParticle.Num();
	for (const FIntVector& Triangle : BodyTriangles)
	{
		if (!BodyPositions.IsValidIndex(Triangle.X) || !BodyPositions.IsValidIndex(Triangle.Y) ||
			!BodyPositions.IsValidIndex(Triangle.Z)) return false;
		Built.Faces.Emplace(BodyBase + Triangle.X, BodyBase + Triangle.Y, BodyBase + Triangle.Z, NumGroups + 1);
		Built.FaceEdges.Add(0);
	}

	Built.AdjacencyRanges.Init(FUintVector4(0, 0, 0, 0), Particles.Num());
	auto VisitConstraints = [&](auto&& Visit)
	{
		int32 Index = 0;
		for (const FChiffonDistanceConstraint& Edge : Distances)
		{
			const int32 Ends[] = {Edge.A, Edge.B};
			if (!Visit(Index++, MakeArrayView(Ends), Edge.RestLength)) return false;
		}
		for (const FChiffonBendConstraint& Bend : Bends)
		{
			const int32 Ends[] = {Bend.A, Bend.B, Bend.C, Bend.D};
			if (!Visit(Index++, MakeArrayView(Ends), Bend.RestAngle)) return false;
		}
		return true;
	};
	if (!VisitConstraints([&](int32, TConstArrayView<int32> Ends, float Rest)
	{
		if (!FMath::IsFinite(Rest)) return false;
		for (int32 Corner = 0; Corner < Ends.Num(); ++Corner)
		{
			const int32 Particle = Ends[Corner];
			if (!Particles.IsValidIndex(Particle) || Particles[Particle].Group != Particles[Ends[0]].Group) return false;
			for (int32 Previous = 0; Previous < Corner; ++Previous)
				if (Ends[Previous] == Particle) return false;
			++Built.AdjacencyRanges[Particle].Y;
		}
		return true;
	})) return false;
	uint32 NumEntries = 0;
	for (FUintVector4& Range : Built.AdjacencyRanges)
	{
		Range.X = NumEntries;
		NumEntries += Range.Y;
	}
	Built.Adjacency.SetNumUninitialized(NumEntries);
	VisitConstraints([&](int32 Index, TConstArrayView<int32> Ends, float)
	{
		for (int32 Corner = 0; Corner < Ends.Num(); ++Corner)
			Built.Adjacency[Built.AdjacencyRanges[Ends[Corner]].X++] = Index * 4 + Corner;
		return true;
	});
	for (FUintVector4& Range : Built.AdjacencyRanges) Range.X -= Range.Y;
	Built.PackDistanceNeighbors([&](uint32 Entry, uint32& Other, float& Rest)
	{
		const uint32 Constraint = Entry / 4;
		if (Constraint >= uint32(Distances.Num())) return false;
		const auto& Edge = Distances[Constraint];
		Other = Entry % 4 == 0 ? Edge.B : Edge.A;
		Rest = Edge.RestLength;
		return true;
	});
	BuildCoarseStretch(*this, Built);
	Built.Signature = TopologySignature(*this, Built, NumGroups);
	Out = MoveTemp(Built);
	return true;
}

void FChiffonCookTopology::PackDistanceNeighbors(TFunctionRef<bool(uint32, uint32&, float&)> GetDistance)
{
	ShapeRanges.Reserve(AdjacencyRanges.Num());
	for (FUintVector4& Range : AdjacencyRanges)
	{
		Range.Z = Adjacency.Num();
		for (uint32 K = 0; K < Range.Y; ++K)
		{
			const uint32 Entry = Adjacency[Range.X + K];
			uint32 Other;
			float Rest;
			if (!GetDistance(Entry, Other, Rest)) continue;
			Adjacency.Add(Other * 2 + Entry % 4);
			Adjacency.Add(FMath::AsUInt(Rest));
		}
		Range.W = (Adjacency.Num() - Range.Z) / 2;
		const int32 Start = Adjacency.Num();
		for (uint32 K = 0; K < Range.Y; ++K)
		{
			const uint32 Entry = Adjacency[Range.X + K];
			uint32 Other;
			float Rest;
			if (GetDistance(Entry, Other, Rest)) Adjacency.Add((Entry / 4) * 2 + Entry % 4);
		}
		ShapeRanges.Emplace(Start, Adjacency.Num() - Start);
	}
}
