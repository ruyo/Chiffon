#include "ChiffonSolverRecorder.h"
#include "ChiffonQueue.h"
#include "HAL/IConsoleManager.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"

namespace
{
TAutoConsoleVariable<int32> CVarClothContacts(TEXT("chiffon.ClothContacts"), 1, TEXT("Debug: 1 cloth against cloth (self collision, other swings) uses the XPBD contact solver: keeps its side, catches pass-through and shares the push; 2 also looks one more thickness around each triangle (slower); 0 the simple contact used for skinned surfaces"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarClothEdgeContacts(TEXT("chiffon.ClothEdgeContacts"), 1, TEXT("Debug: 1 swings with Edge Contacts also test their edges against cloth edges (once per substep, needs chiffon.ClothContacts), 0 never"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCandidateCache(TEXT("chiffon.CandidateCache"), 1, TEXT("1 reuse conservative nearby particle-triangle candidates within a substep; motion/cell changes and overflow use full search; 0 baseline"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<float> CVarCandidateMargin(TEXT("chiffon.CandidateMargin"), 1.0f, TEXT("Conservative candidate margin in cm (0.001-10); query and target each get half. Smaller values rebuild/fall back sooner."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCandidateCapacity(TEXT("chiffon.CandidateCapacity"), 64, TEXT("Cached face IDs per particle (1-256). Overflow uses the full search, never truncates contacts."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCompactCollision(TEXT("chiffon.CompactCollision"), -1, TEXT("-1 compact collision work lists when the colliding faces and receiving particles are at most chiffon.CompactCollisionRatio of all of them; 0 full dispatches; 1 always compact. Results are the same; only the dispatch sizes differ."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<float> CVarCompactCollisionRatio(TEXT("chiffon.CompactCollisionRatio"), 0.25f, TEXT("With chiffon.CompactCollision -1: the largest share of faces plus particles that take part in mesh collision for which the compact lists are used. Provisional; a 10,000-particle test at 0.46 gained nothing."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarEdgeCandidateCapacity(TEXT("chiffon.EdgeCandidateCapacity"), 64, TEXT("Parallel edge candidates per edge (1-64). Overflow uses the complete serial search. 0 always uses the serial search (reference)."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarEdgeCandidatePool(TEXT("chiffon.EdgeCandidatePool"), -1, TEXT("-1 use the deformer's Large Edge Candidate Lists, 0 off, 1 on: edges with more candidates than chiffon.EdgeCandidateCapacity borrow a shared list of up to 256 before falling back to the serial search"), ECVF_RenderThreadSafe);
}

int32 FChiffonSolverRecorder::ClothContactMode()
{
	return CVarClothContacts.GetValueOnRenderThread();
}

// Which kinds of mesh collision run this frame. Cloth contacts always use the bounded XPBD contact solver
// ("stable" contacts); the candidate cache and the simple contact serve the other surfaces.
void FChiffonSolverRecorder::ChooseCollision()
{
	MeshSweeps = FMath::Clamp(Frame.MeshPushOutIterations, 0, 32);
	Common.CapsuleSweeps = Frame.CapsulePushOutIterations < 0 ? MAX_uint32 : uint32(FMath::Min(Frame.CapsulePushOutIterations, 32));
	bTriangles = bEnabled && MeshSweeps > 0 && bCollisionEnabled && Frame.bTriangleCollision && !Data->Faces.IsEmpty();
	BodyVertexCount = bTriangles && Frame.UsesBodyMesh() ? uint32(Data->BodyRest.Num()) : 0u;
	SurfaceVertexCount = Data->RenderToParticle.Num() + BodyVertexCount;
	if (!bTriangles) State.FrameSkin.SafeRelease();
	if (!bRunSolver) return;
	if (bTriangles)
	{
		const int32 Groups = Frame.Groups.Num();
		for (int32 Group = 0; Group < Groups; ++Group)
		{
			const int32 Row = Group * (Groups + 2);
			bSkinnedContacts |= Frame.CollisionRules[Row] != 0 || Frame.CollisionRules[Row + Groups + 1] != 0;
			for (int32 Source = 1; !bMovingSurfaces && Source <= Groups; ++Source)
				bMovingSurfaces = Frame.CollisionRules[Row + Source] != 0;
			if (bMovingSurfaces && bSkinnedContacts) break;
		}
	}
	bClothContacts = bTriangles && bMovingSurfaces && CVarClothContacts.GetValueOnRenderThread() != 0;
	bStableContacts = bClothContacts;
	bClothEdges = bClothContacts && CVarClothEdgeContacts.GetValueOnRenderThread() != 0 && Frame.HasEdgeContacts();
	bool bContinuousEdges = false;
	for (int32 Group = 0; Group < Frame.Groups.Num(); ++Group)
	{
		bContinuousEdges |= Frame.Groups[Group].EdgeContacts != 0 &&
			(Frame.Groups[Group].ContinuousContacts != 0);
	}
	bEdgeManifold=bStableContacts && bClothEdges && bContinuousEdges;
	Common.NumQueryEdges = ConstraintCount;
	Common.StableContacts = bStableContacts;
	bCandidateCache = !bStableContacts && bTriangles && NumIterations > 1 && CVarCandidateCache.GetValueOnRenderThread() != 0;
	if (bCandidateCache)
	{
		Common.CandidateCapacity = FMath::Clamp(CVarCandidateCapacity.GetValueOnRenderThread(), 1, 256);
		Common.CandidateMargin = FMath::Clamp(CVarCandidateMargin.GetValueOnRenderThread(), 0.001f, 10.0f);
		Common.CandidateBounds = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), Data->Faces.Num() * 2), TEXT("Chiffon.CandidateBounds")));
		Common.CandidateFaces = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), ParticleCount * Common.CandidateCapacity), TEXT("Chiffon.CandidateFaces")));
		Common.CandidateQueries = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), ParticleCount), TEXT("Chiffon.CandidateQueries")));
		// No clear is needed: iteration zero builds every active receiver before it can reuse a list.
	}
	const int32 CompactMode = CVarCompactCollision.GetValueOnRenderThread();
	if (bTriangles && CompactMode != 0)
	{
		// The lists are rebuilt only when the collision rules change, so measuring them each frame is cheap.
		UpdateChiffonCollisionWork(*Data, Frame, State.CollisionWork);
		const FChiffonCollisionWork& Work = State.CollisionWork;
		const double Active = double(Work.HashFaces.Y) + Work.Particles.Y;
		const double Total = FMath::Max(1.0, double(Data->Faces.Num()) + ParticleCount);
		bCompactCollision = CompactMode > 0 || Active <= Total * FMath::Clamp(CVarCompactCollisionRatio.GetValueOnRenderThread(), 0.f, 1.f);
	}
	FRDGBufferSRVRef CollisionWorkSRV = nullptr;
	if (bCompactCollision)
	{
		if (!State.CollisionWork.Buffer)
		{
			const auto& Indices = State.CollisionWork.Indices;
			const uint32 Empty = 0;
			State.CollisionWork.Buffer = GraphBuilder.ConvertToExternalBuffer(CreateStructuredBuffer(GraphBuilder,
				TEXT("Chiffon.CollisionWork"), sizeof(uint32), FMath::Max(1, Indices.Num()),
				Indices.IsEmpty() ? &Empty : Indices.GetData(), FMath::Max(1, Indices.Num()) * sizeof(uint32)));
		}
		CollisionWorkSRV = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.CollisionWork.Buffer));
	}
	// Bound also on the baseline path; only the compact collision shader permutations read it.
	Common.CollisionWork = CollisionWorkSRV ? CollisionWorkSRV : GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Mapping));
	bGroupBounds = bStableContacts && Frame.Groups.Num() > 1 && !(bClothEdges && !bEdgeManifold);
	Common.UseGroupBounds = bGroupBounds;
}

