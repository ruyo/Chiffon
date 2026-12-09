#include "ChiffonCpuSolver.h"
#include "ChiffonCookCache.h"
#include "Animation/MorphTarget.h"
#include "Async/ParallelFor.h"
#include <atomic>
#include "Components/ExternalMorphSet.h"
#include "SkeletalRenderPublic.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/SkinnedAsset.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Rendering/SkinWeightVertexBuffer.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeLock.h"

struct FChiffonCpuScratchPool
{
	FCriticalSection Mutex;
	TArray<TUniquePtr<FChiffonCpuScratch>> Free;

	TUniquePtr<FChiffonCpuScratch> Acquire()
	{
		FScopeLock Lock(&Mutex);
		return Free.IsEmpty() ? MakeUnique<FChiffonCpuScratch>() : Free.Pop(EAllowShrinking::No);
	}
	void Release(TUniquePtr<FChiffonCpuScratch> Item)
	{
		if (!Item) return;
		FScopeLock Lock(&Mutex);
		Free.Add(MoveTemp(Item));
	}
};

struct FChiffonCpuContext
{
	TSharedPtr<const FChiffonCpuSkinData> Skin;
	TSharedPtr<const TArray<uint32>> BorderEdges;
	TSharedPtr<const FChiffonSimulationData> Data;
	TSharedPtr<FChiffonCpuScratchPool, ESPMode::ThreadSafe> ScratchPool = MakeShared<FChiffonCpuScratchPool, ESPMode::ThreadSafe>();
	const FSkinWeightVertexBuffer* WeightKey = nullptr;
	TSharedPtr<FChiffonCpuJob> Pending, Committed, Prior;
	TMap<TWeakObjectPtr<const UMorphTarget>, TSharedPtr<const FChiffonMorphPositions>> MorphSources;
	FChiffonFrame Pose;
	float PendingDelta = 0;
	bool bPendingSimulate = false, bPendingCollide = false;
	uint64 CommittedFrame = MAX_uint64;
};

TSharedPtr<const FChiffonCpuSkinData> ReadChiffonSkinData(const FSkeletalMeshLODRenderData& LOD,
	const FSkinWeightVertexBuffer& Weights, const FChiffonSimulationData& Data)
{
	if (&Weights == &LOD.SkinWeightVertexBuffer && Data.CpuSkin) return Data.CpuSkin;
	const auto& Positions = LOD.StaticVertexBuffers.PositionVertexBuffer;
	if (!Positions.GetVertexData() || !Weights.GetDataVertexBuffer()->GetWeightData() ||
		(Weights.GetVariableBonesPerVertex() && !Weights.GetLookupVertexBuffer()->GetLookupData()) ||
		Positions.GetNumVertices() != uint32(Data.RenderToParticle.Num()) || Weights.GetNumVertices() != Positions.GetNumVertices()) return nullptr;
	auto Skin = MakeShared<FChiffonCpuSkinData>();
	Skin->Ranges.SetNumZeroed(Positions.GetNumVertices());
	Skin->Positions.SetNumZeroed(Positions.GetNumVertices());
	for (const auto& Section : LOD.RenderSections)
	{
		auto Map = LOD.HasUnifiedBoneMap() ? LOD.GetUnifiedBoneMap() : TConstArrayView<FBoneIndexType>(Section.BoneMap);
		for (uint32 V = Section.BaseVertexIndex; V < Section.BaseVertexIndex + Section.NumVertices; ++V)
		{
			if (!Skin->Ranges.IsValidIndex(V)) return nullptr;
			Skin->Positions[V] = Positions.VertexPosition(V);
			const int32 Start = Skin->Influences.Num();
			for (uint32 K = 0; K < Weights.GetMaxBoneInfluences(); ++K)
			{
				const uint32 W = Weights.GetBoneWeight(V,K);
				if (!W) continue;
				const uint32 B = Weights.GetBoneIndex(V,K);
				if (!Map.IsValidIndex(B)) return nullptr;
				Skin->Influences.Add((uint32(Map[B]) << 16) | W);
			}
			Skin->Ranges[V] = FIntPoint(Start, Skin->Influences.Num()-Start);
		}
	}
	return Skin;
}

