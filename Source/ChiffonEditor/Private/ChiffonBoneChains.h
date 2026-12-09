#pragma once

#include "ChiffonAutomationLibrary.h"

namespace ChiffonBoneChains
{
	// Render indices stay editor-local. The API returns lightweight, revalidated selection descriptors.
	struct FSelection
	{
		FChiffonBoneChainCandidate Card;
		TArray<int32> Vertices;
		TArray<FName> PinBones;
	};

	bool Detect(UChiffonDeformer* Deformer, EChiffonChainGrouping Grouping, bool bSkipClaimed, int32 Minimum,
		TArray<FSelection>& Out, FString& Error);
	bool Generate(UChiffonDeformer* Deformer, const TArray<FChiffonBoneChainCandidate>& Requested,
		TArray<UChiffonSetting*>& Added, FString& Error);
}
