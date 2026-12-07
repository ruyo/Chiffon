#include "ChiffonCookCache.h"

bool FChiffonCookedData::ValidateSoftBody() const
{
	if (SoftTets.IsEmpty()) return SoftBacking.IsEmpty() && SoftInvMass.IsEmpty() && SoftColorOffsets.IsEmpty();
	const int32 Count = Particles.Num();
	if (!Count || SoftBacking.Num() != Count || SoftInvMass.Num() != 2 * Count ||
		SoftColorOffsets.Num() < 2 || SoftColorOffsets[0] != 0 || SoftColorOffsets.Last() != SoftTets.Num()) return false;
	for (const FVector4f& Basis : SoftBacking) if (Basis.ContainsNaN()) return false;
	for (float Mass : SoftInvMass) if (!FMath::IsFinite(Mass) || Mass < 0) return false;
	TArray<int32> LastColor;
	LastColor.Init(INDEX_NONE, 2 * Count);
	for (int32 Color = 0; Color + 1 < SoftColorOffsets.Num(); ++Color)
	{
		const int32 End = SoftColorOffsets[Color + 1];
		if (End <= SoftColorOffsets[Color] || End > SoftTets.Num()) return false;
		for (int32 T = SoftColorOffsets[Color]; T < End; ++T)
		{
			const auto& Tet = SoftTets[T];
			if (Tet.Row0.ContainsNaN() || Tet.Row1.ContainsNaN() || Tet.Row2.ContainsNaN() || Tet.Row0.W <= 0) return false;
			for (uint32 Node : {Tet.Nodes.X, Tet.Nodes.Y, Tet.Nodes.Z, Tet.Nodes.W})
			{
				if (Node >= uint32(3 * Count) || Particles[Node % Count].Group != Particles[Tet.Nodes.X % Count].Group) return false;
				if (Node >= uint32(2 * Count)) continue;
				if (LastColor[Node] == Color || SoftInvMass[Node] <= 0) return false;
				LastColor[Node] = Color;
			}
		}
	}
	return true;
}
