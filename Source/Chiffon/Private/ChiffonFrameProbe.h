#pragma once

#if WITH_EDITOR
#include "ChiffonRender.h"
#include "Misc/CommandLine.h"

bool ChiffonProbeNeedsPose();
void CaptureChiffonFrameProbe(USkinnedMeshComponent& Component, TSharedPtr<FChiffonRenderState> State, FChiffonFrame Frame, uint64 NotificationTime, TSharedPtr<const struct FProbeSkinSource>& SkinCache);
void MarkChiffonEarlyStage(FRDGBuilder& Graph, FChiffonRenderState& State, const FChiffonFrame& Frame, int32 Stage);
void SampleChiffonEarlyContacts(FRDGBuilder& Graph, FChiffonRenderState& State, const FChiffonFrame& Frame, FRDGBufferRef Counts);
void VerifyChiffonCpuOutput(FRDGBuilder& Graph, FChiffonRenderState& State, const FChiffonFrame& Frame,
	const struct FChiffonCpuResult* Result, FRDGBufferRef Skin, FRDGBufferRef Output);
void CheckChiffonEarlyOutput(FRDGBuilder& Graph, FChiffonRenderState& State, const FChiffonFrame& Frame, FRDGBufferRef BoneSkin,
	FRDGBufferRef Solved, FRDGBufferRef DisplaySkin, FRDGBufferRef Published);
void MarkChiffonProbeEOF(FRDGBuilder& Graph, FChiffonRenderState& State);
void MarkChiffonProductionSolver(FRDGBuilder& Graph, FChiffonRenderState& State, const FChiffonFrame& Frame, bool bStart);
bool PublishChiffonFrameProbe(FRDGBuilder& Graph, FChiffonRenderState& State, uint64 Generation, uint64 Serial, int32 LOD, FRDGBufferRef Position, bool& bTeleport);
#endif
