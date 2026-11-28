#include "ChiffonRemesh.h"
#include "ChiffonCookCache.h"
#include "ChiffonSetting.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAABBTree3.h"
#include "QueueRemesher.h"
#include "MeshConstraintsUtil.h"
#include "ProjectionTargets.h"
#include "Algo/Count.h"

DEFINE_LOG_CATEGORY_STATIC(LogChiffonRemesh, Log, All);

using namespace UE::Geometry;

namespace
{
uint64 EdgeKey(int32 A, int32 B) { return (uint64(uint32(FMath::Min(A, B))) << 32) | uint32(FMath::Max(A, B)); }

/** Barycentric weights of the point of triangle ABC closest to P. */
FVector3f ClosestWeights(const FVector3f& P, const FVector3f& A, const FVector3f& B, const FVector3f& C)
{
	const FVector3f AB = B - A, AC = C - A, AP = P - A;
	const float D1 = FVector3f::DotProduct(AB, AP), D2 = FVector3f::DotProduct(AC, AP);
	if (D1 <= 0 && D2 <= 0) return FVector3f(1, 0, 0);
	const FVector3f BP = P - B;
	const float D3 = FVector3f::DotProduct(AB, BP), D4 = FVector3f::DotProduct(AC, BP);
	if (D3 >= 0 && D4 <= D3) return FVector3f(0, 1, 0);
	const float VC = D1 * D4 - D3 * D2;
	if (VC <= 0 && D1 >= 0 && D3 <= 0) { const float V = D1 / (D1 - D3); return FVector3f(1 - V, V, 0); }
	const FVector3f CP = P - C;
	const float D5 = FVector3f::DotProduct(AB, CP), D6 = FVector3f::DotProduct(AC, CP);
	if (D6 >= 0 && D5 <= D6) return FVector3f(0, 0, 1);
	const float VB = D5 * D2 - D1 * D6;
	if (VB <= 0 && D2 >= 0 && D6 <= 0) { const float W = D2 / (D2 - D6); return FVector3f(1 - W, 0, W); }
	const float VA = D3 * D6 - D5 * D4;
	if (VA <= 0 && D4 - D3 >= 0 && D5 - D6 >= 0) { const float W = (D4 - D3) / ((D4 - D3) + (D5 - D6)); return FVector3f(0, 1 - W, W); }
	const float Den = 1.f / FMath::Max(VA + VB + VC, 1.e-20f);
	return FVector3f(1 - (VB + VC) * Den, VB * Den, VC * Den);
}

/** Along the first edge, across it, along the normal: the frame the shaders build from the same three points. */
bool TriangleFrame(const FVector3f& A, const FVector3f& B, const FVector3f& C, FVector3f& E, FVector3f& Across, FVector3f& N)
{
	E = B - A; N = FVector3f::CrossProduct(E, C - A);
	if (E.SizeSquared() < 1.e-12f || N.SizeSquared() < 1.e-16f) return false;
	E.Normalize(); N.Normalize();
	Across = FVector3f::CrossProduct(N, E);
	return true;
}

/** Uniform grid of points or triangles for nearest queries, searched in growing shells of cells. */
struct FProxyGrid
{
	float Cell = 1;
	TMap<FIntVector, TArray<int32>> Cells;
	FIntVector Key(const FVector3f& P) const { return FIntVector(FMath::FloorToInt(P.X / Cell), FMath::FloorToInt(P.Y / Cell), FMath::FloorToInt(P.Z / Cell)); }
	void Add(int32 Item, const FVector3f& Low, const FVector3f& High)
	{
		const FIntVector L = Key(Low), H = Key(High);
		for (int32 X = L.X; X <= H.X; ++X) for (int32 Y = L.Y; Y <= H.Y; ++Y) for (int32 Z = L.Z; Z <= H.Z; ++Z) Cells.FindOrAdd(FIntVector(X, Y, Z)).Add(Item);
	}
	/** Item of least squared distance (Distance returns a negative value to skip one); INDEX_NONE when none is within MaxShell. */
	int32 Nearest(const FVector3f& P, TFunctionRef<float(int32)> Distance, int32 MaxShell = 16) const
	{
		const FIntVector Center = Key(P);
		int32 Best = INDEX_NONE; float BestDistance = TNumericLimits<float>::Max();
		for (int32 Shell = 0; Shell <= MaxShell; ++Shell)
		{
			for (int32 X = -Shell; X <= Shell; ++X) for (int32 Y = -Shell; Y <= Shell; ++Y) for (int32 Z = -Shell; Z <= Shell; ++Z)
			{
				if (FMath::Max3(FMath::Abs(X), FMath::Abs(Y), FMath::Abs(Z)) != Shell) continue;
				const TArray<int32>* Items = Cells.Find(Center + FIntVector(X, Y, Z));
				if (!Items) continue;
				for (int32 Item : *Items)
				{
					const float D = Distance(Item);
					if (D >= 0 && (D < BestDistance || (D == BestDistance && Item < Best))) { Best = Item; BestDistance = D; }
				}
			}
			// Anything in the next shell is at least Shell cells away.
			if (Best != INDEX_NONE && BestDistance <= FMath::Square(Shell * Cell)) break;
		}
		return Best;
	}
};

struct FRemeshParticle
{
	FChiffonParticle Particle;
	FIntVector SkinVertices = FIntVector(0, 0, 0);
	FVector3f SkinWeights = FVector3f(1, 0, 0);
	int32 Component = INDEX_NONE;
	/** Source particle with the largest weight: the tether is inherited from it. */
	int32 Main = INDEX_NONE;
};

/** One connected piece of a swing's source mesh, with its own surface to project onto. */
struct FRemeshPiece
{
	int32 Component = INDEX_NONE;
	/** Source particles (swing-local ids), indexed by the piece mesh's vertex ids. */
	TArray<int32> Vertices;
	double Area = 0;
	/** Particles of this piece after the edge collapse: what the piece costs when it is not remeshed. */
	int32 CollapsedCount = 0;
	FDynamicMesh3 Mesh;
	TUniquePtr<FDynamicMeshAABBTree3> Spatial;
	FDynamicMesh3 Result;
	bool bRemeshed = false;
};

/** One swing: the new particles and triangles of its remeshed pieces (swing-local ids). */
struct FRemeshGroup
{
	TArray<FRemeshParticle> Particles;
	TArray<FIntVector> Triangles;
	TArray<int32> TriangleComponents;
	TSet<int32> RemeshedComponents;
	float EdgeLength = 0;
	int32 Target = 0, Attempts = 0, Pieces = 0, Count = 0;
};

void SetupRemesher(FQueueRemesher& Remesher, FDynamicMesh3& Work, double Length)
{
	Remesher.SetTargetEdgeLength(Length);
	Remesher.bEnableSplits = Remesher.bEnableFlips = Remesher.bEnableCollapses = Remesher.bEnableSmoothing = true;
	Remesher.SmoothSpeedT = 0.25;
	Remesher.SmoothType = FRemesher::ESmoothTypes::Uniform;
	Remesher.FlipMetric = FRemesher::EFlipMetric::OptimalValence;
	Remesher.bPreventNormalFlips = true;
	Remesher.bPreventTinyTriangles = true;
	Remesher.ProjectionMode = FRemesher::ETargetProjectionMode::AfterRefinement;
	Remesher.bEnableParallelProjection = Remesher.bEnableParallelSmooth = false;
	Remesher.MaxRemeshIterations = 30;
	FMeshConstraints Constraints;
	// Open edges (hems, cuts) are resampled along themselves, and their corners stay.
	FMeshConstraintsUtil::ConstrainAllBoundariesAndSeams(Constraints, Work, EEdgeRefineFlags::NoFlip, EEdgeRefineFlags::NoConstraint,
		EEdgeRefineFlags::NoConstraint, true, true, true, false);
	FMeshConstraintsUtil::SetBoundaryConstraintsWithProjection(Constraints, FMeshConstraintsUtil::EBoundaryType::Mesh, Work, 45.0);
	Remesher.SetExternalConstraints(MoveTemp(Constraints));
}

/**
 * Remeshes the pieces of one swing that gain from it. A piece is remeshed when the new mesh has fewer particles than
 * its collapsed version and every free source vertex stays within one new edge length of the new surface (detail
 * smaller than the triangles rides on them through the render binding; this catches strips and tubes narrower than the
 * triangles, which collapse). Other pieces keep the collapse result.
 */
bool RemeshGroup(const FChiffonCookedData& Source, const TArray<int32>& Ids, const TArray<int32>& Local, const TArray<int32>& CollapsedPerComponent,
	const TArray<int32>& Component, float Percent, int32 Group, FRemeshGroup& Out)
{
	const TArray<FChiffonParticle>& Old = Source.Particles;
	// Each piece is remeshed on its own surface: projecting onto the whole swing would pull a layer onto the one under it.
	TArray<FRemeshPiece> Pieces;
	TMap<int32, int32> PieceOf;
	TArray<int32> PieceVertex; PieceVertex.Init(INDEX_NONE, Ids.Num());
	double Area = 0;
	for (const FIntVector& T : Source.Triangles)
	{
		if (Old[T.X].Group != Group) continue;
		const FIntVector Tri(Local[T.X], Local[T.Y], Local[T.Z]);
		int32& PieceIndex = PieceOf.FindOrAdd(Component[Tri.X], INDEX_NONE);
		if (PieceIndex == INDEX_NONE)
		{
			PieceIndex = Pieces.AddDefaulted();
			Pieces[PieceIndex].Component = Component[Tri.X];
			Pieces[PieceIndex].CollapsedCount = CollapsedPerComponent[Component[Tri.X]];
		}
		FRemeshPiece& Piece = Pieces[PieceIndex];
		FIndex3i PieceTri;
		for (int32 K = 0; K < 3; ++K)
		{
			if (PieceVertex[Tri[K]] == INDEX_NONE) { PieceVertex[Tri[K]] = Piece.Mesh.AppendVertex(FVector3d(Old[Ids[Tri[K]]].Position)); Piece.Vertices.Add(Tri[K]); }
			PieceTri[K] = PieceVertex[Tri[K]];
		}
		// Triangles on non-manifold edges stay out of the piece surface; their vertices still bind to it.
		if (Piece.Mesh.AppendTriangle(PieceTri) < 0) continue;
		const double TriangleArea = VectorUtil::Area(Piece.Mesh.GetVertex(PieceTri.A), Piece.Mesh.GetVertex(PieceTri.B), Piece.Mesh.GetVertex(PieceTri.C));
		Piece.Area += TriangleArea; Area += TriangleArea;
	}
	Out.Pieces = Pieces.Num();
	if (Pieces.IsEmpty() || Area <= UE_DOUBLE_SMALL_NUMBER) return false;
	for (FRemeshPiece& Piece : Pieces) Piece.Spatial = MakeUnique<FDynamicMeshAABBTree3>(&Piece.Mesh);
	Out.Target = FMath::Max(3, FMath::CeilToInt(Ids.Num() * (1.0 - FMath::Clamp(double(Percent), 0.0, 95.0) / 100.0)));
	// Vertices of an even mesh of edge L: about 2 A / (sqrt(3) L^2). The open edges add some; the loop corrects for them.
	double Length = FMath::Sqrt(2.0 * Area / (FMath::Sqrt(3.0) * Out.Target));
	const double FirstLength = Length;
	int32 BestCount = INDEX_NONE;
	double BestLength = Length;
	TArray<FDynamicMesh3> BestResults; TArray<bool> BestRemeshed;
	auto RemeshPiece = [&](FRemeshPiece& Piece, double L, int32& NewCount)
	{
		Piece.Result = Piece.Mesh;
		FQueueRemesher Remesher(&Piece.Result);
		SetupRemesher(Remesher, Piece.Result, L);
		FMeshProjectionTarget Target(&Piece.Mesh, Piece.Spatial.Get());
		Remesher.SetProjectionTarget(&Target);
		Remesher.BasicRemeshPass();
		NewCount = 0;
		for (int32 V : Piece.Result.VertexIndicesItr()) NewCount += Piece.Result.GetVtxTriangleCount(V) > 0 ? 1 : 0;
		if (NewCount < 3 || NewCount >= Piece.CollapsedCount) return false;
		FDynamicMeshAABBTree3 ResultSpatial(&Piece.Result);
		for (int32 V : Piece.Mesh.VertexIndicesItr())
		{
			if (!(Old[Ids[Piece.Vertices[V]]].Mask > 0)) continue; // pinned vertices render on their skin
			double DistanceSquared = 0;
			if (ResultSpatial.FindNearestTriangle(Piece.Mesh.GetVertex(V), DistanceSquared) < 0 || DistanceSquared > L * L) return false;
		}
		return true;
	};
	for (int32 Attempt = 0; Attempt < 5; ++Attempt)
	{
		++Out.Attempts;
		int32 Count = 0, Collapsed = 0;
		for (FRemeshPiece& Piece : Pieces)
		{
			int32 NewCount = 0;
			// A piece smaller than a few new triangles is not remeshed.
			Piece.bRemeshed = Piece.Mesh.VertexCount() >= 12 && Piece.Area >= 2.0 * FMath::Sqrt(3.0) / 4.0 * Length * Length && RemeshPiece(Piece, Length, NewCount);
			if (Piece.bRemeshed) Count += NewCount;
			else { Count += Piece.CollapsedCount; Collapsed += Piece.CollapsedCount; Piece.Result.Clear(); }
		}
		UE_LOG(LogChiffonRemesh, Verbose, TEXT("Remesh group=%d attempt=%d edge=%.2fcm count=%d target=%d collapsed=%d"), Group, Attempt, Length, Count, Out.Target, Collapsed);
		if (BestCount == INDEX_NONE || FMath::Abs(Count - Out.Target) < FMath::Abs(BestCount - Out.Target))
		{
			BestCount = Count; BestLength = Length;
			BestResults.Reset(); BestRemeshed.Reset();
			for (FRemeshPiece& Piece : Pieces) { BestResults.Add(MoveTemp(Piece.Result)); BestRemeshed.Add(Piece.bRemeshed); }
		}
		if (FMath::Abs(Count - Out.Target) <= Out.Target / 10) break;
		// Only the remeshed part responds to the edge length. When no piece gains yet, or the collapsed pieces alone are
		// over the target, larger triangles let more pieces gain. The length stays within four times the first estimate.
		const int32 Remeshed = Count - Collapsed, Wanted = Out.Target - Collapsed;
		const double Scale = Remeshed <= 0 || Wanted <= 0 ? (Count > Out.Target ? 1.5 : 1.0) : FMath::Sqrt(double(Remeshed) / Wanted);
		const double Next = FMath::Clamp(Length * Scale, 0.25 * FirstLength, 4.0 * FirstLength);
		if (FMath::IsNearlyEqual(Next, Length, 1.e-3 * Length)) break;
		Length = Next;
	}
	Out.EdgeLength = float(BestLength);
	Out.Count = BestCount;
	// Each new vertex lies on a source triangle of its piece: its skin target, mask and rest position blend that
	// triangle's corners.
	for (int32 PieceIndex = 0; PieceIndex < Pieces.Num(); ++PieceIndex)
	{
		if (!BestRemeshed[PieceIndex]) continue;
		const FRemeshPiece& Piece = Pieces[PieceIndex];
		const FDynamicMesh3& Mesh = BestResults[PieceIndex];
		Out.RemeshedComponents.Add(Piece.Component);
		TMap<int32, int32> NewIds;
		for (int32 V : Mesh.VertexIndicesItr())
		{
			if (Mesh.GetVtxTriangleCount(V) <= 0) continue;
			double DistanceSquared = 0;
			const int32 Tri = Piece.Spatial->FindNearestTriangle(Mesh.GetVertex(V), DistanceSquared);
			if (Tri < 0) return false;
			const FIndex3i Corners = Piece.Mesh.GetTriangle(Tri);
			const int32 CornerIds[3] = {Ids[Piece.Vertices[Corners.A]], Ids[Piece.Vertices[Corners.B]], Ids[Piece.Vertices[Corners.C]]};
			const FChiffonParticle* C[3] = {&Old[CornerIds[0]], &Old[CornerIds[1]], &Old[CornerIds[2]]};
			const FVector3f W = ClosestWeights(FVector3f(Mesh.GetVertex(V)), C[0]->Position, C[1]->Position, C[2]->Position);
			FRemeshParticle P;
			P.Component = Piece.Component;
			P.Particle.Group = Group;
			P.Particle.Position = C[0]->Position * W.X + C[1]->Position * W.Y + C[2]->Position * W.Z;
			P.Particle.Mask = FMath::Clamp(C[0]->Mask * W.X + C[1]->Mask * W.Y + C[2]->Mask * W.Z, 0.f, 1.f);
			P.Particle.PresetMask = FMath::Clamp(C[0]->PresetMask * W.X + C[1]->PresetMask * W.Y + C[2]->PresetMask * W.Z, 0.f, 1.f);
			P.Particle.PinDistance = FMath::Max3(C[0]->PinDistance, C[1]->PinDistance, C[2]->PinDistance) < 1.e19f
				? FMath::Max(0.f, C[0]->PinDistance * W.X + C[1]->PinDistance * W.Y + C[2]->PinDistance * W.Z) : 1.e20f;
			P.SkinVertices = FIntVector(C[0]->RenderVertex, C[1]->RenderVertex, C[2]->RenderVertex);
			P.SkinWeights = W;
			P.Main = W.X >= W.Y && W.X >= W.Z ? CornerIds[0] : (W.Y >= W.Z ? CornerIds[1] : CornerIds[2]);
			NewIds.Add(V, Out.Particles.Add(P));
		}
		for (int32 T : Mesh.TriangleIndicesItr())
		{
			const FIndex3i Tri = Mesh.GetTriangle(T);
			const int32* A = NewIds.Find(Tri.A); const int32* B = NewIds.Find(Tri.B); const int32* C = NewIds.Find(Tri.C);
			if (!A || !B || !C || *A == *B || *B == *C || *C == *A) continue;
			Out.Triangles.Emplace(*A, *B, *C);
			Out.TriangleComponents.Add(Piece.Component);
		}
	}
	return true;
}
}

