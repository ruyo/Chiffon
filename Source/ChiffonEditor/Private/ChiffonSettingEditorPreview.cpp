#include "ChiffonSettingEditorPrivate.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingEditor"

void FChiffonSettingEditor::SetView(EChiffonMaskView NewView)
{
	if (bStroking) EndStroke();
	if (View != NewView) EndClothGrab();
	if (View != NewView) PerformanceHistory.Reset();
	if (IsPickingRange() && NewView != View) Pick = {};
	if (View != NewView) bEditingWind = false;
	View = NewView;
	ClearHover();
	if (View == EChiffonMaskView::Layer)
	{
		// The layer's own value is computed on demand.
		SoloLayer = SoloLayer == INDEX_NONE ? SelectedLayer : SoloLayer;
		RefreshMask();
		return;
	}
	UpdateMotionPreview(false);
	RebuildOverlayColors();
}

void FChiffonSettingEditor::RebuildOverlayColors()
{
	if (PreviewComponent)
	{
		PreviewComponent->SetVisibility(View == EChiffonMaskView::Model || !bMeshValid || IsMotionPreview());
	}
	OverlayComponent->SetVisibility(bMeshValid && View != EChiffonMaskView::Model && !IsMotionPreview());
	RedrawPreview();
	// The model view hides the overlay; every switch to a mask view comes back here.
	if (!bMeshValid || View == EChiffonMaskView::Model)
	{
		return;
	}
	if (!OverlaySections.IsEmpty())
	{
		for (FOverlaySection& Section : OverlaySections)
		{
			for (int32 I = 0; I < Section.SourceVertices.Num(); ++I)
			{
				Section.Colors[I] = GetOverlayColor(Section.SourceVertices[I]);
			}
			Section.bDirty = true;
		}
		FlushOverlayColors();
		return;
	}

	// Keep the original triangle order and split long runs to bound each brush upload.
	constexpr int32 FacesPerSection = 8192;
	const auto& Faces = CookMesh.Triangles;
	OverlayCopies.Reserve(CookMesh.Vertices.Num());
	for (int32 First = 0; First < Faces.Num(); First += FacesPerSection)
	{
		const int32 SectionIndex = OverlaySections.Num();
		FOverlaySection& Section = OverlaySections.AddDefaulted_GetRef();
		TMap<int32, int32> LocalIndices;
		TArray<int32> Indices;
		TArray<FVector> SectionNormals;
		const int32 End = FMath::Min(First + FacesPerSection, Faces.Num());
		Indices.Reserve((End - First) * 3);
		for (int32 Face = First; Face < End; ++Face)
		{
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				const int32 Vertex = Faces[Face][Corner];
				int32& Local = LocalIndices.FindOrAdd(Vertex, INDEX_NONE);
				if (Local == INDEX_NONE)
				{
					Local = Section.SourceVertices.Add(Vertex);
					Section.Positions.Add(OverlayPositions[Vertex]);
					SectionNormals.Add(OverlayNormals[Vertex]);
					Section.Colors.Add(GetOverlayColor(Vertex));
					OverlayCopies.Add(Vertex, FIntPoint(SectionIndex, Local));
				}
				Indices.Add(Local);
			}
		}
		OverlayComponent->SetMaterial(SectionIndex, OverlayMaterial);
		OverlayComponent->CreateMeshSection(SectionIndex, Section.Positions, Indices, SectionNormals, {}, Section.Colors, {}, false);
	}
}