namespace
{
// Keep short passes on the solver worker. Bound fan-out when several characters solve at once.
constexpr int32 CpuMinBatchSize = 512;

template <typename F>
void ForCpuBatches(bool bParallel, int32 First, int32 Count, F&& Batch)
{
	const int32 NumBatches = bParallel ? FMath::Clamp(Count / CpuMinBatchSize, 1, 8) : 1;
	if (NumBatches == 1)
	{
		Batch(First, First + Count);
		return;
	}
	ParallelFor(TEXT("Chiffon.CpuLightweight"), NumBatches, 1, [&](int32 Index)
	{
		const int32 Size = Count / NumBatches, Extra = Count % NumBatches;
		const int32 Begin = First + Index * Size + FMath::Min(Index, Extra);
		Batch(Begin, Begin + Size + int32(Index < Extra));
	});
}

template <typename F>
void ForCpuItems(bool bParallel, int32 Count, F&& Item)
{
	ForCpuBatches(bParallel, 0, Count, [&](int32 Begin, int32 End)
	{
		for (int32 I = Begin; I < End; ++I) Item(I);
	});
}

static TAutoConsoleVariable<int32> CVarCpuParallel(TEXT("chiffon.CpuParallel"), 1,
	TEXT("Parallelize Lightweight Mode on CPU Async. 0 runs the same solve serially for comparison."));

// Copy immutable deltas once, while morph UObjects and component weights are on the game thread.
bool CaptureMorphs(FChiffonCpuContext& Context, const USkinnedMeshComponent& Component, int32 LOD, FChiffonFrame& Frame)
{
	if (!Frame.bUseMorphTargets) return true;
	if (Component.ExternalMorphWeightData.IsValidIndex(LOD))
	{
		for (const auto& Set : Component.GetExternalMorphWeights(LOD).MorphSets)
		{
			if (Set.Value.Weights.ContainsByPredicate([&](float W){ return FMath::Abs(W) >= Set.Value.ActiveWeightThreshold && W != 0; }))
			{
				Frame.CpuUnavailable = TEXT("Active external GPU morph has no CPU deltas");
				return false;
			}
		}
	}
	static const auto* Enabled = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.EnableMorphTargets"));
	if (Component.bDisableMorphTarget || (Enabled && !Enabled->GetValueOnGameThread())) return true;
	const float MaxWeight = UE::SkeletalRender::Settings::GetMorphTargetMaxBlendWeight();
	for (const auto& Active : Component.ActiveMorphTargets)
	{
		const UMorphTarget* Morph = Active.Key;
		if (!Morph || !Component.MorphTargetWeights.IsValidIndex(Active.Value) || !Morph->HasDataForLOD(LOD)) continue;
		const float Weight = Component.MorphTargetWeights[Active.Value];
		if (FMath::Abs(Weight) < UE_SMALL_NUMBER || FMath::Abs(Weight) > MaxWeight) continue;
		auto& Source = Context.MorphSources.FindOrAdd(Morph);
		if (!Source)
		{
			const auto* Baked = Context.Data->CpuSkin ? Context.Data->CpuSkin->Morphs.Find(Morph->GetFName()) : nullptr;
			auto Positions = MakeShared<FChiffonMorphPositions>();
			if (Baked)
			{
				*Positions = *Baked;
			}
			else
			{
				auto It = Morph->GetDeltaIteratorForLOD(LOD);
				if (It.AtEnd() && Morph->GetNumDeltasForLOD(LOD) > 0)
				{
					Frame.CpuUnavailable = TEXT("CPU morph deltas unavailable; rebuild the Chiffon cook cache");
					return false;
				}
				for (; !It.AtEnd(); ++It)
				{
					if (It->PositionDelta.IsZero()) continue;
					Positions->Vertices.Add(It->SourceIdx);
					Positions->Deltas.Add(It->PositionDelta);
				}
			}
			if (Positions->Vertices.Num() != Positions->Deltas.Num()) return false;
			Source = MoveTemp(Positions);
		}
		Frame.CpuMorphs.Add({Source, Weight});
	}
	return true;
}

FVector3f TransformPoint(const TArray<FVector4f>& Rows, uint32 Bone, const FVector3f& X)
{
	const FVector4f P(X, 1);
	const uint32 B = Bone * 3;
	return FVector3f(Dot4(Rows[B], P), Dot4(Rows[B+1], P), Dot4(Rows[B+2], P));
}

// XPBD on the cook's conflict-free ordering. Each lambda belongs to one substep.
void ProjectConstraint(const FChiffonGPUConstraint& C, TArray<FVector3f>& X, const TArray<float>& W,
	const FVector4f& Group, float Dt, float& Lambda)
{
	const bool bBend = C.Rest.Y > 0;
	const float K = bBend ? Group.Y : Group.X;
	if (K <= 0) return;
	const auto& Id = C.Indices;
	const uint32 V[] = {Id.X, Id.Y, Id.Z, Id.W};
	FVector3f G[4];
	const FVector3f E = X[Id.Y] - X[Id.X];
	const float L = E.Size();
	if (L < 1.e-6f) return;
	float Error = L - C.Rest.X;
	if (bBend)
	{
		const FVector3f A = FVector3f::CrossProduct(E, X[Id.Z] - X[Id.X]);
		const FVector3f B = FVector3f::CrossProduct(X[Id.W] - X[Id.X], E);
		if (A.SizeSquared() < 1.e-10f || B.SizeSquared() < 1.e-10f) return;
		const FVector3f NA = A.GetSafeNormal(), NB = B.GetSafeNormal();
		const float Angle = FMath::Atan2((E/L) | (NA ^ NB), NA | NB);
		Error = FMath::Clamp(FMath::UnwindRadians(Angle-C.Rest.X), -.25f, .25f);
		G[2] = -L*A/A.SizeSquared(); G[3] = -L*B/B.SizeSquared();
		G[1] = -(((X[Id.Z]-X[Id.X]) | E)*G[2] + ((X[Id.W]-X[Id.X]) | E)*G[3]) / E.SizeSquared();
		G[0] = -G[1]-G[2]-G[3];
	}
	else { G[1] = E/L; G[0] = -G[1]; }
	const float Alpha = (1-K) / FMath::Max(K, 1.e-4f) * (bBend ? 1.e-4f : 1.e-5f) / (Dt*Dt);
	float Sum = Alpha;
	const int32 N = bBend ? 4 : 2;
	for (int32 I = 0; I < N; ++I) Sum += W[V[I]] * G[I].SizeSquared();
	if (Sum <= 1.e-9f) return;
	const float Delta = (-Error - Alpha*Lambda) / Sum;
	Lambda += Delta;
	for (int32 I = 0; I < N; ++I) X[V[I]] += (W[V[I]]*Delta)*G[I];
}

// Conservative advancement uses a relative speed bound over one substep.
template<typename FSeparation>
FVector3f ContactCorrection(FSeparation&& Separation, float Radius, float Speed, bool bSwept, FVector3f FallbackNormal)
{
	const FVector3f Final = Separation(1.f);
	float Time = bSwept ? 0.f : 1.f;
	for (int32 K = 0; K < 32; ++K)
	{
		const FVector3f D = Time == 1.f ? Final : Separation(Time);
		const float Distance = D.Size();
		if (Distance <= Radius + 1.e-4f)
		{
			const FVector3f N = D.GetSafeNormal(UE_SMALL_NUMBER, FallbackNormal);
			return N * FMath::Max(0.f, Radius - (Final | N));
		}
		if (Time >= 1.f || Speed < 1.e-6f) break;
		Time = FMath::Min(1.f, Time + FMath::Max(1.e-6f, (Distance-Radius)/Speed));
	}
	return FVector3f::ZeroVector;
}

template <typename T>
void ZeroArrayNoShrink(TArray<T>& Array, int32 Count)
{
	Array.SetNumUninitialized(Count, EAllowShrinking::No);
	if (Count > 0) FMemory::Memzero(Array.GetData(), size_t(Count) * sizeof(T));
}

void ContactEdges(const FChiffonSimulationData& Data, const FChiffonFrame& Frame, const TArray<uint32>& Border,
	TArray<FVector3f>& X, const TArray<FVector3f>& Old, const TArray<float>& Mass, int32 Sub, FChiffonCpuScratch& Scratch)
{
	const int32 Groups = Frame.MotionGroups.Num();
	TArray<FChiffonContactEdge>& Edges = Scratch.Edges;
	Edges.Reset();
	for (int32 K=0; K<Data.Constraints.Num(); ++K)
	{
		const auto& C = Data.Constraints[K];
		if (C.Rest.Y != 0) continue;
		const uint32 A=C.Indices.X, B=C.Indices.Y, G=Data.Particles[A].Y;
		const FVector3f Padding(FMath::Max(.001f,Frame.Thickness[G]));
		Edges.Add({A,B,G, Frame.EdgeContacts[G]==1 || (Frame.EdgeContacts[G]==2 && Border[K]),
			X[A].ComponentMin(X[B]).ComponentMin(Old[A]).ComponentMin(Old[B])-Padding,
			X[A].ComponentMax(X[B]).ComponentMax(Old[A]).ComponentMax(Old[B])+Padding});
	}
	Edges.Sort([](const FChiffonContactEdge& A,const FChiffonContactEdge& B){ return A.Low.X < B.Low.X; });
	TArray<FVector3f>& Push = Scratch.Push;
	ZeroArrayNoShrink(Push, X.Num());
	for (int32 I=0; I<Edges.Num(); ++I)
	{
		const auto& A=Edges[I];
		for (int32 J=I+1; J<Edges.Num() && Edges[J].Low.X<=A.High.X; ++J)
		{
			const auto& B=Edges[J];
			if (A.Low.Y>B.High.Y || B.Low.Y>A.High.Y || A.Low.Z>B.High.Z || B.Low.Z>A.High.Z ||
				A.A==B.A || A.A==B.B || A.B==B.A || A.B==B.B) continue;
			const bool MoveA=A.bQuery && Frame.CollisionRules[A.Group*(Groups+2)+B.Group+1] && Sub<Frame.SolverGroups[2*A.Group+1].W;
			const bool MoveB=B.bQuery && Frame.CollisionRules[B.Group*(Groups+2)+A.Group+1] && Sub<Frame.SolverGroups[2*B.Group+1].W;
			if (!MoveA && !MoveB) continue;
			const float Radius=FMath::Max(.001f,FMath::Max(MoveA?Frame.Thickness[A.Group]:0.f,MoveB?Frame.Thickness[B.Group]:0.f));
			auto Separation = [&](float T)
			{
				FVector3f P,Q;
				FMath::SegmentDistToSegmentSafe(FMath::Lerp(Old[A.A],X[A.A],T),FMath::Lerp(Old[A.B],X[A.B],T),
					FMath::Lerp(Old[B.A],X[B.A],T),FMath::Lerp(Old[B.B],X[B.B],T),P,Q);
				return P-Q;
			};
			const float Speed=FMath::Max((X[A.A]-Old[A.A]).Size(),(X[A.B]-Old[A.B]).Size()) +
				FMath::Max((X[B.A]-Old[B.A]).Size(),(X[B.B]-Old[B.B]).Size());
			const bool Swept=(MoveA && Frame.ContinuousContacts[A.Group]) || (MoveB && Frame.ContinuousContacts[B.Group]);
			const FVector3f Normal=((X[A.B]-X[A.A])^(X[B.B]-X[B.A])).GetSafeNormal(UE_SMALL_NUMBER,FVector3f::UpVector);
			FVector3f D=ContactCorrection(Separation,Radius,Speed,Swept,Normal);
			if (MoveA && MoveB) D*=.5f;
			auto Add=[&](uint32 P,FVector3f Delta)
			{
				if (Mass[P] && Delta.SizeSquared()>Push[P].SizeSquared()) Push[P]=Delta;
			};
			if (MoveA) { Add(A.A,D); Add(A.B,D); }
			if (MoveB) { Add(B.A,-D); Add(B.B,-D); }
		}
	}
	for (int32 I=0; I<X.Num(); ++I) X[I]+=Push[I];
}

// Coulomb friction at position level, as ApplyFriction in ChiffonSimulation.usf: remove up to Mu x Depth of the
// tangential move since the substep began. CPU surfaces and capsules stay put within a frame (Carried = 0).
FVector3f ApplyContactFriction(const FVector3f& X, const FVector3f& Start, const FVector3f& Normal, float Depth, float Mu)
{
	const FVector3f Relative = X - Start;
	const FVector3f Tangent = Relative - (Relative | Normal) * Normal;
	const float Length = Tangent.Size();
	return Length > 1.e-8f ? X - Tangent * FMath::Min(1.f, Mu * Depth / Length) : X;
}

// Bucket particles rather than triangles so a large body triangle cannot explode hash storage.
void ContactSurfaces(const FChiffonSimulationData& Data, const FChiffonFrame& Frame,
	const TArray<FVector3f>& Surface, TArray<FVector3f>& X, const TArray<FVector3f>& Previous,
	const TArray<float>& Mass, int32 Sub, FChiffonCpuScratch& Scratch)
{
	const int32 Groups = Frame.MotionGroups.Num();
	float MaxMargin = .001f;
	for (float T : Frame.Thickness) MaxMargin = FMath::Max(MaxMargin,T);
	float MaxSweep = 0;
	for (int32 I=0; I<X.Num(); ++I) if (Frame.ContinuousContacts[Data.Particles[I].Y])
		MaxSweep=FMath::Max(MaxSweep,(X[I]-Previous[I]).Size());
	const float CellSize = FMath::Max(4.f, 4*MaxMargin);
	auto Cell = [CellSize](FVector3f V) { return FIntVector(FMath::FloorToInt(V.X/CellSize), FMath::FloorToInt(V.Y/CellSize), FMath::FloorToInt(V.Z/CellSize)); };
	// Only groups with a collision rule receive contacts; the others never pass Test below.
	TArray<bool, TInlineAllocator<16>> Receives;
	Receives.Init(false, Groups);
	for (int32 G = 0; G < Groups; ++G)
		for (int32 S = 0; S < Groups + 2; ++S) Receives[G] |= Frame.CollisionRules[G*(Groups+2)+S] != 0;
	TMultiMap<FIntVector,int32>& Grid = Scratch.Grid;
	Grid.Reset();
	for (int32 I = 0; I < X.Num(); ++I)
	{
		const uint32 G = Data.Particles[I].Y;
		if (Mass[I] && Sub < Frame.SolverGroups[2*G+1].W && Receives[G])
			Grid.Add(Cell(X[I]),I);
	}
	TArray<FVector3f>& Push = Scratch.Push;
	ZeroArrayNoShrink(Push, X.Num());
	// Whether each particle's deepest contact is with a skinned surface: only those have friction.
	TBitArray<>& FromSkin = Scratch.FromSkin;
	FromSkin.Init(false, X.Num());
	auto Particle = [&](uint32 V) { return Data.RenderToParticle.IsValidIndex(V) ? Data.RenderToParticle[V] : INDEX_NONE; };
	auto Point = [&](uint32 V, int32 P) { return P == INDEX_NONE ? Surface[V] : X[P]; };
	for (const auto& Face : Data.Faces)
	{
		bool bUsed = false;
		for (int32 G = 0; G < Groups; ++G) bUsed |= Frame.CollisionRules[G*(Groups+2)+Face.W] != 0;
		if (!bUsed) continue;
		const int32 PA = Particle(Face.X), PB = Particle(Face.Y), PC = Particle(Face.Z);
		const FVector3f A = Point(Face.X, PA), B = Point(Face.Y, PB), C = Point(Face.Z, PC);
		const FVector3f OA = PA<0 ? A : Previous[PA], OB = PB<0 ? B : Previous[PB], OC = PC<0 ? C : Previous[PC];
		const FVector3f Normal = ((B-A) ^ (C-A)).GetSafeNormal();
		if (Normal.IsNearlyZero()) continue;
		auto Test = [&](int32 I)
		{
			const int32 G = Data.Particles[I].Y;
			if (I == PA || I == PB || I == PC || !Mass[I] || Sub >= Frame.SolverGroups[2*G+1].W ||
				!Frame.CollisionRules[G*(Groups+2)+Face.W]) return;
			const float Radius = FMath::Max(.001f, Frame.Thickness[G]);
			if (Face.W>0 && Face.W<=uint32(Groups) && Frame.ContinuousContacts[G])
			{
				auto Separation = [&](float T)
				{
					const FVector3f P=FMath::Lerp(Previous[I],X[I],T);
					const FVector3f TA=FMath::Lerp(OA,A,T), TB=FMath::Lerp(OB,B,T), TC=FMath::Lerp(OC,C,T);
					if (((TB-TA)^(TC-TA)).IsNearlyZero()) return P-TA;
					return P-FVector3f(FMath::ClosestPointOnTriangleToPoint(FVector(P),FVector(TA),FVector(TB),FVector(TC)));
				};
				const float Speed=(X[I]-Previous[I]).Size()+FMath::Max3((A-OA).Size(),(B-OB).Size(),(C-OC).Size());
				const FVector3f D=ContactCorrection(Separation,Radius,Speed,true,Normal);
				if (D.SizeSquared()>Push[I].SizeSquared()) { Push[I]=D; FromSkin[I]=false; }
				return;
			}
			if (FMath::Abs((X[I]-A) | Normal) >= Radius) return;
			const FVector3f Q(FMath::ClosestPointOnTriangleToPoint(FVector(X[I]),FVector(A),FVector(B),FVector(C)));
			const FVector3f D = X[I]-Q;
			const float Length = D.Size();
			if (Length >= Radius) return;
			const FVector3f Direction = Length > 1.e-5f ? D/Length : (((Previous[I]-Q) | Normal) < 0 ? -Normal : Normal);
			const FVector3f Correction = Direction*(Radius-Length);
			if (Correction.SizeSquared() > Push[I].SizeSquared())
			{
				Push[I] = Correction;
				FromSkin[I] = PA < 0 && PB < 0 && PC < 0;
			}
		};
		const FIntVector Lo = Cell(A.ComponentMin(B).ComponentMin(C).ComponentMin(OA).ComponentMin(OB).ComponentMin(OC)-FVector3f(MaxMargin+MaxSweep));
		const FIntVector Hi = Cell(A.ComponentMax(B).ComponentMax(C).ComponentMax(OA).ComponentMax(OB).ComponentMax(OC)+FVector3f(MaxMargin+MaxSweep));
		const FVector Extent = FVector(Hi)-FVector(Lo)+FVector::OneVector;
		if (Extent.X * Extent.Y * Extent.Z > 512)
		{
			for (int32 I=0; I<X.Num(); ++I) Test(I);
		}
		else for (int32 Z=Lo.Z; Z<=Hi.Z; ++Z) for (int32 Y=Lo.Y; Y<=Hi.Y; ++Y) for (int32 V=Lo.X; V<=Hi.X; ++V)
		{
			const FIntVector Key(V,Y,Z);
			for (auto It=Grid.CreateConstKeyIterator(Key); It; ++It) Test(It.Value());
		}
	}
	for (int32 I=0; I<X.Num(); ++I)
	{
		X[I] += Push[I];
		const float Depth = Push[I].Size(), Mu = Frame.GetGroupMotionLimits(Data.Particles[I].Y).CollisionFriction;
		if (FromSkin[I] && Mu > 0.f && Depth > 1.e-6f) X[I] = ApplyContactFriction(X[I], Previous[I], Push[I] / Depth, Depth, FMath::Min(Mu, 1.f));
	}
}


} // namespace

