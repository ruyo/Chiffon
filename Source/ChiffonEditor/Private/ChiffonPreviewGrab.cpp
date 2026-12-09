#include "ChiffonPreviewGrab.h"
#include "ChiffonSettingEditorPrivate.h"
#include "Intersection/IntrRay3Triangle3.h"
#include "Misc/ConfigCacheIni.h"

namespace
{
FVector3f DisplayedParticle(const FChiffonCookedData& Data, int32 Particle, const TArray<FVector3f>& Positions)
{
	if (Data.ParticleSkinVertices.IsValidIndex(Particle) && Data.ParticleSkinWeights.IsValidIndex(Particle))
	{
		const FIntVector& V = Data.ParticleSkinVertices[Particle];
		const FVector3f& W = Data.ParticleSkinWeights[Particle];
		return Positions[V.X] * W.X + Positions[V.Y] * W.Y + Positions[V.Z] * W.Z;
	}
	return Positions[Data.Particles[Particle].RenderVertex];
}

bool CanPullMask(float Mask, const UChiffonSetting& Swing, int32 SkinIterations)
{
	const float Strength = FMath::Clamp(Swing.SkinPositionStiffness, 0.f, 1.f);
	const float Excursion = Swing.bEnableTipVariation ? FMath::Clamp(Swing.TipVariationAmplitude, 0.f, 1.f) : 0.f;
	const float TipStrength = Strength * FMath::Max(0.f, FMath::Clamp(Swing.SkinPositionTipMultiplier, 0.f, 1.f) - Excursion);
	return Mask > 0.f && (SkinIterations == 0 || FMath::Lerp(Strength, TipStrength, Mask) < 1.f);
}

// Measure along triangle edges so overlapping cards cannot be grabbed through the air.
void MeasureGrabSurface(const FChiffonCookedData& Data, int32 Center, float Limit, TArray<float>& Distances)
{
	TArray<TArray<int32>> Edges;
	Edges.SetNum(Data.Particles.Num());
	const int32 Group = Data.Particles[Center].Group;
	for (const FIntVector& Face : Data.Triangles)
	{
		for (int32 K = 0; K < 3; ++K)
		{
			const int32 A = Face[K], B = Face[(K + 1) % 3];
			if (Data.Particles[A].Group != Group || Data.Particles[B].Group != Group) continue;
			Edges[A].Add(B);
			Edges[B].Add(A);
		}
	}
	Distances.Init(TNumericLimits<float>::Max(), Data.Particles.Num());
	Distances[Center] = 0.f;
	using FStep = TPair<float, int32>;
	TArray<FStep> Queue;
	const auto Nearest = [](const FStep& A, const FStep& B) { return A.Key < B.Key; };
	Queue.HeapPush(FStep(0.f, Center), Nearest);
	while (!Queue.IsEmpty())
	{
		FStep Step;
		Queue.HeapPop(Step, Nearest, EAllowShrinking::No);
		if (Step.Key > Distances[Step.Value]) continue;
		for (const int32 Next : Edges[Step.Value])
		{
			const float Distance = Step.Key + FVector3f::Distance(Data.Particles[Step.Value].Position, Data.Particles[Next].Position);
			if (Distance >= Limit || Distance >= Distances[Next]) continue;
			Distances[Next] = Distance;
			Queue.HeapPush(FStep(Distance, Next), Nearest);
		}
	}
}
}

bool FChiffonSettingEditor::IsGrabToolActive() const
{
	return bGrabToolEnabled && View == EChiffonMaskView::Model && ClothPreview != EChiffonClothPreview::Off &&
		!Comparison.Active() && bMeshValid && Cache && Cache->Mesh == Mesh && Cache->LOD == LOD && GetPreviewDeformerInstance();
}

void FChiffonSettingEditor::UpdateGrabSource()
{
	if (!bGrabToolEnabled && !GrabSource.IsValid() && !IsGrabbingCloth()) return;
	const bool bVisible = !Viewport || !Viewport->GetClient() || Viewport->GetClient()->IsVisible();
	UChiffonDeformerInstance* Instance = bVisible && IsGrabToolActive() ? GetPreviewDeformerInstance() : nullptr;
	if (GrabSource.Get() == Instance && (Instance || !IsGrabbingCloth())) return;
	EndClothGrab();
	if (GrabSource.IsValid()) GrabSource->SetPreviewGrabPickingEnabled(false);
	GrabSource = Instance;
	if (Instance) Instance->SetPreviewGrabPickingEnabled(true);
}

