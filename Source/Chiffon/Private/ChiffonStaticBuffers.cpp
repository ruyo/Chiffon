#include "ChiffonSimulation.h"
#include "Algo/Count.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"

DEFINE_LOG_CATEGORY_STATIC(LogChiffonStaticBuffers, Log, All);

namespace
{
constexpr float FoldAngleDegrees = 30.0f;

/**
 * Marks the border and fold edges of the cloth faces: bit K+3 of a face's edge bits for its owned edge K, and one
 * flag per distance constraint. Edges of more than two faces (non-manifold) count as borders.
 */
uint32 MarkBorderAndFoldEdges(const FChiffonSimulationData& Data, TArray<uint32>& FaceEdges, TArray<uint32>& ConstraintFlags)
{
	FaceEdges = Data.FaceEdges;
	ConstraintFlags.Init(0, Data.Constraints.Num());
	struct FEdgeFaces { int32 Count = 0; FVector3f Normal = FVector3f::ZeroVector; bool bFold = false; };
	TMap<uint64, FEdgeFaces> Edges;
	auto Key = [](uint32 A, uint32 B) { return (uint64(FMath::Min(A, B)) << 32) | FMath::Max(A, B); };
	auto Corners = [&Data](int32 Face, int32 Out[3])
	{
		const auto& F = Data.Faces[Face];
		if (F.W < 1 || F.W > uint32(Data.NumGroups)) return false;
		Out[0] = Data.RenderToParticle[F.X]; Out[1] = Data.RenderToParticle[F.Y]; Out[2] = Data.RenderToParticle[F.Z];
		return Out[0] >= 0 && Out[1] >= 0 && Out[2] >= 0;
	};
	const float FoldDot = FMath::Cos(FMath::DegreesToRadians(FoldAngleDegrees));
	for (int32 Face = 0; Face < Data.Faces.Num(); ++Face)
	{
		int32 P[3];
		if (!Corners(Face, P)) continue;
		const FVector3f Normal = ((Data.RestPositions[P[1]] - Data.RestPositions[P[0]]) ^ (Data.RestPositions[P[2]] - Data.RestPositions[P[0]])).GetSafeNormal();
		for (int32 K = 0; K < 3; ++K)
		{
			FEdgeFaces& Edge = Edges.FindOrAdd(Key(P[K], P[(K + 1) % 3]));
			if (Edge.Count == 0) Edge.Normal = Normal;
			else if ((Edge.Normal | Normal) < FoldDot) Edge.bFold = true;
			++Edge.Count;
		}
	}
	auto Marked = [&](uint32 A, uint32 B) { const FEdgeFaces* Edge = Edges.Find(Key(A, B)); return Edge && (Edge->Count != 2 || Edge->bFold); };
	for (int32 Face = 0; Face < Data.Faces.Num(); ++Face)
	{
		int32 P[3];
		if (!Corners(Face, P)) continue;
		for (uint32 K = 0; K < 3; ++K)
			if ((Data.FaceEdges[Face] & (1u << K)) != 0 && Marked(P[K], P[(K + 1) % 3])) FaceEdges[Face] |= 8u << K;
	}
	uint32 Count = 0;
	for (int32 C = 0; C < Data.Constraints.Num(); ++C)
	{
		const auto& Constraint = Data.Constraints[C];
		if (Constraint.Rest.Y == 0 && Marked(Constraint.Indices.X, Constraint.Indices.Y)) { ConstraintFlags[C] = 1; ++Count; }
	}
	return Count;
}
}

TArray<uint32> GetChiffonBorderEdgeFlags(const FChiffonSimulationData& Data)
{
	TArray<uint32> FaceBits, Flags;
	MarkBorderAndFoldEdges(Data, FaceBits, Flags);
	return Flags;
}