FColor FChiffonSettingEditor::GetOverlayColor(int32 Vertex) const
{
	const FLinearColor Unsimulated(0.18f, 0.18f, 0.18f);
	const int32 NumVertices = CookMesh.Vertices.Num();
	if (BoneChainHighlight.Num() == NumVertices)
	{
		return (BoneChainHighlight[Vertex] ? FLinearColor(0.f, 0.8f, 0.85f) : Unsimulated).ToFColor(false);
	}
	if (IsPickingRange())
	{
		const bool bPicked = Pick.Selected.IsValidIndex(Vertex) && Pick.Selected[Vertex];
		const bool bClaimed = Pick.Claimed.IsValidIndex(Vertex) && Pick.Claimed[Vertex];
		return (bPicked ? (bClaimed ? FLinearColor(1.f, 0.35f, 0.f) : FLinearColor(0.f, 0.8f, 0.85f)) : Unsimulated).ToFColor(false);
	}
	const bool bSelected = bPreviewValid && Preview.Selected[Vertex];
	FLinearColor Color = Unsimulated;
	switch (View)
	{
	case EChiffonMaskView::FinalMask:
		Color = bSelected ? MaskColor(Preview.Final[Vertex]) : Unsimulated;
		break;
	case EChiffonMaskView::PresetMask:
		Color = bSelected ? MaskColor(Preview.Preset[Vertex]) : Unsimulated;
		break;
	case EChiffonMaskView::Layer:
	{
		// A painted layer is read directly, so strokes show at once.
		const FChiffonMaskLayer* Solo = Setting && Setting->MaskLayers.IsValidIndex(SoloLayer) ? &Setting->MaskLayers[SoloLayer] : nullptr;
		float Value = bPreviewValid && Preview.Solo.IsValidIndex(Vertex) ? Preview.Solo[Vertex] : 1.0f;
		if (Solo && Solo->Source == EChiffonMaskSource::VertexColor && Solo->PaintValues.Num() == NumVertices)
		{
			Value = Solo->bInvert ? 1.0f - Solo->PaintValues[Vertex] : Solo->PaintValues[Vertex];
		}
		Color = MaskColor(Value) * (bSelected ? 1.0f : 0.45f);
		break;
	}
	case EChiffonMaskView::Selection:
		Color = !bSelected ? Unsimulated : Preview.Unpinned[Vertex] ? FLinearColor(0.9f, 0.08f, 0.08f) : FLinearColor(1.0f, 0.55f, 0.1f);
		break;
	case EChiffonMaskView::SkinWeight:
		Color = bPreviewValid && Preview.SkinWeight[Vertex] >= 0.0f ? MaskColor(Preview.SkinWeight[Vertex]) : Unsimulated;
		break;
	default:
		break;
	}
	if (HighlightBone != INDEX_NONE)
	{
		float Weight = 0.0f;
		for (const TPair<int32, float>& Pair : CookMesh.Vertices[Vertex].Weights)
		{
			if (Pair.Key == HighlightBone)
			{
				Weight += Pair.Value;
			}
		}
		Color = FMath::Lerp(Color * 0.7f, FLinearColor(0.1f, 0.9f, 1.0f), Weight > 0.0f ? 0.35f + 0.65f * FMath::Min(Weight, 1.0f) : 0.0f);
	}
	Color.A = 1.f;
	return Color.ToFColor(false);
}

void FChiffonSettingEditor::UpdatePaintOverlay(const TSet<int32>& WeldedRoots)
{
	for (int32 Root : WeldedRoots)
	{
		for (int32 Vertex : WeldMembers.FindChecked(Root))
		{
			const FColor Color = GetOverlayColor(Vertex);
			for (auto It = OverlayCopies.CreateConstKeyIterator(Vertex); It; ++It)
			{
				const FIntPoint Copy = It.Value();
				FOverlaySection& Section = OverlaySections[Copy.X];
				if (Section.Colors[Copy.Y] != Color)
				{
					Section.Colors[Copy.Y] = Color;
					Section.bDirty = true;
				}
			}
		}
	}
	FlushOverlayColors();
}

void FChiffonSettingEditor::FlushOverlayColors()
{
	for (int32 I = 0; I < OverlaySections.Num(); ++I)
	{
		FOverlaySection& Section = OverlaySections[I];
		if (!Section.bDirty) continue;
		// The section already has its normals and UVs. Pass positions only to satisfy the vertex-count check.
		OverlayComponent->UpdateMeshSection(I, Section.Positions, {}, {}, Section.Colors, {});
		Section.bDirty = false;
	}
}

bool FChiffonSettingEditor::IsWindArrowVisible() const
{
	return bEditingWind && bPreviewWind && PreviewComponent && View == EChiffonMaskView::Model &&
		ClothPreview != EChiffonClothPreview::Off && !Comparison.Active();
}

void FChiffonSettingEditor::SetWindEditing(bool bEnable)
{
	bEditingWind = bEnable;
	if (bEnable)
	{
		EndClothGrab();
		bPreviewWind = true;
		if (Viewport) FSlateApplication::Get().SetKeyboardFocus(Viewport);
	}
	RedrawPreview();
}

void FChiffonSettingEditor::ScrollWindSpeed(float WheelDelta)
{
	if (!IsWindArrowVisible()) return;
	WindSpeed = FMath::Clamp(WindSpeed + WheelDelta * 0.5f, 0.f, MaxWindSpeed);
	RedrawPreview();
}