int32 PickChiffonGrabParticle(const UChiffonDeformer& Asset, const FChiffonCookedData& Data,
	const TArray<FIntVector>& Triangles, const TArray<FVector3f>& Positions, const FRay3d& Ray,
	bool bPressSoftBodies, FVector& OutPoint)
{
	struct FSurfaceHit
	{
		FIntVector Face;
		FVector Barycentric;
		double Distance;
	};
	TArray<FSurfaceHit, TInlineAllocator<8>> Hits;
	for (const FIntVector& T : Triangles)
	{
		const UE::Geometry::FTriangle3d Triangle{FVector(Positions[T.X]), FVector(Positions[T.Y]), FVector(Positions[T.Z])};
		UE::Geometry::FIntrRay3Triangle3d Hit(Ray, Triangle);
		if (Hit.Find()) Hits.Add(FSurfaceHit{T, Hit.TriangleBaryCoords, Hit.RayParameter});
	}
	Hits.StableSort([](const FSurfaceHit& A, const FSurfaceHit& B) { return A.Distance < B.Distance; });

	// Only pass through fully bound layers sharing a soft driver. Stop at the first
	// other surface, even when pinned, so a click cannot reach an unrelated body.
	int32 Target = INDEX_NONE;
	const FSurfaceHit* Surface = nullptr;
	for (const FSurfaceHit& Hit : Hits)
	{
		const FIntVector& T = Hit.Face;
		if (!bPressSoftBodies || Data.Followers.IsEmpty() || Data.RenderToParticle[T.X] != INDEX_NONE ||
			Data.RenderToParticle[T.Y] != INDEX_NONE || Data.RenderToParticle[T.Z] != INDEX_NONE)
		{
			Surface = &Hit;
			break;
		}
		for (int32 K = 0; K < 3; ++K)
		{
			const auto* Binding = Data.Followers.FindByPredicate([&](const FChiffonFollowBinding& B) { return B.Vertices.X == T[K]; });
			if (!Binding || !Data.RenderToParticle.IsValidIndex(Binding->Vertices.Y)) return INDEX_NONE;
			const int32 Driver = Data.RenderToParticle[Binding->Vertices.Y];
			if (!Data.Particles.IsValidIndex(Driver)) return INDEX_NONE;
			const int32 Group = Data.Particles[Driver].Group;
			if (Target != INDEX_NONE && Target != Group) return INDEX_NONE;
			if (!Asset.Settings.IsValidIndex(Group) || !Asset.Settings[Group] ||
				Asset.Settings[Group]->Mode != EChiffonCardMode::SoftBody) return INDEX_NONE;
			Target = Group;
		}
	}
	if (!Surface) return INDEX_NONE;

	// A reduced render triangle can be driven by up to nine solver particles.
	// Combine their contributions at the clicked point, including shared particles at welded corners.
	TMap<int32, double> Contributions;
	for (int32 Corner = 0; Corner < 3; ++Corner)
	{
		const int32 V = Surface->Face[Corner];
		if (Data.RenderToParticle[V] == INDEX_NONE) continue;
		if (Data.RenderBindingParticles.IsValidIndex(V) && Data.RenderBindingWeights.IsValidIndex(V))
		{
			const FVector4f& W = Data.RenderBindingWeights[V];
			if (W.W <= 0) continue;
			for (int32 K = 0; K < 3; ++K)
			{
				Contributions.FindOrAdd(Data.RenderBindingParticles[V][K]) += Surface->Barycentric[Corner] * W[K];
			}
		}
		else
		{
			Contributions.FindOrAdd(Data.RenderToParticle[V]) += Surface->Barycentric[Corner];
		}
	}
	double BestWeight = UE_KINDA_SMALL_NUMBER;
	int32 BestParticle = INDEX_NONE;
	for (const auto& Entry : Contributions)
	{
		if (Entry.Value <= BestWeight || !Data.Particles.IsValidIndex(Entry.Key)) continue;
		const FChiffonParticle& P = Data.Particles[Entry.Key];
		if (Target != INDEX_NONE && P.Group != Target) continue;
		const UChiffonSetting* Swing = Asset.Settings.IsValidIndex(P.Group) ? Asset.Settings[P.Group].Get() : nullptr;
		if (!Swing || !Swing->IsSimulated() || Swing->MaxDistance <= 0 || P.Mask <= 0 || !Positions.IsValidIndex(P.RenderVertex)) continue;
		if (!CanPullMask(P.Mask, *Swing, Asset.ResolveSolverCounts(*Swing).SkinPositionIterations)) continue;
		BestWeight = Entry.Value;
		BestParticle = Entry.Key;
	}
	if (BestParticle != INDEX_NONE) OutPoint = Ray.PointAt(Surface->Distance);
	return BestParticle;
}

