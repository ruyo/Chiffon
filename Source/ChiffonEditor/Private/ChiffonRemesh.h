#pragma once
#include "CoreMinimal.h"
struct FChiffonCookedData;
class UChiffonSetting;
/**
 * For every swing whose reduction method is Remesh, rebuilds each piece that gains from it as an even, coarser mesh on
 * the same surface, and binds its render vertices to the new triangles; the other pieces keep the collapse result.
 * Data is the cook after the collapse reduction, Source the same cook before it. Swings using Collapse Edges, and the
 * data of a cook without a remeshed swing, are left exactly as they are.
 */
bool BuildChiffonRemesh(FChiffonCookedData& Data, const FChiffonCookedData& Source, const TArray<UChiffonSetting*>& Settings, FString& Error);