void FChiffonSettingEditor::DragWindDirection(FIntPoint PixelDelta)
{
	if (!IsWindArrowVisible()) return;
	constexpr double DegreesPerPixel = 0.75;
	WindRotation.Yaw = FRotator::NormalizeAxis(WindRotation.Yaw + PixelDelta.X * DegreesPerPixel);
	WindRotation.Pitch = FMath::Clamp(WindRotation.Pitch - PixelDelta.Y * DegreesPerPixel, -90.0, 90.0);
	RedrawPreview();
}

bool FChiffonSettingEditor::CanPlaceSoftRegion() const
{
	return ActiveTab == 0 && View == EChiffonMaskView::Selection && Setting && Setting->Mode == EChiffonCardMode::SoftBody;
}

void FChiffonSettingEditor::PlaceSoftRegionAtHover()
{
	if (!bHover || !CanPlaceSoftRegion()) return;
	const FScopedTransaction Tx(LOCTEXT("PlaceSoftRegion", "Place soft body region"));
	Setting->Modify();
	Setting->SoftRegionCenter = HoverPoint;
	Setting->bLimitSoftRegion = true;
	if (Setting->MaterialSlots.IsEmpty() && CookMesh.Vertices.IsValidIndex(HoverVertex))
		Setting->MaterialSlots.Add(CookMesh.Vertices[HoverVertex].MaterialSlot);
	Setting->PostEditChange();
}

void FChiffonSettingEditor::DrawOverlay(FPrimitiveDrawInterface* PDI)
{
	if (IsWindArrowVisible())
	{
		const auto& Bounds = PreviewComponent->Bounds;
		const auto Basis = PreviewComponent->GetComponentQuat();
		const FVector Front = Basis.GetForwardVector(), Right = Basis.GetRightVector(), Up = Basis.GetUpVector();
		const double Radius = FMath::Max(8.0, Bounds.SphereRadius * 0.42);
		const FVector Center = Bounds.Origin;
		const FLinearColor Guide(0.22f, 0.40f, 0.44f);
		DrawCircle(PDI, Center, Front, Right, Guide, Radius, 40, SDPG_Foreground, 1.f);
		// A notch on the reference ring marks the mesh's front (+X).
		const FVector Nose = Center + Front * Radius * 1.14;
		for (double Side : {-0.1, 0.1})
			PDI->DrawLine(Nose, Center + (Front + Side * Right) * Radius, Guide, SDPG_Foreground, 1.f);
		const FTransform Arrow(Basis * WindRotation.Quaternion(), Center);
		const double Length = Radius * (0.65 + 0.22 * FMath::Sqrt(WindSpeed));
		const FVector Tip = Arrow.TransformPosition(FVector(Length, 0, 0));
		const FVector Foot = Tip - Up * FVector::DotProduct(Tip - Center, Up);
		if (!Tip.Equals(Foot, 0.1))
		{
			PDI->DrawLine(Center, Foot, Guide, SDPG_Foreground, 1.f);
			PDI->DrawLine(Foot, Tip, Guide, SDPG_Foreground, 1.f);
		}
		DrawDirectionalArrow(PDI, Arrow.ToMatrixNoScale(), FLinearColor(0.1f, 0.8f, 1.f), Length, Length * 0.16, SDPG_Foreground, 2.f);
	}
	if (CanPlaceSoftRegion() && Setting->bLimitSoftRegion)
	{
		if (Setting->bSoftCapsuleRegion)
		{
			const FVector Z = Setting->SoftCapsuleHalfAxis.GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
			FVector X, Y;
			Z.FindBestAxisVectors(X, Y);
			DrawWireCapsule(PDI, Setting->SoftRegionCenter, X, Y, Z, FLinearColor::Yellow, Setting->SoftCapsuleRadius,
				Setting->SoftCapsuleHalfAxis.Size() + Setting->SoftCapsuleRadius, 36, SDPG_Foreground);
		}
		else
		{
			const FTransform Region(FQuat::Identity, Setting->SoftRegionCenter, Setting->SoftRegionRadii);
			DrawWireSphere(PDI, Region, FLinearColor::Yellow, 1, 36, SDPG_Foreground);
		}
	}
	if (bCacheProblem && Cache && View == EChiffonMaskView::Selection)
	{
		const FIntVector Invalid = Cache->Data.SoftErrorVertices;
		for (int32 K=0; K<3; ++K) if (CookMesh.Vertices.IsValidIndex(Invalid[K]))
			PDI->DrawPoint(FVector(CookMesh.Vertices[Invalid[K]].Position), FLinearColor::Red, 12, SDPG_Foreground);
	}
	if (bShowSoftVolume && !bCacheProblem && bPreviewValid && Cache && Setting && Setting->Mode == EChiffonCardMode::SoftBody && View == EChiffonMaskView::Selection)
	{
		const auto& Data = Cache->Data;
		const int32 Count = Data.Particles.Num();
		for (const FChiffonTet& Tet : Data.SoftTets)
		{
			if (!Count || Data.Particles[Tet.Nodes.X % Count].Group != SelectedSwing) continue;
			FVector Points[4];
			const uint32 Nodes[] = {Tet.Nodes.X, Tet.Nodes.Y, Tet.Nodes.Z, Tet.Nodes.W};
			for (int32 K = 0; K < 4; ++K)
			{
				const uint32 P = Nodes[K] % Count;
				Points[K] = FVector(Data.Particles[P].Position + FVector3f(Data.SoftBacking[P]) * (0.5f * (Nodes[K] / Count)));
			}
			for (int32 K = 0; K < 4; ++K)
				for (int32 J = 0; J < K; ++J) PDI->DrawLine(Points[J], Points[K], FLinearColor(0.1f,0.7f,1.f), SDPG_Foreground, 0.5f);
		}
	}
	if (bPreviewValid && Setting && Setting->IsFollower() && View == EChiffonMaskView::Selection)
	{
		for (const auto& Binding : Preview.FollowBindings)
		{
			const auto& V = Binding.Vertices;
			if (V.Y == INDEX_NONE)
			{
				PDI->DrawPoint(OverlayPositions[V.X], FLinearColor::Red, 4, SDPG_Foreground);
				continue;
			}
			const FVector& A = OverlayPositions[V.Y];
			const FVector& B = OverlayPositions[V.Z];
			const FVector& C = OverlayPositions[V.W];
			const FVector Closest = A + (B - A) * Binding.Coordinates.X + (C - A) * Binding.Coordinates.Y;
			PDI->DrawLine(OverlayPositions[V.X], Closest, FLinearColor::Green, SDPG_Foreground);
			PDI->DrawLine(A, B, FLinearColor::Yellow, SDPG_Foreground);
			PDI->DrawLine(B, C, FLinearColor::Yellow, SDPG_Foreground);
			PDI->DrawLine(C, A, FLinearColor::Yellow, SDPG_Foreground);
		}
	}
	if (ActiveTab == 3 && bShowPhysicsAsset)
	{
		DrawCollisionShapes(PDI);
	}
	if (IsGrabbingCloth())
	{
		DrawGrabOverlay(PDI);
	}
	if (bHover && (IsPaintEnabled() || IsExcludingRange()))
	{
		FVector AxisX, AxisY;
		HoverNormal.FindBestAxisVectors(AxisX, AxisY);
		const FLinearColor Color = IsExcludingRange() ? FLinearColor::Red : bStrokeInvert && bStroking ? MaskColor(1.0f - BrushValue) : MaskColor(BrushValue);
		DrawCircle(PDI, HoverPoint, AxisX, AxisY, FLinearColor::White, BrushRadius, 48, SDPG_Foreground, 1.5f);
		DrawCircle(PDI, HoverPoint, AxisX, AxisY, Color, BrushRadius * 0.5f, 32, SDPG_Foreground, 1.0f);
	}
}

