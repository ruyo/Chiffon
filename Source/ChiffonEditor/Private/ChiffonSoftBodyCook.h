#pragma once

#include "ChiffonCooker.h"

bool BuildChiffonSoftBody(const FChiffonCookMesh& Mesh, const TArray<UChiffonSetting*>& Settings,
	FChiffonCookedData& Data, FString& Error);
