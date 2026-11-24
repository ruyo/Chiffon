#include "ChiffonSimulation.h"

bool UpdateChiffonCollisionWork(const FChiffonSimulationData& Data, const FChiffonFrame& Frame, FChiffonCollisionWork& Work)
{
	const int32 Groups = Frame.MotionGroups.Num();
	check(Frame.CollisionRules.Num() == Groups * (Groups + 2));
	// Only changes that affect membership invalidate the cache. Animating stiffness,
	// thickness, the pose or substeps does not rebuild/upload the lists every frame.
	TArray<uint32, TInlineAllocator<16>> GroupModes;
	for (int32 G = 0; G < Groups; ++G)
	{
		const bool bMoves = Frame.SolverGroups[2 * G + 1].Z > 0 &&
			(!Frame.ShapeStiffness.IsValidIndex(G) || Frame.ShapeStiffness[G] < 1);
		const uint32 EdgeMode = Frame.EdgeContacts.IsValidIndex(G) ? Frame.EdgeContacts[G] : 0;
		GroupModes.Add((EdgeMode << 1) | uint32(bMoves));
	}
	if (Work.bValid && Work.Rules == Frame.CollisionRules && Work.GroupModes == GroupModes) return false;
	Work.bValid = true;
	Work.Rules = Frame.CollisionRules;
	Work.GroupModes = GroupModes;
	Work.Buffer.SafeRelease();
	Work.Indices.Reset();
	Work.EdgeRanges.Reset();
	++Work.Rebuilds;

	TArray<uint32> Needed;
	Needed.Init(0, Groups + 2);
	TArray<uint32> Receivers;
	Receivers.Init(0, Groups);
	for (int32 G = 0; G < Groups; ++G)
	{
		for (int32 S = 0; S < Groups + 2; ++S)
		{
			if (Frame.CollisionRules[G * (Groups + 2) + S])
			{
				Needed[S] = 1;
				Receivers[G] = 1;
			}
		}
	}
	Work.HashFaces.X = Work.Indices.Num();
	for (int32 F = 0; F < Data.Faces.Num(); ++F)
		if (Needed[Data.Faces[F].W]) Work.Indices.Add(F);
	Work.HashFaces.Y = Work.Indices.Num() - Work.HashFaces.X;
	Work.MovingFaces.X = Work.Indices.Num();
	for (int32 F = 0; F < Data.Faces.Num(); ++F)
	{
		const uint32 G = Data.Faces[F].W;
		// Pinned cloth faces are still surfaces for other particles. Never exclude
		// them on the basis of inverse mass, or change face/edge ownership IDs.
		if (G > 0 && G <= uint32(Groups) && Needed[G]) Work.Indices.Add(F);
	}
	Work.MovingFaces.Y = Work.Indices.Num() - Work.MovingFaces.X;
	auto CanMove = [&](uint32 P)
	{
		float Mask;
		FMemory::Memcpy(&Mask, &Data.Particles[P].Z, sizeof(Mask));
		return Mask > 0 && (GroupModes[Data.Particles[P].Y] & 1u) != 0;
	};
	Work.Particles.X = Work.Indices.Num();
	for (int32 P = 0; P < Data.Particles.Num(); ++P)
		if (CanMove(P) && Receivers[Data.Particles[P].Y]) Work.Indices.Add(P);
	Work.Particles.Y = Work.Indices.Num() - Work.Particles.X;
	for (int32 Color = 0; Color < Data.NumDistanceColors; ++Color)
	{
		const FIntPoint Range = Data.ColorRanges[Color];
		const int32 Start = Work.Indices.Num();
		for (int32 C = Range.X; C < Range.X + Range.Y; ++C)
		{
			const auto& Pair = Data.Constraints[C].Indices;
			const uint32 G = Data.Particles[Pair.X].Y;
			if (Data.Particles[Pair.Y].Y == G && Frame.EdgeContacts.IsValidIndex(G) &&
				Frame.EdgeContacts[G] != 0 && Receivers[G] && (CanMove(Pair.X) || CanMove(Pair.Y)))
				Work.Indices.Add(C);
		}
		// Preserve the original color boundaries and order: edges within a
		// dispatch cannot share particles, and later colors see earlier writes.
		Work.EdgeRanges.Emplace(Start, Work.Indices.Num() - Start);
	}
	return true;
}