// The triangle hash, the skinned surfaces and the contact buffers.
void FChiffonSolverRecorder::BindCollision(FRDGBufferRef BoneRows, bool bReset)
{
	Common.BodySkinned = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,FMath::Max(1u,BodyVertexCount)), TEXT("Chiffon.BodySkinned")));
	if (BodyVertexCount)
	{
		Common.BodyRest = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyRest));
		Common.BodyRanges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyRanges));
		Common.BodyWeights = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyWeights));
		// Prefer the cloth's render bone matrices when skinning an external body.
		Common.BoneRows = BoneRows ? GraphBuilder.CreateSRV(BoneRows) : UploadFrame(Frame.BoneRows, TEXT("Chiffon.BoneRows"));
	}
	const bool bFreshSkin = bReset || bTeleport || !State.FrameSkin.IsValid() || State.FrameSkin->Desc.NumElements != SurfaceVertexCount;
	if (bFreshSkin)
	{
		State.FrameSkin = GraphBuilder.ConvertToExternalBuffer(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), FMath::Max(1u, SurfaceVertexCount)), TEXT("Chiffon.FrameSkin")));
	}
	Common.FrameSkin = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.FrameSkin));
	bInitFrameSkin = bFreshSkin;
	if (!bRunSolver) return;
	FRDGBufferRef GroupBoundsBuffer = GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), FMath::Max(1, Frame.Groups.Num()) * 6), TEXT("Chiffon.GroupBounds"));
	Common.GroupBoundsOut = GraphBuilder.CreateUAV(GroupBoundsBuffer);
	Common.GroupBoundsIn = GraphBuilder.CreateSRV(GroupBoundsBuffer);
	if (!bGroupBounds) ChiffonQueue::Clear(GraphBuilder, Common.GroupBoundsOut, 0u, PassFlags);
	Common.RestPositions = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->RestPositions));
	Common.GroupCount = Frame.Groups.Num();
	Common.MaxThickness = FMath::Max(0.001f, Frame.MaxThickness());
	const uint32 Count = Data->Faces.Num();
	// Edge queries decode a 2x2x2 node layout; the finer grid is only for vertex-face contacts.
	Common.HashSlotShift = bStableContacts && !bClothEdges ? 5u : 3u;
	uint32 NodeFaces = Count;
	if (Common.HashSlotShift != 3)
	{
		// Only faces that some group collides with are hashed (the hash pass's Needed test).
		if (State.FaceGroupCountsData != Data.Get())
		{
			State.FaceGroupCounts.Reset();
			for (const auto& Face : Data->Faces)
			{
				if (State.FaceGroupCounts.Num() <= int32(Face.W)) State.FaceGroupCounts.SetNumZeroed(Face.W + 1);
				++State.FaceGroupCounts[Face.W];
			}
			State.FaceGroupCountsData = Data.Get();
		}
		const uint32 Groups = Common.GroupCount, Row = Groups + 2;
		NodeFaces = 0;
		for (int32 W = 0; W < State.FaceGroupCounts.Num(); ++W)
		{
			bool bNeeded = false;
			for (uint32 G = 0; G < Groups; ++G) bNeeded |= Frame.CollisionRules.IsValidIndex(G * Row + W) && Frame.CollisionRules[G * Row + W] != 0;
			if (bNeeded) NodeFaces += State.FaceGroupCounts[W];
		}
		if (bCompactCollision) NodeFaces = FMath::Max(NodeFaces, uint32(State.CollisionWork.HashFaces.Y));
		NodeFaces = FMath::Min(FMath::Max(1u, NodeFaces), Count);
	}
	Common.HashSlotCapacity = NodeFaces;
	Common.HashMask = FMath::RoundUpToPowerOfTwo(NodeFaces * (bStableContacts ? 8 : 2) << (Common.HashSlotShift - 3)) - 1;
	Common.CollisionRules = GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder, TEXT("Chiffon.CollisionRules"), sizeof(uint32), Frame.CollisionRules.Num(), Frame.CollisionRules.GetData(), Frame.CollisionRules.Num() * sizeof(uint32)));
	Common.Faces = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Faces));
	Common.FaceEdges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->FaceEdges));
	Common.EdgeQueryFlags = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->EdgeQueryFlags));
	FRDGBufferRef Heads = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, Common.HashMask + 3), TEXT("Chiffon.HashHeads"));
	Common.Heads = GraphBuilder.CreateUAV(Heads);
	Common.Links = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, NodeFaces << Common.HashSlotShift), TEXT("Chiffon.HashLinks")));
	Common.HashCells = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, NodeFaces << Common.HashSlotShift), TEXT("Chiffon.HashCells")));
	if (bStableContacts)
	{
		if (bEdgeManifold)
		{
			Common.EdgeLeafCount=State.Static->EdgeLeafCount; Common.EdgeLeafBase=State.Static->EdgeLeafBase;
			Common.EdgeLeaves=GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->EdgeLeaves));
			Common.EdgeBoundsLow=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,Common.EdgeLeafBase*2),TEXT("Chiffon.EdgeBoundsLow")));
			Common.EdgeBoundsHigh=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,Common.EdgeLeafBase*2),TEXT("Chiffon.EdgeBoundsHigh")));
			Common.EdgeCandidateCapacity=FMath::Clamp(CVarEdgeCandidateCapacity.GetValueOnRenderThread(),0,64);
			// Few edges overflow; they share one pool instead of every edge reserving the long list.
			const int32 PoolRequest=CVarEdgeCandidatePool.GetValueOnRenderThread();
			const bool bPool=Common.EdgeCandidateCapacity>0 && (PoolRequest<0 ? Frame.bLargeEdgeCandidateLists : PoolRequest!=0);
			Common.EdgePoolEdges=bPool ? FMath::Clamp(ConstraintCount/16,64u,4096u) : 0;
			Common.EdgeCandidatePool=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(8,FMath::Max(1u,Common.EdgePoolEdges*(MaxEdgeCandidates-Common.EdgeCandidateCapacity))),TEXT("Chiffon.EdgeCandidatePool")));
			Common.EdgePoolIndex=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,FMath::Max(1u,Common.NumQueryEdges)),TEXT("Chiffon.EdgePoolIndex")));
			Common.EdgePoolCounter=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,1),TEXT("Chiffon.EdgePoolCounter")));
			Common.EdgeCandidates=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(8,FMath::Max(1u,Common.NumQueryEdges*Common.EdgeCandidateCapacity)),TEXT("Chiffon.EdgeCandidates")));
			Common.EdgeCandidateCounts=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,FMath::Max(1u,Common.NumQueryEdges)),TEXT("Chiffon.EdgeCandidateCounts")));
			const uint32 EdgeSlots=FMath::Max(1u,Common.NumQueryEdges * 4);
			Common.EdgeContactParticles=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,EdgeSlots),TEXT("Chiffon.EdgeContactParticles")));
			Common.EdgeContactWeights=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,EdgeSlots),TEXT("Chiffon.EdgeContactWeights")));
			Common.EdgeContactPlanes=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,EdgeSlots),TEXT("Chiffon.EdgeContactPlanes")));
			Common.EdgeContactLambdas=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,EdgeSlots),TEXT("Chiffon.EdgeContactLambdas")));
		}
		const uint32 Slots = ParticleCount * 12;
		Common.ContactTimes = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, ParticleCount), TEXT("Chiffon.ContactTimes")));
		Common.ContactFaces = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, Slots), TEXT("Chiffon.ContactFaces")));
		Common.ContactNormals = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Slots), TEXT("Chiffon.ContactNormals")));
		Common.ContactBarycentrics = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Slots), TEXT("Chiffon.ContactBarycentrics")));
		Common.ContactLambdas = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, Slots), TEXT("Chiffon.ContactLambdas")));
		Common.ContactDegrees = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, ParticleCount), TEXT("Chiffon.ContactDegrees")));
		Common.ContactDeltas = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, ParticleCount), TEXT("Chiffon.ContactDeltas")));
	}

	Common.FacePositions = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Count * 3), TEXT("Chiffon.FacePositions")));
	Common.FacePrevious = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Count * 3), TEXT("Chiffon.FacePrevious")));
}

