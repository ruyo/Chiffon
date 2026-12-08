#include "ChiffonQueue.h"
#include "ChiffonPreviewTiming.h"
#include "HAL/IConsoleManager.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"

#if PLATFORM_WINDOWS
#include "ID3D12DynamicRHI.h"
#include "Misc/CoreDelegates.h"

DEFINE_LOG_CATEGORY_STATIC(LogChiffonQueue, Log, All);

BEGIN_SHADER_PARAMETER_STRUCT(FChiffonQueueBridgeParameters, )
	RDG_BUFFER_ACCESS_ARRAY(Buffers)
END_SHADER_PARAMETER_STRUCT()

namespace ChiffonQueue
{
#include "ChiffonQueueCode.inl"

static TAutoConsoleVariable<int32> Enable(TEXT("chiffon.EarlyQueue"), 1,
	TEXT("Run the finalized-bone solver on a dedicated D3D12 compute queue. 0 uses the early RDG solver."), ECVF_RenderThreadSafe);

static void Verify(HRESULT Result)
{
	if (FAILED(Result))
	{
		auto* RHI = GetID3D12DynamicRHI();
		RHI->RHIVerifyResult(RHI->RHIGetDevice(0), Result, "Chiffon dedicated compute", __FILE__, __LINE__);
	}
}

struct FBuffer
{
	TRefCountPtr<ID3D12Resource> Resource;
	uint32 Size = 0;
	D3D12_RESOURCE_STATES State = D3D12_RESOURCE_STATE_COMMON;
};
struct FMirror
{
	TRefCountPtr<FRDGPooledBuffer> Pooled;
	TSharedPtr<FBuffer> Native;
	bool bWritten = false;
};
struct FPage
{
	TRefCountPtr<ID3D12Resource> Resource;
	uint8* Data = nullptr;
	uint32 Size = 0, Used = 0;
};
struct FTable
{
	TRefCountPtr<ID3D12DescriptorHeap> Visible, Cpu;
	uint32 Used = 0;
};
struct FView
{
	ID3D12Resource* Resource;
	uint32 Offset, Size, Stride;
};
struct FExchange
{
	FRDGBufferRef RDG;
	TSharedPtr<FBuffer> Native;
};
}

struct FChiffonQueueSlot
{
	TRefCountPtr<ID3D12CommandAllocator> Allocator;
	TRefCountPtr<ID3D12GraphicsCommandList> List;
	TRefCountPtr<ID3D12Fence> Imported, Ready, Consumed;
	uint64 Generation = 0, Consumers = 0, LastFrame = 0;
	bool bImports = false;
	TArray<ChiffonQueue::FPage> Upload;
	TArray<ChiffonQueue::FTable> Tables;
	TArray<TSharedPtr<ChiffonQueue::FBuffer>> Retained;
	TSharedPtr<ChiffonQueue::FBuffer> Skin, Solved;
	TRefCountPtr<ID3D12QueryHeap> Queries;
	TRefCountPtr<ID3D12Resource> Times;
	TSharedPtr<FChiffonGpuTime> Timing;
};

struct FChiffonQueueState
{
	TMap<FRDGPooledBuffer*, ChiffonQueue::FMirror> Mirrors;
	TMap<FName, TSharedPtr<ChiffonQueue::FBuffer>> Scratch;
	TSharedPtr<FChiffonQueueSlot> Last;
};