void FChiffonSettingEditor::RedrawPreview()
{
	if (const TSharedPtr<FChiffonSettingViewportClient> Client = Viewport ? Viewport->GetClient() : nullptr)
	{
		Client->Invalidate();
	}
}

bool FChiffonSettingEditor::IsMotionPreview() const
{
	return View == EChiffonMaskView::Model &&
		(ClothPreview != EChiffonClothPreview::Off || (!bReferencePose && PreviewAnimation != nullptr) || SwayAmplitude > 0.0f);
}

void FChiffonSettingEditor::SetMotionPreview(EChiffonClothPreview NewMode, UAnimationAsset* NewAnimation, float NewSwayAmplitude, float NewAnimationSpeed)
{
	AnimationSpeed = FMath::Clamp(NewAnimationSpeed, 0.05f, MaxAnimationSpeed);
	ClothPreview = NewMode;
	if (NewMode != EChiffonClothPreview::SideBySide)
	{
		bClothInNormalView = NewMode == EChiffonClothPreview::Simulated;
	}
	const bool bAnimationChanged = PreviewAnimation != NewAnimation;
	PreviewAnimation = NewAnimation;
	bReferencePose = NewAnimation == nullptr;
	SwayAmplitude = FMath::Max(0.0f, NewSwayAmplitude);
	if (bAnimationChanged) bAnimationPlaying = true;
	SetView(EChiffonMaskView::Model);
	if (bAnimationChanged) RestartPreviewAnimation();
	else ResetCloth();
}

