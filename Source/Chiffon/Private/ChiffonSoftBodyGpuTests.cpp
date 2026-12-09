#include "ChiffonSoftBodyTest.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "ChiffonDeformer.h"
#include "ChiffonFrameBindings.h"
#include "ChiffonSimulation.h"
#include "ChiffonRender.h"
#include "ChiffonQueue.h"
#include "Components/SkinnedMeshComponent.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

bool RunChiffonSoftBodyFixture(const UChiffonDeformer& Asset, const USkinnedMeshComponent& Component,
	const TArray<FChiffonSoftTestStep>& Steps, TArray<FChiffonSoftTestReadback>& Result)
{
	if (GMaxRHIFeatureLevel < ERHIFeatureLevel::SM6 || Steps.IsEmpty()) return false;
	const auto Instance = BuildChiffonInstanceData(&Asset, &Component);
	const auto Data = Instance->LODs.FindRef(0);
	if (!Data) return false;
	FChiffonFrameBindings Bindings;
	FChiffonFrame Base = Bindings.Capture(Component, Asset);
	if (Asset.SolverMode == EChiffonSolverMode::CPUAsync && !Data->SoftTets.IsEmpty() && Base.SolverMode != EChiffonSolverMode::GPUNormal) return false;
	Base.UpdateBudget.Reset();
	Base.PassFlags = ERDGPassFlags::Compute;
	Result.Reset();
	ENQUEUE_RENDER_COMMAND(ChiffonSoftFixture)([&](FRHICommandListImmediate& Cmd)
	{
		FChiffonSimulationState State;
		for (int32 I = 0; I < Steps.Num(); ++I)
		{
			const auto& Step = Steps[I];
			if (Step.Skin.Num() != Data->RenderToParticle.Num()) return;
			FChiffonFrame Frame = Base;
			Frame.PoseFrame = I;
			Frame.Transform.SetLocation(Step.ComponentLocation);
			if (!Step.BoneRows.IsEmpty()) Frame.BoneRows = Step.BoneRows;
			Frame.AddPressSphere(Step.PressGroup, Step.Sphere);
			FRDGBuilder Graph(Cmd);
			auto* Skin = CreateStructuredBuffer(Graph, TEXT("SoftTest.Skin"), sizeof(FVector4f), Step.Skin.Num(), Step.Skin.GetData(), Step.Skin.Num()*sizeof(FVector4f));
			auto* Render = Graph.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(4, 3*Step.Skin.Num()), TEXT("SoftTest.Render"));
			auto Queries = RHICreateRenderQueryPool(RQT_AbsoluteTime, 2);
			auto Start = Queries->AllocateQuery(), End = Queries->AllocateQuery();
			Graph.AddPass(RDG_EVENT_NAME("SoftTest.Begin"), ERDGPassFlags::None, [&](FRHICommandList& List){ List.EndRenderQuery(Start.GetQuery()); });
			State.LastFrame = MAX_uint64;
			AddChiffonSimulationPasses(Graph, ERHIFeatureLevel::SM6, State, Data, Skin, Render, nullptr, nullptr, Step.DeltaSeconds, I==0 || Step.bReset, Frame);
			if (!Data->Followers.IsEmpty())
			{
				// Match the final surface pass in ChiffonRender, after the soft solver has written the driver.
				auto* Tangents = Graph.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(8, 2 * Step.Skin.Num()), TEXT("SoftTest.FollowTangents"));
				AddClearUAVPass(Graph, Graph.CreateUAV(Tangents, PF_R32_UINT), 0u);
				auto Buffers = GetChiffonStaticBuffers(Graph, Data);
				AddChiffonFollowPass(Graph, ERHIFeatureLevel::SM6, ERDGPassFlags::Compute, Data->Followers.Num(),
					Graph.RegisterExternalBuffer(Buffers->Followers), Skin, Render, Tangents);
			}
			Graph.AddPass(RDG_EVENT_NAME("SoftTest.End"), ERDGPassFlags::None, [&](FRHICommandList& List){ List.EndRenderQuery(End.GetQuery()); });
			FRHIGPUBufferReadback Visible(TEXT("SoftTest.Visible")), Outer(TEXT("SoftTest.Outer")), Interior(TEXT("SoftTest.Interior"));
			AddEnqueueCopyPass(Graph,&Visible,Render,Step.Skin.Num()*sizeof(FVector3f));
			AddEnqueueCopyPass(Graph,&Outer,Graph.RegisterExternalBuffer(State.Positions),Data->Particles.Num()*sizeof(FVector4f));
			if (State.SoftInterior) AddEnqueueCopyPass(Graph,&Interior,Graph.RegisterExternalBuffer(State.SoftInterior),Data->Particles.Num()*sizeof(FVector4f));
			FRHIGPUBufferReadback SwingState(TEXT("SoftTest.SwingState"));
			const uint32 SwingBytes = Data->NumGroups * ChiffonSoftLumpStride * sizeof(FVector4f);
			if (State.SoftLumpState) AddEnqueueCopyPass(Graph, &SwingState, Graph.RegisterExternalBuffer(State.SoftLumpState), SwingBytes);
			Graph.Execute();
			Cmd.SubmitAndBlockUntilGPUIdle();
			if (State.SoftLumpState && !SwingState.IsReady()) return;
			if (!Visible.IsReady() || !Outer.IsReady() || (State.SoftInterior && !Interior.IsReady())) return;
			auto& Read = Result.AddDefaulted_GetRef();
			uint64 BeginTime=0, EndTime=0;
			if (RHIGetRenderQueryResult(Start.GetQuery(),BeginTime,true) && RHIGetRenderQueryResult(End.GetQuery(),EndTime,true))
				Read.GpuMilliseconds = double(EndTime - BeginTime) * .001;
			const int32 Count = Data->Particles.Num();
			Read.Surface.Append(static_cast<const FVector3f*>(Visible.Lock(Step.Skin.Num()*sizeof(FVector3f))), Step.Skin.Num());
			Visible.Unlock();
			if (State.SoftLumpState)
			{
				const auto* Values = static_cast<const FVector4f*>(SwingState.Lock(SwingBytes));
				for (int32 G = 0; G < Data->NumGroups; ++G)
				{
					const FVector4f& Spring = Values[G * ChiffonSoftLumpStride];
					Read.SwingOffsets.Add(FVector3f(Spring) * Spring.W);
				}
				SwingState.Unlock();
			}
			if (!State.SoftInterior) continue;
			const auto* X = static_cast<const FVector4f*>(Outer.Lock(Count*sizeof(FVector4f)));
			const auto* Mid = static_cast<const FVector4f*>(Interior.Lock(Count*sizeof(FVector4f)));
			auto Node = [&](uint32 N)
			{
				const uint32 P = N % Count;
				if (N < uint32(Count)) return FVector3f(X[P]);
				if (N < uint32(2*Count)) return FVector3f(Mid[P]);
				const FVector3f Local(Data->SoftBacking[P]);
				FVector3f Offset = Local;
				const int32 Row = 3 * int32(Data->SoftBacking[P].W);
				if (Row >= 0 && Frame.BoneRows.IsValidIndex(Row+2))
					for (int32 Axis=0; Axis<3; ++Axis) Offset[Axis] = Local | FVector3f(Frame.BoneRows[Row+Axis]);
				const auto Span=Data->SoftBoneRanges[P];
				FVector3f Weighted=FVector3f::ZeroVector;
				float WeightedLength=0.f;
				uint32 Sum=0;
				for (uint32 K=0; K<Span.Y; ++K)
				{
					const uint32 Packed=Data->SoftBoneWeights[Span.X+K], Weight=Packed&65535;
					const int32 Start=3*(Packed>>16);
					if (!Frame.BoneRows.IsValidIndex(Start+2) || Weight==0) continue;
					FVector3f Rotated;
					for (int32 Axis=0; Axis<3; ++Axis) Rotated[Axis]=Local | FVector3f(Frame.BoneRows[Start+Axis]);
					Weighted+=Weight*Rotated;
					WeightedLength+=Weight*Rotated.Size();
					Sum+=Weight;
				}
				if (Sum)
				{
					const float BlendedLength=Weighted.Size();
					if (BlendedLength>1.e-6f) Offset=Weighted*((WeightedLength/Sum)/BlendedLength);
				}
				// The fixed backing follows the same mask-weighted spring target as the GPU Anchor().
				const auto& Particle = Data->Particles[P];
				const float Mask = FMath::AsFloat(Particle.Z);
				if (Read.SwingOffsets.IsValidIndex(Particle.Y) && Mask > 0.f && Frame.Groups[Particle.Y].Constraints.Z > 0.f
					&& Frame.ParticleSkinStrength(Particle.Y, Mask, Data->RestPositions[P]) < 1.f)
					Offset += Read.SwingOffsets[Particle.Y] * Mask;
				if (!Data->ParticleSkinVertices.IsEmpty())
				{
					const auto& V = Data->ParticleSkinVertices[P];
					const auto& W = Data->ParticleSkinWeights[P];
					return FVector3f(Step.Skin[V.X] * W.X + Step.Skin[V.Y] * W.Y + Step.Skin[V.Z] * W.Z) + Offset;
				}
				return FVector3f(Step.Skin[Data->Particles[P].X]) + Offset;
			};
			for (const auto& T : Data->SoftTets)
			{
				const FVector3f A = Node(T.Nodes.X), E1 = Node(T.Nodes.Y)-A, E2=Node(T.Nodes.Z)-A, E3=Node(T.Nodes.W)-A;
				const float InvDet = FVector3f(T.Row0) | (FVector3f(T.Row1)^FVector3f(T.Row2));
				const float J = (E1 | (E2^E3)) * InvDet;
				if (!FMath::IsFinite(J)) Read.MinJacobian = -FLT_MAX;
				Read.MinJacobian = FMath::Min(Read.MinJacobian, J);
				Read.MaxVolumeError = FMath::Max(Read.MaxVolumeError, FMath::Abs(J-1.f));
			}
			Outer.Unlock();
			Interior.Unlock();
		}
	});
	FlushRenderingCommands();
	return Result.Num() == Steps.Num();
}
bool RunChiffonSoftQueueFixture(const UChiffonDeformer& Asset, const USkinnedMeshComponent& Component,
	const TArray<FChiffonSoftTestStep>& Steps, TArray<FVector3f>& Surface)
{
	const auto Instance = BuildChiffonInstanceData(&Asset, &Component);
	const auto Data = Instance->LODs.FindRef(0);
	if (!Data || Steps.IsEmpty()) return false;
	FChiffonFrameBindings Bindings;
	const auto Base = Bindings.Capture(Component,Asset);
	Surface.Reset();
	ENQUEUE_RENDER_COMMAND(ChiffonSoftQueueFixture)([&](FRHICommandListImmediate& Cmd)
	{
		FChiffonSimulationState State;
		TRefCountPtr<FRDGPooledBuffer> Final;
		for (int32 I=0; I<Steps.Num(); ++I)
		{
			FRDGBuilder Graph(Cmd);
			if (!ChiffonQueue::Begin(Graph, State.DedicatedQueue, nullptr)) { Graph.Execute(); return; }
			const auto& Step = Steps[I];
			auto Frame = Base;
			Frame.PoseFrame = I;
			Frame.UpdateBudget.Reset();
			Frame.PassFlags = ERDGPassFlags::AsyncCompute;
			Frame.AddPressSphere(Step.PressGroup, Step.Sphere);
			auto* Skin=ChiffonQueue::Upload(Graph,TEXT("SoftQueue.Skin"),sizeof(FVector4f),Step.Skin.Num(),Step.Skin.GetData(),Step.Skin.Num()*sizeof(FVector4f));
			auto* Render=Graph.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(4,3*Step.Skin.Num()),TEXT("SoftQueue.Render"));
			if (I+1==Steps.Num()) Final=Graph.ConvertToExternalBuffer(Render);
			State.LastFrame=MAX_uint64;
			AddChiffonSimulationPasses(Graph,ERHIFeatureLevel::SM6,State,Data,Skin,Render,nullptr,nullptr,Step.DeltaSeconds,I==0,Frame);
			auto Batch=ChiffonQueue::Close(Graph);
			Graph.Execute();
			ChiffonQueue::Execute(Cmd,Batch);
			Cmd.SubmitAndBlockUntilGPUIdle();
		}
		FRDGBuilder Read(Cmd);
		ChiffonQueue::Restore(Read, State.DedicatedQueue);
		FRHIGPUBufferReadback Output(TEXT("SoftQueue.Output"));
		const int32 Count=Steps.Last().Skin.Num();
		AddEnqueueCopyPass(Read,&Output,Read.RegisterExternalBuffer(Final),Count*sizeof(FVector3f));
		Read.Execute();
		Cmd.SubmitAndBlockUntilGPUIdle();
		if (!Output.IsReady()) return;
		Surface.Append(static_cast<const FVector3f*>(Output.Lock(Count*sizeof(FVector3f))),Count);
		Output.Unlock();
	});
	FlushRenderingCommands();
	return Surface.Num()==Steps.Last().Skin.Num();
}
#endif
