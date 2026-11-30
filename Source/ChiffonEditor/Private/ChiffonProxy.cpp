#include "ChiffonProxy.h"
#include "ChiffonCookGeometry.h"
#include "ChiffonCookCache.h"
#include "ChiffonSetting.h"

DEFINE_LOG_CATEGORY_STATIC(LogChiffonProxy, Log, All);

using namespace ChiffonCook;

namespace
{
/** Why an edge was not collapsed in a round. Only the first failing check is counted. */
enum class EProxyBlock : uint8
{
	Pinned, PinnedFront, Tether, Stitch, Boundary, OpenEdgeJoint, Corner, NonManifold, Neighbor, CrossGroup, Mask, Target, Link, Flip, Duplicate, Count
};
const TCHAR* const ProxyBlockNames[] = {
	TEXT("pinned"), TEXT("pinnedFront"), TEXT("tether"), TEXT("stitch"), TEXT("boundary"), TEXT("openEdgeJoint"), TEXT("corner"), TEXT("nonManifold"),
	TEXT("neighbor"), TEXT("crossGroup"), TEXT("mask"), TEXT("target"), TEXT("link"), TEXT("flip"),
	TEXT("duplicate")
};
static_assert(UE_ARRAY_COUNT(ProxyBlockNames) == int32(EProxyBlock::Count), "Name every proxy block reason");
enum class EProxyLock : uint8 { None, Pinned, Tether, Stitch };

struct FProxyEdge { int32 A=0, B=0; TArray<int32> Faces; };
}