namespace ChiffonQueue
{
struct FDevice
{
	ID3D12Device* Device = nullptr;
	TRefCountPtr<ID3D12CommandQueue> Queue;
	TRefCountPtr<ID3D12RootSignature> Root;
	TMap<int32, TRefCountPtr<ID3D12PipelineState>> Pipelines;
	TArray<TSharedPtr<FChiffonQueueSlot>> Slots;
	uint32 Increment = 0;
	uint64 Frequency = 0;
	FDelegateHandle CollectHandle;
};
static TUniquePtr<FDevice> Device;

// One shader binding: which buffer goes to which SRV/UAV register, as Bind received it.
struct FBinding
{
	FRDGBufferRef Buffer;
	FView View;
	EPixelFormat Format;
	uint8 Index;
	bool bWrite;
	bool SameView(const FBinding& Other) const
	{
		return Buffer == Other.Buffer && Index == Other.Index && bWrite == Other.bWrite && Format == Other.Format;
	}
};
// A descriptor range already written in this recording. Its views stay valid until the slot is recorded
// again, so a dispatch with the same bindings (colors, iterations, substeps) points at it instead.
struct FBoundTable
{
	TArray<FBinding, TInlineAllocator<16>> Bindings;
	int32 Table;
	uint32 Base;
};
struct FRecording
{
	FRDGBuilder* Graph;
	FChiffonQueueState* State;
	TSharedPtr<FChiffonQueueSlot> Slot;
	TMap<FRDGBufferRef, FView> Uploads;
	TMap<FRDGBufferRef, TSharedPtr<FBuffer>> Buffers;
	TArray<FExchange> Imports;
	TArray<FBinding, TInlineAllocator<16>> Pending;
	TArray<FBoundTable> Bound;
	TMultiMap<uint32, int32> BoundByHash;
	// Barriers wait here until the next command that touches the buffers, so each dispatch issues one call.
	TArray<D3D12_RESOURCE_BARRIER, TInlineAllocator<16>> Barriers;
	bool bUAVBarrier = false;
	int32 Page = 0, Table = 0;
	uint32 Base = 0;
};
static TUniquePtr<FRecording> Current;
static constexpr uint32 TableSize = 4096;

static TRefCountPtr<ID3D12Resource> Allocate(uint32 Size, D3D12_HEAP_TYPE Type)
{
	D3D12_HEAP_PROPERTIES Heap = {};
	Heap.Type = Type;
	Heap.CreationNodeMask = Heap.VisibleNodeMask = 1;
	D3D12_RESOURCE_DESC Desc = {};
	Desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	Desc.Width = Size;
	Desc.Height = Desc.DepthOrArraySize = Desc.MipLevels = Desc.SampleDesc.Count = 1;
	Desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	Desc.Flags = Type == D3D12_HEAP_TYPE_DEFAULT ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
	const auto State = Type == D3D12_HEAP_TYPE_DEFAULT ? D3D12_RESOURCE_STATE_COMMON :
		Type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST;
	TRefCountPtr<ID3D12Resource> Resource;
	Verify(Device->Device->CreateCommittedResource(&Heap, D3D12_HEAP_FLAG_NONE, &Desc, State, nullptr, IID_PPV_ARGS(Resource.GetInitReference())));
	return Resource;
}

static void Collect()
{
#if WITH_EDITOR
	for (auto& Slot : Device->Slots)
	{
		if (!Slot->Timing || Slot->Ready->GetCompletedValue() < Slot->Generation) continue;
		D3D12_RANGE Range = {0, 16};
		void* Data = nullptr;
		Verify(Slot->Times->Map(0, &Range, &Data));
		const uint64* T = static_cast<uint64*>(Data);
		Slot->Timing->ComputeBusy = 1000.0 * double(T[1] - T[0]) / Device->Frequency;
		Slot->Timing->Complete.store(true);
		D3D12_RANGE Empty = {};
		Slot->Times->Unmap(0, &Empty);
		Slot->Timing.Reset();
	}
#endif
	// A destroyed deformer can own the last reference to a buffer while a list is still in flight.
	// Keep resources until both engines are finished, even if the pose was never published.
	for (int32 I = Device->Slots.Num() - 1; I >= 0; --I)
	{
		auto& Slot = Device->Slots[I];
		if (Slot.IsUnique() && Slot->Ready->GetCompletedValue() >= Slot->Generation &&
			Slot->Consumed->GetCompletedValue() >= Slot->Consumers)
		{
			Slot->Retained.Reset();
			if (GFrameCounterRenderThread - Slot->LastFrame > 120)
				Device->Slots.RemoveAtSwap(I);
		}
	}
}
bool Available()
{
	if (!IsRHID3D12() || GNumExplicitGPUsForRendering != 1 || Enable.GetValueOnRenderThread() == 0) return false;
	// Unused descriptor table entries are intentionally unbound on tier 3.
	static ID3D12Device* CheckedDevice = nullptr;
	static bool bSparseTables = false;
	auto* D = GetID3D12DynamicRHI()->RHIGetDevice(0);
	if (D != CheckedDevice)
	{
		D3D12_FEATURE_DATA_D3D12_OPTIONS Options = {};
		bSparseTables = SUCCEEDED(D->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &Options, sizeof(Options))) &&
			Options.ResourceBindingTier == D3D12_RESOURCE_BINDING_TIER_3;
		CheckedDevice = D;
	}
	return bSparseTables;
}
static void Initialize()
{
	Device = MakeUnique<FDevice>();
	auto* D = Device->Device = GetID3D12DynamicRHI()->RHIGetDevice(0);
	D3D12_COMMAND_QUEUE_DESC Desc = {};
	Desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
	Verify(D->CreateCommandQueue(&Desc, IID_PPV_ARGS(Device->Queue.GetInitReference())));
	Device->Queue->SetName(L"Chiffon cloth");
	auto Code = GetCode(-1);
	Verify(D->CreateRootSignature(0, Code.GetData(), Code.Num(), IID_PPV_ARGS(Device->Root.GetInitReference())));
	Verify(Device->Queue->GetTimestampFrequency(&Device->Frequency));
	Device->Increment = D->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	Device->CollectHandle = FCoreDelegates::OnBeginFrameRT.AddStatic(&Collect);
}
static TSharedPtr<FChiffonQueueSlot> GetSlot()
{
	for (auto& S : Device->Slots)
		if (S.IsUnique() && S->Ready->GetCompletedValue() >= S->Generation && S->Consumed->GetCompletedValue() >= S->Consumers)
			return S;
	auto S = MakeShared<FChiffonQueueSlot>();
	auto* D = Device->Device;
	Verify(D->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(S->Allocator.GetInitReference())));
	Verify(D->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, S->Allocator, nullptr, IID_PPV_ARGS(S->List.GetInitReference())));
	Verify(S->List->Close());
	for (auto* Fence : {&S->Imported, &S->Ready, &S->Consumed})
		Verify(D->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(Fence->GetInitReference())));
	Device->Slots.Add(S);
	return S;
}
bool Begin(FRDGBuilder& Graph, TSharedPtr<FChiffonQueueState>& State, TSharedPtr<FChiffonGpuTime> Timing)
{
	if (!Available()) return false;
	if (!Device) Initialize();
	Collect();
	check(!Current);
	if (!State)
	{
		State = MakeShared<FChiffonQueueState>();
		UE_LOG(LogChiffonQueue, Verbose, TEXT("Chiffon dedicated D3D12 solver started"));
	}
	// The RDG pool owns one reference. Drop obsolete topology/work lists once only the pool and this mirror own them.
	for (auto It = State->Mirrors.CreateIterator(); It; ++It)
		if (It.Value().Pooled->GetRefCount() <= 2) It.RemoveCurrent();
	Current = MakeUnique<FRecording>();
	Current->Graph = &Graph;
	Current->State = State.Get();
	auto& Slot = Current->Slot = GetSlot();
	++Slot->Generation;
	Slot->LastFrame = GFrameCounterRenderThread;
	Slot->Timing = MoveTemp(Timing);
	Slot->Retained.Reset();
	for (auto& Page : Slot->Upload) Page.Used = 0;
	for (auto& Table : Slot->Tables) Table.Used = 0;
	Verify(Slot->Allocator->Reset());
	Verify(Slot->List->Reset(Slot->Allocator, nullptr));
	Slot->List->SetComputeRootSignature(Device->Root);
#if WITH_EDITOR
	if (Slot->Timing && !Slot->Queries)
	{
		D3D12_QUERY_HEAP_DESC Desc = {};
		Desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
		Desc.Count = 2;
		Verify(Device->Device->CreateQueryHeap(&Desc, IID_PPV_ARGS(Slot->Queries.GetInitReference())));
		Slot->Times = Allocate(16, D3D12_HEAP_TYPE_READBACK);
	}
	if (Slot->Timing) Slot->List->EndQuery(Slot->Queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
#endif
	return true;
}
bool Recording() { return Current.IsValid(); }

static FView Stage(uint32 Alignment, uint32 Size, const void* Data, uint8** Mapped = nullptr)
{
	auto& Pages = Current->Slot->Upload;
	for (;; ++Current->Page)
	{
		if (!Pages.IsValidIndex(Current->Page))
		{
			auto& Page = Pages.AddDefaulted_GetRef();
			Page.Size = FMath::Max(262144u, Size);
			Page.Resource = Allocate(Page.Size, D3D12_HEAP_TYPE_UPLOAD);
			D3D12_RANGE Empty = {};
			void* Ptr = nullptr;
			Verify(Page.Resource->Map(0, &Empty, &Ptr));
			Page.Data = static_cast<uint8*>(Ptr);
		}
		auto& Page = Pages[Current->Page];
		const uint32 Offset = FMath::DivideAndRoundUp(Page.Used, Alignment) * Alignment;
		if (uint64(Offset) + Size > Page.Size) continue;
		Page.Used = Offset + Size;
		if (Data) FMemory::Memcpy(Page.Data + Offset, Data, Size);
		if (Mapped) *Mapped = Page.Data + Offset;
		return {Page.Resource, Offset, Size, Alignment};
	}
}
FRDGBufferRef Upload(FRDGBuilder& G, const TCHAR* Name, uint32 Stride, uint32 Count, const void* Data, uint64 Bytes)
{
	if (!Current) return CreateStructuredBuffer(G, Name, Stride, Count, Data, Bytes);
	check(Data && Bytes == uint64(Stride) * Count);
	auto B = G.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(Stride, Count), Name);
	Current->Uploads.Add(B, Stage(Stride, Bytes, Data));
	return B;
}
static void Resize(TSharedPtr<FBuffer>& B, uint32 Bytes)
{
	if (B && B->Size == Bytes) return;
	B = MakeShared<FBuffer>();
	B->Resource = Allocate(Bytes, D3D12_HEAP_TYPE_DEFAULT);
	B->Size = Bytes;
}
static TSharedPtr<FBuffer> Buffer(FRDGBufferRef B, bool bWrite)
{
	if (const auto* Found = Current->Buffers.Find(B))
	{
		if (bWrite && B->IsExternal()) Current->State->Mirrors.FindChecked(Current->Graph->GetPooledBuffer(B).GetReference()).bWritten = true;
		return *Found;
	}
	TSharedPtr<FBuffer> Value;
	auto& S = *Current->Slot;
	if (B->IsExternal())
	{
		const auto& Pooled = Current->Graph->GetPooledBuffer(B);
		auto& Mirror = Current->State->Mirrors.FindOrAdd(Pooled.GetReference());
		if (!Mirror.Native)
		{
			Mirror.Pooled = Pooled;
			Resize(Mirror.Native, B->Desc.GetSize());
			Current->Imports.Add({B, Mirror.Native});
		}
		Mirror.bWritten |= bWrite;
		Value = Mirror.Native;
	}
	else
	{
		auto& Cached = Current->State->Scratch.FindOrAdd(FName(B->Name));
		Resize(Cached, B->Desc.GetSize());
		Value = Cached;
	}
	S.Retained.Add(Value);
	Current->Buffers.Add(B, Value);
	return Value;
}
static void Transition(FBuffer& B, D3D12_RESOURCE_STATES State)
{
	if (B.State != State)
	{
		D3D12_RESOURCE_BARRIER Barrier = {};
		Barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		Barrier.Transition = {B.Resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, B.State, State};
		B.State = State;
		Current->Barriers.Add(Barrier);
	}
	// One barrier on all UAV accesses orders this command after every earlier write; it covers each
	// buffer that stays in the UAV state.
	else if (State == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) Current->bUAVBarrier = true;
}
static void FlushBarriers()
{
	if (Current->bUAVBarrier)
	{
		D3D12_RESOURCE_BARRIER Barrier = {};
		Barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
		Barrier.UAV.pResource = nullptr;
		Current->Barriers.Add(Barrier);
		Current->bUAVBarrier = false;
	}
	if (Current->Barriers.IsEmpty()) return;
	Current->Slot->List->ResourceBarrier(Current->Barriers.Num(), Current->Barriers.GetData());
	Current->Barriers.Reset();
}
static FView View(FRDGBufferRef B, bool Write)
{
	if (auto* V = Current->Uploads.Find(B)) return *V;
	auto Native = Buffer(B, Write);
	Transition(*Native, Write ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	return {Native->Resource, 0, Native->Size, B->Desc.BytesPerElement};
}
static FTable& Reserve(uint32 Count)
{
	auto& Tables = Current->Slot->Tables;
	if (Tables.IsValidIndex(Current->Table) && Tables[Current->Table].Used + Count > TableSize) ++Current->Table;
	if (!Tables.IsValidIndex(Current->Table))
	{
		auto& Table = Tables.AddDefaulted_GetRef();
		D3D12_DESCRIPTOR_HEAP_DESC Desc = {};
		Desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
		Desc.NumDescriptors = TableSize;
		Desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
		Verify(Device->Device->CreateDescriptorHeap(&Desc, IID_PPV_ARGS(Table.Visible.GetInitReference())));
		Desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
		Verify(Device->Device->CreateDescriptorHeap(&Desc, IID_PPV_ARGS(Table.Cpu.GetInitReference())));
	}
	auto& Table = Tables[Current->Table];
	if (!Table.Used)
	{
		ID3D12DescriptorHeap* Heaps[] = {Table.Visible};
		Current->Slot->List->SetDescriptorHeaps(1, Heaps);
	}
	Current->Base = Table.Used;
	Table.Used += Count;
	return Table;
}
static D3D12_CPU_DESCRIPTOR_HANDLE Cpu(ID3D12DescriptorHeap* Heap, uint32 Offset)
{
	auto H = Heap->GetCPUDescriptorHandleForHeapStart();
	H.ptr += SIZE_T(Current->Base + Offset) * Device->Increment;
	return H;
}
static D3D12_GPU_DESCRIPTOR_HANDLE Gpu(uint32 Offset)
{
	auto H = Current->Slot->Tables[Current->Table].Visible->GetGPUDescriptorHandleForHeapStart();
	H.ptr += uint64(Current->Base + Offset) * Device->Increment;
	return H;
}
uint8* Prepare(int32 Key)
{
	auto& Pipeline = Device->Pipelines.FindOrAdd(Key);
	if (!Pipeline)
	{
		auto Code = GetCode(Key);
		D3D12_COMPUTE_PIPELINE_STATE_DESC Desc = {};
		Desc.pRootSignature = Device->Root;
		Desc.CS = {Code.GetData(), SIZE_T(Code.Num())};
		Verify(Device->Device->CreateComputePipelineState(&Desc, IID_PPV_ARGS(Pipeline.GetInitReference())));
	}
	Current->Pending.Reset();
	uint8* Mapped = nullptr;
	const auto Constants = Stage(256, ConstantBytes, nullptr, &Mapped);
	auto* List = Current->Slot->List.GetReference();
	List->SetPipelineState(Pipeline);
	List->SetComputeRootConstantBufferView(0, Constants.Resource->GetGPUVirtualAddress() + Constants.Offset);
	return Mapped;
}
static void SetView(FRDGBufferRef BufferRef, uint32 Index, bool Write, EPixelFormat Format)
{
	// Resolve now: the transition (and UAV barrier) must stay in dispatch order even when the
	// descriptors are reused.
	Current->Pending.Add({BufferRef, View(BufferRef, Write), Format, uint8(Index), Write});
}
static void WriteView(const FBinding& B, ID3D12DescriptorHeap* Heap)
{
	const FView& V = B.View;
	const bool Typed = B.Format != PF_Unknown;
	const uint32 Stride = Typed ? GPixelFormats[B.Format].BlockBytes : V.Stride;
	const auto NativeFormat = Typed ? DXGI_FORMAT(GPixelFormats[B.Format].PlatformFormat) : DXGI_FORMAT_UNKNOWN;
	if (B.bWrite)
	{
		D3D12_UNORDERED_ACCESS_VIEW_DESC D = {};
		D.Format = NativeFormat;
		D.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
		D.Buffer.FirstElement = V.Offset / Stride;
		D.Buffer.NumElements = V.Size / Stride;
		D.Buffer.StructureByteStride = Typed ? 0 : Stride;
		Device->Device->CreateUnorderedAccessView(V.Resource, nullptr, &D, Cpu(Heap, 32 + B.Index));
	}
	else
	{
		D3D12_SHADER_RESOURCE_VIEW_DESC D = {};
		D.Format = NativeFormat;
		D.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
		D.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		D.Buffer.FirstElement = V.Offset / Stride;
		D.Buffer.NumElements = V.Size / Stride;
		D.Buffer.StructureByteStride = Typed ? 0 : Stride;
		Device->Device->CreateShaderResourceView(V.Resource, &D, Cpu(Heap, B.Index));
	}
}
void Bind(FRDGBufferSRVRef V, int32 I) { SetView(V->GetParent(), I, false, V->Desc.Format); }
void Bind(FRDGBufferUAVRef V, int32 I) { SetView(V->GetParent(), I, true, V->Desc.Format); }
// Points the dispatch at descriptors for the pending bindings: a range written earlier in the
// current table when one matches, otherwise a new range.
static void BindTables()
{
	auto& Pending = Current->Pending;
	uint32 Hash = Pending.Num();
	for (const FBinding& B : Pending)
		Hash = HashCombineFast(Hash, HashCombineFast(GetTypeHash(B.Buffer), uint32(B.Index) | uint32(B.bWrite) << 8 | uint32(B.Format) << 9));
	TArray<int32, TInlineAllocator<4>> Candidates;
	Current->BoundByHash.MultiFind(Hash, Candidates);
	for (int32 Candidate : Candidates)
	{
		const FBoundTable& Entry = Current->Bound[Candidate];
		if (Entry.Table != Current->Table || Entry.Bindings.Num() != Pending.Num()) continue;
		bool bSame = true;
		for (int32 I = 0; bSame && I < Pending.Num(); ++I) bSame = Entry.Bindings[I].SameView(Pending[I]);
		if (!bSame) continue;
		Current->Base = Entry.Base;
		return;
	}
	auto& Table = Reserve(64);
	for (const FBinding& B : Pending) WriteView(B, Table.Visible);
	Current->BoundByHash.Add(Hash, Current->Bound.Num());
	Current->Bound.Add({Pending, Current->Table, Current->Base});
}
void Dispatch(FIntVector Groups)
{
	BindTables();
	FlushBarriers();
	auto* List = Current->Slot->List.GetReference();
	List->SetComputeRootDescriptorTable(1, Gpu(0));
	List->SetComputeRootDescriptorTable(2, Gpu(32));
	List->Dispatch(Groups.X, Groups.Y, Groups.Z);
}
void Skin(uint32 Base, uint32 Count, bool bWeight16, TConstArrayView<FRDGBufferRef> Inputs, FRDGBufferRef Skin, FRDGBufferRef Solved)
{
	// Outputs can still be read by graphics while the next pose is solved.
	if (!Current->Buffers.Contains(Skin))
	{
		Resize(Current->Slot->Skin, Skin->Desc.GetSize());
		Resize(Current->Slot->Solved, Solved->Desc.GetSize());
		Current->Buffers.Add(Skin, Current->Slot->Skin);
		Current->Buffers.Add(Solved, Current->Slot->Solved);
	}
	uint32 Params[] = {Base, Count, uint32(bWeight16)};
	FMemory::Memcpy(Prepare(63), Params, sizeof(Params));
	for (int32 I = 0; I < Inputs.Num(); ++I) SetView(Inputs[I], I, false, PF_Unknown);
	SetView(Skin, 0, true, PF_Unknown);
	SetView(Solved, 1, true, PF_R32_FLOAT);
	Dispatch(FIntVector(FMath::DivideAndRoundUp(Count, 64u), 1, 1));
}
void Clear(FRDGBuilder& G, FRDGBufferUAVRef U, uint32 Value, ERDGPassFlags Flags)
{
	if (!Current) { AddClearUAVPass(G, U, Value, Flags); return; }
	const auto V = View(U->GetParent(), true);
	auto& Table = Reserve(1);
	D3D12_UNORDERED_ACCESS_VIEW_DESC D = {};
	D.Format = DXGI_FORMAT_R32_UINT;
	D.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
	D.Buffer.NumElements = V.Size / 4;
	auto Handle = Cpu(Table.Cpu, 0);
	Device->Device->CreateUnorderedAccessView(V.Resource, nullptr, &D, Handle);
	Device->Device->CopyDescriptorsSimple(1, Cpu(Table.Visible, 0), Handle, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	const uint32 Values[] = {Value, Value, Value, Value};
	FlushBarriers();
	Current->Slot->List->ClearUnorderedAccessViewUint(Gpu(0), Handle, V.Resource, Values, 0, nullptr);
}
void Copy(FRDGBuilder& G, FRDGBufferRef To, FRDGBufferRef From)
{
	if (!Current) { AddCopyBufferPass(G, To, From); return; }
	auto Src = Buffer(From, false), Dst = Buffer(To, true);
	Transition(*Src, D3D12_RESOURCE_STATE_COPY_SOURCE);
	Transition(*Dst, D3D12_RESOURCE_STATE_COPY_DEST);
	FlushBarriers();
	Current->Slot->List->CopyBufferRegion(Dst->Resource, 0, Src->Resource, 0, Src->Size);
}

// Schedule both the state transition and the cross-queue dependency in the RHI submission stream.
// Resource GPU addresses include suballocation offsets and are resolved at execution (after any relocation).
static void Exchange(FRDGBuilder& Graph, const TSharedPtr<FChiffonQueueSlot>& Slot, TArray<FExchange> Batch, bool bImport)
{
	if (Batch.IsEmpty()) return;
	auto* P = Graph.AllocParameters<FChiffonQueueBridgeParameters>();
	for (const auto& Item : Batch)
		P->Buffers.Emplace(Item.RDG, bImport ? ERHIAccess::CopySrc : ERHIAccess::CopyDest);
	const uint64 Generation = Slot->Generation;
	const uint64 Signal = bImport ? Generation : ++Slot->Consumers;
	Graph.AddPass(RDG_EVENT_NAME("Chiffon.%s", bImport ? TEXT("ImportQueueInputs") : TEXT("AcquireCloth")),
		P, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull,
		[Slot, Generation, Signal, Batch = MoveTemp(Batch), bImport](FRHICommandList& Cmd)
	{
		struct FCopy
		{
			TArray<FRHIResource*> Resources;
			TArray<FBufferRHIRef> Owners;
			TArray<uint64> Addresses;
			TArray<TSharedPtr<FBuffer>> Mirrors;
		};
		auto Copy = MakeShared<FCopy>();
		for (const auto& Item : Batch)
		{
			FRHIBuffer* B = Item.RDG->GetRHI();
			Copy->Resources.Add(B);
			Copy->Owners.Add(B);
			Copy->Mirrors.Add(Item.Native);
		}
		Copy->Addresses.SetNumUninitialized(Batch.Num());
		auto* RHI = GetID3D12DynamicRHI();
		RHI->RHIWriteResourceGPUAddresses(Cmd, 0, Copy->Resources, Copy->Addresses.GetData());
		Cmd.EnqueueLambda([Slot, Generation, Signal, Copy, bImport, RHI](FRHICommandList& List)
		{
			if (!bImport) RHI->RHIWaitManualFence(List, Slot->Ready, Generation, nullptr);
			RHI->RHIFlushResourceBarriers(List, 0);
			auto* CL = RHI->RHIGetGraphicsCommandList(List, 0);
			for (int32 I = 0; I < Copy->Owners.Num(); ++I)
			{
				const auto& Native = *Copy->Mirrors[I];
				auto* Buffer = Copy->Owners[I].GetReference();
				RHI->RHIUpdateResourceResidency(List, 0, Buffer);
				auto* Resource = RHI->RHIGetResource(Buffer);
				const uint64 Offset = Copy->Addresses[I] - Resource->GetGPUVirtualAddress();
				check(Offset + Native.Size <= Resource->GetDesc().Width);
				if (bImport) CL->CopyBufferRegion(Native.Resource, 0, Resource, Offset, Native.Size);
				else CL->CopyBufferRegion(Resource, Offset, Native.Resource, 0, Native.Size);
			}
			RHI->RHISignalManualFence(List, bImport ? Slot->Imported : Slot->Consumed, Signal);
		});
	});
}
TSharedPtr<FChiffonQueueSlot> Close(FRDGBuilder& Graph)
{
	auto Slot = Current->Slot;
	for (const auto& Pair : Current->Buffers) Transition(*Pair.Value, D3D12_RESOURCE_STATE_COMMON);
	Current->bUAVBarrier = false;
	FlushBarriers();
#if WITH_EDITOR
	if (Slot->Timing)
	{
		Slot->List->EndQuery(Slot->Queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
		Slot->List->ResolveQueryData(Slot->Queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, Slot->Times, 0);
	}
#endif
	Verify(Slot->List->Close());
	Slot->bImports = !Current->Imports.IsEmpty();
	if (Slot->bImports)
	{
		UE_LOG(LogChiffonQueue, Verbose, TEXT("Importing %d solver buffers at frame %llu"), Current->Imports.Num(), uint64(GFrameCounterRenderThread));
		Exchange(Graph, Slot, MoveTemp(Current->Imports), true);
	}
	Current->State->Last = Slot;
	Current.Reset();
	return Slot;
}
void Execute(FRHICommandListImmediate& Cmd, const TSharedPtr<FChiffonQueueSlot>& Slot)
{
	// An input handoff may allocate and upload UE resources. Finish submitting that graph
	// before involving the private queue, so UE can make those resources resident independently.
	if (Slot->bImports)
	{
		Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		Verify(Slot->Imported->SetEventOnCompletion(Slot->Generation, nullptr));
	}
	ID3D12CommandList* Lists[] = {Slot->List};
	Device->Queue->ExecuteCommandLists(1, Lists);
	Verify(Device->Queue->Signal(Slot->Ready, Slot->Generation));
}
void Acquire(FRDGBuilder& Graph, const TSharedPtr<FChiffonQueueSlot>& Slot, FRDGBufferRef Skin, FRDGBufferRef Solved)
{
	Exchange(Graph, Slot, {{Skin, Slot->Skin}, {Solved, Slot->Solved}}, false);
}
void Restore(FRDGBuilder& Graph, TSharedPtr<FChiffonQueueState>& State)
{
	if (!State) return;
	TArray<FExchange> Batch;
	for (const auto& Pair : State->Mirrors)
	{
		const auto& Mirror = Pair.Value;
		if (Mirror.bWritten)
		{
			Batch.Add({Graph.RegisterExternalBuffer(Mirror.Pooled), Mirror.Native});
			State->Last->Retained.Add(Mirror.Native);
		}
	}
	Exchange(Graph, State->Last, MoveTemp(Batch), false);
	State.Reset();
}
void Shutdown()
{
	if (!GDynamicRHI)
	{
		if (Device) FCoreDelegates::OnBeginFrameRT.Remove(Device->CollectHandle);
		Device.Reset();
		return;
	}
	ENQUEUE_RENDER_COMMAND(ChiffonStopQueue)([](FRHICommandListImmediate& Cmd)
	{
		if (!Device) return;
		Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		Cmd.SubmitAndBlockUntilGPUIdle();
		for (const auto& Slot : Device->Slots)
			Verify(Slot->Ready->SetEventOnCompletion(Slot->Generation, nullptr));
		Collect();
		FCoreDelegates::OnBeginFrameRT.Remove(Device->CollectHandle);
		Device.Reset();
	});
	FlushRenderingCommands();
}
}
#else
namespace ChiffonQueue
{
bool Available() { return false; }
bool Begin(FRDGBuilder&, TSharedPtr<FChiffonQueueState>&, TSharedPtr<FChiffonGpuTime>) { return false; }
bool Recording() { return false; }
FRDGBufferRef Upload(FRDGBuilder& G, const TCHAR* N, uint32 S, uint32 C, const void* D, uint64 B)
{ return CreateStructuredBuffer(G, N, S, C, D, B); }
void Clear(FRDGBuilder& G, FRDGBufferUAVRef U, uint32 V, ERDGPassFlags F) { AddClearUAVPass(G,U,V,F); }
void Copy(FRDGBuilder& G, FRDGBufferRef To, FRDGBufferRef From) { AddCopyBufferPass(G,To,From); }
void Skin(uint32, uint32, bool, TConstArrayView<FRDGBufferRef>, FRDGBufferRef, FRDGBufferRef) {}
TSharedPtr<FChiffonQueueSlot> Close(FRDGBuilder&) { return {}; }
void Execute(FRHICommandListImmediate&, const TSharedPtr<FChiffonQueueSlot>&) {}
void Acquire(FRDGBuilder&, const TSharedPtr<FChiffonQueueSlot>&, FRDGBufferRef, FRDGBufferRef) {}
void Restore(FRDGBuilder&, TSharedPtr<FChiffonQueueState>&) {}
void Shutdown() {}
}
#endif
