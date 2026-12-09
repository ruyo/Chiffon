#pragma once

#if WITH_EDITOR
#include "ChiffonRender.h"

void MarkChiffonEarlyStage(FRDGBuilder& Graph, FChiffonRenderState& State, const FChiffonFrame& Frame, int32 Stage);
void SampleChiffonEarlyContacts(FRDGBuilder& Graph, FChiffonRenderState& State, const FChiffonFrame& Frame, FRDGBufferRef Counts);
void VerifyChiffonCpuOutput(FRDGBuilder& Graph, FChiffonRenderState& State, const FChiffonFrame& Frame,
	const struct FChiffonCpuResult* Result, FRDGBufferRef Skin, FRDGBufferRef Output);
void CheckChiffonEarlyOutput(FRDGBuilder& Graph, FChiffonRenderState& State, const FChiffonFrame& Frame, FRDGBufferRef BoneSkin,
	FRDGBufferRef Solved, FRDGBufferRef DisplaySkin, FRDGBufferRef Published);
#endif
