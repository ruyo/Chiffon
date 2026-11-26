#pragma once

#include "DataDrivenShaderPlatformInfo.h"
#include "Misc/EngineVersionComparison.h"

inline bool SupportsChiffonShaders(EShaderPlatform Platform)
{
	if (IsFeatureLevelSupported(Platform, ERHIFeatureLevel::SM6))
	{
		return true;
	}
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 9, 0)
	return IsWebGPUSM5ShaderPlatform(Platform);
#else
	return false;
#endif
}