// Cloth contacts of a substep: hash the surfaces, then find each particle's (and edge's) contacts.
void FChiffonSolverRecorder::BuildClothContacts()
{
	if (bGroupBounds)
	{
		ChiffonQueue::Clear(GraphBuilder, Common.GroupBoundsOut, 0u, PassFlags);
		Pass(ChiffonPass::GroupBounds, ParticleCount);
	}
	ChiffonQueue::Clear(GraphBuilder, Common.Heads, MAX_uint32, PassFlags);
	Pass(ChiffonPass::Hash, Data->Faces.Num());
	ChiffonQueue::Clear(GraphBuilder, Common.ContactTimes, 0x3f800000u, PassFlags);
	ChiffonQueue::Clear(GraphBuilder, Common.ContactDegrees, 0u, PassFlags);
	Pass(ChiffonPass::ContactBuild, ParticleCount);
	if (bEdgeManifold)
	{
		if (Common.EdgeCandidateCapacity>0)
		{
			Pass(ChiffonPass::EdgeBounds, Common.EdgeLeafBase);
			for (uint32 Level = Common.EdgeLeafBase / 2; Level > 0; Level /= 2)
				Pass(ChiffonPass::EdgeBoundsRefit, Level, Level);
			ChiffonQueue::Clear(GraphBuilder,Common.EdgePoolCounter,0u, PassFlags);
			Pass(ChiffonPass::EdgeCandidates, Common.NumQueryEdges);
			Pass(ChiffonPass::EdgeNarrowPhase, Common.NumQueryEdges * ThreadGroupSize);
		}
		Pass(ChiffonPass::EdgeContactBuild, Common.NumQueryEdges); // Complete serial path for overflowing candidate lists.
	}
	Pass(ChiffonPass::ContactClamp, ParticleCount);
}

