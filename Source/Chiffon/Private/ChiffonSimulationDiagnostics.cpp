#include "ChiffonSimulationDiagnostics.h"

#if !UE_BUILD_SHIPPING
#include "ChiffonSimulationPasses.h"
#include "Algo/MaxElement.h"
#include "Async/Async.h"
#include "DrawDebugHelpers.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"

namespace
{
TAutoConsoleVariable<int32> CVarProfileEdges(TEXT("chiffon.ProfileEdges"), 0, TEXT("Increment to measure edge candidate/build/solve GPU passes for one frame without blocking."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarDumpSolver(TEXT("chiffon.DumpSolver"), 0, TEXT("Write ValidateSolver snapshots under Chiffon/Intermediate/SiennaDiagnostic when enabled."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarDebug(TEXT("chiffon.Debug"), 0, TEXT("Bit mask: 1 particles, 2 constraints, 4 capsules, 8 hash cells, 16 preset mask, 32 final mask"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarLogTiming(TEXT("chiffon.LogTiming"), 0, TEXT("Debug: 1 logs the adaptive-step timing (delta, ticks, interpolation) of every simulated mesh each frame; 2 also logs the rendered positions of a free, a half-pinned and a pinned vertex"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarValidateSolver(TEXT("chiffon.ValidateSolver"), 0, TEXT("Increment to validate GPU output, pins and welded seams once"), ECVF_RenderThreadSafe);
}

bool NeedsChiffonEdgeProfile(const FChiffonSimulationState& State)
{
	const int32 Request = CVarProfileEdges.GetValueOnRenderThread();
	return Request > 0 && Request != State.EdgeProfileRequest;
}

bool NeedsChiffonRenderDiagnostics(const FChiffonSimulationState& State)
{
	return CVarDebug.GetValueOnRenderThread() != 0 || CVarLogTiming.GetValueOnRenderThread() >= 2 ||
		CVarValidateSolver.GetValueOnRenderThread() > State.Request;
}

namespace ChiffonDiagnostics
{
bool WantsReadback(const FChiffonSimulationState& State)
{
	const int32 Request = CVarValidateSolver.GetValueOnRenderThread();
	return Request > 0 && Request != State.Request;
}

void ConsumeReadback(FChiffonSimulationState& State, const FModes& Modes)
{
	if (State.RenderReadback && State.RenderReadback->IsReady() && State.PositionReadback->IsReady() && State.TargetReadback->IsReady() && State.SkinReadback->IsReady() && State.ContactReadback->IsReady() && State.TangentReadback->IsReady())
	{
		const auto& ReadData = *State.ReadbackData;
		const auto* X = static_cast<const FVector4f*>(State.PositionReadback->Lock(ReadData.Particles.Num() * sizeof(FVector4f)));
		const auto* T = static_cast<const FVector4f*>(State.TargetReadback->Lock(ReadData.Particles.Num() * sizeof(FVector4f)));
		const auto* Skin = static_cast<const FVector4f*>(State.SkinReadback->Lock(ReadData.RenderToParticle.Num()*sizeof(FVector4f)));
		const auto* R = static_cast<const float*>(State.RenderReadback->Lock(ReadData.RenderToParticle.Num() * 3 * sizeof(float)));
		float WorstPenetration = 0;
		uint32 InsideCapsule = 0, InsideSolid = 0;
		float WorstSolid = 0;
		const auto& Sample = State.ValidationFrame;
		uint32 Invalid = 0; float MaxOffset = 0, MaxPinError = 0, MaxSeamError = 0, MaxParticleOffset = 0;
		for (int32 P = 0; P < ReadData.Particles.Num(); ++P)
		{
			Invalid += FVector3f(X[P]).ContainsNaN() || FVector3f(T[P]).ContainsNaN();
			MaxParticleOffset = FMath::Max(MaxParticleOffset, FVector3f(X[P] - T[P]).Size());
		}
		for (int32 V = 0; V < ReadData.RenderToParticle.Num(); ++V)
		{
			const FVector3f Position(R[V * 3], R[V * 3 + 1], R[V * 3 + 2]); Invalid += Position.ContainsNaN();
			const int32 P = ReadData.RenderToParticle[V]; if (P == INDEX_NONE) continue;
			const uint32 Representative = ReadData.Particles[P].X;
			const uint32 NormalRepresentative = !ReadData.BindingParticles.IsEmpty() && !ReadData.NormalMapping.IsEmpty()
				? ReadData.Members[ReadData.MemberRanges[ReadData.NormalMapping[V]].X] : Representative;
			const FVector3f Rep(R[NormalRepresentative * 3], R[NormalRepresentative * 3 + 1], R[NormalRepresentative * 3 + 2]);
			MaxSeamError = FMath::Max(MaxSeamError, (Position - Rep).Size());
			const float Offset = (Position - FVector3f(Skin[V])).Size(); MaxOffset = FMath::Max(MaxOffset,Offset);
			const uint32 Group = ReadData.Particles[P].Y;
			const float RenderMask=ReadData.BindingWeights.IsEmpty()?FMath::AsFloat(ReadData.Particles[P].Z):ReadData.BindingWeights[V].W;
			const float Radius = RenderMask * Sample.SolverGroups[Group * 2 + 1].Z;
			if (Radius > 0 && Sample.ParticleSkinStrength(Group, RenderMask, ReadData.RestPositions[P])<1)
			{
				const auto& Motion = Sample.MotionGroups[Group];
				float Depth = 0, SolidDepth = 0;
				for (int32 C=int32(Motion.Z); C<int32(Motion.Z+Motion.W); ++C)
				{
					const FVector3f A(Sample.Capsules[2*C]), B(Sample.Capsules[2*C+1]);
					const FVector3f Axis = B-A;
					const float H = FMath::Clamp(FVector3f::DotProduct(Position-A,Axis)/FMath::Max(Axis.SizeSquared(),1.e-8f),0.f,1.f);
					const float FullDepth=Sample.Capsules[2*C].W-(Position-A-H*Axis).Size();
					const float Margin=FMath::Min(Sample.Thickness[Group],ReadData.PinDistances.IsEmpty()?1.e20f:ReadData.PinDistances[P]*0.25f);
					Depth=FMath::Max(Depth,FullDepth-Sample.Thickness[Group]+Margin);
					SolidDepth=FMath::Max(SolidDepth,FullDepth-Sample.Thickness[Group]);
				}
				InsideCapsule += Depth > 0.01f;
				WorstPenetration = FMath::Max(WorstPenetration,Depth);
				InsideSolid += SolidDepth>0.001f;
				WorstSolid=FMath::Max(WorstSolid,SolidDepth);
			}
			MaxPinError = FMath::Max(MaxPinError, FMath::Max(0.0f, Offset - Radius));
		}
		const auto* Totals=static_cast<const uint32*>(State.ContactReadback->Lock(52));
		if (Modes.ContactSolver!=0 && Sample.EdgeContacts.ContainsByPredicate([](uint32 Mode) { return Mode != 0; })) UE_LOG(LogChiffonSolver,Display,TEXT("Edge manifold request=%d constraints=%u swept=%u conservative=%u overflowEdges=%u"),State.Request,Totals[10],Totals[11],Totals[9],Totals[12]);
		const auto* Tangents=static_cast<const int16*>(State.TangentReadback->Lock(ReadData.RenderToParticle.Num()*16));
		float NormalError=0, OrthogonalError=0;
		for(int32 V=0; V<ReadData.RenderToParticle.Num(); ++V)
		{
			if (ReadData.RenderToParticle[V]==INDEX_NONE) continue;
			const int16* Packed=Tangents+V*8;
			const FVector3f Tangent=FVector3f(Packed[0],Packed[1],Packed[2])/32767.f;
			const FVector3f Normal=FVector3f(Packed[4],Packed[5],Packed[6])/32767.f;
			NormalError=FMath::Max(NormalError,FMath::Abs(1.f-Normal.Size()));
			OrthogonalError=FMath::Max(OrthogonalError,FMath::Abs(FVector3f::DotProduct(Normal,Tangent)));
		}
		if (CVarDebug.GetValueOnRenderThread()==0)
			UE_LOG(LogChiffonSolver,Display,TEXT("Surface sample %s request=%d body=%u group=%u self=%u external=%u normalError=%.5f tangentDot=%.5f"),*ReadData.Name,State.Request,Totals[0],Totals[1],Totals[2],Totals[3],NormalError,OrthogonalError);
		if (Modes.ContactSolver!=0 && Totals[5]>0)
		{
			UE_LOG(LogChiffonSolver, Display, TEXT("Contact manifold %s solved=%u queries=%u reduced=%u bucketNodes=%u constraints=%u"), *ReadData.Name, Totals[4], Totals[5], Totals[6], Totals[7], Totals[8]);
		}
		else if (Totals[4] + Totals[5] + Totals[6] > 0)
		{
			UE_LOG(LogChiffonSolver, Display, TEXT("Candidate cache %s reused=%u rebuilt=%u motionOrOverflowFallback=%u bucketNodes=%u surfaceMotion=%u queryMoved=%u overflow=%u"), *ReadData.Name, Totals[4], Totals[5], Totals[6], Totals[7], Totals[8], Totals[9], Totals[10]);
		}
		State.ContactReadback->Unlock(); State.TangentReadback->Unlock();
		State.ContactReadback.Reset(); State.TangentReadback.Reset();
		const int32 Debug = CVarDebug.GetValueOnRenderThread();
		if (Debug)
		{
			TArray<FVector> Points, Ends, Centers, Extents;
			TArray<FColor> Colors;
			const FTransform& Transform = Sample.Transform;
			if (Debug & (1 | 16 | 32))
			{
				for (int32 P = 0; P < ReadData.Particles.Num(); P += FMath::Max(1, ReadData.Particles.Num()/1200))
				{
					Points.Add(Transform.TransformPosition(FVector(FVector3f(X[P]))));
					const float Mask = FMath::AsFloat((Debug & 32) ? ReadData.Particles[P].Z : ReadData.Particles[P].W);
					Colors.Add(Debug & 48 ? FColor(uint8(Mask*255), 40, uint8((1-Mask)*255)) : FColor::Green);
				}
			}
			if (Debug & 2)
			{
				for (int32 I=0; I<ReadData.Constraints.Num(); I+=FMath::Max(1,ReadData.Constraints.Num()/600))
				{
					const auto& Indices=ReadData.Constraints[I].Indices;
					Ends.Add(Transform.TransformPosition(FVector(FVector3f(X[Indices.X]))));
					Ends.Add(Transform.TransformPosition(FVector(FVector3f(X[Indices.Y]))));
				}
			}
			if ((Debug & 8) && Sample.bTriangleCollision && !Sample.Thickness.IsEmpty())
			{
				const float Pad = *Algo::MaxElement(Sample.Thickness);
				for (int32 I=0; I<ReadData.Faces.Num(); I+=FMath::Max(1,ReadData.Faces.Num()/120))
				{
					const auto& F=ReadData.Faces[I];
					if (F.X >= uint32(ReadData.RenderToParticle.Num())) continue;
					FBox Box(ForceInit);
					for (uint32 V : {F.X,F.Y,F.Z}) Box+=FVector(R[V*3],R[V*3+1],R[V*3+2]);
					Box=Box.ExpandBy(Pad);
					const double Size=FMath::Pow(2.0,FMath::Clamp(FMath::CeilToInt(FMath::Log2(FMath::Max(1.0, Box.GetSize().GetMax()))),0,15));
					const FVector Low=Box.Min/Size, High=Box.Max/Size;
					for (int32 A=FMath::FloorToInt(Low.X); A<=FMath::FloorToInt(High.X); ++A)
						for (int32 B=FMath::FloorToInt(Low.Y); B<=FMath::FloorToInt(High.Y); ++B)
							for (int32 C=FMath::FloorToInt(Low.Z); C<=FMath::FloorToInt(High.Z); ++C)
							{
								Centers.Add(Transform.TransformPosition((FVector(A,B,C)+FVector(0.5))*Size));
								Extents.Add(Transform.GetScale3D().GetAbs()*(Size*0.5));
							}
				}
			}
			AsyncTask(ENamedThreads::GameThread, [World=Sample.World, Transform, Debug, Capsules=Sample.Capsules, Points=MoveTemp(Points), Colors=MoveTemp(Colors), Ends=MoveTemp(Ends), Centers=MoveTemp(Centers), Extents=MoveTemp(Extents)]()
			{
				if (!World.IsValid()) return;
				for(int32 I=0; I<Points.Num(); ++I) DrawDebugPoint(World.Get(),Points[I],3,Colors[I],false,0.12f);
				for(int32 I=0; I<Ends.Num(); I+=2) DrawDebugLine(World.Get(),Ends[I],Ends[I+1],FColor::Yellow,false,0.12f);
				for(int32 I=0; I<Centers.Num(); ++I) DrawDebugBox(World.Get(),Centers[I],Extents[I],Transform.GetRotation(),FColor::Cyan,false,0.12f);
				if (Debug & 4) for(int32 I=0; I<Capsules.Num(); I+=2)
				{
					const FVector A=Transform.TransformPosition(FVector(FVector3f(Capsules[I]))), B=Transform.TransformPosition(FVector(FVector3f(Capsules[I+1])));
					const FVector Axis=B-A;
					const float Radius=Capsules[I].W*Transform.GetScale3D().GetAbsMin();
					DrawDebugCapsule(World.Get(),(A+B)*0.5,Axis.Size()*0.5+Radius,Radius,Axis.IsNearlyZero()? FQuat::Identity : FQuat::FindBetweenNormals(FVector::UpVector,Axis.GetSafeNormal()),FColor::Orange,false,0.12f);
				}
			});
		}
		{
			// Edge strain (length / rest - 1) of distance constraints of at least 0.3 cm (tiny edges dominate a plain maximum),
			// and the strain of the straight particle-anchor distance against the tether's rest surface distance (>= 2 cm).
			TArray<float> Strains, SkinStrains, TetherStrains;
			for (const FChiffonGPUConstraint& C : ReadData.Constraints)
			{
				if (C.Rest.Y > 0 || C.Rest.X < 0.3f) continue;
				Strains.Add(FVector3f(X[C.Indices.X] - X[C.Indices.Y]).Size() / C.Rest.X - 1.0f);
				// The same edge on the skinned targets: stretch that comes from skinning, not from the solver.
				SkinStrains.Add(FVector3f(T[C.Indices.X] - T[C.Indices.Y]).Size() / C.Rest.X - 1.0f);
			}
			for (int32 P = 0; P < ReadData.Tethers.Num(); ++P)
			{
				const FIntPoint& Tether = ReadData.Tethers[P];
				const float Rest = FMath::AsFloat(uint32(Tether.Y));
				if (Tether.X < 0 || Rest < 2.0f) continue;
				TetherStrains.Add(FVector3f(X[P] - X[Tether.X]).Size() / Rest - 1.0f);
			}
			{
				// The most stretched edges, with the masks and skin offsets of their ends, to tell what holds them apart.
				TArray<TPair<float, int32>> Worst;
				for (int32 I = 0; I < ReadData.Constraints.Num(); ++I)
				{
					const FChiffonGPUConstraint& C = ReadData.Constraints[I];
					if (C.Rest.Y > 0 || C.Rest.X < 0.3f) continue;
					Worst.Emplace(FVector3f(X[C.Indices.X] - X[C.Indices.Y]).Size() / C.Rest.X - 1.0f, I);
				}
				Worst.Sort([](const TPair<float, int32>& A, const TPair<float, int32>& B) { return A.Key > B.Key; });
				for (int32 K = 0; K < FMath::Min(5, Worst.Num()); ++K)
				{
					const FChiffonGPUConstraint& C = ReadData.Constraints[Worst[K].Value];
					const uint32 A = C.Indices.X, B = C.Indices.Y;
					UE_LOG(LogChiffonSolver, Display, TEXT("Worst edge %s #%d strain=%.3f rest=%.3f maskA=%.3f maskB=%.3f offsetA=%.2f offsetB=%.2f"),
						*ReadData.Name, K, Worst[K].Key, C.Rest.X, FMath::AsFloat(ReadData.Particles[A].Z), FMath::AsFloat(ReadData.Particles[B].Z),
						FVector3f(X[A] - T[A]).Size(), FVector3f(X[B] - T[B]).Size());
				}
			}
			auto Percentile = [](TArray<float>& Values, float Fraction) { return Values.IsEmpty() ? 0.0f : Values[FMath::Min(Values.Num() - 1, int32(Fraction * Values.Num()))]; };
			Strains.Sort();
			SkinStrains.Sort();
			TetherStrains.Sort();
			UE_LOG(LogChiffonSolver, Display, TEXT("Skin stretch sample %s request=%d strain p50=%.4f p99=%.4f max=%.4f"),
				*ReadData.Name, State.Request, Percentile(SkinStrains, 0.5f), Percentile(SkinStrains, 0.99f), Percentile(SkinStrains, 1.0f));
			UE_LOG(LogChiffonSolver, Display, TEXT("Stretch sample %s request=%d collision=%d iterations=%d solver=%d tethersCVar=%d edges=%d strain p50=%.4f p99=%.4f max=%.4f | tethers=%d strain p50=%.4f p99=%.4f max=%.4f"),
				*ReadData.Name, State.Request, Modes.Collision, Modes.Iterations, Modes.SolverMode,
				Modes.Tethers, Strains.Num(), Percentile(Strains, 0.5f), Percentile(Strains, 0.99f), Percentile(Strains, 1.0f),
				TetherStrains.Num(), Percentile(TetherStrains, 0.5f), Percentile(TetherStrains, 0.99f), Percentile(TetherStrains, 1.0f));
		}
		{
			// Cloth edges that pass through a cloth triangle they share no particle with. 0 = the cloth does not cut through itself.
			TArray<FIntVector> ClothTriangles;
			for (const auto& Face : ReadData.Faces)
			{
				if (Face.W < 1 || int32(Face.W) > Sample.Thickness.Num() || !ReadData.RenderToParticle.IsValidIndex(Face.X)) continue;
				ClothTriangles.Emplace(ReadData.RenderToParticle[Face.X], ReadData.RenderToParticle[Face.Y], ReadData.RenderToParticle[Face.Z]);
			}
			TArray<int32> Edges;
			for (int32 I = 0; I < ReadData.Constraints.Num(); ++I) if (ReadData.Constraints[I].Rest.Y <= 0) Edges.Add(I);
			const int32 Step = FMath::Max(1, Edges.Num() / 2000);
			// Counted for the simulated cloth and for the skinned (modeled) shape: crossings the model already has are not the solver's.
			int32 Tested = 0, Crossings = 0, SkinCrossings = 0, RestCrossings=0;
			TSet<uint64> Pairs[3];
			TArray<FVector4f> Rest; for (const auto& P:ReadData.RestPositions) Rest.Emplace(P,1);
			for (int32 E = 0; E < Edges.Num() && !ClothTriangles.IsEmpty(); E += Step, ++Tested)
			{
				const FChiffonGPUConstraint& C = ReadData.Constraints[Edges[E]];
				const int32 A = C.Indices.X, B = C.Indices.Y;
				for (int32 Pose = 0; Pose < 3; ++Pose)
				{
					const FVector4f* Points = Pose == 0 ? X : Pose == 1 ? T : Rest.GetData();
					const FVector3f P0(Points[A]), P1(Points[B]), D = P1 - P0;
					const FVector3f Lo = P0.ComponentMin(P1), Hi = P0.ComponentMax(P1);
					for (int32 TI=0; TI<ClothTriangles.Num(); ++TI)
					{
						const auto& Tri=ClothTriangles[TI];
						if (Tri.X == A || Tri.Y == A || Tri.Z == A || Tri.X == B || Tri.Y == B || Tri.Z == B) continue;
						const FVector3f T0(Points[Tri.X]), T1(Points[Tri.Y]), T2(Points[Tri.Z]);
						const FVector3f TLo = T0.ComponentMin(T1).ComponentMin(T2), THi = T0.ComponentMax(T1).ComponentMax(T2);
						if (TLo.X > Hi.X || TLo.Y > Hi.Y || TLo.Z > Hi.Z || THi.X < Lo.X || THi.Y < Lo.Y || THi.Z < Lo.Z) continue;
						const FVector3f E1 = T1 - T0, E2 = T2 - T0, H = FVector3f::CrossProduct(D, E2);
						const float Det = FVector3f::DotProduct(E1, H);
						if (FMath::Abs(Det) < 1.e-12f) continue;
						const FVector3f S = P0 - T0, Q = FVector3f::CrossProduct(S, E1);
						const float U = FVector3f::DotProduct(S, H) / Det, V = FVector3f::DotProduct(D, Q) / Det, Along = FVector3f::DotProduct(E2, Q) / Det;
						if (U < 0 || V < 0 || U + V > 1 || Along <= 0 || Along >= 1) continue;
						++(Pose == 0 ? Crossings : Pose == 1 ? SkinCrossings : RestCrossings);
						Pairs[Pose].Add((uint64(Edges[E])<<32)|uint32(TI));
					}
				}
			}
			int32 NewCrossings=0, AdjacentNew=0, ExistingSkin=0, ExistingRest=0;
			for (uint64 Key:Pairs[0])
			{
				if (Pairs[1].Contains(Key)) { ++ExistingSkin; continue; }
				if (Pairs[2].Contains(Key)) { ++ExistingRest; continue; }
				++NewCrossings;
				const auto& C=ReadData.Constraints[int32(Key>>32)]; const auto& Tri=ClothTriangles[int32(uint32(Key))];
				bool Neighbor=false;
				for (uint32 P:{C.Indices.X,C.Indices.Y})
				{
					const auto& NeighborRange=ReadData.AdjacencyRanges[P];
					for (uint32 J=0; J<NeighborRange.Y; ++J)
					{
						const auto& E=ReadData.Constraints[ReadData.Adjacency[NeighborRange.X+J]/4]; if (E.Rest.Y!=0) continue;
						const int32 Other=E.Indices.X==P?E.Indices.Y:E.Indices.X;
						Neighbor|=Other==Tri.X || Other==Tri.Y || Other==Tri.Z;
					}
				}
				AdjacentNew+=Neighbor;
			}
			UE_LOG(LogChiffonSolver,Display,TEXT("Intersection classes request=%d new=%d adjacentNew=%d sharedSkin=%d sharedRest=%d restTotal=%d"),State.Request,NewCrossings,AdjacentNew,ExistingSkin,ExistingRest,RestCrossings);
			UE_LOG(LogChiffonSolver, Display, TEXT("Self intersection sample %s request=%d clothContacts=%d edges=%d triangles=%d crossings=%d skinCrossings=%d"),
				*ReadData.Name, State.Request, Modes.ClothContacts, Tested, ClothTriangles.Num(), Crossings, SkinCrossings);
		}
		const FString DumpPath=FPaths::Combine(FPaths::ProjectPluginsDir(),TEXT("Chiffon/Intermediate/SiennaDiagnostic"),FString::Printf(TEXT("solver_%d.csv"),State.Request));
		if (CVarDumpSolver.GetValueOnRenderThread()!=0 && State.Request>0)
		{
			FString CSV;
			for (int32 P=0; P<ReadData.Particles.Num(); ++P)
			{
				const auto& ReferencePosition=ReadData.RestPositions[P];
				CSV+=FString::Printf(TEXT("P,%d,%u,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g\n"),P,ReadData.Particles[P].Y,FMath::AsFloat(ReadData.Particles[P].Z),X[P].X,X[P].Y,X[P].Z,T[P].X,T[P].Y,T[P].Z,ReferencePosition.X,ReferencePosition.Y,ReferencePosition.Z);
			}
			for (int32 E=0; E<ReadData.Constraints.Num(); ++E)
			{
				const auto& C=ReadData.Constraints[E];
				if (C.Rest.Y==0) CSV+=FString::Printf(TEXT("E,%d,%u,%u,%.9g\n"),E,C.Indices.X,C.Indices.Y,C.Rest.X);
			}
			for (int32 I=0; I<ReadData.Faces.Num(); ++I)
			{
				const auto& F=ReadData.Faces[I];
				if (F.W>=1 && F.W<=uint32(Sample.MotionGroups.Num())) CSV+=FString::Printf(TEXT("F,%d,%d,%d,%d\n"),I,ReadData.RenderToParticle[F.X],ReadData.RenderToParticle[F.Y],ReadData.RenderToParticle[F.Z]);
			}
			for (int32 I=0; I<Sample.Capsules.Num(); I+=2)
			{
				const auto& A=Sample.Capsules[I]; const auto& B=Sample.Capsules[I+1];
				CSV+=FString::Printf(TEXT("C,%d,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g\n"),I/2,A.X,A.Y,A.Z,A.W,B.X,B.Y,B.Z);
			}
			UE_LOG(LogChiffonSolver,Display,TEXT("Solver snapshot request=%d saved=%d path=%s"),State.Request,FFileHelper::SaveStringToFile(CSV,*DumpPath),*DumpPath);
		}
		State.SkinReadback->Unlock(); State.PositionReadback->Unlock(); State.TargetReadback->Unlock(); State.RenderReadback->Unlock();
		UE_LOG(LogChiffonSolver, Display, TEXT("M3 GPU validation: %s request=%d particles=%d ticks=%llu invalid=%u maxOffsetCm=%.6f particleOffsetCm=%.6f pinViolationCm=%.6f seamErrorCm=%.9f"),
			*ReadData.Name, State.Request, ReadData.Particles.Num(), State.TickCount, Invalid, MaxOffset, MaxParticleOffset, MaxPinError, MaxSeamError);
		if (!Debug)
			UE_LOG(LogChiffonSolver, Display, TEXT("Contact sample %s request=%d capsules=%d marginInside=%u marginCm=%.4f solidInside=%u solidCm=%.4f"), *ReadData.Name, State.Request, Sample.Capsules.Num()/2, InsideCapsule, WorstPenetration, InsideSolid, WorstSolid);
		State.SkinReadback.Reset(); State.PositionReadback.Reset(); State.TargetReadback.Reset(); State.RenderReadback.Reset();
	}
}

void EnqueueReadback(FRDGBuilder& GraphBuilder, FChiffonSimulationState& State, const TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe>& Data,
	const FChiffonFrame& Frame, FRDGBufferRef Totals, FRDGBufferRef SkinPositions, FRDGBufferRef Position, FRDGBufferRef Targets,
	FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents)
{
	const int32 Request = CVarValidateSolver.GetValueOnRenderThread();
	const bool bDebugSample = CVarDebug.GetValueOnRenderThread() != 0 && (GFrameCounterRenderThread % 6 == 0);
	if ((WantsReadback(State) || bDebugSample) && !State.RenderReadback)
	{
		State.Request = Request; State.ReadbackData = Data; State.ValidationFrame = Frame;
		State.ContactReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.Contacts"));
		State.TangentReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.Tangents"));
		AddEnqueueCopyPass(GraphBuilder, State.ContactReadback.Get(), Totals, 52);
		AddEnqueueCopyPass(GraphBuilder, State.TangentReadback.Get(), OutputTangents, Data->RenderToParticle.Num() * 16);
		State.PositionReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.SolverReadback"));
		State.TargetReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.TargetReadback"));
		State.SkinReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.SkinReadback"));
		AddEnqueueCopyPass(GraphBuilder,State.SkinReadback.Get(),SkinPositions,Data->RenderToParticle.Num()*sizeof(FVector4f));
		State.RenderReadback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.OutputReadback"));
		AddEnqueueCopyPass(GraphBuilder, State.PositionReadback.Get(), Position, Data->Particles.Num() * sizeof(FVector4f));
		AddEnqueueCopyPass(GraphBuilder, State.TargetReadback.Get(), Targets, Data->Particles.Num() * sizeof(FVector4f));
		AddEnqueueCopyPass(GraphBuilder, State.RenderReadback.Get(), OutputPositions, Data->RenderToParticle.Num() * 3 * sizeof(float));
	}
}

void LogTiming(const FChiffonSimulationData& Data, const FChiffonStepPlan& Plan, bool bNewFrame, float DeltaSeconds, double Move, int32 MaxUpdates)
{
	if (CVarLogTiming.GetValueOnRenderThread() != 0)
	{
		UE_LOG(LogChiffonSolver, Display, TEXT("Timing %s frame=%llu new=%d dt=%.5f ticks=%u acc=%.5f alpha=%.3f move=%.3f time=%.4f step=%.6f limit=%d"),
			*Data.Name, uint64(GFrameCounterRenderThread), bNewFrame ? 1 : 0, DeltaSeconds, uint32(Plan.Count), Plan.Remainder, Plan.InterpolationAlpha(),
			Move, FPlatformTime::Seconds(), Plan.Step, MaxUpdates);
	}
}

void TrackVertices(FRDGBuilder& GraphBuilder, FChiffonSimulationState& State, const FChiffonSimulationData& Data, const FChiffonFrame& Frame, FRDGBufferRef OutputPositions)
{
	if (CVarLogTiming.GetValueOnRenderThread() >= 2)
	{
		const int32 VertexCount = Data.RenderToParticle.Num();
		if (State.TrackData != &Data)
		{
			// Track the freest particle, one near mask 0.5 and a pinned one (by their representative render vertex).
			State.TrackData = &Data; State.TrackVertices.Reset();
			int32 Free = INDEX_NONE, Middle = INDEX_NONE, Pinned = INDEX_NONE; float FreeMask = -1, MiddleError = 2, PinnedMask = 2;
			for (int32 P = 0; P < Data.Particles.Num(); ++P)
			{
				const float ParticleMask = FMath::Abs(FMath::AsFloat(Data.Particles[P].Z));
				if (ParticleMask > FreeMask) { FreeMask = ParticleMask; Free = P; }
				if (FMath::Abs(ParticleMask - 0.5f) < MiddleError) { MiddleError = FMath::Abs(ParticleMask - 0.5f); Middle = P; }
				if (ParticleMask < PinnedMask) { PinnedMask = ParticleMask; Pinned = P; }
			}
			for (int32 P : { Free, Middle, Pinned })
				if (P != INDEX_NONE) State.TrackVertices.Add(int32(Data.Particles[P].X));
		}
		for (int32 Slot = 0; Slot < FChiffonSimulationState::NumTrackSlots; ++Slot)
		{
			auto& Readback = State.TrackReadback[Slot];
			if (!Readback || !Readback->IsReady()) continue;
			const int32 Count = State.TrackVertexCount[Slot];
			const float* R = static_cast<const float*>(Readback->Lock(Count * 3 * sizeof(float)));
			FString Line = FString::Printf(TEXT("Track %s frame=%llu time=%.4f loc=%.3f,%.3f,%.3f"), *Data.Name, State.TrackFrame[Slot], State.TrackTime[Slot],
				State.TrackLocation[Slot].X, State.TrackLocation[Slot].Y, State.TrackLocation[Slot].Z);
			for (int32 V : State.TrackVertices)
				if (V >= 0 && V < Count) Line += FString::Printf(TEXT(" v%d=%.3f,%.3f,%.3f"), V, R[3 * V], R[3 * V + 1], R[3 * V + 2]);
			Readback->Unlock();
			Readback.Reset();
			UE_LOG(LogChiffonSolver, Display, TEXT("%s"), *Line);
		}
		for (int32 Slot = 0; Slot < FChiffonSimulationState::NumTrackSlots; ++Slot)
		{
			if (State.TrackReadback[Slot]) continue;
			State.TrackReadback[Slot] = MakeUnique<FRHIGPUBufferReadback>(TEXT("Chiffon.Track"));
			State.TrackFrame[Slot] = GFrameCounterRenderThread; State.TrackTime[Slot] = FPlatformTime::Seconds();
			State.TrackLocation[Slot] = Frame.Transform.GetLocation(); State.TrackVertexCount[Slot] = VertexCount;
			AddEnqueueCopyPass(GraphBuilder, State.TrackReadback[Slot].Get(), OutputPositions, VertexCount * 3 * sizeof(float));
			break;
		}
	}
}

void ConsumeEdgeProfile(FChiffonSimulationState& State)
{
	if (!State.EdgeProfileQueries.IsEmpty())
	{
		uint64 Last=0;
		if (RHIGetRenderQueryResult(State.EdgeProfileQueries.Last().GetQuery(),Last,false))
		{
			double Milliseconds[6]={}; bool Ready=true;
			for (int32 Q=0; Q<State.EdgeProfileTypes.Num(); ++Q)
			{
				uint64 Begin=0,End=0;
				const bool PairReady=RHIGetRenderQueryResult(State.EdgeProfileQueries[Q*2].GetQuery(),Begin,false) && RHIGetRenderQueryResult(State.EdgeProfileQueries[Q*2+1].GetQuery(),End,false);
				Ready &= PairReady;
				if (PairReady && End>=Begin) Milliseconds[State.EdgeProfileTypes[Q]-ChiffonPass::EdgeContactBuild]+=double(End-Begin)/1000.;
			}
			if (Ready)
			{
				UE_LOG(LogChiffonSolver,Display,TEXT("Edge GPU profile request=%d ticks=%u serialBuildMs=%.4f solveMs=%.4f candidatesMs=%.4f narrowMs=%.4f boundsMs=%.4f refitMs=%.4f"),State.EdgeProfileRequest,State.EdgeProfileTicks,Milliseconds[0],Milliseconds[1],Milliseconds[2],Milliseconds[3],Milliseconds[4],Milliseconds[5]);
				State.EdgeProfileQueries.Reset(); State.EdgeProfileTypes.Reset(); State.EdgeProfilePool.SafeRelease();
			}
		}
	}
}

bool BeginEdgeProfile(FChiffonSimulationState& State, uint32 Ticks, uint32 NumSubsteps, uint32 SolvesPerSubstep, uint32 EdgeLeafBase)
{
	const int32 Request = CVarProfileEdges.GetValueOnRenderThread();
	if (!GSupportsTimestampRenderQueries || Request <= 0 || Request == State.EdgeProfileRequest || !State.EdgeProfileQueries.IsEmpty()) return false;
	State.EdgeProfileRequest = Request;
	State.EdgeProfileTicks = Ticks;
	uint32 BuildPasses = 4;
	for (uint32 Level = EdgeLeafBase / 2; Level > 0; Level /= 2) ++BuildPasses;
	State.EdgeProfilePool = RHICreateRenderQueryPool(RQT_AbsoluteTime, NumSubsteps * (SolvesPerSubstep + BuildPasses) * 2);
	return true;
}
}
#endif