TSharedPtr<FChiffonStaticBuffers> GetChiffonStaticBuffers(FRDGBuilder& GraphBuilder, const TSharedPtr<const FChiffonSimulationData>& Data)
{
	auto Upload = [&](const auto& Array, const TCHAR* Name)
	{
		using TElement = typename std::decay_t<decltype(Array)>::ElementType;
		const TElement Dummy{};
		return GraphBuilder.ConvertToExternalBuffer(CreateStructuredBuffer(GraphBuilder, Name, sizeof(TElement), FMath::Max(1, Array.Num()), Array.IsEmpty() ? &Dummy : Array.GetData(), FMath::Max(1, Array.Num()) * sizeof(TElement)));
	};
	auto Buffers = Data->GPU.Pin();
	if (!Buffers)
	{
		Buffers = MakeShared<FChiffonStaticBuffers, ESPMode::ThreadSafe>();
		if (!Data->SoftTets.IsEmpty())
		{
			static_assert(sizeof(FChiffonTet) == 64);
			Buffers->SoftBoneRanges = Upload(Data->SoftBoneRanges, TEXT("Chiffon.SoftBoneRanges"));
			Buffers->SoftBoneWeights = Upload(Data->SoftBoneWeights, TEXT("Chiffon.SoftBoneWeights"));
			Buffers->SoftNodeRanges = Upload(Data->SoftNodeRanges, TEXT("Chiffon.SoftNodeRanges"));
			Buffers->SoftNodeCorners = Upload(Data->SoftNodeCorners, TEXT("Chiffon.SoftNodeCorners"));
			Buffers->SoftTets = Upload(Data->SoftTets, TEXT("Chiffon.SoftTets"));
			Buffers->SoftPrismTets = Upload(Data->SoftPrismTets, TEXT("Chiffon.SoftPrismTets"));
			Buffers->SoftBacking = Upload(Data->SoftBacking, TEXT("Chiffon.SoftBacking"));
			Buffers->SoftInvMass = Upload(Data->SoftInvMass, TEXT("Chiffon.SoftInvMass"));
			Buffers->SoftParticles = Upload(Data->SoftParticles, TEXT("Chiffon.SoftParticles"));
			Buffers->SoftGroupParticles = Upload(Data->SoftGroupParticles, TEXT("Chiffon.SoftGroupParticles"));
			Buffers->SoftGroupRanges = Upload(Data->SoftGroupRanges, TEXT("Chiffon.SoftGroupRanges"));
		}
		Buffers->RestPositions = Upload(Data->RestPositions,TEXT("Chiffon.RestPositions"));
		Buffers->BodyRest = Upload(Data->BodyRest,TEXT("Chiffon.BodyRest"));
		Buffers->BodyRanges = Upload(Data->BodyRanges,TEXT("Chiffon.BodyRanges"));
		Buffers->BodyWeights = Upload(Data->BodyWeights,TEXT("Chiffon.BodyWeights"));
		Buffers->Faces = Upload(Data->Faces, TEXT("Chiffon.Faces"));
		TArray<uint32> FaceEdgeBits, EdgeQueryFlags;
		const uint32 MarkedEdges = MarkBorderAndFoldEdges(*Data, FaceEdgeBits, EdgeQueryFlags);
		UE_LOG(LogChiffonStaticBuffers, Display, TEXT("Edge contacts %s: %u of %zu distance edges are borders or folds"), *Data->Name, MarkedEdges,
			Algo::CountIf(Data->Constraints, [](const auto& C) { return C.Rest.Y == 0; }));
		Buffers->FaceEdges = Upload(FaceEdgeBits, TEXT("Chiffon.FaceEdges"));
		Buffers->EdgeQueryFlags = Upload(EdgeQueryFlags, TEXT("Chiffon.EdgeQueryFlags"));
		// Keep render indices for skin queries and use particle indices directly in
		// the cloth contact passes. Both tables have the same face IDs and columns.
		TArray<FChiffonUInt4> ParticleFaces = Data->Faces;
		// Immutable edge ordering is shared by instances. Only the swept bounds are refitted on the GPU.
		TArray<FChiffonUInt4> EdgeLeaves;
		for (int32 Face=0; Face<Data->Faces.Num(); ++Face)
		{
			const auto& F=Data->Faces[Face];
			if (F.W<1 || F.W>uint32(Data->NumGroups)) continue;
			const int32 Corners[3]={Data->RenderToParticle[F.X],Data->RenderToParticle[F.Y],Data->RenderToParticle[F.Z]};
			if (Corners[0]<0 || Corners[1]<0 || Corners[2]<0)
			{
				ParticleFaces[Face] = FChiffonUInt4(0, 0, 0, 0); // Never interpret unmapped render indices as particles.
				continue;
			}
			ParticleFaces[Face] = FChiffonUInt4(Corners[0], Corners[1], Corners[2], F.W);
			// Bit 31 of the group: a border or fold edge.
			for (uint32 K=0; K<3; ++K) if ((FaceEdgeBits[Face]&(1u<<K))!=0)
				EdgeLeaves.Add({uint32(Corners[K]),uint32(Corners[(K+1)%3]),uint32(Corners[(K+2)%3]),(F.W-1)|((FaceEdgeBits[Face]&(8u<<K))!=0 ? 0x80000000u : 0u)});
		}
		Buffers->ParticleFaces = Upload(ParticleFaces, TEXT("Chiffon.ParticleFaces"));
		FVector3f Low(FLT_MAX),High(-FLT_MAX);
		for (const auto& E:EdgeLeaves)
		{
			const FVector3f Center=(Data->RestPositions[E.X]+Data->RestPositions[E.Y])*0.5f;
			Low=Low.ComponentMin(Center); High=High.ComponentMax(Center);
		}
		auto Spread=[](uint32 X) { X&=1023; X=(X|(X<<16))&0x030000ff; X=(X|(X<<8))&0x0300f00f; X=(X|(X<<4))&0x030c30c3; return (X|(X<<2))&0x09249249; };
		auto Morton=[&](const FChiffonUInt4& E)
		{
			const FVector3f Center=(Data->RestPositions[E.X]+Data->RestPositions[E.Y])*0.5f;
			uint32 Key=0;
			for (int32 Axis=0; Axis<3; ++Axis) Key|=Spread(uint32(FMath::Clamp((Center[Axis]-Low[Axis])/FMath::Max(High[Axis]-Low[Axis],1.e-6f)*1023.f,0.f,1023.f)))<<Axis;
			return Key;
		};
		TArray<TPair<uint32, FChiffonUInt4>> Keyed;
		Keyed.Reserve(EdgeLeaves.Num());
		for (const auto& E : EdgeLeaves) Keyed.Emplace(Morton(E), E);
		Keyed.Sort([](const auto& A, const auto& B)
		{
			return A.Key != B.Key ? A.Key < B.Key : (A.Value.X != B.Value.X ? A.Value.X < B.Value.X : A.Value.Y < B.Value.Y);
		});
		for (int32 Index = 0; Index < Keyed.Num(); ++Index) EdgeLeaves[Index] = Keyed[Index].Value;
		Buffers->EdgeLeafCount=EdgeLeaves.Num();
		Buffers->EdgeLeafBase=FMath::RoundUpToPowerOfTwo(FMath::Max(1u,Buffers->EdgeLeafCount));
		Buffers->EdgeLeaves=Upload(EdgeLeaves,TEXT("Chiffon.EdgeLeaves"));
		if (!Data->Followers.IsEmpty())
		{
			static_assert(sizeof(FChiffonFollowBinding) == 48 && STRUCT_OFFSET(FChiffonFollowBinding, Coordinates) == 16 && STRUCT_OFFSET(FChiffonFollowBinding, NormalOffset) == 32 && STRUCT_OFFSET(FChiffonFollowBinding, AnimatedClearance) == 40
				&& STRUCT_OFFSET(FChiffonFollowBinding, bSoftBodyTarget) == 44);
			Buffers->Followers = Upload(Data->Followers, TEXT("Chiffon.Followers"));
		}
		Buffers->UV = Upload(Data->UV, TEXT("Chiffon.UV"));
		Buffers->Corners = Upload(Data->Corners, TEXT("Chiffon.Corners"));
		Buffers->CornerRanges = Upload(Data->CornerRanges, TEXT("Chiffon.CornerRanges"));
		{
			TArray<float> Signs = Data->NormalSigns;
			if (Signs.IsEmpty()) Signs.Init(1.f, FMath::Max(1, Data->RenderToParticle.Num()));
			Buffers->NormalSigns = Upload(Signs, TEXT("Chiffon.NormalSigns"));
		}
		Buffers->Members = Upload(Data->Members, TEXT("Chiffon.Members"));
		Buffers->MemberRanges = Upload(Data->MemberRanges, TEXT("Chiffon.MemberRanges"));
		Buffers->NormalMapping = Upload(Data->NormalMapping.IsEmpty() ? Data->RenderToParticle : Data->NormalMapping, TEXT("Chiffon.NormalMapping"));
		Buffers->BindingParticles = Upload(Data->BindingParticles, TEXT("Chiffon.BindingParticles"));
		Buffers->FadePairs = Upload(Data->FadePairs, TEXT("Chiffon.FadePairs"));
		Buffers->BindingWeights = Upload(Data->BindingWeights, TEXT("Chiffon.BindingWeights"));
		Buffers->BindingOffsets = Upload(Data->BindingOffsets, TEXT("Chiffon.BindingOffsets"));
		Buffers->ParticleSkinVertices = Upload(Data->ParticleSkinVertices, TEXT("Chiffon.ParticleSkinVertices"));
		Buffers->ParticleSkinWeights = Upload(Data->ParticleSkinWeights, TEXT("Chiffon.ParticleSkinWeights"));
		Buffers->Tethers = Upload(Data->Tethers, TEXT("Chiffon.Tethers"));
		TArray<float> PinDistances=Data->PinDistances; if (PinDistances.IsEmpty()) PinDistances.Init(1.e20f,Data->Particles.Num());
		Buffers->PinDistances = Upload(PinDistances, TEXT("Chiffon.PinDistances"));
		Buffers->Meta = Upload(Data->Particles, TEXT("Chiffon.Meta")); Buffers->Mapping = Upload(Data->RenderToParticle, TEXT("Chiffon.Mapping"));
		Buffers->Constraints = Upload(Data->Constraints, TEXT("Chiffon.Constraints"));
		const FChiffonCookTopology* Topology = Data.Get();
		FChiffonCookTopology Generated;
		if (Topology->ShapeRanges.IsEmpty() && !Topology->AdjacencyRanges.IsEmpty())
		{
			// Procedural solver inputs (including automation fixtures) may supply raw constraints.
			Generated.Adjacency = Topology->Adjacency;
			Generated.AdjacencyRanges = Topology->AdjacencyRanges;
			Generated.PackDistanceNeighbors([&](uint32 Entry, uint32& Other, float& Rest)
			{
				const auto& Constraint = Data->Constraints[Entry / 4];
				if (Constraint.Rest.Y != 0 || Entry % 4 >= 2) return false;
				Other = Entry % 4 == 0 ? Constraint.Indices.Y : Constraint.Indices.X;
				Rest = Constraint.Rest.X;
				return true;
			});
			Topology = &Generated;
		}
		if (!Data->CoarseAdjacency.IsEmpty())
		{
			Buffers->CoarseRanges = Upload(Data->CoarseRanges, TEXT("Chiffon.CoarseRanges"));
			Buffers->CoarseAdjacency = Upload(Data->CoarseAdjacency, TEXT("Chiffon.CoarseAdjacency"));
		}
		Buffers->ShapeRanges = Upload(Topology->ShapeRanges, TEXT("Chiffon.ShapeRanges"));
		Buffers->Ranges = Upload(Topology->AdjacencyRanges, TEXT("Chiffon.AdjRanges"));
		if (Data->NumDistanceConstraints() < Data->Constraints.Num())
		{
			// The cook writes distance corners before bend corners. Z/W still address the stretch neighbors.
			TArray<FUintVector4> Ranges = Topology->AdjacencyRanges;
			for (FUintVector4& Range : Ranges) Range.Y = Range.W;
			Buffers->DistanceOnlyRanges = Upload(Ranges, TEXT("Chiffon.DistanceOnlyRanges"));
		}
		Buffers->Adjacency = Upload(Topology->Adjacency, TEXT("Chiffon.Adjacency"));
		Data->GPU = Buffers;
	}
	return Buffers;
}