FVector FChiffonSettingEditor::GetScreenRight() const
{
	if (const TSharedPtr<FChiffonSettingViewportClient> Client = Viewport ? Viewport->GetClient() : nullptr)
	{
		return FRotationMatrix(FRotator(0.0, Client->GetViewRotation().Yaw, 0.0)).GetUnitAxis(EAxis::Y);
	}
	return FVector::RightVector;
}

void FChiffonSettingEditor::UpdateMotionPreview(bool bRebuildOverlay)
{
	if (!PreviewComponent || !CompareComponent || !Deformer)
	{
		return;
	}
	if (!PreviewComponent->GetSkinnedAsset())
	{
		CompareComponent->SetVisibility(false);
		RedrawPreview();
		return;
	}

	if (ClothPreview != EChiffonClothPreview::Off) PreviewGuardWarning = FText::GetEmpty();
	PreviewGuard.Reset();
	GuardSource.Reset();

	// Animation: single-node playback of the chosen asset, or the reference pose.
	UAnimSingleNodeInstance* Single = PreviewComponent->GetSingleNodeInstance();
	if (!Single || Single->GetCurrentAsset() != PreviewAnimation)
	{
		PreviewComponent->PlayAnimation(PreviewAnimation, true);
		Single = PreviewComponent->GetSingleNodeInstance();
	}
	UpdatePreviewPlayback();

	// Cloth: the character's own deformer runs on the preview.
	const bool bCanSimulate = Cache && Cache->Mesh == Mesh && Cache->LOD == LOD && !Cache->BuiltSettings.IsEmpty();
	const bool bSimulate = View == EChiffonMaskView::Model && bCanSimulate && ClothPreview != EChiffonClothPreview::Off;
	if (DeformerState != int32(bSimulate) || DeformerMesh != Mesh)
	{
		// Explicitly none (not unset), so a default deformer on the mesh asset does not run either.
		// The comparison copy is the plain side in every mode, including Side By Side.
		PreviewComponent->SetMeshDeformer(bSimulate ? Deformer.Get() : nullptr);
		CompareComponent->SetMeshDeformer(nullptr);
		DeformerState = int32(bSimulate);
	}
	DeformerMesh = Mesh;
	if (!bWasMotionPreview && IsMotionPreview()) ClearHover();
	bWasMotionPreview = IsMotionPreview();

	// Side by side: a plain copy following the same pose; simulated on the screen-right, plain on the screen-left.
	const bool bCompare = View == EChiffonMaskView::Model && ClothPreview == EChiffonClothPreview::SideBySide;
	CompareComponent->SetVisibility(bCompare);
	CompareComponent->SetLeaderPoseComponent(bCompare ? PreviewComponent.Get() : nullptr);
	CompareOffset = FVector::ZeroVector;
	if (bCompare)
	{
		const FVector Right = GetScreenRight();
		const FVector Extent = Mesh->GetBounds().BoxExtent;
		const double Width = FMath::Abs(Right.X) * Extent.X + FMath::Abs(Right.Y) * Extent.Y;
		CompareOffset = Right * FMath::Max(Width * 1.1, 20.0);
	}
	SwayAxis = CompareOffset.IsNearlyZero() ? GetScreenRight() : CompareOffset.GetSafeNormal();
	PlaceComponents();
	if (bRebuildOverlay) RebuildOverlayColors();
}

void FChiffonSettingEditor::PlaceComponents()
{
	if (!PreviewComponent || !CompareComponent)
	{
		return;
	}
	const FVector Sway = View == EChiffonMaskView::Model && SwayAmplitude > 0.0f
		? SwayAxis * (SwayAmplitude * FMath::Sin(UE_TWO_PI * SwayTime / FMath::Max(SwayPeriod, 0.1f)))
		: FVector::ZeroVector;
	PreviewComponent->SetWorldLocation(Sway + CompareOffset);
	CompareComponent->SetWorldLocation(Sway - CompareOffset);
}