bool FChiffonSettingEditor::BeginClothGrab(const FVector& Origin, const FVector& Direction, const FVector& ViewNormal)
{
	UpdateGrabSource();
	if (!GrabSource.IsValid() || IsGrabbingCloth()) return false;
	const FChiffonCookedData& Data = Cache->Data;
	TArray<FVector3f> Positions;
	if (!GrabSource->GetPreviewGrabPositions(LOD, Positions) || Positions.Num() != Data.RenderToParticle.Num() ||
		Positions.Num() != CookMesh.Vertices.Num()) return false;

	const FTransform Transform = PreviewComponent->GetComponentTransform();
	const FRay3d Ray(Transform.InverseTransformPosition(Origin), Transform.InverseTransformVector(Direction).GetSafeNormal());
	FVector Contact;
	const int32 BestParticle = PickChiffonGrabParticle(*Deformer, Data, CookMesh.Triangles, Positions, Ray, bPressSoftBodies, Contact);
	if (BestParticle == INDEX_NONE) return false;
	const FVector3f Start = DisplayedParticle(Data, BestParticle, Positions);
	GrabPlaneOrigin = Transform.TransformPosition(Contact);
	GrabPlaneNormal = ViewNormal;
	GrabWorldTarget = Transform.TransformPosition(FVector(Start));
	const int32 Group = Data.Particles[BestParticle].Group;
	if (bPressSoftBodies && Deformer->Settings[Group]->Mode == EChiffonCardMode::SoftBody)
	{
		SoftPressGroup = Group;
		// Begin with one quarter of the radius under the surface; scrolling adjusts the press.
		GrabWorldTarget = GrabPlaneOrigin - Direction.GetSafeNormal() * (0.75f * SoftPressRadius);
	}
	GrabOffset = GrabWorldTarget - GrabPlaneOrigin;
	GrabParticle = BestParticle;
	if (SoftPressGroup == INDEX_NONE) RebuildGrabNeighbors(Positions);
	UpdateGrabTarget();
	if (Viewport && !GIsAutomationTesting)
	{
		bool bSeen = false;
		GConfig->GetBool(TEXT("Chiffon.Preview"), TEXT("GrabWheelHintSeen"), bSeen, GEditorPerProjectIni);
		if (!bSeen)
		{
			GrabHintUntil = FPlatformTime::Seconds() + 2.0;
			GConfig->SetBool(TEXT("Chiffon.Preview"), TEXT("GrabWheelHintSeen"), true, GEditorPerProjectIni);
			GConfig->Flush(false, GEditorPerProjectIni);
		}
	}
	RedrawPreview();
	return true;
}

void FChiffonSettingEditor::DragCloth(const FVector& Origin, const FVector& Direction)
{
	if (!IsGrabbingCloth() || !GrabSource.IsValid()) return;
	const double Denominator = FVector::DotProduct(Direction, GrabPlaneNormal);
	if (FMath::IsNearlyZero(Denominator)) return;
	const double Distance = FVector::DotProduct(GrabPlaneOrigin - Origin, GrabPlaneNormal) / Denominator;
	if (Distance < 0) return;
	GrabWorldTarget = Origin + Distance * Direction + GrabOffset;
	UpdateGrabTarget();
	RedrawPreview();
}

void FChiffonSettingEditor::UpdateGrabTarget()
{
	if (SoftPressGroup != INDEX_NONE)
	{
		const FVector3f Center(PreviewComponent->GetComponentTransform().InverseTransformPosition(GrabWorldTarget));
		GrabSource->SetPreviewPress(SoftPressGroup, FVector4f(Center, SoftPressRadius));
		return;
	}
	GrabSource->SetPreviewGrab(GrabParticle, FVector3f(PreviewComponent->GetComponentTransform().InverseTransformPosition(GrabWorldTarget)), GrabNeighbors);
}

