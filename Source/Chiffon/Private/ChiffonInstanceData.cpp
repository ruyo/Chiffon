#include "ChiffonSimulation.h"
#include "ChiffonDeformer.h"
#include "ChiffonSetting.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/ScopeLock.h"

DEFINE_LOG_CATEGORY_STATIC(LogChiffonInstanceData, Log, All);

namespace
{
// Build the render-only stencil once on the original welded surface. No per-frame searches.
void BuildFadePairs(const FChiffonCookedData& Cook, FChiffonSimulationData& Data)
{
	const auto& Rest = Cook.CpuSkin.Positions;
	if (Data.BindingParticles.IsEmpty() || Rest.Num() != Data.RenderToParticle.Num() ||
		Data.CornerRanges.Num() != Rest.Num() || Data.MemberRanges.IsEmpty()) return;
	const int32 Count = Data.MemberRanges.Num();
	TArray<uint8> Retained, Protected;
	Retained.Init(0, Count);
	Protected.Init(0, Count);
	for (const auto& P : Cook.Particles)
	{
		const int32 W = Data.NormalMapping[P.RenderVertex];
		if (Retained.IsValidIndex(W)) Retained[W] = 1;
	}
	auto Rep = [&](int32 W) { return int32(Data.Members[Data.MemberRanges[W].X]); };
	auto Mask = [&](int32 W) { return Data.BindingWeights[Rep(W)].W; };
	auto Fade = [&](int32 W) { return Mask(W) > 0 && Mask(W) < 1; };
	struct FPair { int32 A, B; float Score, T; };
	TArray<TArray<FPair, TInlineAllocator<2>>> Pairs;
	Pairs.SetNum(Count);
	for (int32 W=0; W<Count; ++W)
	{
		const FIntPoint Range = Data.MemberRanges[W];
		if (!Range.Y) continue;
		const int32 Group = Cook.Particles[Data.RenderToParticle[Rep(W)]].Group;
		TArray<int32, TInlineAllocator<12>> Neighbors;
		for (int32 J=0; J<Range.Y; ++J)
		{
			const FIntPoint R = Data.CornerRanges[Data.Members[Range.X+J]];
			for (int32 K=0; K<R.Y; ++K)
			{
				const FIntPoint Ends = Data.Corners[R.X+K];
				for (int32 V : {Ends.X, Ends.Y})
				{
					const int32 P = Data.RenderToParticle[V];
					if (P >= 0 && Cook.Particles[P].Group == Group && Data.NormalMapping[V] != W)
						Neighbors.AddUnique(Data.NormalMapping[V]);
				}
			}
		}
		bool bTouchesFade = Fade(W);
		for (int32 N : Neighbors) bTouchesFade |= Fade(N);
		if (!bTouchesFade) continue;
		Neighbors.Sort();
		const FVector3f Center = Rest[Rep(W)];
		FPair Best[2]{};
		for (int32 J=0; J<Neighbors.Num(); ++J)
		for (int32 K=J+1; K<Neighbors.Num(); ++K)
		{
			const int32 A=Neighbors[J], B=Neighbors[K];
			const FVector3f U=Rest[Rep(A)]-Center, V=Rest[Rep(B)]-Center;
			const float L=U.Size(), H=V.Size();
			if (FMath::Min(L,H)<1.e-4f || FMath::Max(L,H)>3.f*FMath::Min(L,H) ||
				(U | V) > -0.93f*L*H) continue;
			FPair Candidate{A,B,2.f*L*H/(L+H),L/(L+H)};
			if (Candidate.Score >= Best[0].Score) { Best[1]=Best[0]; Best[0]=Candidate; }
			else if (Candidate.Score >= Best[1].Score) Best[1]=Candidate;
		}
		for (int32 J=0; J<2; ++J)
		{
			const auto& Pair = Best[J];
			if (!Pair.Score) break;
			const int32 A=Pair.A, B=Pair.B;
			if (J && (A==Best[0].A || B==Best[0].A || A==Best[0].B || B==Best[0].B)) continue;
			if (!(Fade(A) || Fade(B) || Fade(W)) || FMath::Abs(Mask(A)-Mask(B)) <= 0.05f) continue;
			if (Mask(A)==0 || Mask(B)==0 || Mask(W)==0)
				Protected[A]=Protected[B]=Protected[W]=1;
			else Pairs[W].Add(Pair);
		}
	}
	int32 Anchors=0, Blended=0;
	for (int32 W=0; W<Count; ++W)
	{
		const auto Range=Data.MemberRanges[W];
		if (!Range.Y || Retained[W] || Mask(W)<=0) continue;
		// BindingParticles.w: 0 unchanged, 1 near a pin, 2+ indexes the pair stream.
		uint32 Code=0;
		if (Protected[W])
		{
			if (Mask(W)>=0.25f) continue;
			Code=1;
			++Anchors;
		}
		else if (Pairs[W].Num())
		{
			Code=2+Data.FadePairs.Num();
			for (const auto& Pair : Pairs[W])
				Data.FadePairs.Add({uint32(Rep(Pair.A)), uint32(Rep(Pair.B)), FMath::AsUInt(Pair.T), uint32(Pairs[W].Num())});
			++Blended;
		}
		for (int32 J=0; J<Range.Y; ++J)
			Data.BindingParticles[Data.Members[Range.X+J]].W=Code;
	}
	UE_LOG(LogChiffonInstanceData, Display, TEXT("Fade interpolation: pinned neighbors=%d blended=%d pairs=%d"), Anchors, Blended, Data.FadePairs.Num());
}

TSharedPtr<FChiffonSimulationData, ESPMode::ThreadSafe> Snapshot(const UChiffonDeformer& Deformer, const UChiffonCookCache& Cache)
{
	const FChiffonCookedData& Cook = Cache.Data;
	if (Cache.FormatVersion != UChiffonCookCache::CurrentFormatVersion || Cache.Fingerprint.IsEmpty() || Cache.BuiltSettings != Deformer.Settings || Cook.Particles.IsEmpty()) return nullptr;
	auto Out = MakeShared<FChiffonSimulationData, ESPMode::ThreadSafe>();
	if (Cook.CpuSkin.Positions.Num() == Cook.RenderToParticle.Num() && Cook.CpuSkin.Ranges.Num() == Cook.RenderToParticle.Num())
		Out->CpuSkin = MakeShared<FChiffonCpuSkinData>(Cook.CpuSkin);
	Out->OriginalParticleCount = FMath::Max(Cook.OriginalParticleCount, Cook.Particles.Num());
	Out->Name = Cache.GetName(); Out->RenderToParticle = Cook.RenderToParticle;
	Out->NormalMapping = Cook.RenderNormalGroups.IsEmpty() ? Cook.RenderToParticle : Cook.RenderNormalGroups;
	if (!Cook.ValidateFollowers() || !Cook.ValidateSoftBody()) return nullptr;
	Out->SoftTets = Cook.SoftTets;
	Out->SoftColorOffsets = Cook.SoftColorOffsets;
	if (!Cook.SoftTets.IsEmpty())
	{
		for (int32 P=0; P<Cook.Particles.Num(); ++P)
		{
			if (Cook.SoftInvMass[P] > 0.f) Out->SoftParticles.Add(uint32(P));
			const int32 V=Cook.Particles[P].RenderVertex;
			const int32 Start=Out->SoftBoneWeights.Num();
			if (Cook.SoftInvMass[P]>0 && Cook.CpuSkin.Ranges.IsValidIndex(V))
			{
				const auto Range=Cook.CpuSkin.Ranges[V];
				if (Range.X<0 || Range.Y<0 || int64(Range.X)+Range.Y>Cook.CpuSkin.Influences.Num()) return nullptr;
				if (Range.Y>0) Out->SoftBoneWeights.Append(Cook.CpuSkin.Influences.GetData()+Range.X,Range.Y);
			}
			Out->SoftBoneRanges.Emplace(Start, Out->SoftBoneWeights.Num()-Start);
		}
		// Soft particles by group for the whole-body swing, which sums each group in one workgroup.
		{
			const int32 GroupCount = Deformer.Settings.Num();
			Out->SoftGroupRanges.SetNumZeroed(GroupCount);
			for (uint32 P : Out->SoftParticles)
			{
				const int32 Group = Cook.Particles[P].Group;
				if (Out->SoftGroupRanges.IsValidIndex(Group)) ++Out->SoftGroupRanges[Group].Y;
			}
			uint32 Cursor = 0;
			for (FUintVector2& Range : Out->SoftGroupRanges) { Range.X = Cursor; Cursor += Range.Y; }
			Out->SoftGroupParticles.SetNumUninitialized(Cursor);
			TArray<uint32> Fill;
			Fill.SetNumZeroed(GroupCount);
			for (uint32 P : Out->SoftParticles)
			{
				const int32 Group = Cook.Particles[P].Group;
				if (Out->SoftGroupRanges.IsValidIndex(Group)) Out->SoftGroupParticles[Out->SoftGroupRanges[Group].X + Fill[Group]++] = P;
			}
		}
		// CSR adjacency for the two sets of mobile nodes; the third layer is kinematic.
		Out->SoftNodeRanges.SetNumZeroed(2 * Cook.Particles.Num());
		for (const auto& T : Cook.SoftTets)
			for (int32 K = 0; K < 4; ++K) if (Out->SoftNodeRanges.IsValidIndex(T.Nodes[K])) ++Out->SoftNodeRanges[T.Nodes[K]].Y;
		uint32 Total = 0;
		for (auto& Range : Out->SoftNodeRanges)
		{
			Range.X = Total;
			Total += Range.Y;
			Range.Y = 0;
		}
		Out->SoftNodeCorners.SetNumUninitialized(Total);
		for (int32 I = 0; I < Cook.SoftTets.Num(); ++I)
			for (int32 K = 0; K < 4; ++K)
			{
				const uint32 Node = Cook.SoftTets[I].Nodes[K];
				if (!Out->SoftNodeRanges.IsValidIndex(Node)) continue;
				auto& Range = Out->SoftNodeRanges[Node];
				Out->SoftNodeCorners[Range.X + Range.Y++] = 4 * I + K;
			}
		// Group the 6 tetrahedra of each surface prism so one thread solves inner-to-outer along the column,
		// cutting Gauss-Seidel color dispatches from ~6x vertex valence down to triangle vertex-conflict colors.
		const int32 Count = Cook.Particles.Num();
		struct FPrismBucket
		{
			TArray<int32, TInlineAllocator<4>> Columns;
			TArray<uint32, TInlineAllocator<6>> Tets;
			int32 DegreeSum = 0;
		};
		TMap<FIntVector4, TArray<uint32>> Grouped;
		for (int32 I = 0; I < Cook.SoftTets.Num(); ++I)
		{
			const auto& Tet = Cook.SoftTets[I];
			TArray<int32, TInlineAllocator<4>> Base;
			for (uint32 Node : {Tet.Nodes.X, Tet.Nodes.Y, Tet.Nodes.Z, Tet.Nodes.W})
				Base.AddUnique(int32(Node % uint32(Count)));
			Base.Sort();
			FIntVector4 Key(INDEX_NONE, INDEX_NONE, INDEX_NONE, INDEX_NONE);
			for (int32 K = 0; K < Base.Num() && K < 4; ++K) Key[K] = Base[K];
			Grouped.FindOrAdd(Key).Add(uint32(I));
		}
		TArray<FPrismBucket> Prisms;
		TArray<int32> ColumnDegree;
		ColumnDegree.Init(0, Count);
		for (auto& Pair : Grouped)
		{
			// Solve inner (bone-attached Layer 2) tets before outer (visible Layer 0) tets within each prism.
			Pair.Value.StableSort([&](uint32 A, uint32 B)
			{
				auto MaxLayer = [&](uint32 Index)
				{
					const auto& N = Cook.SoftTets[Index].Nodes;
					return FMath::Max(FMath::Max(N.X, N.Y), FMath::Max(N.Z, N.W)) / uint32(Count);
				};
				return MaxLayer(A) > MaxLayer(B);
			});
			TArray<int32, TInlineAllocator<4>> Columns;
			for (int32 K = 0; K < 4; ++K) if (Pair.Key[K] != INDEX_NONE) Columns.Add(Pair.Key[K]);
			for (int32 Offset = 0; Offset < Pair.Value.Num(); Offset += 6)
			{
				auto& Prism = Prisms.AddDefaulted_GetRef();
				Prism.Columns = Columns;
				const int32 Take = FMath::Min(6, Pair.Value.Num() - Offset);
				for (int32 K = 0; K < Take; ++K) Prism.Tets.Add(Pair.Value[Offset + K]);
				for (int32 Col : Columns) ++ColumnDegree[Col];
			}
		}
		for (auto& Prism : Prisms)
			for (int32 Col : Prism.Columns) Prism.DegreeSum += ColumnDegree[Col];
		Prisms.StableSort([](const FPrismBucket& A, const FPrismBucket& B) { return A.DegreeSum > B.DegreeSum; });
		TArray<TArray<uint64, TInlineAllocator<1>>> UsedColors;
		UsedColors.SetNum(Count);
		TArray<TArray<int32>> ColorBuckets;
		for (int32 PIdx = 0; PIdx < Prisms.Num(); ++PIdx)
		{
			const auto& Prism = Prisms[PIdx];
			int32 Word = 0;
			uint64 Taken = 0;
			for (;; ++Word)
			{
				Taken = 0;
				for (int32 Col : Prism.Columns) if (UsedColors[Col].IsValidIndex(Word)) Taken |= UsedColors[Col][Word];
				if (Taken != MAX_uint64) break;
			}
			const int32 Bit = int32(FMath::CountTrailingZeros64(~Taken));
			const int32 Color = Word * 64 + Bit;
			if (ColorBuckets.Num() <= Color) ColorBuckets.SetNum(Color + 1);
			ColorBuckets[Color].Add(PIdx);
			for (int32 Col : Prism.Columns)
			{
				if (UsedColors[Col].Num() <= Word) UsedColors[Col].SetNumZeroed(Word + 1);
				UsedColors[Col][Word] |= uint64(1) << Bit;
			}
		}
		// Runtime GPU layout only: word offsets for each color (plus sentinel), then
		// 16 words per prism. The original inner-to-outer tet order is significant.
		int32 PrismCursor = 0;
		Out->SoftPrismTets.SetNumZeroed(ColorBuckets.Num() + 1);
		for (const auto& Bucket : ColorBuckets)
		{
			if (Bucket.IsEmpty()) continue;
			Out->SoftPrismTets[Out->SoftPrismColorOffsets.Num()] = Out->SoftPrismTets.Num();
			Out->SoftPrismColorOffsets.Add(PrismCursor);
			for (int32 PIdx : Bucket)
			{
				const auto& Prism = Prisms[PIdx];
				const auto& Tets = Prism.Tets;
				for (int32 K = 0; K < 4; ++K)
					Out->SoftPrismTets.Add(Prism.Columns.IsValidIndex(K) ? uint32(Prism.Columns[K]) : MAX_uint32);
				for (int32 K = 0; K < 6; ++K)
				{
					const uint32 Tet = Tets.IsValidIndex(K) ? Tets[K] : MAX_uint32;
					uint32 Corners = 0;
					if (Tet != MAX_uint32)
					{
						// A four-bit local address selects one of four columns in three layers.
						for (int32 J = 0; J < 4; ++J)
						{
							const uint32 Node = Cook.SoftTets[Tet].Nodes[J];
							const int32 Column = Prism.Columns.IndexOfByKey(int32(Node % Count));
							check(Column != INDEX_NONE);
							Corners |= (4u * (Node / Count) + Column) << (4 * J);
						}
					}
					Out->SoftPrismTets.Add(Tet);
					Out->SoftPrismTets.Add(Corners);
				}
				++PrismCursor;
			}
		}
		Out->SoftPrismTets[Out->SoftPrismColorOffsets.Num()] = Out->SoftPrismTets.Num();
		Out->SoftPrismColorOffsets.Add(PrismCursor);
	}
	Out->SoftBacking = Cook.SoftBacking;
	Out->SoftInvMass = Cook.SoftInvMass;
	if (!Cook.SoftTets.IsEmpty() && Out->SoftInvMass.Num() == 2 * Cook.Particles.Num())
	{
		// Soft-body inverse masses are inverse lumped volumes (cm^-3, i.e. g^-1 at 1 g/cm^3 tissue density).
		// Store negative area-weighted inverse masses (0.05 g/cm^2 fabric areal density) for cloth particles so
		// two-way cloth/tissue contacts stay dimensionally consistent and resolution-independent.
		constexpr float ClothArealDensity = 0.05f;
		TArray<float> LumpedArea;
		LumpedArea.Init(0.f, Cook.Particles.Num());
		TArray<double> GroupAreaSum;
		TArray<int32> GroupAreaCount;
		GroupAreaSum.Init(0.0, Deformer.Settings.Num());
		GroupAreaCount.Init(0, Deformer.Settings.Num());
		for (const FIntVector& T : Cook.Triangles)
		{
			if (!Cook.Particles.IsValidIndex(T.X) || !Cook.Particles.IsValidIndex(T.Y) || !Cook.Particles.IsValidIndex(T.Z)) continue;
			const float ThirdArea = ((Cook.Particles[T.Y].Position - Cook.Particles[T.X].Position) ^
				(Cook.Particles[T.Z].Position - Cook.Particles[T.X].Position)).Size() * (0.5f / 3.f);
			LumpedArea[T.X] += ThirdArea;
			LumpedArea[T.Y] += ThirdArea;
			LumpedArea[T.Z] += ThirdArea;
		}
		for (int32 P = 0; P < Cook.Particles.Num(); ++P)
		{
			const int32 G = Cook.Particles[P].Group;
			if (Out->SoftInvMass[P] == 0.f && GroupAreaSum.IsValidIndex(G) && LumpedArea[P] > 0.f)
			{
				GroupAreaSum[G] += LumpedArea[P];
				++GroupAreaCount[G];
			}
		}
		for (int32 P = 0; P < Cook.Particles.Num(); ++P)
		{
			if (Out->SoftInvMass[P] > 0.f) continue;
			const int32 G = Cook.Particles[P].Group;
			float Area = LumpedArea[P];
			if (Area <= 0.f && GroupAreaCount.IsValidIndex(G) && GroupAreaCount[G] > 0)
			{
				Area = float(GroupAreaSum[G] / GroupAreaCount[G]);
			}
			if (Area <= 0.f) Area = 1.f;
			Out->SoftInvMass[P] = -1.f / FMath::Max(ClothArealDensity * Area, 1.e-3f);
		}
	}
	for (const auto& Binding : Cook.Followers)
	{
		if (Binding.Vertices.Y == INDEX_NONE) continue;
		// ValidateFollowers checked that all three source vertices belong to the same group.
		const int32 Group = Cook.Particles[Cook.RenderToParticle[Binding.Vertices.Y]].Group;
		if (!Deformer.Settings.IsValidIndex(Group) || !Deformer.Settings[Group]) return nullptr;
		auto& Follower = Out->Followers.Add_GetRef(Binding);
		Follower.bSoftBodyTarget = Deformer.Settings[Group]->Mode == EChiffonCardMode::SoftBody;
	}
	Out->BindingWeights = Cook.RenderBindingWeights;
	for (const auto& B : Cook.RenderBindingParticles) Out->BindingParticles.Add({uint32(B.X),uint32(B.Y),uint32(B.Z),0});
	if (!Out->BindingParticles.IsEmpty() && (Out->BindingParticles.Num()!=Out->RenderToParticle.Num() || Out->BindingWeights.Num()!=Out->RenderToParticle.Num())) return nullptr;
	Out->NumGroups = Deformer.Settings.Num();
	for (const UChiffonSetting* Setting : Deformer.Settings)
	{
		if (!Setting || Setting->Gravity.ContainsNaN() || !FMath::IsFinite(Setting->Stiffness) || !FMath::IsFinite(Setting->BendStiffness) ||
			!FMath::IsFinite(Setting->SkinPositionStiffness) || !FMath::IsFinite(Setting->SkinPositionTipMultiplier) ||
			!FMath::IsFinite(Setting->Damping) || !FMath::IsFinite(Setting->MaxDistance)) return nullptr;
	}
	for (int32 P : Cook.RenderToParticle) if (P != INDEX_NONE && !Cook.Particles.IsValidIndex(P)) return nullptr;
	if (!Cook.RenderBindingParticles.IsEmpty())
	{
		if (Cook.RenderNormalGroups.Num()!=Cook.RenderToParticle.Num() || Cook.OriginalParticleCount<Cook.Particles.Num()) return nullptr;
		for (int32 V=0; V<Cook.RenderToParticle.Num(); ++V)
		{
			const int32 P=Cook.RenderToParticle[V];
			if (P==INDEX_NONE) { if (Cook.RenderNormalGroups[V]!=INDEX_NONE) return nullptr; continue; }
			const auto& B=Cook.RenderBindingParticles[V]; const auto& W=Cook.RenderBindingWeights[V];
			if (Cook.RenderNormalGroups[V]<0 || Cook.RenderNormalGroups[V]>=Cook.OriginalParticleCount || W.ContainsNaN() || W.W<0 || W.W>1 || !FMath::IsNearlyEqual(W.X+W.Y+W.Z,1.f,1.e-4f)) return nullptr;
			for (int32 K=0; K<3; ++K) if (!Cook.Particles.IsValidIndex(B[K]) || W[K]<0 || Cook.Particles[B[K]].Group!=Cook.Particles[P].Group) return nullptr;
		}
	}
	else if (!Cook.RenderBindingWeights.IsEmpty() || !Cook.RenderNormalGroups.IsEmpty()) return nullptr;
	// Remesh: offsets that turn render detail with its triangle, and particles whose skin target blends render vertices.
	if (!Cook.RenderBindingOffsets.IsEmpty())
	{
		if (Cook.RenderBindingParticles.IsEmpty() || Cook.RenderBindingOffsets.Num()!=Cook.RenderToParticle.Num()) return nullptr;
		for (const FVector4f& Offset : Cook.RenderBindingOffsets) if (Offset.ContainsNaN()) return nullptr;
		Out->BindingOffsets = Cook.RenderBindingOffsets;
	}
	if (!Cook.ParticleSkinVertices.IsEmpty() || !Cook.ParticleSkinWeights.IsEmpty())
	{
		if (Cook.ParticleSkinVertices.Num()!=Cook.Particles.Num() || Cook.ParticleSkinWeights.Num()!=Cook.Particles.Num()) return nullptr;
		for (int32 I=0; I<Cook.Particles.Num(); ++I)
		{
			const FIntVector& V=Cook.ParticleSkinVertices[I]; const FVector3f& W=Cook.ParticleSkinWeights[I];
			if (W.ContainsNaN() || !FMath::IsNearlyEqual(W.X+W.Y+W.Z,1.f,1.e-4f)) return nullptr;
			for (int32 K=0; K<3; ++K) if (!Cook.RenderToParticle.IsValidIndex(V[K]) || W[K]<0) return nullptr;
			Out->ParticleSkinVertices.Add({uint32(V.X),uint32(V.Y),uint32(V.Z),0});
			Out->ParticleSkinWeights.Emplace(W,0);
		}
	}
	for (const auto& T:Cook.Triangles) for (int32 K=0; K<3; ++K) if (!Cook.Particles.IsValidIndex(T[K])) return nullptr;

	for (int32 I = 0; I < Cook.Particles.Num(); ++I)
	{
		const auto& P = Cook.Particles[I];
		if (!Deformer.Settings.IsValidIndex(P.Group) || !Cook.RenderToParticle.IsValidIndex(P.RenderVertex) || Cook.RenderToParticle[P.RenderVertex] != I ||
			!FMath::IsFinite(P.Mask) || P.Mask < 0 || P.Mask > 1) return nullptr;
		if (!FMath::IsFinite(P.PinDistance) || P.PinDistance<0) return nullptr;
		Out->PinDistances.Add(P.PinDistance);
		Out->RestPositions.Add(P.Position);
		Out->Particles.Add({uint32(P.RenderVertex), uint32(P.Group), FMath::AsUInt(P.Mask), FMath::AsUInt(P.PresetMask)});
		if (P.TetherAnchor != INDEX_NONE && (!Cook.Particles.IsValidIndex(P.TetherAnchor) || Cook.Particles[P.TetherAnchor].Group != P.Group || !FMath::IsFinite(P.TetherLength))) return nullptr;
		Out->Tethers.Emplace(P.TetherAnchor, int32(FMath::AsUInt(P.TetherLength)));
	}
	if (Cook.RenderUV.Num() != Cook.RenderToParticle.Num() && !Cook.RenderTriangles.IsEmpty()) return nullptr;
	if (!Cook.HasRuntimeTopology(Deformer.Settings.Num()))
	{
		if (!Cook.BuildTopology(Deformer.Settings.Num(), *Out)) return nullptr;
	}
	else
	{
		static_cast<FChiffonCookTopology&>(*Out) = Cook.Topology;
	}
	BuildFadePairs(Cook, *Out);
	if (!Cook.RenderTriangles.IsEmpty()) Out->UV = Cook.RenderUV;
	if (Cook.RenderNormalSigns.Num() == Cook.RenderToParticle.Num())
	{
		Out->NormalSigns.Reserve(Cook.RenderNormalSigns.Num());
		for (const int8 Sign : Cook.RenderNormalSigns) Out->NormalSigns.Add(Sign < 0 ? -1.f : 1.f);
	}
	if (!Cook.BodyPositions.IsEmpty())
	{
		if (Cook.BodyWeightRanges.Num()!=Cook.BodyPositions.Num() || Cook.BodyWeights.Num()!=Cook.BodyBones.Num()) return nullptr;
		Out->BodyRanges=Cook.BodyWeightRanges;
		for (const auto& P : Cook.BodyPositions) Out->BodyRest.Emplace(P,1);
		for (int32 I=0; I<Cook.BodyBones.Num(); ++I) Out->BodyWeights.Emplace(Cook.BodyBones[I],FMath::AsUInt(Cook.BodyWeights[I]));
	}
	for (const auto& C : Cook.Distances) Out->Constraints.Add({{uint32(C.A), uint32(C.B), 0, 0}, FVector4f(C.RestLength, 0, 0, 0)});
	for (const auto& C : Cook.Bends) Out->Constraints.Add({{uint32(C.A), uint32(C.B), uint32(C.C), uint32(C.D)}, FVector4f(C.RestAngle, 1, C.LocalBendScale, 0)});
	TArray<int32> LastColor;
	LastColor.Init(INDEX_NONE, Out->Particles.Num());
	auto AddColors = [&](const TArray<int32>& Offsets, int32 Base, int32 Count)
	{
		if (Offsets.IsEmpty() || Offsets[0] != 0 || Offsets.Last() != Count) return false;
		for (int32 Color = 0; Color + 1 < Offsets.Num(); ++Color)
		{
			if (Offsets[Color] > Offsets[Color + 1]) return false;
			const int32 ColorId = Out->ColorRanges.Num();
			for (int32 I = Base + Offsets[Color]; I < Base + Offsets[Color + 1]; ++I)
			{
				if (!Out->Constraints.IsValidIndex(I)) return false;
				const auto& C = Out->Constraints[I]; const uint32 Ids[4] = {C.Indices.X, C.Indices.Y, C.Indices.Z, C.Indices.W};
				if (!FMath::IsFinite(C.Rest.X)) return false;
				for (int32 K = 0; K < (C.Rest.Y > 0 ? 4 : 2); ++K)
				{
					const uint32 Particle = Ids[K];
					if (!Out->Particles.IsValidIndex(Particle) || LastColor[Particle] == ColorId ||
						Out->Particles[Particle].Y != Out->Particles[Ids[0]].Y) return false;
					LastColor[Particle] = ColorId;
				}
			}
			Out->ColorRanges.Emplace(Base + Offsets[Color], Offsets[Color + 1] - Offsets[Color]);
		}
		return true;
	};
	if (!AddColors(Cook.DistanceColorOffsets, 0, Cook.Distances.Num())) return nullptr;
	Out->NumDistanceColors = Out->ColorRanges.Num();
	if (!AddColors(Cook.BendColorOffsets, Cook.Distances.Num(), Cook.Bends.Num())) return nullptr;
	return Out;
}
}