FVector FChiffonSettingEditor::AdvancePreviewWind(float DeltaSeconds)
{
	if (View != EChiffonMaskView::Model || ClothPreview == EChiffonClothPreview::Off || !PreviewComponent)
	{
		WindTime = 0.0;
		GustRemaining = 0.f;
		return FVector::ZeroVector;
	}
	GustRemaining = FMath::Max(0.f, GustRemaining - DeltaSeconds);
	WindTime = bPreviewWind ? WindTime + DeltaSeconds : 0.0;
	if (!bPreviewWind && GustRemaining == 0.f) return FVector::ZeroVector;
	const float Pulse = 0.5f * (1.f - FMath::Cos(UE_TWO_PI * GustRemaining));
	const FVector Direction = PreviewComponent->GetComponentQuat().RotateVector(WindRotation.Vector());
	// Overlapping slow rhythms vary the pressure smoothly without changing the chosen direction.
	const double Breeze = bPreviewWind ? 1.0 + 0.22 * FMath::Sin(1.7 * WindTime) + 0.08 * FMath::Sin(4.1 * WindTime) : 0.0;
	return Direction * (WindSpeed * (Breeze + Pulse));
}

void FChiffonSettingEditor::TickPreview(float DeltaSeconds)
{
	const FVector PreviewWind = AdvancePreviewWind(DeltaSeconds);
	UChiffonDeformerInstance* Instance = GetPreviewDeformerInstance();
	if (!Instance || !IsWindArrowVisible()) bEditingWind = false;
	if (Instance)
	{
		Instance->SetWindVelocity(PreviewWind);
		Instance->SetCollectPreviewPerformance((bShowPerformance || bAutoDisableHeavyCloth) && ClothPreview != EChiffonClothPreview::Off);
	}
	if (Viewport && Viewport->GetClient() && !Viewport->GetClient()->IsVisible())
	{
		bEditingWind = false;
		PerformanceHistory.Reset();
		if (Comparison.Active()) StopComparison(TEXT("Preview hidden. Run comparison again."), false);
	}
	AdvanceComparison();
	UpdatePreviewGuard();
	if (RebuildDueTime > 0.0 && FPlatformTime::Seconds() >= RebuildDueTime && !bStroking && !bStrengthSliding && !(GEditor && GEditor->IsTransactionActive()))
	{
		RebuildPreviewCache();
	}
	if (IsMotionPreview() != bWasMotionPreview)
	{
		// Sway was turned on or off from its spin box: switch between the mask overlay and the posed model.
		UpdateMotionPreview();
	}
	if (View == EChiffonMaskView::Model && !Comparison.Active() && bAnimationPlaying && !bAnimationScrubbing && SwayAmplitude > 0.0f)
	{
		SwayTime += DeltaSeconds;
	}
	if (UAnimSingleNodeInstance* Single = PreviewAnimation && PreviewComponent ? PreviewComponent->GetSingleNodeInstance() : nullptr)
	{
		// Follows the speed spin box while it is dragged.
		Single->SetPlayRate(AnimationSpeed);
	}
	PlaceComponents();
	UpdateGrabSource();
	if (IsGrabbingCloth() && GrabSource.IsValid())
	{
		// The component can move (for example Sway) while the cursor is held still.
		UpdateGrabTarget();
	}
}

float FChiffonSettingEditor::GetPreviewFOV() const
{
	const auto Client = Viewport ? Viewport->GetClient() : nullptr;
	return Client ? Client->ViewFOV : 45.0f;
}

void FChiffonSettingEditor::SetPreviewFOV(float Degrees)
{
	if (const auto Client = Viewport ? Viewport->GetClient() : nullptr)
	{
		Client->ViewFOV = Client->FOVAngle = Degrees;
		Client->Invalidate();
	}
}

void FChiffonSettingEditor::ResetCloth()
{
	EndClothGrab();
	if (PreviewComponent && DeformerState == 1)
	{
		// A new deformer instance starts again from the skinned pose.
		PreviewComponent->SetMeshDeformer(Deformer);
	}
	RedrawPreview();
}