void FChiffonSettingEditor::RebuildGrabNeighbors(const TArray<FVector3f>& Positions)
{
	if (GrabRadius <= 0.f)
	{
		GrabNeighbors.Reset();
		return;
	}
	const FChiffonCookedData& Data = Cache->Data;
	if (GrabSurfaceDistances.IsEmpty()) MeasureGrabSurface(Data, GrabParticle, MaxGrabRadius, GrabSurfaceDistances);
	const FVector3f Center(PreviewComponent->GetComponentTransform().InverseTransformPosition(GrabWorldTarget));
	auto Points = MakeShared<TArray<FChiffonPreviewGrabPoint>>();
	const UChiffonSetting& Swing = *Deformer->Settings[Data.Particles[GrabParticle].Group];
	const int32 SkinIterations = Deformer->ResolveSolverCounts(Swing).SkinPositionIterations;
	int32 OldIndex = 0;
	for (int32 I = 0; I < GrabSurfaceDistances.Num(); ++I)
	{
		const float Distance = GrabSurfaceDistances[I];
		if (I == GrabParticle || Distance >= GrabRadius || !CanPullMask(Data.Particles[I].Mask, Swing, SkinIterations)) continue;
		// Keep existing attachments. New particles take their offsets from the displayed pose at the moment of joining.
		while (GrabNeighbors && OldIndex < GrabNeighbors->Num() && (*GrabNeighbors)[OldIndex].Particle < I) ++OldIndex;
		const bool bRetained = GrabNeighbors && GrabNeighbors->IsValidIndex(OldIndex) && (*GrabNeighbors)[OldIndex].Particle == I;
		const FVector3f Offset = bRetained ? (*GrabNeighbors)[OldIndex].Offset : DisplayedParticle(Data, I, Positions) - Center;
		const float T = 1.f - Distance / GrabRadius;
		Points->Add({Offset, I, T * T * (3.f - 2.f * T)});
	}
	GrabNeighbors = MoveTemp(Points);
}

void FChiffonSettingEditor::DrawGrabOverlay(FPrimitiveDrawInterface* PDI) const
{
	if (SoftPressGroup != INDEX_NONE)
	{
		DrawWireSphere(PDI, GrabWorldTarget, FLinearColor::Yellow, SoftPressRadius, 24, SDPG_Foreground);
		return;
	}
	PDI->DrawPoint(GrabWorldTarget, FLinearColor::Yellow, 6.f, SDPG_Foreground);
	if (!GrabNeighbors || GrabNeighbors->IsEmpty() || FPlatformTime::Seconds() >= GrabRadiusUntil || !GrabSource.IsValid()) return;
	TArray<FVector3f> Positions;
	if (!GrabSource->GetPreviewGrabPositions(LOD, Positions) || Positions.Num() != Cache->Data.RenderToParticle.Num()) return;
	for (const FChiffonPreviewGrabPoint& Point : *GrabNeighbors)
	{
		const FVector Position(DisplayedParticle(Cache->Data, Point.Particle, Positions));
		PDI->DrawPoint(PreviewComponent->GetComponentTransform().TransformPosition(Position),
			FMath::Lerp(FLinearColor::White, FLinearColor::Yellow, Point.Weight), 3.f, SDPG_World);
	}
}

void FChiffonSettingEditor::AdjustGrabRadius(float DeltaCm)
{
	if (!IsGrabbingCloth() || !GrabSource.IsValid()) return;
	if (SoftPressGroup != INDEX_NONE)
	{
		SoftPressRadius = FMath::Clamp(SoftPressRadius + DeltaCm, 0.25f, MaxGrabRadius);
		UpdateGrabTarget();
		RedrawPreview();
		return;
	}
	const float NewRadius = FMath::Clamp(GrabRadius + DeltaCm, 0.f, MaxGrabRadius);
	if (NewRadius != GrabRadius)
	{
		TArray<FVector3f> Positions;
		if (!GrabSource->GetPreviewGrabPositions(LOD, Positions) || Positions.Num() != Cache->Data.RenderToParticle.Num()) return;
		GrabRadius = NewRadius;
		RebuildGrabNeighbors(Positions);
		UpdateGrabTarget();
	}
	GrabHintUntil = 0.0;
	GrabRadiusUntil = FPlatformTime::Seconds() + 1.0;
	RedrawPreview();
}

void FChiffonSettingEditor::EndClothGrab()
{
	if (IsGrabbingCloth() && GrabSource.IsValid()) GrabSource->SetPreviewGrab(INDEX_NONE, FVector3f::ZeroVector);
	SoftPressGroup = INDEX_NONE;
	GrabParticle = INDEX_NONE;
	GrabSurfaceDistances.Reset();
	GrabNeighbors.Reset();
	GrabHintUntil = GrabRadiusUntil = 0.0;
}