TSharedPtr<const FChiffonInstanceData, ESPMode::ThreadSafe> BuildChiffonInstanceData(const UChiffonDeformer* Deformer, const USkinnedMeshComponent* Component)
{
	auto Result = MakeShared<FChiffonInstanceData, ESPMode::ThreadSafe>();
	if (!Deformer || !Component) return Result;
	FString Key = Deformer->GetPathName() + TEXT("|") + GetPathNameSafe(Component->GetSkinnedAsset());
	for (const UChiffonCookCache* Cache : Deformer->CookCaches)
	{
		if (!Cache || Cache->Mesh != Component->GetSkinnedAsset() || Cache->BuiltSettings != Deformer->Settings) continue;
		Key += TEXT("|") + Cache->GetPathName() + TEXT(":") + Cache->Fingerprint;
	}
	static FCriticalSection CacheLock;
	static TMap<FString, TWeakPtr<const FChiffonInstanceData, ESPMode::ThreadSafe>> Shared;
	FScopeLock Guard(&CacheLock);
	if (const auto* Existing = Shared.Find(Key)) if (auto Pinned = Existing->Pin()) return Pinned;
	for (auto It = Shared.CreateIterator(); It; ++It) if (!It.Value().IsValid()) It.RemoveCurrent();
	TArray<TSharedPtr<FChiffonSimulationData, ESPMode::ThreadSafe>> Built;
	for (const UChiffonCookCache* Cache : Deformer->CookCaches)
	{
		if (!Cache || Cache->Mesh != Component->GetSkinnedAsset()) continue;
		if (auto Data = Snapshot(*Deformer, *Cache))
		{
			Built.Add(Data);
			Result->LODs.Add(Cache->LOD, Data);
			UE_LOG(LogChiffonInstanceData, Display, TEXT("M3 snapshot: %s particles=%d constraints=%d groups=%d"),
				*Cache->GetName(), Data->Particles.Num(), Data->Constraints.Num(), Data->NumGroups);
		}
		else UE_LOG(LogChiffonInstanceData, Error, TEXT("M3 rejected invalid/stale cache: %s; rebuild before creating the instance"), *Cache->GetPathName());
	}
	// Map by reference-space proximity within the same group. Newly visible or distant areas start at skin.
	constexpr float CellSize = 4.f;
	auto Cell = [](FVector3f P) { return FIntVector(FMath::FloorToInt(P.X / CellSize), FMath::FloorToInt(P.Y / CellSize), FMath::FloorToInt(P.Z / CellSize)); };
	for (const auto& Source : Built)
	{
		if (Built.Num() < 2) break;
		TMap<FIntVector, TArray<int32>> Buckets;
		for (int32 P = 0; P < Source->Particles.Num(); ++P) Buckets.FindOrAdd(Cell(Source->RestPositions[P])).Add(P);
		for (const auto& Dest : Built)
		{
			if (Source == Dest) continue;
			auto& Map = Dest->TransferFrom.Add(Source->Name);
			for (int32 P = 0; P < Dest->Particles.Num(); ++P)
			{
				const FIntVector Center = Cell(Dest->RestPositions[P]);
				int32 Best = INDEX_NONE;
				float BestDist = CellSize * CellSize;
				for (int32 X = -1; X <= 1; ++X) for (int32 Y = -1; Y <= 1; ++Y) for (int32 Z = -1; Z <= 1; ++Z)
				{
					const auto* Candidates = Buckets.Find(Center + FIntVector(X,Y,Z));
					if (!Candidates) continue;
					for (int32 S : *Candidates)
					{
						if (Source->Particles[S].Y != Dest->Particles[P].Y) continue;
						const float Dist = FVector3f::DistSquared(Source->RestPositions[S], Dest->RestPositions[P]);
						if (Dist < BestDist) { Best = S; BestDist = Dist; }
					}
				}
				Map.Add(Best);
			}
		}
	}
	Shared.Add(Key, Result);
	return Result;
}