TSharedPtr<const FChiffonCpuResult> SolveChiffonCpu(const FChiffonSimulationData& Data, const FChiffonCpuSkinData& Source,
	const TArray<uint32>& Border, const FChiffonFrame& Frame, float Delta, const FChiffonCpuResult* Last,
	bool bSimulate, bool bCollide, bool bAllowParallel, FChiffonCpuScratch* InScratch)
{
	// Parallel batches follow the distance colors, so they need the bend constraints (which have their own colors) skipped.
	const bool bParallel = !Frame.bBendConstraints && bAllowParallel && Data.Particles.Num() >= 2 * CpuMinBatchSize;
#if WITH_EDITOR
	const uint64 StartCycles = Frame.bCollectPreviewPerformance ? FPlatformTime::Cycles64() : 0;
#endif
	const int32 N = Data.Particles.Num(), VCount = Data.RenderToParticle.Num(), Groups = Frame.MotionGroups.Num();
	if (!N || !Groups || Frame.SolverGroups.Num()!=2*Groups || Source.Positions.Num()!=VCount ||
		Source.Ranges.Num()!=VCount || Frame.BoneRows.IsEmpty()) return nullptr;
	FChiffonCpuScratch LocalScratch;
	FChiffonCpuScratch& S = InScratch ? *InScratch : LocalScratch;
	// A simulation blend of 0 pauses the solver as on the GPU: no ticks, the history held at the skin.
	bSimulate = bSimulate && Frame.GetSimulationBlend() > 0.f;
	auto Result = MakeShared<FChiffonCpuResult>();
	auto& R = *Result;
	const FVector Location = Frame.Transform.GetLocation();
	R.bUsedMorphTargets = Frame.bUseMorphTargets;
	// A reset requested by the game (ResetSimulation) arrives as a new serial.
	const bool bRequestedReset = Frame.ResetSerial != (Last ? Last->ResetSerial : 0u);
	R.ResetSerial = Frame.ResetSerial;
	// The turn that keeps a point's world position, as on the GPU (FChiffonSolverRecorder::PrepareHistory).
	FVector3f FrameTurn = FVector3f::ZeroVector;
	double TurnAngle = 0;
	if (Last)
	{
		FQuat Turn = Frame.Transform.GetRotation().GetNormalized().Inverse() * Last->Transform.GetRotation().GetNormalized();
		Turn.Normalize();
		if (Turn.W < 0) Turn = FQuat(-Turn.X, -Turn.Y, -Turn.Z, -Turn.W);
		FVector Axis;
		Turn.ToAxisAndAngle(Axis, TurnAngle);
		if (TurnAngle > UE_DOUBLE_KINDA_SMALL_NUMBER) FrameTurn = FVector3f(Axis * TurnAngle);
	}
	R.bReset = !Last || bRequestedReset || Last->bUsedMorphTargets != Frame.bUseMorphTargets || !bSimulate || (Frame.TeleportDistance>0 && FVector::Dist(Last->Transform.GetLocation(), Location) > Frame.TeleportDistance)
		|| (Frame.TeleportAngle > 0 && TurnAngle > Frame.TeleportAngle);
	R.Transform = Frame.Transform;
	TArray<FVector3f>& Surface = S.Surface;
	// Body faces are only read when a group collides with the body; only touched vertices are written, so skip zeroing VCount slots.
	Surface.SetNumUninitialized(VCount + (Frame.UsesBodyMesh() ? Data.BodyRest.Num() : 0), EAllowShrinking::No);
	TArray<FVector3f>& MorphDeltas = S.MorphDeltas;
	MorphDeltas.Reset();
	if (!Frame.CpuMorphs.IsEmpty())
	{
		ZeroArrayNoShrink(MorphDeltas, VCount);
		for (const auto& Morph : Frame.CpuMorphs)
		{
			const auto& D = *Morph.Positions;
			for (int32 K = 0; K < D.Vertices.Num(); ++K)
			{
				if (!MorphDeltas.IsValidIndex(D.Vertices[K])) return nullptr;
				MorphDeltas[D.Vertices[K]] += D.Deltas[K] * Morph.Weight;
			}
		}
	}
	auto SkinVertex = [&](int32 V)
	{
		const FVector3f Rest = MorphDeltas.IsEmpty() ? Source.Positions[V] : Source.Positions[V] + MorphDeltas[V];
		const FIntPoint Range = Source.Ranges[V];
		if (Range.X < 0 || Range.Y < 0 || int64(Range.X)+Range.Y > Source.Influences.Num()) return false;
		FVector3f Skinned = FVector3f::ZeroVector;
		for (int32 J=0; J<Range.Y; ++J)
		{
			const uint32 Influence=Source.Influences[Range.X+J], Bone=Influence >> 16;
			if (Bone >= uint32(Frame.BoneRows.Num()/3)) return false;
			Skinned += TransformPoint(Frame.BoneRows,Bone,Rest)*(float(Influence & 65535)/65535.f);
		}
		Surface[V] = Skinned;
#if WITH_EDITOR
		if (Frame.bValidateExecution && Data.RenderToParticle[V] != INDEX_NONE && !MorphDeltas.IsEmpty() && MorphDeltas[V].Size() > R.MorphCheckDelta)
		{
			R.MorphCheckDelta = MorphDeltas[V].Size();
			R.MorphCheckTarget = Skinned;
			R.MorphCheckVertex = V;
		}
#endif
		return true;
	};
	bool bSameMeshBody = false, bExternalBody = false;
	const bool bHasRules = Frame.bTriangleCollision && Frame.CollisionRules.Num() == Groups * (Groups + 2);
	for (int32 G=0; bHasRules && G<Groups; ++G)
	{
		bSameMeshBody |= Frame.CollisionRules[G*(Groups+2)] != 0;
		bExternalBody |= Frame.CollisionRules[G*(Groups+2)+Groups+1] != 0;
	}
	// The backstop reads the skin normal from the triangles around each particle's render vertex.
	bool bBackstop = false;
	for (int32 G=0; G<Groups && Data.HasSkinNormals(); ++G) bBackstop |= Frame.GetGroupMotionLimits(G).BackstopClearanceCm >= 0.f;
	bool bParallelSkin = bParallel;
#if WITH_EDITOR
	bParallelSkin &= !Frame.bValidateExecution;
#endif
	if (bSameMeshBody && bCollide)
	{
		std::atomic<bool> bInvalidSkin{false};
		ForCpuItems(bParallelSkin, VCount, [&](int32 V)
		{
			if (!SkinVertex(V)) bInvalidSkin.store(true, std::memory_order_relaxed);
		});
		if (bInvalidSkin.load(std::memory_order_relaxed)) return nullptr;
	}
	else if (!bBackstop && Data.ParticleSkinVertices.IsEmpty())
	{
		// Snapshot validates that representative render vertices are unique.
		std::atomic<bool> bInvalidSkin{false};
		ForCpuItems(bParallelSkin, N, [&](int32 I)
		{
			if (!SkinVertex(Data.Particles[I].X)) bInvalidSkin.store(true, std::memory_order_relaxed);
		});
		if (bInvalidSkin.load(std::memory_order_relaxed)) return nullptr;
	}
	else
	{
		// Remeshed particles blend three render vertices, and backstop cards also read the 1-ring around
		// their particles' render vertices; skin only the unique vertices needed instead of the whole mesh.
		TBitArray<> Needed(false, VCount);
		TArray<int32>& ActiveVertices = S.ActiveVertices;
		ActiveVertices.Reset();
		auto RequireVertex = [&](uint32 V)
		{
			if (V >= uint32(VCount)) return false;
			if (!Needed[V]) { Needed[V] = true; ActiveVertices.Add(int32(V)); }
			return true;
		};
		auto RequireNormalRing = [&](uint32 V)
		{
			if (!RequireVertex(V)) return false;
			const FIntPoint Range = Data.CornerRanges[V];
			if (Range.X < 0 || Range.Y < 0 || int64(Range.X) + Range.Y > Data.Corners.Num()) return false;
			for (int32 K = 0; K < Range.Y; ++K)
			{
				const FIntPoint Pair = Data.Corners[Range.X + K];
				if (Pair.X < 0 || Pair.Y < 0 || !RequireVertex(uint32(Pair.X)) || !RequireVertex(uint32(Pair.Y))) return false;
			}
			return true;
		};
		for (int32 I = 0; I < N; ++I)
		{
			const bool bNeedRing = bBackstop && Frame.GetGroupMotionLimits(Data.Particles[I].Y).BackstopClearanceCm >= 0.f;
			if (Data.ParticleSkinVertices.IsEmpty())
			{
				if (!(bNeedRing ? RequireNormalRing(Data.Particles[I].X) : RequireVertex(Data.Particles[I].X))) return nullptr;
			}
			else
			{
				const auto& V = Data.ParticleSkinVertices[I];
				for (int32 K = 0; K < 3; ++K)
					if (!(bNeedRing ? RequireNormalRing(V[K]) : RequireVertex(V[K]))) return nullptr;
			}
		}
		std::atomic<bool> bInvalidSkin{false};
		ForCpuItems(bParallelSkin, ActiveVertices.Num(), [&](int32 Index)
		{
			if (!SkinVertex(ActiveVertices[Index])) bInvalidSkin.store(true, std::memory_order_relaxed);
		});
		if (bInvalidSkin.load(std::memory_order_relaxed)) return nullptr;
	}
	auto ParticleSkin = [&](int32 I)
	{
		if (Data.ParticleSkinVertices.IsEmpty()) return Surface[Data.Particles[I].X];
		const auto& V = Data.ParticleSkinVertices[I]; const auto& W = Data.ParticleSkinWeights[I];
		return Surface[V.X]*W.X + Surface[V.Y]*W.Y + Surface[V.Z]*W.Z;
	};
	if (bExternalBody && bCollide)
	{
		for (int32 I=0; I<Data.BodyRest.Num(); ++I)
		{
			const auto Range=Data.BodyRanges[I];
			FVector3f Skinned = FVector3f::ZeroVector;
			for (int32 J=0; J<Range.Y; ++J)
			{
				const auto W=Data.BodyWeights[Range.X+J];
				if (uint32(W.X)>=uint32(Frame.BoneRows.Num()/3)) return nullptr;
				Skinned += TransformPoint(Frame.BoneRows,W.X,FVector3f(Data.BodyRest[I]))*FMath::AsFloat(uint32(W.Y));
			}
			Surface[VCount+I] = Skinned;
		}
	}
	TArray<FVector3f>& SkinNormals = S.SkinNormals;
	SkinNormals.Reset();
	if (bBackstop)
	{
		auto RenderNormal = [&](int32 V)
		{
			const FIntPoint Range = Data.CornerRanges[V];
			FVector3f Sum = FVector3f::ZeroVector;
			for (int32 K = 0; K < Range.Y; ++K)
			{
				const FIntPoint Pair = Data.Corners[Range.X + K];
				Sum += (Surface[Pair.X] - Surface[V]) ^ (Surface[Pair.Y] - Surface[V]);
			}
			return Sum * Data.NormalSigns[V];
		};
		ZeroArrayNoShrink(SkinNormals, N);
		ForCpuItems(bParallel, N, [&](int32 I)
		{
			if (Frame.GetGroupMotionLimits(Data.Particles[I].Y).BackstopClearanceCm < 0.f) return;
			FVector3f Normal;
			if (Data.ParticleSkinVertices.IsEmpty()) Normal = RenderNormal(Data.Particles[I].X);
			else
			{
				const auto& V = Data.ParticleSkinVertices[I]; const auto& W = Data.ParticleSkinWeights[I];
				Normal = RenderNormal(V.X).GetSafeNormal() * W.X + RenderNormal(V.Y).GetSafeNormal() * W.Y + RenderNormal(V.Z).GetSafeNormal() * W.Z;
			}
			SkinNormals[I] = Normal.GetSafeNormal();
		});
	}
	TArray<float>& Mass = S.Mass;
	TArray<float>& Radius = S.Radius;
	TArray<float>& SkinStrengths = S.SkinStrengths;
	SkinStrengths.SetNumUninitialized(N, EAllowShrinking::No);
	Mass.SetNumUninitialized(N, EAllowShrinking::No);
	Radius.SetNumUninitialized(N, EAllowShrinking::No);
	R.FrameTargets.SetNumUninitialized(N);
	ForCpuItems(bParallel, N, [&](int32 I)
	{
		const auto& P = Data.Particles[I];
		R.FrameTargets[I] = ParticleSkin(I);
		Radius[I] = FMath::AsFloat(P.Z)*Frame.SolverGroups[2*P.Y+1].Z;
		SkinStrengths[I] = Frame.ParticleSkinStrength(P.Y, FMath::AsFloat(P.Z), Data.RestPositions[I]);
		Mass[I] = Radius[I]>0 && SkinStrengths[I]<1 ? 1.f : 0.f;
	});
#if WITH_EDITOR
	const int32 Grab = Frame.PreviewGrabParticle;
	const bool bGrab = bSimulate && Mass.IsValidIndex(Grab) && Mass[Grab] > 0 && !Frame.PreviewGrabTarget.ContainsNaN();
	if (bGrab) Mass[Grab] = 0; // Constraints move the neighbors around this kinematic particle.
#endif
	// A partially pinned tether anchor can move in the very pass that reads it.
	bool bIndependentTethers = bParallel;
	if (bIndependentTethers)
	{
		for (int32 I = 0; I < N; ++I)
		{
			const int32 AnchorIndex = Data.Tethers[I].X;
			if (AnchorIndex >= 0 && Mass[AnchorIndex] && Frame.TetherSlack[Data.Particles[I].Y] >= 0)
			{
				bIndependentTethers = false;
				break;
			}
		}
	}
	TArray<FVector3f>& X=R.Positions;
	if (R.bReset)
	{
		X = R.Previous = R.Targets = R.FrameTargets;
		R.PreviousOffsets.Init(FVector3f::ZeroVector,N);
	}
	else
	{
		X=Last->Positions; R.Previous=Last->Previous; R.Targets=Last->Targets;
		R.PreviousOffsets=Last->PreviousOffsets; R.Clock=Last->Clock;
		const FVector3f Shift(Frame.Transform.InverseTransformVector(Location-Last->Transform.GetLocation()));
		// Per group: the part of the turn the cloth resists (Rotation Inertia, capped by Max Rotation Speed).
		const float Angle = FrameTurn.Size();
		const FVector3f Axis = Angle > 0.f ? FrameTurn / Angle : FVector3f::ZeroVector;
		TArray<FQuat4f, TInlineAllocator<16>> GroupTurns;
		for (int32 G = 0; G < Groups; ++G)
		{
			const float GroupAngle = Frame.GetGroupMotionLimits(G).GetResistedAngle(Angle, Delta);
			GroupTurns.Add(GroupAngle > 0.f ? FQuat4f(Axis, GroupAngle) : FQuat4f::Identity);
		}
		ForCpuItems(bParallel, N, [&](int32 I)
		{
			const uint32 G=Data.Particles[I].Y;
			const FVector3f D=Shift*Frame.MotionGroups[G].X;
			if (GroupTurns[G].Equals(FQuat4f::Identity, 0.f))
			{
				X[I]-=D; R.Previous[I]-=D;
				// Without a tick this frame, both ends of the render interpolation must have moved (as on the GPU).
				R.PreviousOffsets[I]-=D;
				return;
			}
			const FVector3f Moved=GroupTurns[G].RotateVector(X[I])-D;
			R.PreviousOffsets[I]+=Moved-X[I];
			X[I]=Moved;
			R.Previous[I]=GroupTurns[G].RotateVector(R.Previous[I])-D;
		});
	}
	const FChiffonStepPlan Plan = Frame.AdvanceClock(R.Clock, bSimulate && !R.bReset ? Delta : 0.f);
	const float Step = Plan.Step;
	const int32 Ticks = Plan.Count;
#if !UE_BUILD_SHIPPING
	static const auto* LogTiming = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("chiffon.LogTiming"));
	if (LogTiming && LogTiming->GetValueOnAnyThread() != 0)
	{
		UE_LOG(LogTemp, Display, TEXT("CPU timing %s frame=%llu dt=%.5f ticks=%d step=%.6f limit=%d"),
			*Data.Name, Frame.PoseFrame, Delta, Ticks, Step, Frame.MaxUpdatesPerFrame);
	}
