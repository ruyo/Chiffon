#pragma once

#include "RenderGraphUtils.h"

struct FChiffonQueueState;
struct FChiffonQueueSlot;
struct FChiffonGpuTime;

namespace ChiffonQueue
{
	constexpr uint32 ConstantBytes = 1024;
	bool Available();
	bool Begin(FRDGBuilder& Graph, TSharedPtr<FChiffonQueueState>& State, TSharedPtr<FChiffonGpuTime> Timing);
	bool Recording();
	FRDGBufferRef Upload(FRDGBuilder& Graph, const TCHAR* Name, uint32 Stride, uint32 Count, const void* Data, uint64 Bytes);
	void Clear(FRDGBuilder& Graph, FRDGBufferUAVRef UAV, uint32 Value, ERDGPassFlags Flags);
	void Copy(FRDGBuilder& Graph, FRDGBufferRef To, FRDGBufferRef From);
	uint8* Prepare(int32 Key);
	void Bind(FRDGBufferSRVRef View, int32 Index);
	void Bind(FRDGBufferUAVRef View, int32 Index);
	void Dispatch(FIntVector Groups);
	void Skin(uint32 Base, uint32 Count, bool bWeight16, TConstArrayView<FRDGBufferRef> Inputs, FRDGBufferRef Skin, FRDGBufferRef Solved);
	TSharedPtr<FChiffonQueueSlot> Close(FRDGBuilder& Graph);
	void Execute(FRHICommandListImmediate& Cmd, const TSharedPtr<FChiffonQueueSlot>& Slot);
	void Acquire(FRDGBuilder& Graph, const TSharedPtr<FChiffonQueueSlot>& Slot, FRDGBufferRef Skin, FRDGBufferRef Solved);
	void Restore(FRDGBuilder& Graph, TSharedPtr<FChiffonQueueState>& State);
	void Shutdown();
}