void FChiffonSettingEditor::DrawHud(FCanvas& Canvas, FViewport& InViewport)
{
	const UFont* Font = GEngine ? GEngine->GetSmallFont() : nullptr;
	if (!Font)
	{
		return;
	}
	const double Now = FPlatformTime::Seconds();
	if (IsGrabbingCloth() && (Now < GrabHintUntil || Now < GrabRadiusUntil))
	{
		const FString Message = (Now < GrabRadiusUntil
			? FText::Format(LOCTEXT("GrabRadiusReadout", "Radius {0} cm"), FText::AsNumber(GrabRadius))
			: LOCTEXT("GrabWheelHint", "Scroll to change the grab radius")).ToString();
		int32 Height, Width;
		Font->GetStringHeightAndWidth(Message, Height, Width);
		const float Scale = Canvas.GetDPIScale();
		const FVector2D Size = FVector2D(InViewport.GetSizeXY()) / Scale;
		const FVector2D Mouse = FVector2D(InViewport.GetMouseX(), InViewport.GetMouseY()) / Scale;
		const auto Place = [](double Cursor, double Extent, double Available)
		{
			const double After = Cursor + 14.0;
			return FMath::Clamp(After + Extent <= Available ? After : Cursor - Extent - 14.0, 0.0, FMath::Max(0.0, Available - Extent));
		};
		Canvas.DrawShadowedString(Place(Mouse.X, Width, Size.X), Place(Mouse.Y, Height, Size.Y), Message, Font, FLinearColor::White);
	}
	double Y = 36.0;
	auto Line = [&](const FText& Text)
	{
		Canvas.DrawShadowedString(10.0, Y, Text.ToString(), Font, FLinearColor::White);
		Y += 16.0;
	};
	if (bShowPerformance && View == EChiffonMaskView::Model)
	{
		UpdatePerformanceHistory();
		TArray<FString> Lines;
		GetPerformanceText().ToString().ParseIntoArrayLines(Lines);
		for (const FString& Text : Lines) Line(FText::FromString(Text));
		Y += DrawComparison(Canvas, Y + 4.0, Font);
		Y += DrawPerformanceGraph(Canvas, Y + 6.0, Font);
		Y += 8.0;
	}
	if (!IsPickingRange() && bPreviewValid && Setting && !Setting->IsFollower() && Preview.Selected.IsValidIndex(HoverVertex))
	{
		FNumberFormattingOptions Format;
		Format.MinimumFractionalDigits = 2;
		Format.MaximumFractionalDigits = 2;
		const float Weight = Preview.SkinWeight[HoverVertex];
		Line(FText::Format(LOCTEXT("HoverVertex", "Vertex {0}: {1}"), HoverVertex,
			Preview.Selected[HoverVertex] ? LOCTEXT("Simulated", "simulated") : LOCTEXT("NotSimulated", "not simulated")));
		Line(FText::Format(LOCTEXT("HoverMaskValues", "Final {0}   Presets {1}"),
			FText::AsNumber(Preview.Final[HoverVertex], &Format), FText::AsNumber(Preview.Preset[HoverVertex], &Format)));
		if (View == EChiffonMaskView::Layer && Preview.Solo.IsValidIndex(HoverVertex))
		{
			Line(FText::Format(LOCTEXT("HoverLayer", "Selected layer {0}"), FText::AsNumber(Preview.Solo[HoverVertex], &Format)));
		}
		if (Weight >= 0.0f)
		{
			Line(FText::Format(LOCTEXT("HoverWeight", "Skin weight {0} ({1})"), FText::AsNumber(Weight, &Format), FText::FromString(Preview.SkinWeightBones)));
		}
	}
	if (IsBonePickEnabled())
	{
		if (CookMesh.BoneNames.IsValidIndex(HighlightBone))
		{
			const FName Bone = CookMesh.BoneNames[HighlightBone];
			Line(FText::Format(Setting->SelectionBones.Contains(Bone) ? LOCTEXT("HudBoneListed", "Bone {0}: in the list (click removes it)") : LOCTEXT("HudBone", "Bone {0} (click adds it)"), FText::FromName(Bone)));
		}
		Line(LOCTEXT("PickHelp", "Click: add or remove the bone under the mouse   Shift: with the bones below it   Alt + drag / right drag: camera"));
	}
	if (View == EChiffonMaskView::Model && ClothPreview == EChiffonClothPreview::SideBySide)
	{
		Line(LOCTEXT("HudSideBySide", "Left: normal skinning   Right: simulated"));
	}
	if (IsPaintEnabled())
	{
		Line(LOCTEXT("PaintHelp", "Left drag: paint   Shift: opposite value   [ ]: brush size   Alt + drag / right drag: camera"));
	}
}

void FChiffonSettingEditor::BuildHoverMesh()
{
	if (!CookMesh.Triangles.IsEmpty())
	{
		HoverMesh = MakeUnique<FHoverMesh>(OverlayPositions, CookMesh.Triangles);
	}
}

