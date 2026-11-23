#include "ChiffonSimulation.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"

// Group nearby particles by mesh connectivity. A region owns each point and each
// edge/face whose first particle is that point. Its bounds include every endpoint.
void BuildChiffonContactRegions(FRDGBuilder& GraphBuilder, const FChiffonSimulationData& Data, FChiffonStaticBuffers& Buffers)
{
	constexpr int32 ParticlesPerRegion = 16;
	constexpr int32 MaxRegions = 2048;
	Buffers.bTriedContactRegions = true;
	if (Data.Particles.Num() > MaxRegions * ParticlesPerRegion) return;
	TArray<int32> Owners;
	Owners.Init(INDEX_NONE, Data.Particles.Num());
	TArray<TArray<uint32>> Members, Faces;
	for (int32 Seed = 0; Seed < Owners.Num(); ++Seed)
	{
		if (Owners[Seed] != INDEX_NONE) continue;
		if (Members.Num() == MaxRegions) return;
		const int32 Region = Members.AddDefaulted();
		auto& Patch = Members[Region];
		Patch.Add(Seed);
		Owners[Seed] = Region;
		for (int32 Head = 0; Head < Patch.Num() && Patch.Num() < ParticlesPerRegion; ++Head)
		{
			const uint32 P = Patch[Head];
			const auto Range = Data.AdjacencyRanges[P];
			for (uint32 J = 0; J < Range.Y && Patch.Num() < ParticlesPerRegion; ++J)
			{
				const auto& C = Data.Constraints[Data.Adjacency[Range.X + J] / 4];
				if (C.Rest.Y != 0) continue;
				const uint32 Other = C.Indices.X == P ? C.Indices.Y : C.Indices.X;
				if (Owners[Other] == INDEX_NONE)
				{
					Owners[Other] = Region;
					Patch.Add(Other);
				}
			}
		}
	}
	Faces.SetNum(Members.Num());
	for (const auto& C : Data.Constraints)
		if (C.Rest.Y == 0) Members[Owners[C.Indices.X]].AddUnique(C.Indices.Y);
	for (int32 Index = 0; Index < Data.Faces.Num(); ++Index)
	{
		const auto F = Data.Faces[Index];
		if (F.W < 1 || F.W > uint32(Data.Groups.Num() / 2)) continue;
		const int32 A = Data.RenderToParticle[F.X], B = Data.RenderToParticle[F.Y], C = Data.RenderToParticle[F.Z];
		if (A < 0 || B < 0 || C < 0) return;
		const int32 Owner = Owners[A];
		Members[Owner].AddUnique(B);
		Members[Owner].AddUnique(C);
		Faces[Owner].Add(Index);
	}

	TArray<FChiffonUInt4> Ranges;
	TArray<uint32> Entries;
	for (int32 Region = 0; Region < Members.Num(); ++Region)
	{
		const uint32 FirstMember = Entries.Num();
		Entries.Append(Members[Region]);
		const uint32 FirstFace = Entries.Num();
		Entries.Append(Faces[Region]);
		Ranges.Add({FirstMember, FirstFace, FirstFace, uint32(Entries.Num())});
	}
	if (Ranges.IsEmpty()) return;
	auto Upload = [&](const auto& Values, const TCHAR* Name)
	{
		return GraphBuilder.ConvertToExternalBuffer(CreateStructuredBuffer(GraphBuilder, Name,
			sizeof(Values[0]), Values.Num(), Values.GetData(), Values.Num() * sizeof(Values[0])));
	};
	Buffers.RegionOwners = Upload(Owners, TEXT("Chiffon.RegionOwners"));
	Buffers.RegionRanges = Upload(Ranges, TEXT("Chiffon.RegionRanges"));
	Buffers.RegionEntries = Upload(Entries, TEXT("Chiffon.RegionEntries"));
	Buffers.NumContactRegions = Ranges.Num();
}
