#include "ChiffonDiagnostics.h"

bool BuildChiffonDiagnostics(const FChiffonCookMesh& Mesh, const FChiffonCookMesh* Body,
	const TArray<UChiffonSetting*>& Settings, float WeldTolerance, FChiffonDiagnostics& Out, FString& Error)
{
	Out = {};
	Out.LOD = Mesh.LOD;
	TArray<UChiffonSetting*> Active;
	TArray<int32> ActiveGroups;
	TArray<bool> Claimed;
	Claimed.Init(false, Mesh.Vertices.Num());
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
		for (int32 Vertex = 0; Vertex < Alone.RenderToParticle.Num(); ++Vertex)
		{
			if (Alone.RenderToParticle[Vertex] == INDEX_NONE) continue;
			++Stats.SelectedVertices;
			if (Claimed[Vertex]) ++Stats.OverriddenVertices;
			if (Swing->bEnabled) Claimed[Vertex] = true;
		}
		if (Swing->bEnabled)
		{
			Active.Add(Swing);
			ActiveGroups.Add(Group);
		}
	}
	if (Active.IsEmpty()) return true;
	FChiffonCookedData Effective;
	// Preview cooks deliberately include disabled settings. Filter them out, retaining the original group mapping.
	if (!FChiffonCooker::Cook(Mesh, Body, Active, WeldTolerance, Effective, Error, true)) return false;
	TArray<double> MaskSums;
	MaskSums.Init(0, Settings.Num());
	for (int32 ParticleIndex : Effective.RenderToParticle)
	{
		if (ParticleIndex == INDEX_NONE) continue;
		const FChiffonParticle& Particle = Effective.Particles[ParticleIndex];
		const int32 Group = ActiveGroups[Particle.Group];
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
		FChiffonSwingDiagnostics& Stats = Out.Swings[ActiveGroups[Effective.Particles[Piece.Key].Group]];
		++Stats.Pieces;
		if (Piece.Value > 0) ++Stats.UnpinnedPieces;
	}
	return true;
}