void FChiffonSettingEditor::UpdateHover(const FVector& Origin, const FVector& Direction)
{
	ON_SCOPE_EXIT { UpdateBoneHighlight(); };
	bHover = false;
	HoverVertex = INDEX_NONE;
	if (!HoverMesh || IsMotionPreview())
	{
		return;
	}
	const FRay3d Ray(Origin, Direction);
	double Best;
	int32 BestTriangle;
	if (!HoverMesh->Tree.FindNearestHitTriangle(Ray, Best, BestTriangle))
	{
		return;
	}
	const FIntVector& Triangle = CookMesh.Triangles[BestTriangle];
	HoverPoint = Ray.PointAt(Best);
	const FVector3d A(CookMesh.Vertices[Triangle.X].Position), B(CookMesh.Vertices[Triangle.Y].Position), C(CookMesh.Vertices[Triangle.Z].Position);
	HoverNormal = FVector::CrossProduct(B - A, C - A).GetSafeNormal();
	if (FVector::DotProduct(HoverNormal, Direction) > 0.0)
	{
		HoverNormal = -HoverNormal;
	}
	double Nearest = TNumericLimits<double>::Max();
	for (int32 Corner = 0; Corner < 3; ++Corner)
	{
		const double Distance = FVector::DistSquared(HoverPoint, FVector(CookMesh.Vertices[Triangle[Corner]].Position));
		if (Distance < Nearest)
		{
			Nearest = Distance;
			HoverVertex = Triangle[Corner];
		}
	}
	bHover = true;
}

void FChiffonSettingEditor::ClearHover()
{
	bHover = false;
	HoverVertex = INDEX_NONE;
	UpdateBoneHighlight();
}

FText FChiffonSettingEditor::GetLegendText() const
{
	switch (View)
	{
	case EChiffonMaskView::PickRange:
		return LOCTEXT("PickRangeColors", "Cyan: selected. Orange: already assigned to a swing.");
	case EChiffonMaskView::Model:
		return LOCTEXT("LegendModel", "The mesh with its own materials.");
	case EChiffonMaskView::Selection:
		if (Setting && Setting->IsFollower())
			return LOCTEXT("FollowLegend", "Green lines connect the lining to its yellow target faces. Red points are unbound and follow the skin.");
		return LOCTEXT("LegendSelection", "Orange: simulated. Red: simulated piece without a pinned vertex. Gray: not simulated.");
	case EChiffonMaskView::SkinWeight:
		return bPreviewValid && !Preview.SkinWeightBones.IsEmpty()
			? FText::Format(LOCTEXT("LegendWeight", "Summed skin weight of {0}. Blue = 0, red = 1."), FText::FromString(Preview.SkinWeightBones))
			: LOCTEXT("LegendWeightNone", "No bones to show. Add bones to a Skin Weight layer or to Only Vertices Weighted To.");
	case EChiffonMaskView::Layer:
		return LOCTEXT("LegendLayer", "One layer alone, before it is combined. Blue = pinned (0), red = free (1). Darker: not simulated.");
	default:
		return LOCTEXT("LegendMask", "Blue = pinned to the skin (0), red = free (1). Gray: not simulated.");
	}
}

void FChiffonSettingEditor::DrawCollisionShapes(FPrimitiveDrawInterface* PDI) const
{
	const UPhysicsAsset* Asset = GetEffectivePhysicsAsset();
	if (!Asset || !Setting || !PreviewComponent)
	{
		return;
	}
	const FLinearColor Color(0.2f, 0.9f, 1.0f);
	for (const USkeletalBodySetup* BodySetup : Asset->SkeletalBodySetups)
	{
		const int32 Bone = BodySetup ? PreviewComponent->GetBoneIndex(BodySetup->BoneName) : INDEX_NONE;
		if (Bone == INDEX_NONE || (!Setting->CollisionBones.IsEmpty() && !Setting->CollisionBones.Contains(BodySetup->BoneName)))
		{
			continue;
		}
		const FTransform BoneTransform = PreviewComponent->GetBoneTransform(Bone);
		for (const FKSphylElem& Capsule : BodySetup->AggGeom.SphylElems)
		{
			const FTransform Shape = Capsule.GetTransform() * BoneTransform;
			DrawWireCapsule(PDI, Shape.GetLocation(), Shape.GetUnitAxis(EAxis::X), Shape.GetUnitAxis(EAxis::Y), Shape.GetUnitAxis(EAxis::Z),
				Color, Capsule.Radius, Capsule.Length * 0.5f + Capsule.Radius, 16, SDPG_Foreground, 0.5f);
		}
		for (const FKSphereElem& Sphere : BodySetup->AggGeom.SphereElems)
		{
			DrawWireSphere(PDI, BoneTransform.TransformPosition(Sphere.Center), Color, Sphere.Radius, 16, SDPG_Foreground, 0.5f);
		}
	}
}

#undef LOCTEXT_NAMESPACE