bool BuildChiffonProxy(FChiffonCookedData& Data, const TArray<UChiffonSetting*>& Settings, FString& Error)
{
	const int32 Count=Data.Particles.Num();
	Data.OriginalParticleCount=Count;
	TArray<int32> Remaining, Targets;
	Remaining.Init(0, Settings.Num());
	for (const auto& Particle : Data.Particles) ++Remaining[Particle.Group];
	Targets = Remaining;
	bool Enabled = false;
	for (int32 Group = 0; Group < Settings.Num(); ++Group)
	{
		const UChiffonSetting* Setting = Settings[Group];
		if (!Setting || !Setting->bEnableReduction) continue;
		const float Percent = FMath::IsFinite(Setting->SimulationReductionPercent) ? FMath::Clamp(Setting->SimulationReductionPercent, 0.f, 100.f) : 0.f;
		Targets[Group] = FMath::Max(1, FMath::CeilToInt(Remaining[Group] * (1.0 - double(Percent) / 100.0)));
		Enabled |= Remaining[Group] > Targets[Group];
	}
	if (!Enabled || Count<4) return true;
	const auto Original=Data.Particles;
	const auto OriginalMap=Data.RenderToParticle;
	const auto OriginalDistances=Data.Distances;
	TArray<int32> Parent,Component;
	TArray<bool> Locked;
	TArray<EProxyLock> LockReason;
	Locked.Init(false,Count); LockReason.Init(EProxyLock::None,Count);
	// Pinned particles stay unless the swing reduces them (Reduce Pinned Vertices); then the edge loop keeps the pinned front.
	auto Reduces=[&Settings](int32 Group) { return Settings.IsValidIndex(Group) && Settings[Group] && Settings[Group]->bEnableReduction; };
	auto ReducesPinned=[&](int32 Group) { return Reduces(Group) && Settings[Group]->bReducePinnedVertices; };
	for (int32 I=0; I<Count; ++I)
	{
		Parent.Add(I); Component.Add(I); Locked[I]=Original[I].Mask<=0 && !ReducesPinned(Original[I].Group);
		if (Locked[I]) LockReason[I]=EProxyLock::Pinned;
	}
	auto Root=[](TArray<int32>& Set,int32 I) { while (Set[I]!=I) { Set[I]=Set[Set[I]]; I=Set[I]; } return I; };
	for (const auto& T:Data.Triangles) for (int32 K=1; K<3; ++K) Component[Root(Component,T[K])]=Root(Component,T[0]);
	// Preserve tether anchors. Stitched vertices may collapse (Reduce Stitched Vertices): a stitch only joins two pieces, a
	// collapse stays inside one piece, and the distance rebuild below moves each stitch to the surviving particles at their
	// reference distance. With the option off, both ends of every stitch (a distance off the triangle surface) stay.
	auto Lock=[&](int32 I, EProxyLock Reason) { if (!Locked[I]) LockReason[I]=Reason; Locked[I]=true; };
	for (const auto& P:Original) if (P.TetherAnchor!=INDEX_NONE) Lock(P.TetherAnchor, EProxyLock::Tether);
	{
		TSet<uint64> SurfaceEdges;
		for (const auto& T:Data.Triangles) for (int32 K=0; K<3; ++K) SurfaceEdges.Add(EdgeKey(T[K],T[(K+1)%3]));
		for (const auto& E:OriginalDistances)
		{
			const UChiffonSetting* Setting = Settings.IsValidIndex(Original[E.A].Group) ? Settings[Original[E.A].Group] : nullptr;
			if (Setting && !Setting->bReduceStitchedVertices && !SurfaceEdges.Contains(EdgeKey(E.A,E.B))) { Lock(E.A, EProxyLock::Stitch); Lock(E.B, EProxyLock::Stitch); }
		}
	}
	TArray<FIntVector> Triangles=Data.Triangles;
	// Block counts of the last round, per group: they say what stopped the reduction.
	TArray<TArray<int32>> Blocks;
	Blocks.SetNum(Settings.Num());
	int32 Rounds=0;
	bool bRoundCap=false;
	for (int32 Round=0; Round<64; ++Round)
	{
		++Rounds;
		for (auto& Group:Blocks) Group.Init(0, int32(EProxyBlock::Count));
		auto Block=[&](int32 Group, EProxyBlock Reason) { if (Blocks.IsValidIndex(Group)) ++Blocks[Group][int32(Reason)]; };
		auto LockBlock=[&](int32 A, int32 B)
		{
			const EProxyLock L = LockReason[Locked[A] ? A : B];
			return L==EProxyLock::Tether ? EProxyBlock::Tether : L==EProxyLock::Stitch ? EProxyBlock::Stitch : EProxyBlock::Pinned;
		};
		TMap<uint64,FProxyEdge> Edges;
		TArray<TSet<int32>> Neighbors; Neighbors.SetNum(Count);
		TArray<TArray<int32>> Faces; Faces.SetNum(Count);
		for (int32 F=0; F<Triangles.Num(); ++F)
		{
			const auto& T=Triangles[F];
			for (int32 K=0; K<3; ++K)
			{
				const int32 A=T[K],B=T[(K+1)%3];
				FProxyEdge& E=Edges.FindOrAdd(EdgeKey(A,B)); E.A=FMath::Min(A,B); E.B=FMath::Max(A,B); E.Faces.Add(F);
				Neighbors[A].Add(B); Neighbors[B].Add(A); Faces[A].Add(F);
			}
		}
		TArray<bool> Boundary; Boundary.Init(false,Count);
		// Open edges (one face) per vertex, for collapsing along hems; a vertex on a non-manifold edge is never moved.
		TArray<TArray<int32, TInlineAllocator<2>>> OpenNeighbors; OpenNeighbors.SetNum(Count);
		TArray<bool> Junction; Junction.Init(false,Count);
		for (const auto& Pair:Edges)
		{
			const FProxyEdge& E=Pair.Value;
			if (E.Faces.Num()==2) continue;
			Boundary[E.A]=true; Boundary[E.B]=true;
			if (E.Faces.Num()==1) { OpenNeighbors[E.A].Add(E.B); OpenNeighbors[E.B].Add(E.A); }
			else { Junction[E.A]=true; Junction[E.B]=true; }
		}
		TArray<uint64> Order; Edges.GetKeys(Order);
		Order.Sort([&](uint64 L,uint64 R)
		{
			const auto& A=Edges[L]; const auto& B=Edges[R];
			const float DL=FVector3f::DistSquared(Original[A.A].Position,Original[A.B].Position);
			const float DR=FVector3f::DistSquared(Original[B.A].Position,Original[B.B].Position);
			return DL==DR ? L<R : DL<DR;
		});
		TSet<int32> Touched; int32 Collapsed=0;
		for (uint64 OrderKey:Order)
		{
			const auto& E=Edges[OrderKey]; int32 A=E.A,B=E.B;
			const int32 EdgeGroup = Original[A].Group;
			if (!Reduces(EdgeGroup)) continue;
			if (Locked[A] || Locked[B]) { Block(EdgeGroup, LockBlock(A, B)); continue; }
			// Reduced pinned particles merge only with each other, and B, which disappears, must touch no free particle:
			// a free particle merged into a pinned one would be held to the skin, and the front must keep its anchors.
			{
				const bool bPinnedA=Original[A].Mask<=0, bPinnedB=Original[B].Mask<=0;
				if (bPinnedA!=bPinnedB) { Block(EdgeGroup, EProxyBlock::Pinned); continue; }
				if (bPinnedB)
				{
					auto IsFront=[&](int32 V) { for (int32 N:Neighbors[V]) if (Original[N].Mask>0) return true; return false; };
					// Keep whichever end is on the front.
					if (IsFront(B)) { if (IsFront(A)) { Block(EdgeGroup, EProxyBlock::PinnedFront); continue; } Swap(A,B); }
				}
			}
			// An open edge collapses along itself (Reduce Open Edges): B moves onto A, so the hem loses B and keeps A.
			bool bOpenEdge=false;
			if (Boundary[A] || Boundary[B])
			{
				const UChiffonSetting* EdgeSetting = Settings.IsValidIndex(EdgeGroup) ? Settings[EdgeGroup] : nullptr;
				if (!EdgeSetting || !EdgeSetting->bReduceOpenEdges || E.Faces.Num()!=1) { Block(EdgeGroup, EProxyBlock::Boundary); continue; }
				// Both ends on one simple open loop: exactly two open edges each, no non-manifold edge.
				if (Junction[A] || Junction[B] || OpenNeighbors[A].Num()!=2 || OpenNeighbors[B].Num()!=2) { Block(EdgeGroup, EProxyBlock::OpenEdgeJoint); continue; }
				const int32 C = OpenNeighbors[B][0]==A ? OpenNeighbors[B][1] : OpenNeighbors[B][0];
				const int32 AOther = OpenNeighbors[A][0]==B ? OpenNeighbors[A][1] : OpenNeighbors[A][0];
				// A three-vertex hole would close into a two-edge loop.
				if (C==AOther) { Block(EdgeGroup, EProxyBlock::Link); continue; }
				// The open edge turns at B by at most the swing's angle, so corners stay.
				const FVector3f In=(Original[B].Position-Original[A].Position).GetSafeNormal();
				const FVector3f Out=(Original[C].Position-Original[B].Position).GetSafeNormal();
				const float MaxTurn = FMath::IsFinite(EdgeSetting->OpenEdgeMaxTurnAngle) ? FMath::Clamp(EdgeSetting->OpenEdgeMaxTurnAngle, 0.f, 90.f) : 0.f;
				if (In.IsNearlyZero() || Out.IsNearlyZero() || FVector3f::DotProduct(In,Out) < FMath::Cos(FMath::DegreesToRadians(MaxTurn))) { Block(EdgeGroup, EProxyBlock::Corner); continue; }
				bOpenEdge=true;
			}
			else if (E.Faces.Num()!=2) { Block(EdgeGroup, EProxyBlock::NonManifold); continue; }
			if (Touched.Contains(A) || Touched.Contains(B)) { Block(EdgeGroup, EProxyBlock::Neighbor); continue; }
			if (Original[A].Group!=Original[B].Group) { Block(EdgeGroup, EProxyBlock::CrossGroup); continue; }
			const int32 Group = Original[A].Group;
			const UChiffonSetting* Setting = Settings[Group];
			if (!Setting) continue;
			const float MaskPercent = FMath::IsFinite(Setting->SimulationMaskTolerancePercent) ? FMath::Clamp(Setting->SimulationMaskTolerancePercent, 0.f, 100.f) : 0.f;
			const float MaskTolerance = FMath::Lerp(0.05f, 1.0f, MaskPercent / 100.f);
			if (FMath::Abs(Original[A].Mask - Original[B].Mask) > MaskTolerance) { Block(Group, EProxyBlock::Mask); continue; }
			if (Remaining[Group] <= Targets[Group]) { Block(Group, EProxyBlock::Target); continue; }
			// Link condition: only the opposite corners of the edge's faces (two inside, one on an open edge) may be shared neighbors.
			int32 Shared=0; for (int32 V:Neighbors[A]) Shared+=Neighbors[B].Contains(V)?1:0;
			if (Shared!=(bOpenEdge ? 1 : 2)) { Block(Group, EProxyBlock::Link); continue; }
			bool Safe=true;
			// A face of B that becomes a face A already has (a closed piece collapsing to a tetrahedron) would leave a
			// two-sided pillow whose hinge repeats a vertex.
			TSet<FIntVector> FacesOfA;
			bool bDuplicate=false;
			for (int32 F:Faces[A]) FacesOfA.Add(FaceKey(Triangles[F]));
			for (int32 F:Faces[B])
			{
				const auto& T=Triangles[F]; if (T.X==A || T.Y==A || T.Z==A) continue;
				FIntVector Next=T; for (int32 K=0; K<3; ++K) if (Next[K]==B) Next[K]=A;
				if (FacesOfA.Contains(FaceKey(Next))) { Safe=false; bDuplicate=true; break; }
				const FVector3f OldN=FVector3f::CrossProduct(Original[T.Y].Position-Original[T.X].Position,Original[T.Z].Position-Original[T.X].Position);
				const FVector3f NewN=FVector3f::CrossProduct(Original[Next.Y].Position-Original[Next.X].Position,Original[Next.Z].Position-Original[Next.X].Position);
				if (NewN.SizeSquared()<SMALL_NUMBER || FVector3f::DotProduct(OldN,NewN)<0.5f*OldN.Size()*NewN.Size()) { Safe=false; break; }
			}
			if (!Safe) { Block(Group, bDuplicate ? EProxyBlock::Duplicate : EProxyBlock::Flip); continue; }
			Parent[B]=A;
			Touched.Add(A); Touched.Add(B); for (int32 V:Neighbors[A]) Touched.Add(V); for (int32 V:Neighbors[B]) Touched.Add(V);
			--Remaining[Group];
			++Collapsed;
		}
		if (!Collapsed) break;
		bRoundCap = Round == 63;
		TArray<FIntVector> Next;
		for (auto T:Triangles)
		{
			for (int32 K=0; K<3; ++K) T[K]=Root(Parent,T[K]);
			if (T.X!=T.Y && T.Y!=T.Z && T.Z!=T.X) Next.Add(T);
		}
		Triangles=MoveTemp(Next);
	}
	// One line per reducing group: particles before and after, and why the last round's edges stayed.
	{
		TArray<int32> Before; Before.Init(0, Settings.Num());
		for (const auto& P:Original) ++Before[P.Group];
		TArray<int32> After; After.Init(0, Settings.Num());
		for (int32 I=0; I<Count; ++I) if (Root(Parent,I)==I) ++After[Original[I].Group];
		// Pinned particles left, and how many touch only pinned particles off any open edge: those could merge without
		// changing the pinned front that free particles hang from.
		TArray<int32> PinnedLeft, PinnedInner; PinnedLeft.Init(0, Settings.Num()); PinnedInner.Init(0, Settings.Num());
		{
			TArray<bool> FreeNeighbor; FreeNeighbor.Init(false, Count);
			TMap<uint64,int32> FaceCount;
			for (const auto& T:Triangles) for (int32 K=0; K<3; ++K)
			{
				const int32 A=T[K], B=T[(K+1)%3];
				++FaceCount.FindOrAdd(EdgeKey(A,B));
				if (Original[B].Mask>0) FreeNeighbor[A]=true;
				if (Original[A].Mask>0) FreeNeighbor[B]=true;
			}
			TArray<bool> OnOpenEdge; OnOpenEdge.Init(false, Count);
			for (const auto& Pair:FaceCount) if (Pair.Value!=2) { OnOpenEdge[uint32(Pair.Key>>32)]=true; OnOpenEdge[uint32(Pair.Key)]=true; }
			for (int32 I=0; I<Count; ++I) if (Root(Parent,I)==I && Original[I].Mask<=0)
			{
				++PinnedLeft[Original[I].Group];
				if (!FreeNeighbor[I] && !OnOpenEdge[I]) ++PinnedInner[Original[I].Group];
			}
		}
		for (int32 Group=0; Group<Settings.Num(); ++Group)
		{
			const UChiffonSetting* Setting = Settings[Group];
			if (!Setting || !Setting->bEnableReduction) continue;
			if (Before[Group] <= Targets[Group]) continue;
			FString Reasons;
			for (int32 R=0; R<int32(EProxyBlock::Count); ++R) Reasons += FString::Printf(TEXT(" %s=%d"), ProxyBlockNames[R], Blocks[Group][R]);
			UE_LOG(LogChiffonProxy, Display, TEXT("Proxy group=%d (%s) particles=%d->%d target=%d rounds=%d roundCap=%d pinnedLeft=%d pinnedInner=%d blocked:%s"),
				Group, *Setting->GetName(), Before[Group], After[Group], Targets[Group], Rounds, bRoundCap ? 1 : 0, PinnedLeft[Group], PinnedInner[Group], *Reasons);
		}
	}
	TArray<int32> Remap; Remap.Init(INDEX_NONE,Count);
	TArray<FChiffonParticle> Particles;
	for (int32 I=0; I<Count; ++I) if (Root(Parent,I)==I) { Remap[I]=Particles.Add(Original[I]); }
	if (Particles.Num()==Count) return true;
	for (int32 I=0; I<Count; ++I) Remap[I]=Remap[Root(Parent,I)];
	for (auto& P:Particles) if (P.TetherAnchor!=INDEX_NONE) P.TetherAnchor=Remap[P.TetherAnchor];
	for (auto& T:Triangles) for (int32 K=0; K<3; ++K) T[K]=Remap[T[K]];
	// A removed particle follows the closest remaining triangle of its own piece.
	TMap<int32,TArray<int32>> PieceTriangles;
	for (int32 F=0; F<Triangles.Num(); ++F) PieceTriangles.FindOrAdd(Root(Component,OriginalMap[Particles[Triangles[F].X].RenderVertex])).Add(F);
	TMap<int32,TUniquePtr<FTriangleTree>> Trees;
	for (auto& Pair:PieceTriangles) Trees.Add(Pair.Key,MakeUnique<FTriangleTree>(Particles,Triangles,MoveTemp(Pair.Value)));
	TArray<FIntVector> Bindings; Bindings.SetNum(Count);
	TArray<FVector3f> Weights; Weights.SetNum(Count);
	for (int32 I=0; I<Count; ++I)
	{
		const int32 P=Remap[I]; Bindings[I]=FIntVector(P,P,P); Weights[I]=FVector3f(1,0,0);
		if (Root(Parent,I)==I) continue;
		const TUniquePtr<FTriangleTree>* Tree=Trees.Find(Root(Component,I));
		FVector3f W=FVector3f::ZeroVector;
		const int32 Nearest=Tree ? (*Tree)->Nearest(Original[I].Position,W) : INDEX_NONE;
		if (Nearest!=INDEX_NONE) { Bindings[I]=Triangles[Nearest]; Weights[I]=W; }
	}
	Data.RenderNormalGroups=OriginalMap;
	Data.RenderBindingParticles.SetNum(OriginalMap.Num()); Data.RenderBindingWeights.SetNum(OriginalMap.Num());
	for (int32 V=0; V<OriginalMap.Num(); ++V)
	{
		const int32 I=OriginalMap[V];
		if (I<0) { Data.RenderBindingParticles[V]=FIntVector(0,0,0); Data.RenderBindingWeights[V]=FVector4f(0,0,0,0); continue; }
		Data.RenderToParticle[V]=Remap[I]; Data.RenderBindingParticles[V]=Bindings[I]; Data.RenderBindingWeights[V]=FVector4f(Weights[I],Original[I].Mask);
	}
	Data.Particles=MoveTemp(Particles); Data.Triangles=MoveTemp(Triangles);
	Data.GroupParticleCounts.Init(0,Settings.Num()); for (const auto& P:Data.Particles) ++Data.GroupParticleCounts[P.Group];
	Data.Distances.Reset(); Data.Bends.Reset();
	TSet<uint64> Seen;
	for (const auto& E:OriginalDistances)
	{
		const int32 A=Remap[E.A],B=Remap[E.B]; if (A==B || Seen.Contains(EdgeKey(A,B))) continue;
		const float L=FVector3f::Distance(Data.Particles[A].Position,Data.Particles[B].Position); if (L<=SMALL_NUMBER) continue;
		Seen.Add(EdgeKey(A,B)); FChiffonDistanceConstraint C; C.A=A; C.B=B; C.RestLength=L; Data.Distances.Add(C);
	}
	FHingeBuilder Hinges;
	for (const auto& T:Data.Triangles) Hinges.Add(T);
	Hinges.AppendBends(Data.Particles,Data.Bends);
	return true;
}
