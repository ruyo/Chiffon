#pragma once
#include "CoreMinimal.h"
struct FChiffonCookedData;
class UChiffonSetting;
/** Topology-preserving interior edge collapse and render displacement binding. */
bool BuildChiffonProxy(FChiffonCookedData& Data, const TArray<UChiffonSetting*>& Settings, FString& Error);