bool BuildChiffonRemesh(FChiffonCookedData& Data, const FChiffonCookedData& Source, const TArray<UChiffonSetting*>& Settings, FString& Error)
{
	TArray<bool> Remesh; Remesh.Init(false, Settings.Num());
	bool bAny = false;
	for (int32 G = 0; G < Settings.Num(); ++G)
	{
		const UChiffonSetting* S = Settings[G];
		if (!S || S->IsFollower() || !S->RemeshesMesh() || !(S->SimulationReductionPercent > 0)) continue;
		Remesh[G] = true; bAny = true;
	}
	if (!bAny || Data.Particles.IsEmpty()) return true;
	const int32 VCount = Data.RenderToParticle.Num();
	if (Source.RenderToParticle.Num() != VCount) { Error = TEXT("Remesh: source and collapsed cook disagree"); return false; }
	// Data is the collapsed cook (the collapse reduction runs on every reduced swing); Source is the cook before it.
	const TArray<FChiffonParticle> Old = Data.Particles;
	const TArray<FChiffonParticle>& SourceParticles = Source.Particles;
	if (Data.RenderBindingParticles.IsEmpty())
	{
		// The collapse removed nothing: every render vertex is bound to its own particle.
		Data.OriginalParticleCount = SourceParticles.Num();
		Data.RenderBindingParticles.SetNum(VCount); Data.RenderBindingWeights.SetNum(VCount); Data.RenderNormalGroups.SetNum(VCount);
		for (int32 V = 0; V < VCount; ++V)
		{
			const int32 P = Data.RenderToParticle[V];
			Data.RenderBindingParticles[V] = P < 0 ? FIntVector(0, 0, 0) : FIntVector(P, P, P);
			Data.RenderBindingWeights[V] = P < 0 ? FVector4f(0, 0, 0, 0) : FVector4f(1, 0, 0, Old[P].Mask);
			Data.RenderNormalGroups[V] = Source.RenderToParticle[V];
		}
	}
	if (Data.RenderBindingParticles.Num() != VCount || Data.RenderBindingWeights.Num() != VCount || Data.RenderNormalGroups.Num() != VCount)
	{ Error = TEXT("Remesh: invalid render bindings"); return false; }

	// Source particles per swing, and their connected pieces (by triangles).
	TArray<int32> Local; Local.Init(INDEX_NONE, SourceParticles.Num());
	TArray<TArray<int32>> Ids; Ids.SetNum(Settings.Num());
	for (int32 I = 0; I < SourceParticles.Num(); ++I)
		if (Remesh.IsValidIndex(SourceParticles[I].Group) && Remesh[SourceParticles[I].Group]) Local[I] = Ids[SourceParticles[I].Group].Add(I);
	TArray<TArray<int32>> Components; Components.SetNum(Settings.Num());
	for (int32 G = 0; G < Settings.Num(); ++G) if (Remesh[G])
	{
		TArray<int32>& Component = Components[G];
		Component.SetNum(Ids[G].Num());
		for (int32 I = 0; I < Component.Num(); ++I) Component[I] = I;
	}
	auto Root = [](TArray<int32>& Set, int32 I) { while (Set[I] != I) { Set[I] = Set[Set[I]]; I = Set[I]; } return I; };
	for (const FIntVector& T : Source.Triangles)
	{
		const int32 G = SourceParticles[T.X].Group;
		if (!Remesh.IsValidIndex(G) || !Remesh[G]) continue;
		TArray<int32>& Component = Components[G];
		Component[Root(Component, Local[T.Y])] = Root(Component, Local[T.X]);
		Component[Root(Component, Local[T.Z])] = Root(Component, Local[T.X]);
	}
	for (int32 G = 0; G < Settings.Num(); ++G) for (int32 I = 0; I < Components[G].Num(); ++I) Components[G][I] = Root(Components[G], I);
	// The piece of a collapsed particle: that of the source particle on its render vertex.
	auto PieceOfCollapsed = [&](int32 P) { const int32 S = Source.RenderToParticle[Old[P].RenderVertex]; return Components[Old[P].Group][Local[S]]; };
	TArray<FRemeshGroup> Built; Built.SetNum(Settings.Num());
	for (int32 G = 0; G < Settings.Num(); ++G)
	{
		if (!Remesh[G]) continue;
		TArray<int32> CollapsedPerComponent; CollapsedPerComponent.Init(0, Ids[G].Num());
		for (int32 P = 0; P < Old.Num(); ++P) if (Old[P].Group == G) ++CollapsedPerComponent[PieceOfCollapsed(P)];
		if (!RemeshGroup(Source, Ids[G], Local, CollapsedPerComponent, Components[G], Settings[G]->SimulationReductionPercent, G, Built[G]) || Built[G].RemeshedComponents.IsEmpty())
		{
			UE_LOG(LogChiffonRemesh, Display, TEXT("Remesh group=%d (%s): no piece gains from remeshing; the swing keeps the collapsed mesh"), G, *Settings[G]->GetName());
			Remesh[G] = false;
		}
	}
	if (!Remesh.Contains(true)) return true;

	// Collapsed particles outside the remeshed pieces keep their order; the new ones follow, swing by swing.
	auto Replaced = [&](int32 P) { return Remesh.IsValidIndex(Old[P].Group) && Remesh[Old[P].Group] && Built[Old[P].Group].RemeshedComponents.Contains(PieceOfCollapsed(P)); };
	TArray<int32> NewIndex; NewIndex.Init(INDEX_NONE, Old.Num());
	TArray<FChiffonParticle> Particles;
	TArray<FIntVector> SkinVertices; TArray<FVector3f> SkinWeights;
	for (int32 P = 0; P < Old.Num(); ++P)
	{
		if (Replaced(P)) continue;
		NewIndex[P] = Particles.Add(Old[P]);
		SkinVertices.Add(FIntVector(Old[P].RenderVertex)); SkinWeights.Emplace(1, 0, 0);
	}
	TArray<int32> Base; Base.Init(INDEX_NONE, Settings.Num());
	for (int32 G = 0; G < Settings.Num(); ++G) if (Remesh[G])
	{
		Base[G] = Particles.Num();
		for (const FRemeshParticle& P : Built[G].Particles)
		{
			FChiffonParticle Particle = P.Particle; Particle.TetherAnchor = INDEX_NONE; Particle.TetherLength = 0;
			Particles.Add(Particle); SkinVertices.Add(P.SkinVertices); SkinWeights.Add(P.SkinWeights);
		}
	}

	// Per remeshed swing: grids of its new particles and triangles.
	TArray<FProxyGrid> PointGrids, TriangleGrids; PointGrids.SetNum(Settings.Num()); TriangleGrids.SetNum(Settings.Num());
	for (int32 G = 0; G < Settings.Num(); ++G) if (Remesh[G])
	{
		PointGrids[G].Cell = TriangleGrids[G].Cell = FMath::Max(0.1f, Built[G].EdgeLength);
		for (int32 I = 0; I < Built[G].Particles.Num(); ++I) { const FVector3f& P = Particles[Base[G] + I].Position; PointGrids[G].Add(I, P, P); }
		for (int32 T = 0; T < Built[G].Triangles.Num(); ++T)
		{
			const FIntVector& Tri = Built[G].Triangles[T];
			const FVector3f A = Particles[Base[G] + Tri.X].Position, B = Particles[Base[G] + Tri.Y].Position, C = Particles[Base[G] + Tri.Z].Position;
			TriangleGrids[G].Add(T, A.ComponentMin(B.ComponentMin(C)), A.ComponentMax(B.ComponentMax(C)));
		}
	}
	// Nearest new particle of swing G in a piece.
	auto NearestNew = [&](int32 G, const FVector3f& P, int32 Piece, TFunctionRef<bool(int32)> Accept)
	{
		auto Distance = [&](int32 I) { return (!Accept(I) || Built[G].Particles[I].Component != Piece) ? -1.f : FVector3f::DistSquared(P, Particles[Base[G] + I].Position); };
		int32 Found = PointGrids[G].Nearest(P, Distance);
		if (Found == INDEX_NONE)
		{
			float BestDistance = TNumericLimits<float>::Max();
			for (int32 I = 0; I < Built[G].Particles.Num(); ++I) { const float D = Distance(I); if (D >= 0 && D < BestDistance) { BestDistance = D; Found = I; } }
		}
		return Found == INDEX_NONE ? INDEX_NONE : Base[G] + Found;
	};
	// Where a source particle went: a new particle of its remeshed piece, or the collapsed particle it merged into.
	auto Successor = [&](int32 S, TFunctionRef<bool(int32)> Accept)
	{
		const int32 G = SourceParticles[S].Group;
		if (Remesh.IsValidIndex(G) && Remesh[G])
		{
			const int32 Piece = Components[G][Local[S]];
			if (Built[G].RemeshedComponents.Contains(Piece)) return NearestNew(G, SourceParticles[S].Position, Piece, [&](int32 I) { return Accept(Base[G] + I); });
		}
		const int32 Collapsed = Data.RenderToParticle[SourceParticles[S].RenderVertex];
		return Collapsed >= 0 ? NewIndex[Collapsed] : INDEX_NONE;
	};

	// Representatives: each new particle takes the nearest free render vertex of its piece. Faces, the weld map and
	// the validation keep working with them; the skin target itself comes from the particle's skin source.
	TArray<int32> RenderToParticle; RenderToParticle.Init(INDEX_NONE, VCount);
	for (int32 V = 0; V < VCount; ++V) { const int32 P = Data.RenderToParticle[V]; if (P >= 0 && NewIndex[P] != INDEX_NONE) RenderToParticle[V] = NewIndex[P]; }
	{
		TArray<FProxyGrid> VertexGrids; VertexGrids.SetNum(Settings.Num());
		TArray<int32> VertexPiece; VertexPiece.Init(INDEX_NONE, VCount);
		for (int32 G = 0; G < Settings.Num(); ++G) if (Remesh[G]) VertexGrids[G].Cell = PointGrids[G].Cell;
		for (int32 V = 0; V < VCount; ++V)
		{
			const int32 P = Data.RenderToParticle[V];
			if (P < 0 || NewIndex[P] != INDEX_NONE) continue;
			const int32 S = Source.RenderToParticle[V];
			VertexPiece[V] = Components[Old[P].Group][Local[S]];
			VertexGrids[Old[P].Group].Add(V, SourceParticles[S].Position, SourceParticles[S].Position);
		}
		TBitArray<> Used(false, VCount);
		for (int32 G = 0; G < Settings.Num(); ++G) if (Remesh[G])
		{
			for (int32 I = 0; I < Built[G].Particles.Num(); ++I)
			{
				const FVector3f& P = Particles[Base[G] + I].Position;
				const int32 Piece = Built[G].Particles[I].Component;
				auto Distance = [&](int32 V) { return Used[V] || VertexPiece[V] != Piece ? -1.f : FVector3f::DistSquared(P, SourceParticles[Source.RenderToParticle[V]].Position); };
				int32 Found = VertexGrids[G].Nearest(P, Distance, 64);
				if (Found == INDEX_NONE)
				{
					float BestDistance = TNumericLimits<float>::Max();
					for (int32 V = 0; V < VCount; ++V) if (VertexPiece[V] != INDEX_NONE)
					{
						const float D = Distance(V);
						if (D >= 0 && D < BestDistance) { BestDistance = D; Found = V; }
					}
				}
				if (Found == INDEX_NONE) { Error = FString::Printf(TEXT("Remesh: no render vertex left for particle %d of swing %d"), I, G); return false; }
				Used[Found] = true;
				Particles[Base[G] + I].RenderVertex = Found;
				RenderToParticle[Found] = Base[G] + I;
			}
		}
	}

	// Render bindings: the closest new triangle of the same piece, and the vertex's offset from it in that triangle's frame.
	TArray<FVector4f> Offsets; Offsets.Init(FVector4f(0, 0, 0, 0), VCount);
	TArray<double> BindSum; TArray<float> BindMax; TArray<int32> BindCount; TArray<TArray<float>> Gaps;
	BindSum.Init(0, Settings.Num()); BindMax.Init(0, Settings.Num()); BindCount.Init(0, Settings.Num()); Gaps.SetNum(Settings.Num());
	for (int32 V = 0; V < VCount; ++V)
	{
		const int32 OP = Data.RenderToParticle[V];
		if (OP < 0) continue;
		if (NewIndex[OP] != INDEX_NONE)
		{
			const FIntVector B = Data.RenderBindingParticles[V];
			Data.RenderBindingParticles[V] = FIntVector(NewIndex[B.X], NewIndex[B.Y], NewIndex[B.Z]);
			if (Data.RenderBindingParticles[V].X < 0 || Data.RenderBindingParticles[V].Y < 0 || Data.RenderBindingParticles[V].Z < 0)
			{ Error = TEXT("Remesh: a kept binding refers to a replaced particle"); return false; }
			continue;
		}
		const int32 G = Old[OP].Group;
		const FRemeshGroup& R = Built[G];
		const int32 S = Source.RenderToParticle[V];
		const FVector3f X = SourceParticles[S].Position;
		const int32 Piece = Components[G][Local[S]];
		auto TriangleDistance = [&](int32 T)
		{
			if (R.TriangleComponents[T] != Piece) return -1.f;
			const FIntVector& Tri = R.Triangles[T];
			const FVector3f A = Particles[Base[G] + Tri.X].Position, B = Particles[Base[G] + Tri.Y].Position, C = Particles[Base[G] + Tri.Z].Position;
			const FVector3f W = ClosestWeights(X, A, B, C);
			return FVector3f::DistSquared(X, A * W.X + B * W.Y + C * W.Z);
		};
		int32 Tri = TriangleGrids[G].Nearest(X, TriangleDistance);
		if (Tri == INDEX_NONE)
		{
			float BestDistance = TNumericLimits<float>::Max();
			for (int32 T = 0; T < R.Triangles.Num(); ++T) { const float D = TriangleDistance(T); if (D >= 0 && D < BestDistance) { BestDistance = D; Tri = T; } }
		}
		if (Tri == INDEX_NONE) { Error = TEXT("Remesh: a render vertex found no triangle in its piece"); return false; }
		const FIntVector T(Base[G] + R.Triangles[Tri].X, Base[G] + R.Triangles[Tri].Y, Base[G] + R.Triangles[Tri].Z);
		const FVector3f A = Particles[T.X].Position, B = Particles[T.Y].Position, C = Particles[T.Z].Position;
		const FVector3f W = ClosestWeights(X, A, B, C);
		Data.RenderBindingParticles[V] = T;
		Data.RenderBindingWeights[V] = FVector4f(W, SourceParticles[S].Mask);
		if (RenderToParticle[V] == INDEX_NONE) RenderToParticle[V] = W.X >= W.Y && W.X >= W.Z ? T.X : (W.Y >= W.Z ? T.Y : T.Z);
		const FVector3f Detail = X - (A * W.X + B * W.Y + C * W.Z);
		FVector3f E, Across, N;
		if (TriangleFrame(A, B, C, E, Across, N) && Detail.SizeSquared() > 1.e-12f)
			Offsets[V] = FVector4f(FVector3f::DotProduct(Detail, E), FVector3f::DotProduct(Detail, Across), FVector3f::DotProduct(Detail, N), 0);
		const float Gap = Detail.Size();
		BindSum[G] += Gap; BindMax[G] = FMath::Max(BindMax[G], Gap); ++BindCount[G]; Gaps[G].Add(Gap);
	}

	// Triangles, distances (surface edges and stitches) and bends.
	TArray<FIntVector> Triangles;
	for (const FIntVector& T : Data.Triangles)
		if (NewIndex[T.X] != INDEX_NONE && NewIndex[T.Y] != INDEX_NONE && NewIndex[T.Z] != INDEX_NONE) Triangles.Emplace(NewIndex[T.X], NewIndex[T.Y], NewIndex[T.Z]);
	for (int32 G = 0; G < Settings.Num(); ++G) if (Remesh[G])
		for (const FIntVector& T : Built[G].Triangles) Triangles.Emplace(Base[G] + T.X, Base[G] + T.Y, Base[G] + T.Z);
	TArray<FChiffonDistanceConstraint> Distances;
	TSet<uint64> Seen;
	auto AddDistance = [&](int32 A, int32 B)
	{
		if (A < 0 || B < 0 || A == B || Seen.Contains(EdgeKey(A, B))) return false;
		const float L = FVector3f::Distance(Particles[A].Position, Particles[B].Position); if (L <= SMALL_NUMBER) return false;
		Seen.Add(EdgeKey(A, B)); FChiffonDistanceConstraint C; C.A = A; C.B = B; C.RestLength = L; Distances.Add(C);
		return true;
	};
	for (const FChiffonDistanceConstraint& E : Data.Distances)
		if (NewIndex[E.A] != INDEX_NONE && NewIndex[E.B] != INDEX_NONE) AddDistance(NewIndex[E.A], NewIndex[E.B]);
	for (int32 G = 0; G < Settings.Num(); ++G) if (Remesh[G])
		for (const FIntVector& T : Built[G].Triangles) for (int32 K = 0; K < 3; ++K) AddDistance(Base[G] + T[K], Base[G] + T[(K + 1) % 3]);
	// A stitch (a distance off the surface) with an end in a remeshed piece moves to that end's successor.
	int32 Stitches = 0;
	{
		TSet<uint64> SurfaceEdges;
		for (const FIntVector& T : Source.Triangles) for (int32 K = 0; K < 3; ++K) SurfaceEdges.Add(EdgeKey(T[K], T[(K + 1) % 3]));
		for (const FChiffonDistanceConstraint& E : Source.Distances)
		{
			if (SurfaceEdges.Contains(EdgeKey(E.A, E.B))) continue;
			const int32 G = SourceParticles[E.A].Group;
			if (!Remesh.IsValidIndex(G) || !Remesh[G]) continue;
			const bool bA = Built[G].RemeshedComponents.Contains(Components[G][Local[E.A]]), bB = Built[G].RemeshedComponents.Contains(Components[G][Local[E.B]]);
			if (!bA && !bB) continue;
			const int32 A = Successor(E.A, [](int32) { return true; });
			const int32 B = Successor(E.B, [&](int32 I) { return I != A; });
			Stitches += AddDistance(A, B) ? 1 : 0;
		}
	}
	TArray<FChiffonBendConstraint> Bends;
	for (const FChiffonBendConstraint& C : Data.Bends)
	{
		if (NewIndex[C.A] == INDEX_NONE || NewIndex[C.B] == INDEX_NONE || NewIndex[C.C] == INDEX_NONE || NewIndex[C.D] == INDEX_NONE) continue;
		FChiffonBendConstraint Kept = C; Kept.A = NewIndex[C.A]; Kept.B = NewIndex[C.B]; Kept.C = NewIndex[C.C]; Kept.D = NewIndex[C.D];
		Bends.Add(Kept);
	}
	{
		struct FHinge { int32 A, B; TArray<int32> Opposite; TArray<bool> Forward; };
		TMap<uint64, FHinge> Hinges;
		for (int32 G = 0; G < Settings.Num(); ++G) if (Remesh[G]) for (const FIntVector& Tri : Built[G].Triangles)
		{
			const FIntVector T(Base[G] + Tri.X, Base[G] + Tri.Y, Base[G] + Tri.Z);
			for (int32 K = 0; K < 3; ++K)
			{
				const int32 A = T[K], B = T[(K + 1) % 3]; FHinge& H = Hinges.FindOrAdd(EdgeKey(A, B)); H.A = FMath::Min(A, B); H.B = FMath::Max(A, B);
				H.Opposite.Add(T[(K + 2) % 3]); H.Forward.Add(A == H.A);
			}
		}
		TArray<uint64> Order; Hinges.GetKeys(Order); Order.Sort();
		for (uint64 K : Order)
		{
			const FHinge& H = Hinges[K];
			if (H.Opposite.Num() != 2 || H.Forward[0] == H.Forward[1]) continue;
			FChiffonBendConstraint C; C.A = H.A; C.B = H.B; C.C = H.Opposite[H.Forward[0] ? 0 : 1]; C.D = H.Opposite[H.Forward[0] ? 1 : 0];
			const FVector3f A = Particles[C.A].Position, B = Particles[C.B].Position;
			const FVector3f N0 = FVector3f::CrossProduct(B - A, Particles[C.C].Position - A).GetSafeNormal();
			const FVector3f N1 = FVector3f::CrossProduct(Particles[C.D].Position - A, B - A).GetSafeNormal();
			C.RestAngle = FMath::Atan2(FVector3f::DotProduct((B - A).GetSafeNormal(), FVector3f::CrossProduct(N0, N1)), FMath::Clamp(FVector3f::DotProduct(N0, N1), -1.f, 1.f));
			Bends.Add(C);
		}
	}

	// Tethers move with their anchor's successor and grow by both moves, so the limit never gets tighter:
	// |P' - A'| <= |P' - P| + |P - A| + |A - A'|.
	int32 Tethers = 0;
	for (int32 P = 0; P < Old.Num(); ++P)
	{
		if (NewIndex[P] == INDEX_NONE || Old[P].TetherAnchor == INDEX_NONE) continue;
		FChiffonParticle& Kept = Particles[NewIndex[P]];
		const int32 Anchor = Old[P].TetherAnchor;
		if (NewIndex[Anchor] != INDEX_NONE) { Kept.TetherAnchor = NewIndex[Anchor]; continue; }
		const int32 Moved = Successor(Source.RenderToParticle[Old[Anchor].RenderVertex], [&](int32 I) { return I != NewIndex[P]; });
		Kept.TetherAnchor = Moved;
		if (Moved != INDEX_NONE) { Kept.TetherLength = Old[P].TetherLength + FVector3f::Distance(Particles[Moved].Position, Old[Anchor].Position); ++Tethers; }
	}
	for (int32 G = 0; G < Settings.Num(); ++G) if (Remesh[G])
		for (int32 I = 0; I < Built[G].Particles.Num(); ++I)
		{
			const FChiffonParticle& Main = SourceParticles[Built[G].Particles[I].Main];
			if (Main.TetherAnchor == INDEX_NONE) continue;
			const FChiffonParticle& Anchor = SourceParticles[Main.TetherAnchor];
			const int32 Self = Base[G] + I;
			const int32 Moved = Successor(Main.TetherAnchor, [&](int32 J) { return J != Self; });
			if (Moved == INDEX_NONE || Moved == Self) continue;
			FChiffonParticle& P = Particles[Self];
			P.TetherAnchor = Moved;
			P.TetherLength = Main.TetherLength + FVector3f::Distance(P.Position, Main.Position) + FVector3f::Distance(Particles[Moved].Position, Anchor.Position);
			++Tethers;
		}

	for (int32 G = 0; G < Settings.Num(); ++G) if (Remesh[G])
	{
		Gaps[G].Sort();
		const float P95 = Gaps[G].IsEmpty() ? 0.f : Gaps[G][FMath::Min(Gaps[G].Num() - 1, Gaps[G].Num() * 95 / 100)];
		int32 Count = 0; for (const FChiffonParticle& P : Particles) Count += P.Group == G ? 1 : 0;
		UE_LOG(LogChiffonRemesh, Display, TEXT("Remesh group=%d (%s) particles=%d->%d (collapse alone %d) target=%d edge=%.2fcm pieces=%d remeshed=%d attempts=%d bind mean=%.3fcm p95=%.3fcm max=%.3fcm"),
			G, *Settings[G]->GetName(), Ids[G].Num(), Count, int32(Algo::CountIf(Old, [G](const FChiffonParticle& P) { return P.Group == G; })), Built[G].Target, Built[G].EdgeLength,
			Built[G].Pieces, Built[G].RemeshedComponents.Num(), Built[G].Attempts, BindCount[G] ? BindSum[G] / BindCount[G] : 0.0, P95, BindMax[G]);
	}
	UE_LOG(LogChiffonRemesh, Display, TEXT("Remesh total particles=%d->%d stitches=%d moved tethers=%d"), Old.Num(), Particles.Num(), Stitches, Tethers);

	Data.Particles = MoveTemp(Particles);
	Data.Triangles = MoveTemp(Triangles);
	Data.Distances = MoveTemp(Distances);
	Data.Bends = MoveTemp(Bends);
	Data.RenderToParticle = MoveTemp(RenderToParticle);
	Data.RenderBindingOffsets = MoveTemp(Offsets);
	Data.ParticleSkinVertices = MoveTemp(SkinVertices);
	Data.ParticleSkinWeights = MoveTemp(SkinWeights);
	Data.GroupParticleCounts.Init(0, Settings.Num());
	for (const FChiffonParticle& P : Data.Particles) ++Data.GroupParticleCounts[P.Group];
	return true;
}