#endif
	const int32 ConstraintCount = Frame.bBendConstraints ? Data.Constraints.Num() : Data.NumDistanceConstraints();
	// Colors run in cook order. Edges within a color have disjoint endpoints.
	auto ForConstraintBatches = [&](auto&& Batch)
	{
		if (!bParallel)
		{
			Batch(0, ConstraintCount);
			return;
		}
		for (int32 Color = 0; Color < Data.NumDistanceColors; ++Color)
		{
			const FIntPoint Range = Data.ColorRanges[Color];
			ForCpuBatches(true, Range.X, Range.Y, Batch);
		}
	};
	const int32 StretchSweeps = !Frame.TetherSlack.ContainsByPredicate([](float Slack) { return Slack >= 0.f; }) ? 0 :
		(Frame.bCoarseToFineStretch && Frame.MaxStretchIterations < 0 ? 2 : Frame.MaxStretchIterations);
	int32 Steps=1;
	TArray<FIntPoint, TInlineAllocator<16>> SpringCounts;
	const FIntPoint MaxCounts = Frame.MaxSpringIterations(Frame.Iterations);
	const int32 Rounds = FMath::Max3(Frame.Iterations, MaxCounts.X, MaxCounts.Y);
	for (int32 G = 0; G < Groups; ++G)
		SpringCounts.Add(Frame.ResolveSpringIterations(G, Frame.Iterations));
	for (int32 G=0; G<Groups; ++G) Steps=FMath::Max(Steps,int32(Frame.SolverGroups[2*G+1].W));
	TArray<float>& Lambdas = S.Lambdas;
	TArray<FVector3f>& EdgeLambdas = S.EdgeLambdas;
	TArray<FVector3f>& PoseLambdas = S.PoseLambdas;
	TArray<FVector3f>& Anchor = S.Anchor;
	TArray<FVector3f>& CoarseDisplacement = S.CoarseDisplacement;
	Anchor.SetNumUninitialized(N, EAllowShrinking::No);
	auto PushCapsules = [&](int32 I, uint32 G)
	{
		for (int32 K=0; K<int32(Frame.MotionGroups[G].W); ++K)
		{
			const int32 J=2*(int32(Frame.MotionGroups[G].Z)+K);
			const FVector3f A(Frame.Capsules[J]), B(Frame.Capsules[J+1]);
			const FVector3f Q=FMath::ClosestPointOnSegment(X[I],A,B);
			const FVector3f D=X[I]-Q;
			if (D.SizeSquared()<FMath::Square(Frame.Capsules[J].W))
			{
				const FVector3f Before=X[I];
				X[I]=Q+D.GetSafeNormal(UE_SMALL_NUMBER,FVector3f::UpVector)*Frame.Capsules[J].W;
				const float Depth=(X[I]-Before).Size(), Mu=Frame.GetGroupMotionLimits(G).CollisionFriction;
				if (Mu > 0.f && Depth > 1.e-6f) X[I]=ApplyContactFriction(X[I], R.Previous[I], (X[I]-Before)/Depth, Depth, FMath::Min(Mu, 1.f));
			}
		}
	};
	// The limits around the skin target: the backstop (as ProjectBackstop on the GPU), then Max Swing Distance.
	auto ClampPin = [&](int32 I)
	{
		FVector3f P = X[I];
		const FChiffonGroupMotionLimits& Limits = Frame.GetGroupMotionLimits(Data.Particles[I].Y);
		if (!SkinNormals.IsEmpty() && Limits.BackstopClearanceCm >= 0.f && !SkinNormals[I].IsZero())
		{
			const FVector3f& Normal = SkinNormals[I];
			const float Clearance = FMath::AsFloat(Data.Particles[I].Z) * Limits.BackstopClearanceCm;
			if (Limits.BackstopRadiusCm <= 0.f) P += FMath::Max(0.f, -Clearance - ((P - Anchor[I]) | Normal)) * Normal;
			else
			{
				const FVector3f SphereCenter = Anchor[I] - (Limits.BackstopRadiusCm + Clearance) * Normal;
				const FVector3f D = P - SphereCenter;
				const float Length = D.Size();
				if (Length < Limits.BackstopRadiusCm) P = SphereCenter + Limits.BackstopRadiusCm * (Length > 1.e-6f ? D / Length : Normal);
			}
		}
		X[I] = Anchor[I] + (P - Anchor[I]).GetClampedToMaxSize(Radius[I]);
	};
	// After a requested reset, extra ticks at this frame's pose (as on the GPU), so the first frame starts settled.
	const int32 WarmupTicks = bRequestedReset && bSimulate ? FMath::Clamp(Frame.WarmupTicks, 0, ChiffonMaxWarmupTicks) : 0;
	// A reset frame has no previous pose: it starts from its own.
	const TArray<FVector3f>& StartPose = R.bReset ? R.FrameTargets : Last->FrameTargets;
	for (int32 Tick=0; Tick<Ticks+WarmupTicks; ++Tick)
	{
		const bool bWarmup = Tick >= Ticks;
		const float Begin = bWarmup ? 1.f : Plan.PoseFraction(Tick);
		const float End = bWarmup ? 1.f : Plan.PoseFraction(Tick + 1);
		ForCpuItems(bParallel, N, [&](int32 I) { R.PreviousOffsets[I] = X[I] - R.Targets[I]; });
		for (int32 Sub=0; Sub<Steps; ++Sub)
		{
			ForCpuItems(bParallel, N, [&](int32 I)
			{
				const uint32 G=Data.Particles[I].Y;
				const float Substeps=Frame.SolverGroups[2*G+1].W;
				if (Sub>=Substeps) return;
				const float Dt=Step/Substeps;
				Anchor[I]=FMath::Lerp(StartPose[I],R.FrameTargets[I],FMath::Lerp(Begin,End,(Sub+1)/Substeps));
				const FVector3f Old=X[I];
				const FVector4f Motion=Frame.SolverGroups[2*G];
				const float VelocityScale = Tick == 0 && Sub == 0 && !bWarmup ? Plan.FirstVelocityScale : 1.f;
				FVector3f V=(Old-R.Previous[I])*VelocityScale*FMath::Pow(1.f-Motion.W,Dt*60.f);
				if (Frame.MotionGroups[G].Y>0) V=V.GetClampedToMaxSize(Frame.MotionGroups[G].Y*Dt);
				X[I]=Mass[I] ? Old+V+FVector3f(Motion)*(Dt*Dt) : Anchor[I];
				R.Previous[I]=Old;
			});
#if WITH_EDITOR
			if (bGrab)
			{
				X[Grab] = Anchor[Grab] + (Frame.PreviewGrabTarget - Anchor[Grab]).GetClampedToMaxSize(Radius[Grab]);
				if (Frame.PreviewGrabNeighbors)
				{
					for (const FChiffonPreviewGrabPoint& Point : *Frame.PreviewGrabNeighbors)
					{
						const int32 I = Point.Particle;
						if (!Mass.IsValidIndex(I) || Mass[I] == 0 || Sub >= Frame.SolverGroups[2*Data.Particles[I].Y+1].W) continue;
						const FVector3f Target = Anchor[I] + (Frame.PreviewGrabTarget + Point.Offset - Anchor[I]).GetClampedToMaxSize(Radius[I]);
						const FVector3f Correction = (Target - X[I]) * Point.Weight;
						X[I] += Correction;
						R.Previous[I] += Correction;
					}
				}
			}
#endif
			ZeroArrayNoShrink(Lambdas, ConstraintCount);
			ZeroArrayNoShrink(PoseLambdas, N);
			ZeroArrayNoShrink(EdgeLambdas, ConstraintCount);
			for (int32 Iter = Frame.Iterations - Rounds; Iter < Frame.Iterations; ++Iter)
			{
				const int32 SpringIndex = FChiffonFrame::SpringIterationIndex(Iter, Frame.Iterations);
				ForConstraintBatches([&](int32 First, int32 EndIndex)
				{
					for (int32 C=First; C<EndIndex; ++C)
					{
						const auto& Constraint=Data.Constraints[C];
						const uint32 G=Data.Particles[Constraint.Indices.X].Y;
						const auto Params=Frame.SolverGroups[2*G+1];
						if (Sub>=Params.W) continue;
						if (Iter >= 0) ProjectConstraint(Constraint,X,Mass,Params,Step/Params.W,Lambdas[C]);
						if (SpringIndex >= SpringCounts[G].X) continue;
						const int32 A=Constraint.Indices.X, B=Constraint.Indices.Y;
						const float Shape=Frame.ShapeStiffness[G], Weight=Mass[A]+Mass[B];
						if (Constraint.Rest.Y<=0 && Shape>0 && Weight>0)
						{
							const FVector3f TargetEdge=Anchor[A]-Anchor[B];
							if (TargetEdge.IsNearlyZero(1.e-8f)) continue;
							const FVector3f Desired=TargetEdge.GetSafeNormal()*Constraint.Rest.X;
							const float S2=Shape*Shape, S8=FMath::Pow(S2,4.f);
							const float Compliance=(1.f-S8)/FMath::Max(100000.f*S2*(.0625f+.9375f*S8*S8),1.e-8f);
							const float Alpha=Compliance/FMath::Square(Step/Params.W);
							const FVector3f Correction=(Desired-(X[A]-X[B])-Alpha*EdgeLambdas[C])/(Weight+Alpha);
							EdgeLambdas[C]+=Correction;
							X[A]+=Mass[A]*Correction;
							X[B]-=Mass[B]*Correction;
						}
					}
				});
				ForCpuItems(bParallel && (Iter < 0 || bIndependentTethers), N, [&](int32 I)
				{
					const uint32 G=Data.Particles[I].Y;
					if (!Mass[I] || Sub>=Frame.SolverGroups[2*G+1].W) return;
					const float Shape=SkinStrengths[I];
					const float Dt=Step/Frame.SolverGroups[2*G+1].W;
					if (Shape>0 && SpringIndex < SpringCounts[G].Y)
					{
						const float S4=FMath::Pow(Shape,4.f);
						const float Scale=0.0625f+0.9375f*FMath::Pow(S4,4.f);
						const float Compliance=FMath::Square(1.f-Shape)/FMath::Max(1000.f*S4*S4*Scale,1.e-12f);
						const float Alpha=Compliance/(Dt*Dt);
						const FVector3f Correction=(Anchor[I]-X[I]-Alpha*PoseLambdas[I])/(1.f+Alpha);
						PoseLambdas[I]+=Correction;
						X[I]+=Correction;
						if (Iter < 0) ClampPin(I);
					}
					if (Iter < 0) return;
					const auto T=Data.Tethers[I];
					if (T.X>=0 && Frame.TetherSlack[G]>=0)
						X[I]=X[T.X]+(X[I]-X[T.X]).GetClampedToMaxSize(FMath::AsFloat(uint32(T.Y))*(1+Frame.TetherSlack[G]));
					if (bCollide && Frame.CapsulePushOutIterations < 0) PushCapsules(I,G);
					ClampPin(I);
				});
				if (Iter < 0) continue;
				const int32 CoarseLevels = Frame.bCoarseToFineStretch ? Data.StretchLevelsForBudget(StretchSweeps, N) : 0;
				auto Shorten = [&](uint32 A, uint32 B, float Rest)
				{
					const uint32 G = Data.Particles[A].Y;
					const float Weight = Mass[A] + Mass[B];
					if (Sub >= Frame.SolverGroups[2*G+1].W || Frame.TetherSlack[G] < 0 || Weight <= 0) return false;
					const FVector3f Segment = X[B] - X[A];
					const float Length = Segment.Size(), Limit = Rest * (1.f + Frame.TetherSlack[G]);
					if (Length <= Limit || Length <= UE_SMALL_NUMBER) return false;
					const FVector3f Correction = Segment * ((Length - Limit) / (Length * Weight));
					X[A] += Mass[A] * Correction;
					X[B] -= Mass[B] * Correction;
					for (uint32 I : {A, B})
					{
						if (Mass[I] <= 0) continue;
						if (bCollide && Frame.CapsulePushOutIterations < 0) PushCapsules(I,Data.Particles[I].Y);
						ClampPin(I);
					}
					return true;
				};
				for (int32 Sweep = 0; Sweep < StretchSweeps; ++Sweep)
				{
					if (Sweep < CoarseLevels)
					{
						const int32 Base = (CoarseLevels - Sweep - 1) * N;
						CoarseDisplacement.SetNumUninitialized(N, EAllowShrinking::No);
						ForCpuItems(bParallel, N, [&](int32 I)
						{
							CoarseDisplacement[I] = FVector3f::ZeroVector;
							const uint32 G = Data.Particles[I].Y;
							if (Mass[I] <= 0 || Sub >= Frame.SolverGroups[2*G+1].W || Frame.TetherSlack[G] < 0) return;
							const auto& Range = Data.CoarseRanges[Base + I];
							FVector3f Sum = FVector3f::ZeroVector;
							float TotalWeight = 0;
							for (uint32 K = 0; K < Range.W; ++K)
							{
								const uint32 Entry = Range.Z + 2*K;
								const uint32 Other = Data.CoarseAdjacency[Entry];
								const FVector3f Segment = X[Other] - X[I];
								const float Length = Segment.Size();
								const float Rest = FMath::AsFloat(Data.CoarseAdjacency[Entry+1]);
								const float Limit = Rest * (1.f + Frame.TetherSlack[G]);
								if (Length <= Limit || Length <= UE_SMALL_NUMBER) continue;
								const float Strain = (Length - Limit) / FMath::Max(Rest, 1.e-6f);
								Sum += Segment * (Strain * Mass[I] * (Length - Limit) / (Length * (Mass[I] + Mass[Other])));
								TotalWeight += Strain;
							}
							CoarseDisplacement[I] = Sum / FMath::Max(TotalWeight, 1.e-12f);
						});
						ForCpuItems(bParallel, N, [&](int32 I)
						{
							const uint32 G = Data.Particles[I].Y;
							if (Mass[I] <= 0 || Sub >= Frame.SolverGroups[2*G+1].W) return;
							const auto& Range = Data.CoarseRanges[Base + I];
							FVector3f Correction = FVector3f::ZeroVector;
							for (uint32 K = 0; K < Range.Y; ++K)
							{
								const uint32 Entry = Range.X + 2*K;
								Correction += FMath::AsFloat(Data.CoarseAdjacency[Entry+1]) * CoarseDisplacement[Data.CoarseAdjacency[Entry]];
							}
							if (Correction == FVector3f::ZeroVector) return;
							X[I] += Correction;
							if (bCollide && Frame.CapsulePushOutIterations < 0) PushCapsules(I, G);
							ClampPin(I);
						});
						continue;
					}
					std::atomic<bool> bExceeded{false};
					ForConstraintBatches([&](int32 First, int32 EndIndex)
					{
						bool bChanged = false;
						for (int32 C = First; C < EndIndex; ++C)
						{
							const auto& Edge = Data.Constraints[C];
							if (Edge.Rest.Y == 0) bChanged |= Shorten(Edge.Indices.X, Edge.Indices.Y, Edge.Rest.X);
						}
						if (bChanged) bExceeded.store(true, std::memory_order_relaxed);
					});
					if (!bExceeded.load(std::memory_order_relaxed)) break;
				}
				if (bCollide && Frame.CapsulePushOutIterations > 0)
				ForCpuItems(bParallel, N, [&](int32 I)
				{
					const uint32 G = Data.Particles[I].Y;
					if (!Mass[I] || Sub >= Frame.SolverGroups[2*G+1].W || Frame.MotionGroups[G].W == 0) return;
					for (int32 Sweep = 0; Sweep < Frame.CapsulePushOutIterations; ++Sweep)
					{
						const FVector3f Before = X[I];
						PushCapsules(I,G);
						ClampPin(I);
						if (X[I] == Before) break;
					}
				});
			}
			for (int32 Sweep = 0; bCollide && Frame.bTriangleCollision && Sweep < Frame.MeshPushOutIterations; ++Sweep)
			{
				ContactSurfaces(Data,Frame,Surface,X,R.Previous,Mass,Sub,S);
				if (Frame.EdgeContacts.ContainsByPredicate([](uint32 Mode){ return Mode!=0; }))
					ContactEdges(Data,Frame,Border,X,R.Previous,Mass,Sub,S);
			}
			ForCpuItems(bParallel, N, [&](int32 I)
			{
				if (Sub < Frame.SolverGroups[2*Data.Particles[I].Y+1].W)
					ClampPin(I);
			});
		}
		R.Targets=Anchor;
	}
