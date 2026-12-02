#include "ChiffonSettingEditorPrivate.h"
#include "Intersection/IntrRay3Triangle3.h"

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
	double Nearest = TNumericLimits<double>::Max();
	const FIntVector* HitTriangle = nullptr;
	FVector Barycentric = FVector::ZeroVector;
	// Only on mouse-down. Include plain-skinned faces so a body in front of the cloth occludes the pick.
	for (const FIntVector& T : CookMesh.Triangles)
	{
		const UE::Geometry::FTriangle3d Triangle{FVector(Positions[T.X]), FVector(Positions[T.Y]), FVector(Positions[T.Z])};
		UE::Geometry::FIntrRay3Triangle3d Hit(Ray, Triangle);
		if (Hit.Find() && Hit.RayParameter < Nearest)
		{
			Nearest = Hit.RayParameter;
			HitTriangle = &T;
			Barycentric = Hit.TriangleBaryCoords;
		}
	}
	if (!HitTriangle) return false;

	// A reduced render triangle can be driven by up to nine solver particles.
	// Combine their contributions at the clicked point, including shared particles at welded corners.
	TMap<int32, double> Contributions;
	for (int32 Corner = 0; Corner < 3; ++Corner)
	{
		const int32 V = (*HitTriangle)[Corner];
		if (Data.RenderToParticle[V] == INDEX_NONE) continue;
		if (Data.RenderBindingParticles.IsValidIndex(V) && Data.RenderBindingWeights.IsValidIndex(V))
		{
			const FVector4f& W = Data.RenderBindingWeights[V];
			if (W.W <= 0) continue;
			for (int32 K = 0; K < 3; ++K)
			{
				Contributions.FindOrAdd(Data.RenderBindingParticles[V][K]) += Barycentric[Corner] * W[K];
			}
		}
		else
		{
			Contributions.FindOrAdd(Data.RenderToParticle[V]) += Barycentric[Corner];
		}
	}
	double BestWeight = UE_KINDA_SMALL_NUMBER;
	int32 BestParticle = INDEX_NONE;
	for (const auto& Entry : Contributions)
	{
		if (Entry.Value <= BestWeight || !Data.Particles.IsValidIndex(Entry.Key)) continue;
		const FChiffonParticle& P = Data.Particles[Entry.Key];
		const UChiffonSetting* Swing = Deformer->Settings.IsValidIndex(P.Group) ? Deformer->Settings[P.Group].Get() : nullptr;
		if (!Swing || !Swing->IsSimulated() || Swing->MaxDistance <= 0 || P.Mask <= 0 || !Positions.IsValidIndex(P.RenderVertex)) continue;
		const float SkinStrength = FMath::Clamp(Swing->SkinPositionStiffness, 0.f, 1.f);
		const float TipStrength = SkinStrength * FMath::Clamp(Swing->SkinPositionTipMultiplier, 0.f, 1.f);
		if (FMath::Lerp(SkinStrength, TipStrength, P.Mask) >= 1.f && Deformer->ResolveSolverCounts(*Swing).SkinPositionIterations > 0) continue;
		BestWeight = Entry.Value;
		BestParticle = Entry.Key;
	}
	if (BestParticle == INDEX_NONE) return false;
	FVector3f Start = Positions[Data.Particles[BestParticle].RenderVertex];
	if (Data.ParticleSkinVertices.IsValidIndex(BestParticle) && Data.ParticleSkinWeights.IsValidIndex(BestParticle))
	{
		// A remeshed particle can be anywhere inside its source face, away from its representative vertex.
		const FIntVector& V = Data.ParticleSkinVertices[BestParticle];
		const FVector3f& W = Data.ParticleSkinWeights[BestParticle];
		Start = Positions[V.X] * W.X + Positions[V.Y] * W.Y + Positions[V.Z] * W.Z;
	}
	GrabPlaneOrigin = Transform.TransformPosition(Ray.PointAt(Nearest));
	GrabPlaneNormal = ViewNormal;
	GrabWorldTarget = Transform.TransformPosition(FVector(Start));
	GrabOffset = GrabWorldTarget - GrabPlaneOrigin;
	GrabParticle = BestParticle;
	GrabSource->SetPreviewGrab(GrabParticle, Start);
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
	GrabSource->SetPreviewGrab(GrabParticle, FVector3f(PreviewComponent->GetComponentTransform().InverseTransformPosition(GrabWorldTarget)));
	RedrawPreview();
}

void FChiffonSettingEditor::EndClothGrab()
{
	if (IsGrabbingCloth() && GrabSource.IsValid()) GrabSource->SetPreviewGrab(INDEX_NONE, FVector3f::ZeroVector);
	GrabParticle = INDEX_NONE;
}