void FChiffonSolverRecorder::SolveClothContacts()
{
	ChiffonQueue::Clear(GraphBuilder, Common.ContactDeltas, 0u, PassFlags);
	Pass(ChiffonPass::ContactSolve, ParticleCount * 12);
	if (bEdgeManifold) Pass(ChiffonPass::EdgeContactSolve, Common.NumQueryEdges * 4);
	Pass(ChiffonPass::ContactApply, ParticleCount);
}

// Contacts inside the iteration loop: the next constraint solve spreads each push to the
// neighbors instead of leaving single vertices pulled away from their edges.
void FChiffonSolverRecorder::RunMeshContacts(int32 Iteration)
{
	for (int32 ContactSweep = 0; bTriangles && ContactSweep < MeshSweeps; ++ContactSweep)
	{
		if (bStableContacts)
		{
			if (Iteration == 0 && ContactSweep == 0) BuildClothContacts();
			SolveClothContacts();
		}
		if ((!bStableContacts || bSkinnedContacts) && !bFuseContacts) Pass(ChiffonPass::TriangleContact, ParticleCount);
		// Edges against edges once per substep, by distance colors: each dispatch moves both ends of its edges.
		if (bClothEdges && !bEdgeManifold && Iteration + 1 == NumIterations)
		{
			Pass(ChiffonPass::RefreshFaces, Data->Faces.Num());
			Pass(ChiffonPass::EdgeJacobi, ConstraintCount); Pass(ChiffonPass::Gather, ParticleCount); Pass(ChiffonPass::PinAndCapsule, ParticleCount);
		}
	}
}