#if WITH_EDITOR
	if (bGrab)
	{
		// Keep the grabbed point under the cursor even on frames between fixed ticks.
		// Match both interpolation endpoints and the Verlet history so release has no artificial kick.
		const FVector3f Offset = (Frame.PreviewGrabTarget - R.FrameTargets[Grab]).GetClampedToMaxSize(Radius[Grab]);
		R.PreviousOffsets[Grab] = Offset;
		X[Grab] = R.Targets[Grab] + Offset;
		R.Previous[Grab] = X[Grab];
		Mass[Grab] = 1;
	}
#endif
	R.ParticleOffsets.SetNumUninitialized(N);
	std::atomic<bool> bInvalidOffset{false};
	// A reset frame shows its solved state whole (as on the GPU); before warmup existed it was at the skin either way.
	const float InterpolationAlpha = R.bReset ? 1.f : Plan.InterpolationAlpha();
	// Only the displayed offsets are blended toward the skin; the solver history stays whole.
	const float SimulationBlend = Frame.GetSimulationBlend();
	ForCpuItems(bParallel, N, [&](int32 I)
	{
		const FVector3f Offset=Mass[I] ? FMath::Lerp(R.PreviousOffsets[I],X[I]-R.Targets[I],InterpolationAlpha).GetClampedToMaxSize(Radius[I]) : FVector3f::ZeroVector;
		if (Offset.ContainsNaN() || X[I].ContainsNaN()) bInvalidOffset.store(true, std::memory_order_relaxed);
		R.ParticleOffsets[I] = FVector4f(Offset * SimulationBlend, Frame.SolverGroups[2*Data.Particles[I].Y+1].Z);
	});
	if (bInvalidOffset.load(std::memory_order_relaxed)) return nullptr;
