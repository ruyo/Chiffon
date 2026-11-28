#include "ChiffonDiagnostics.h"

bool BuildChiffonDiagnostics(const FChiffonCookMesh& Mesh, const FChiffonCookMesh* Body,
	const TArray<UChiffonSetting*>& Settings, float WeldTolerance, FChiffonDiagnostics& Out, FString& Error)
{
	Out = {};
	Out.LOD = Mesh.LOD;
	TArray<int32> Owners;
	Owners.Init(INDEX_NONE, Mesh.Vertices.Num());
	for (int32 Group = 0; Group < Settings.Num(); ++Group)
	{
		UChiffonSetting* Swing = Settings[Group];
		if (!IsValid(Swing))
		{
			Error = FString::Printf(TEXT("Invalid swing at group %d."), Group);
			return false;
		}
		FChiffonCookedData Alone;
		if (!FChiffonCooker::Cook(Mesh, Body, { Swing }, WeldTolerance, Alone, Error, true))
		{
			Error = FString::Printf(TEXT("Group %d (%s): %s"), Group, *Swing->SwingName, *Error);
			return false;
		}
		FChiffonSwingDiagnostics& Stats = Out.Swings.AddDefaulted_GetRef();
		Stats.Swing = Swing;
		Stats.Group = Group;
		Stats.bEnabled = Swing->bEnabled;
		auto CountSelected = [&](int32 Vertex)
		{
			++Stats.SelectedVertices;
			if (Owners[Vertex] != INDEX_NONE) ++Stats.OverriddenVertices;
			else if (Swing->bEnabled) Owners[Vertex] = Group;
		};
		for (int32 Vertex = 0; Vertex < Alone.RenderToParticle.Num(); ++Vertex)
		{
			if (Alone.RenderToParticle[Vertex] != INDEX_NONE) CountSelected(Vertex);
		}
		for (const FChiffonFollowBinding& Binding : Alone.Followers) CountSelected(Binding.Vertices.X);
	}
	if (Settings.IsEmpty()) return true;
	FChiffonCookedData Effective;
	// FollowTarget indexes the original array, including disabled entries.
	if (!FChiffonCooker::Cook(Mesh, Body, Settings, WeldTolerance, Effective, Error, true, nullptr, false)) return false;
	for (const FChiffonFollowBinding& Binding : Effective.Followers)
	{
		FChiffonSwingDiagnostics& Stats = Out.Swings[Owners[Binding.Vertices.X]];
		++Stats.EffectiveVertices;
		if (Binding.Vertices.Y == INDEX_NONE) ++Stats.UnboundFollowVertices;
		else ++Stats.BoundFollowVertices;
	}
	TArray<double> MaskSums;
	MaskSums.Init(0, Settings.Num());
	for (int32 ParticleIndex : Effective.RenderToParticle)
	{
		if (ParticleIndex == INDEX_NONE) continue;
		const FChiffonParticle& Particle = Effective.Particles[ParticleIndex];
		const int32 Group = Particle.Group;
		FChiffonSwingDiagnostics& Stats = Out.Swings[Group];
		if (Stats.EffectiveVertices == 0) Stats.MaskMin = Stats.MaskMax = Particle.Mask;
		++Stats.EffectiveVertices;
		Stats.MaskMin = FMath::Min(Stats.MaskMin, Particle.Mask);
		Stats.MaskMax = FMath::Max(Stats.MaskMax, Particle.Mask);
		MaskSums[Group] += Particle.Mask;
		if (Particle.Mask == 0) ++Stats.PinnedVertices;
		else if (Particle.Mask == 1) ++Stats.FreeVertices;
		else ++Stats.PartialVertices;
	}
	for (FChiffonSwingDiagnostics& Stats : Out.Swings)
	{
		if (Stats.EffectiveVertices > 0) Stats.MaskMean = float(MaskSums[Stats.Group] / Stats.EffectiveVertices);
	}
	// Match the cooker's definition of a piece, including stitch constraints and isolated particles.
	TArray<int32> Parents;
	for (int32 P = 0; P < Effective.Particles.Num(); ++P) Parents.Add(P);
	auto Find = [&Parents](int32 P)
	{
		while (Parents[P] != P)
		{
			Parents[P] = Parents[Parents[P]];
			P = Parents[P];
		}
		return P;
	};
	for (const FChiffonDistanceConstraint& Distance : Effective.Distances) Parents[Find(Distance.B)] = Find(Distance.A);
	TMap<int32, float> PieceMasks;
	for (int32 P = 0; P < Effective.Particles.Num(); ++P)
	{
		float& Min = PieceMasks.FindOrAdd(Find(P), 1.f);
		Min = FMath::Min(Min, Effective.Particles[P].Mask);
	}
	for (const auto& Piece : PieceMasks)
	{
		FChiffonSwingDiagnostics& Stats = Out.Swings[Effective.Particles[Piece.Key].Group];
		++Stats.Pieces;
		if (Piece.Value > 0) ++Stats.UnpinnedPieces;
	}
	return true;
}
