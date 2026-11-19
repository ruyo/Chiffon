#pragma once

#include "ChiffonAutomationLibrary.h"
#include "ChiffonCooker.h"

/** Uses the cooker's selection, welding, stitching and mask rules without building a cache. */
bool BuildChiffonDiagnostics(const FChiffonCookMesh& Mesh, const FChiffonCookMesh* Body,
	const TArray<UChiffonSetting*>& Settings, float WeldTolerance, FChiffonDiagnostics& Out, FString& Error);