#if WITH_EDITOR
	if (StartCycles) R.SolveMs = FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - StartCycles);
#endif
	return Result;
}

void PrepareChiffonCpu(TSharedPtr<FChiffonCpuContext>& Context, const USkinnedMeshComponent& Component,
	const FChiffonInstanceData& Input, FChiffonFrame& Frame, float Delta, bool bPublish)
{
	const int32 LOD=Component.GetPredictedLODLevel();
	const auto Data=Input.LODs.FindRef(LOD);
	const auto* Mesh=Component.GetSkinnedAsset();
	const auto* Render=Mesh ? Mesh->GetResourceForRendering() : nullptr;
	if (!Data || Frame.BoneRows.IsEmpty() || Frame.MotionGroups.IsEmpty() || !Render || !Render->LODRenderData.IsValidIndex(LOD))
	{
		Context.Reset();
		Frame.CpuUnavailable=TEXT("CPU pose or LOD unavailable");
		return;
	}
	const auto* Weights=Component.GetSkinWeightBuffer(LOD);
	if (!Context || Context->Data!=Data || Context->WeightKey!=Weights)
	{
		Context=MakeShared<FChiffonCpuContext>();
		Context->Data=Data; Context->WeightKey=Weights;
		if (Weights) Context->Skin=ReadChiffonSkinData(Render->LODRenderData[LOD],*Weights,*Data);
	}
	if (!Context->BorderEdges && Frame.bTriangleCollision && Frame.EdgeContacts.Contains(2u))
		Context->BorderEdges = MakeShared<TArray<uint32>>(GetChiffonBorderEdgeFlags(*Data));
	if (!Context->Skin)
	{
		Frame.CpuUnavailable=TEXT("CPU skin weights unavailable; rebuild cook or enable CPU access for this weight profile");
		return;
	}
	if (!CaptureMorphs(*Context, Component, LOD, Frame))
	{
		Context.Reset();
		return;
	}
	static const auto* Sim=IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("chiffon.Simulate"));
	static const auto* Collision=IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("chiffon.Collision"));
	const bool bSimulate=!Sim || Sim->GetValueOnGameThread()!=0;
	const bool bCollide=!Collision || Collision->GetValueOnGameThread()!=0;
	if (!Context->Pending || !ChiffonSameSolverInputs(Context->Pose,Frame) || Context->PendingDelta!=Delta ||
		Context->bPendingSimulate!=bSimulate || Context->bPendingCollide!=bCollide)
	{
		const auto Prior=Context->CommittedFrame==Frame.PoseFrame ? Context->Prior :
			(Context->CommittedFrame+1==Frame.PoseFrame ? Context->Committed : nullptr);
		auto Job=MakeShared<FChiffonCpuJob>();
		Job->Data=Data; Job->LOD=LOD;
		auto Work=[Data,Skin=Context->Skin,Border=Context->BorderEdges,ScratchPool=Context->ScratchPool,Pose=Frame,Prior,Delta,bSimulate,bCollide]()
		{
			const auto History=Prior ? Prior->Task.GetResult() : nullptr;
			static const TArray<uint32> NoBorderEdges;
			TUniquePtr<FChiffonCpuScratch> Scratch = ScratchPool->Acquire();
			auto Result = SolveChiffonCpu(*Data,*Skin,Border ? *Border : NoBorderEdges,Pose,Delta,History.Get(),bSimulate,bCollide,CVarCpuParallel.GetValueOnAnyThread() != 0,Scratch.Get());
			ScratchPool->Release(MoveTemp(Scratch));
			return Result;
		};
		Job->Task=Prior ? UE::Tasks::Launch(UE_SOURCE_LOCATION,MoveTemp(Work),UE::Tasks::Prerequisites(Prior->Task))
			: UE::Tasks::Launch(UE_SOURCE_LOCATION,MoveTemp(Work));
		Context->Pending=Job; Context->Pose=Frame; Context->PendingDelta=Delta;
		Context->bPendingSimulate=bSimulate; Context->bPendingCollide=bCollide;
	}
	if (bPublish)
	{
		if (Context->CommittedFrame!=Frame.PoseFrame) Context->Prior=Context->Committed;
		Context->Committed=Context->Pending;
		Context->CommittedFrame=Frame.PoseFrame;
		Frame.CpuJob=Context->Pending;
	}
}
