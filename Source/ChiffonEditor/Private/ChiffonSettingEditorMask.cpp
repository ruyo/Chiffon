#include "ChiffonSettingEditorPrivate.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingEditor"

/** Details of one mask layer of a setting: its own properties and nothing else. Enabled and Combine are edited in the layer's row. */
class FChiffonLayerDetails : public IDetailCustomization
{
public:
	explicit FChiffonLayerDetails(TFunction<int32()> InIndex) : Index(MoveTemp(InIndex)) {}

	virtual void CustomizeDetails(IDetailLayoutBuilder& Layout) override
	{
		TArray<FName> Categories;
		Layout.GetCategoryNames(Categories);
		const TSharedRef<IPropertyHandle> Layers = Layout.GetProperty(GET_MEMBER_NAME_CHECKED(UChiffonSetting, MaskLayers));
		const TSharedPtr<IPropertyHandleArray> Array = Layers->AsArray();
		uint32 Num = 0;
		if (Array)
		{
			Array->GetNumElements(Num);
		}
		const int32 Shown = Index();
		IDetailCategoryBuilder& Category = Layout.EditCategory(TEXT("ChiffonLayer"), LOCTEXT("LayerCategory", "Selected Layer"), ECategoryPriority::Important);
		if (Array && Shown >= 0 && uint32(Shown) < Num)
		{
			const TSharedRef<IPropertyHandle> Element = Array->GetElement(Shown);
			uint32 Children = 0;
			Element->GetNumChildren(Children);
			for (uint32 Child = 0; Child < Children; ++Child)
			{
				const TSharedPtr<IPropertyHandle> Handle = Element->GetChildHandle(Child);
				const FProperty* Property = Handle ? Handle->GetProperty() : nullptr;
				if (!Property || Property->GetFName() == GET_MEMBER_NAME_CHECKED(FChiffonMaskLayer, bEnabled) || Property->GetFName() == GET_MEMBER_NAME_CHECKED(FChiffonMaskLayer, Blend))
				{
					continue;
				}
				Category.AddProperty(Handle);
			}
		}
		for (const FName Name : Categories)
		{
			Layout.HideCategory(Name);
		}
	}

private:
	TFunction<int32()> Index;
};

bool FChiffonSettingEditor::IsPaintEnabled() const
{
	return !IsPickingRange() && bPaintMode && ActiveTab == 1 && bMeshValid && !IsMotionPreview() && IsPaintLayerSelected();
}

bool FChiffonSettingEditor::BeginStroke(bool bInvert)
{
	if (!IsPaintEnabled() || !bHover || !GEditor)
	{
		return false;
	}
	bStroking = true;
	bStrokeInvert = bInvert;
	bHasLastDab = false;
	GEditor->BeginTransaction(LOCTEXT("PaintStroke", "Paint Chiffon Mask"));
	Setting->Modify();
	FChiffonMaskLayer& Layer = Setting->MaskLayers[SelectedLayer];
	if (AlignPaint(Layer, Layer.Blend == EChiffonMaskBlend::Maximum ? 0.0f : 1.0f) && View == EChiffonMaskView::Layer)
	{
		// First paint or remapped mesh: untouched values may also have changed.
		RebuildOverlayColors();
	}
	ContinueStroke();
	return true;
}

void FChiffonSettingEditor::ContinueStroke()
{
	if (!bStroking || !bHover)
	{
		return;
	}
	if (bHasLastDab && FVector::Dist(HoverPoint, LastDab) < BrushRadius * 0.25f)
	{
		return;
	}
	ApplyDab(FVector3f(HoverPoint));
	LastDab = HoverPoint;
	bHasLastDab = true;
	RedrawPreview();
}

void FChiffonSettingEditor::EndStroke()
{
	if (!bStroking)
	{
		return;
	}
	bStroking = false;
	if (GEditor)
	{
		GEditor->EndTransaction();
	}
	// Like any other mask edit: the preview is recomputed and the cook cache rebuilt.
	NotifySettingEdited();
}

void FChiffonSettingEditor::ApplyDab(const FVector3f& Center)
{
	if (!IsPaintLayerSelected() || Setting->MaskLayers[SelectedLayer].PaintValues.Num() != CookMesh.Vertices.Num())
	{
		return;
	}
	TArray<float>& Values = Setting->MaskLayers[SelectedLayer].PaintValues;
	const float Target = bStrokeInvert ? 1.0f - BrushValue : BrushValue;
	const float RadiusSquared = BrushRadius * BrushRadius;
	TArray<int32> Touched;
	auto DistanceSquared = [&](int32 Vertex) { return FVector3f::DistSquared(CookMesh.Vertices[Vertex].Position, Center); };
	// For a large brush a dense grid walk would visit mostly empty cells.
	const float CellsAcross = 2.f + 2.f * BrushRadius / FHoverMesh::PaintCellCm;
	if (HoverMesh && CellsAcross * CellsAcross * CellsAcross * 8.f < CookMesh.Vertices.Num())
	{
		HoverMesh->PaintGrid.FindPointsInBall(Center, BrushRadius, DistanceSquared, Touched);
	}
	else
	{
		for (int32 Vertex = 0; Vertex < CookMesh.Vertices.Num(); ++Vertex)
		{
			if (DistanceSquared(Vertex) < RadiusSquared) Touched.Add(Vertex);
		}
	}
	TArray<float> Goals;
	Goals.SetNum(Touched.Num());
	for (int32 Index = 0; Index < Touched.Num(); ++Index)
	{
		Goals[Index] = Target;
		if (BrushMode == EChiffonBrushMode::Smooth)
		{
			const TArray<int32>& Around = Neighbors[Touched[Index]];
			float Sum = Values[Touched[Index]];
			for (const int32 Other : Around)
			{
				Sum += Values[Other];
			}
			Goals[Index] = Sum / float(Around.Num() + 1);
		}
	}
	TSet<int32> Roots;
	for (int32 Index = 0; Index < Touched.Num(); ++Index)
	{
		float& Value = Values[Touched[Index]];
		const float Falloff = FMath::Square(1.0f - DistanceSquared(Touched[Index]) / RadiusSquared);
		Value = FMath::Clamp(Value + (Goals[Index] - Value) * BrushStrength * Falloff, 0.0f, 1.0f);
		Roots.Add(WeldRoot[Touched[Index]]);
	}
	// Vertices that share a position (UV seams) always keep one value.
	for (const int32 Root : Roots)
	{
		const TArray<int32>& Members = WeldMembers[Root];
		float Sum = 0.0f;
		for (const int32 Member : Members)
		{
			Sum += Values[Member];
		}
		for (const int32 Member : Members)
		{
			Values[Member] = Sum / float(Members.Num());
		}
	}
	// Only the solo paint layer reads live values. The composite is resolved once at EndStroke.
	if (View == EChiffonMaskView::Layer && SoloLayer == SelectedLayer) UpdatePaintOverlay(Roots);
}

void FChiffonSettingEditor::ScaleBrush(float Factor)
{
	BrushRadius = FMath::Clamp(BrushRadius * Factor, 0.2f, 200.0f);
}

int32 FChiffonSettingEditor::FindLayer(EChiffonMaskSource Source) const
{
	return Setting ? Setting->MaskLayers.IndexOfByPredicate([Source](const FChiffonMaskLayer& Layer) { return Layer.Source == Source; }) : INDEX_NONE;
}

void FChiffonSettingEditor::GetSelectionHeight(float& OutTop, float& OutBottom) const
{
	OutTop = -FLT_MAX;
	OutBottom = FLT_MAX;
	const bool bUseSelection = bPreviewValid && Preview.Selected.Contains(true);
	for (int32 Vertex = 0; Vertex < CookMesh.Vertices.Num(); ++Vertex)
	{
		if (bUseSelection && !Preview.Selected[Vertex])
		{
			continue;
		}
		OutTop = FMath::Max(OutTop, CookMesh.Vertices[Vertex].Position.Z);
		OutBottom = FMath::Min(OutBottom, CookMesh.Vertices[Vertex].Position.Z);
	}
	if (OutTop < OutBottom)
	{
		OutTop = 100.0f;
		OutBottom = 0.0f;
	}
}

FChiffonMaskLayer FChiffonSettingEditor::MakeDefaultLayer(EChiffonMaskSource Source) const
{
	FChiffonMaskLayer Layer;
	Layer.Source = Source;
	Layer.Blend = EChiffonMaskBlend::Multiply;
	Layer.Strength = 1.0f;
	switch (Source)
	{
	case EChiffonMaskSource::Height:
	{
		// Pinned at the top of the simulated part, free from 60% of its height down.
		float Top, Bottom;
		GetSelectionHeight(Top, Bottom);
		Layer.RangeMin = Top;
		Layer.RangeMax = Top - 0.6f * FMath::Max(Top - Bottom, 1.0f);
		break;
	}
	case EChiffonMaskSource::BoundaryDistance:
		Layer.RangeMin = 0.0f;
		Layer.RangeMax = 10.0f;
		break;
	case EChiffonMaskSource::PieceRoot:
		// Only adds pinning: 0 at the root of every piece, the other layers' result from 3 cm on.
		Layer.Blend = EChiffonMaskBlend::Minimum;
		Layer.RangeMin = 0.0f;
		Layer.RangeMax = 3.0f;
		break;
	case EChiffonMaskSource::BoneDistance:
		Layer.RangeMin = 0.0f;
		Layer.RangeMax = 30.0f;
		Layer.BoneNames = Setting ? Setting->SelectionBones : TArray<FName>();
		break;
	case EChiffonMaskSource::SkinWeight:
		Layer.WeightMin = 0.0f;
		Layer.WeightMax = 1.0f;
		Layer.BoneNames = Setting ? Setting->SelectionBones : TArray<FName>();
		break;
	case EChiffonMaskSource::BodyDistance:
		Layer.RangeMin = 0.0f;
		Layer.RangeMax = 5.0f;
		break;
	default:
		break;
	}
	return Layer;
}

void FChiffonSettingEditor::SetPresetLayer(EChiffonMaskSource Source, bool bEnabled)
{
	if (!Setting || Source == EChiffonMaskSource::VertexColor || (FindLayer(Source) != INDEX_NONE) == bEnabled)
	{
		return;
	}
	const FScopedTransaction Transaction(bEnabled ? LOCTEXT("AddPresetLayer", "Add Chiffon Mask Preset") : LOCTEXT("RemovePresetLayer", "Remove Chiffon Mask Preset"));
	Setting->Modify();
	if (bEnabled)
	{
		// Painted layers are evaluated last anyway; keep them at the bottom of the list too.
		const int32 PaintIndex = FindPaintLayer();
		Setting->MaskLayers.Insert(MakeDefaultLayer(Source), PaintIndex == INDEX_NONE ? Setting->MaskLayers.Num() : PaintIndex);
	}
	else
	{
		Setting->MaskLayers.RemoveAll([Source](const FChiffonMaskLayer& Layer) { return Layer.Source == Source; });
	}
	NotifySettingEdited();
}

void FChiffonSettingEditor::ApplyTemplate(EChiffonMaskTemplate Template)
{
	if (!Setting)
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("ApplyTemplate", "Apply Chiffon Mask Template"));
	Setting->Modify();
	float Top, Bottom;
	GetSelectionHeight(Top, Bottom);
	const float Height = FMath::Max(Top - Bottom, 1.0f);
	TArray<FChiffonMaskLayer> Layers;
	float Start = 1.0f;
	switch (Template)
	{
	case EChiffonMaskTemplate::Skirt:
		Layers.Add(MakeDefaultLayer(EChiffonMaskSource::Height));
		break;
	case EChiffonMaskTemplate::LongCloth:
	{
		FChiffonMaskLayer Layer = MakeDefaultLayer(EChiffonMaskSource::Height);
		Layer.RangeMax = Top - 0.25f * Height;
		Layers.Add(Layer);
		break;
	}
	case EChiffonMaskTemplate::FreeEdges:
	{
		FChiffonMaskLayer Layer = MakeDefaultLayer(EChiffonMaskSource::BoundaryDistance);
		Layer.RangeMin = 3.0f;
		Layer.RangeMax = 0.0f;
		Layers.Add(Layer);
		break;
	}
	case EChiffonMaskTemplate::StayNearBody:
		Layers.Add(MakeDefaultLayer(EChiffonMaskSource::BodyDistance));
		break;
	case EChiffonMaskTemplate::AllPinned:
		Start = 0.0f;
		break;
	default:
		break;
	}
	// Painted layers (and their vertex colors) stay; everything else is replaced.
	for (const FChiffonMaskLayer& Layer : Setting->MaskLayers)
	{
		if (Layer.Source == EChiffonMaskSource::VertexColor)
		{
			Layers.Add(Layer);
		}
	}
	Setting->InitialMask = Start;
	Setting->MaskLayers = MoveTemp(Layers);
	// A Replace painted layer would hide the template completely.
	if (!NeutralizePaint(false))
	{
		NotifySettingEdited();
	}
}

bool FChiffonSettingEditor::NeutralizePaint(bool bAlways)
{
	const int32 Index = FindPaintLayer();
	if (!bMeshValid || Index == INDEX_NONE)
	{
		return false;
	}
	FChiffonMaskLayer& Layer = Setting->MaskLayers[Index];
	if (!bAlways && Layer.Blend != EChiffonMaskBlend::Override)
	{
		return false;
	}
	Setting->Modify();
	if (Layer.Blend == EChiffonMaskBlend::Override)
	{
		// A Replace layer hides every preset change; Multiply by 1 has no effect and follows the presets.
		Layer.Blend = EChiffonMaskBlend::Multiply;
	}
	const float Neutral = Layer.Blend == EChiffonMaskBlend::Maximum ? 0.0f : 1.0f;
	AlignPaint(Layer, Neutral);
	for (float& Value : Layer.PaintValues)
	{
		Value = Neutral;
	}
	NotifySettingEdited();
	return true;
}

FReply FChiffonSettingEditor::ResetPaintToNeutral()
{
	const int32 Layer = FindPaintLayer();
	if (!bMeshValid || Layer == INDEX_NONE)
	{
		return FReply::Handled();
	}
	const FScopedTransaction Transaction(LOCTEXT("ResetPaint", "Reset Chiffon Mask Painting"));
	Setting->Modify();
	NeutralizePaint(true);
	return FReply::Handled();
}

FReply FChiffonSettingEditor::StartPaintFromPresets()
{
	if (!bMeshValid || !bPreviewValid || !Setting)
	{
		return FReply::Handled();
	}
	const FScopedTransaction Transaction(LOCTEXT("PaintFromPresets", "Start Chiffon Mask Painting From Presets"));
	Setting->Modify();
	// Copy the preset result first: changing the layers below recomputes Preview.
	const TArray<float> PresetValues = Preview.Preset;
	const TArray<bool> Selected = Preview.Selected;
	int32 Index = FindPaintLayer();
	if (Index == INDEX_NONE)
	{
		FChiffonMaskLayer NewLayer;
		NewLayer.Source = EChiffonMaskSource::VertexColor;
		Index = Setting->MaskLayers.Add(NewLayer);
	}
	FChiffonMaskLayer& Layer = Setting->MaskLayers[Index];
	// Replace, so the painted copy is the result instead of being applied on top of the presets a second time.
	Layer.Blend = EChiffonMaskBlend::Override;
	Layer.Strength = 1.0f;
	Layer.bInvert = false;
	Layer.bEnabled = true;
	AlignPaint(Layer, 1.0f);
	for (int32 Vertex = 0; Vertex < Layer.PaintValues.Num() && Vertex < PresetValues.Num(); ++Vertex)
	{
		if (Selected[Vertex])
		{
			Layer.PaintValues[Vertex] = PresetValues[Vertex];
		}
	}
	SelectedLayer = Index;
	NotifySettingEdited();
	RefreshLayerList();
	return FReply::Handled();
}

FReply FChiffonSettingEditor::FixUnpinnedPieces()
{
	if (!Setting)
	{
		return FReply::Handled();
	}
	const FScopedTransaction Transaction(LOCTEXT("FixUnpinnedTransaction", "Pin Chiffon Pieces At Their Roots"));
	Setting->Modify();
	const int32 Index = FindLayer(EChiffonMaskSource::PieceRoot);
	if (Index == INDEX_NONE)
	{
		// Painted layers are evaluated last anyway; keep them at the bottom of the list too.
		const int32 PaintIndex = FindPaintLayer();
		Setting->MaskLayers.Insert(MakeDefaultLayer(EChiffonMaskSource::PieceRoot), PaintIndex == INDEX_NONE ? Setting->MaskLayers.Num() : PaintIndex);
	}
	else
	{
		FChiffonMaskLayer& Layer = Setting->MaskLayers[Index];
		Layer.Blend = EChiffonMaskBlend::Minimum;
		Layer.Strength = 1.0f;
		Layer.bInvert = false;
		// The root (distance 0) must map to 0.
		if (Layer.RangeMax <= Layer.RangeMin || Layer.RangeMin < 0.0f)
		{
			Layer.RangeMin = 0.0f;
			Layer.RangeMax = 3.0f;
		}
	}
	NotifySettingEdited();
	return FReply::Handled();
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildTemplateMenu()
{
	FMenuBuilder Menu(true, nullptr);
	auto Add = [this, &Menu](EChiffonMaskTemplate Template, const FText& Label, const FText& ToolTip)
	{
		Menu.AddMenuEntry(Label, ToolTip, FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([this, Template]() { ApplyTemplate(Template); })));
	};
	Add(EChiffonMaskTemplate::Skirt, LOCTEXT("TemplateSkirt", "Skirt"),
		LOCTEXT("TemplateSkirtTip", "Pinned at the top of the simulated part, free from 60% of its height down."));
	Add(EChiffonMaskTemplate::LongCloth, LOCTEXT("TemplateLong", "Cape / Long Cloth"),
		LOCTEXT("TemplateLongTip", "Pinned only near the top, free from 25% of the height down."));
	Add(EChiffonMaskTemplate::FreeEdges, LOCTEXT("TemplateEdges", "Frills / Free Edges"),
		LOCTEXT("TemplateEdgesTip", "Open edges are free; 3 cm or more inside the edge is pinned."));
	Add(EChiffonMaskTemplate::StayNearBody, LOCTEXT("TemplateBody", "Stay Near Body"),
		LOCTEXT("TemplateBodyTip", "Pinned where the cloth touches the body mesh, free from 5 cm away. Needs a body mesh in the cook cache."));
	Add(EChiffonMaskTemplate::AllFree, LOCTEXT("TemplateFree", "All Free"),
		LOCTEXT("TemplateFreeTip", "No preset layers; every simulated vertex is free. Paint to pin."));
	Add(EChiffonMaskTemplate::AllPinned, LOCTEXT("TemplatePinned", "All Pinned"),
		LOCTEXT("TemplatePinnedTip", "Start value 0: everything is pinned. Paint with Maximum or Replace to free parts."));
	return Menu.MakeWidget();
}

FReply FChiffonSettingEditor::FillPaint()
{
	if (!bMeshValid || !IsPaintLayerSelected())
	{
		return FReply::Handled();
	}
	const FScopedTransaction Transaction(LOCTEXT("FillPaint", "Fill Chiffon Mask"));
	Setting->Modify();
	FChiffonMaskLayer& Layer = Setting->MaskLayers[SelectedLayer];
	AlignPaint(Layer, BrushValue);
	for (float& Value : Layer.PaintValues)
	{
		Value = BrushValue;
	}
	NotifySettingEdited();
	return FReply::Handled();
}

int32 FChiffonSettingEditor::FindPaintLayer() const
{
	if (!Setting)
	{
		return INDEX_NONE;
	}
	if (Setting->MaskLayers.IsValidIndex(SelectedLayer) && Setting->MaskLayers[SelectedLayer].Source == EChiffonMaskSource::VertexColor)
	{
		return SelectedLayer;
	}
	return Setting->MaskLayers.IndexOfByPredicate([](const FChiffonMaskLayer& Layer) { return Layer.Source == EChiffonMaskSource::VertexColor; });
}

bool FChiffonSettingEditor::IsPaintLayerSelected() const
{
	return Setting && Setting->MaskLayers.IsValidIndex(SelectedLayer) && Setting->MaskLayers[SelectedLayer].Source == EChiffonMaskSource::VertexColor;
}

bool FChiffonSettingEditor::AlignPaint(FChiffonMaskLayer& Layer, float Unpainted) const
{
	const int32 NumVertices = CookMesh.Vertices.Num();
	bool bAligned = Layer.PaintValues.Num() == NumVertices && Layer.PaintPositions.Num() == NumVertices;
	for (int32 Vertex = 0; bAligned && Vertex < NumVertices; ++Vertex)
	{
		bAligned = Layer.PaintPositions[Vertex] == CookMesh.Vertices[Vertex].Position;
	}
	if (bAligned) return false;
	TArray<float> Values;
	int32 Unmatched = 0;
	if (!FChiffonCooker::ResolvePaint(CookMesh, Layer, Values, Unmatched))
	{
		Values.Init(Unpainted, NumVertices);
	}
	Layer.PaintValues = MoveTemp(Values);
	Layer.PaintPositions.SetNum(NumVertices);
	for (int32 Vertex = 0; Vertex < NumVertices; ++Vertex)
	{
		Layer.PaintPositions[Vertex] = CookMesh.Vertices[Vertex].Position;
	}
	return true;
}

void FChiffonSettingEditor::RefreshLayerList()
{
	const int32 Num = Setting ? Setting->MaskLayers.Num() : 0;
	if (LayerItems.Num() != Num)
	{
		LayerItems.Reset();
		for (int32 Index = 0; Index < Num; ++Index)
		{
			LayerItems.Add(MakeShared<int32>(Index));
		}
	}
	SelectedLayer = FMath::Min(SelectedLayer, Num - 1);
	if (SoloLayer >= Num)
	{
		SoloLayer = INDEX_NONE;
		if (View == EChiffonMaskView::Layer)
		{
			View = EChiffonMaskView::FinalMask;
		}
	}
	if (LayerList)
	{
		LayerList->RequestListRefresh();
		if (LayerItems.IsValidIndex(SelectedLayer))
		{
			LayerList->SetSelection(LayerItems[SelectedLayer], ESelectInfo::Direct);
		}
		else
		{
			LayerList->ClearSelection();
		}
	}
	// Rebuilding the details while one of its sliders is dragged would end the drag: only when another layer is shown.
	const int32 Key = Num * 1000 + (SelectedLayer + 1) * 10 + (Setting && Setting->MaskLayers.IsValidIndex(SelectedLayer) ? int32(Setting->MaskLayers[SelectedLayer].Source) : 9);
	if (LayerDetails && Key != ShownLayerKey)
	{
		ShownLayerKey = Key;
		LayerDetails->ForceRefresh();
	}
}

void FChiffonSettingEditor::SelectLayer(int32 Index)
{
	if (Index == SelectedLayer)
	{
		return;
	}
	if (bStroking)
	{
		EndStroke();
	}
	SelectedLayer = Index;
	RefreshLayerList();
}

void FChiffonSettingEditor::AddLayer(EChiffonMaskSource Source)
{
	if (!Setting)
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("AddLayer", "Add Chiffon Pin Layer"));
	Setting->Modify();
	FChiffonMaskLayer Layer = MakeDefaultLayer(Source);
	if (Source == EChiffonMaskSource::VertexColor && bMeshValid)
	{
		// Multiply by 1: no effect until painted.
		AlignPaint(Layer, 1.0f);
	}
	SelectedLayer = Setting->MaskLayers.Add(Layer);
	NotifySettingEdited();
	RefreshLayerList();
}

void FChiffonSettingEditor::RemoveLayer(int32 Index)
{
	if (!Setting || !Setting->MaskLayers.IsValidIndex(Index))
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("RemoveLayer", "Remove Chiffon Pin Layer"));
	Setting->Modify();
	Setting->MaskLayers.RemoveAt(Index);
	SelectedLayer = SelectedLayer > Index ? SelectedLayer - 1 : SelectedLayer;
	SoloLayer = SoloLayer == Index ? INDEX_NONE : SoloLayer > Index ? SoloLayer - 1 : SoloLayer;
	if (SoloLayer == INDEX_NONE && View == EChiffonMaskView::Layer)
	{
		View = EChiffonMaskView::FinalMask;
	}
	ShownLayerKey = INDEX_NONE;
	NotifySettingEdited();
	RefreshLayerList();
}

void FChiffonSettingEditor::MoveLayer(int32 From, int32 InsertBefore)
{
	if (!Setting || !Setting->MaskLayers.IsValidIndex(From) || InsertBefore == From || InsertBefore == From + 1)
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("MoveLayer", "Move Chiffon Pin Layer"));
	Setting->Modify();
	const FChiffonMaskLayer Moved = Setting->MaskLayers[From];
	Setting->MaskLayers.RemoveAt(From);
	const int32 To = FMath::Clamp(InsertBefore > From ? InsertBefore - 1 : InsertBefore, 0, Setting->MaskLayers.Num());
	Setting->MaskLayers.Insert(Moved, To);
	// Selection and solo follow their layers.
	auto Follow = [From, To](int32 Index)
	{
		if (Index == From) return To;
		if (From < Index && Index <= To) return Index - 1;
		if (To <= Index && Index < From) return Index + 1;
		return Index;
	};
	SelectedLayer = Follow(SelectedLayer);
	SoloLayer = SoloLayer == INDEX_NONE ? INDEX_NONE : Follow(SoloLayer);
	ShownLayerKey = INDEX_NONE;
	NotifySettingEdited();
	RefreshLayerList();
}

void FChiffonSettingEditor::ToggleSolo(int32 Index)
{
	if (View == EChiffonMaskView::Layer && SoloLayer == Index)
	{
		SoloLayer = INDEX_NONE;
		SetView(EChiffonMaskView::FinalMask);
	}
	else
	{
		SoloLayer = Index;
		SetView(EChiffonMaskView::Layer);
	}
}

FReply FChiffonSettingEditor::ImportPaintFromVertexColors()
{
	if (!bMeshValid || !IsPaintLayerSelected())
	{
		return FReply::Handled();
	}
	const FScopedTransaction Transaction(LOCTEXT("ImportPaint", "Import Chiffon Painted Values"));
	Setting->Modify();
	FChiffonCooker::ImportPaintFromColors(CookMesh, ImportChannel, Setting->MaskLayers[SelectedLayer]);
	NotifySettingEdited();
	return FReply::Handled();
}

TSharedRef<ITableRow> FChiffonSettingEditor::MakeLayerRow(TSharedPtr<int32> Item, const TSharedRef<STableViewBase>& Owner)
{
	const int32 Index = *Item;
	auto Layer = [this, Index]() -> FChiffonMaskLayer* { return Setting && Setting->MaskLayers.IsValidIndex(Index) ? &Setting->MaskLayers[Index] : nullptr; };
	auto Name = [Layer]()
	{
		const FChiffonMaskLayer* Found = Layer();
		return Found ? StaticEnum<EChiffonMaskSource>()->GetDisplayNameTextByValue(int64(Found->Source)) : FText::GetEmpty();
	};
	return SNew(STableRow<TSharedPtr<int32>>, Owner)
		.OnDragDetected_Lambda([Index, Name](const FGeometry&, const FPointerEvent& Event)
		{
			if (!Event.IsMouseButtonDown(EKeys::LeftMouseButton))
			{
				return FReply::Unhandled();
			}
			return FReply::Handled().BeginDragDrop(FChiffonRowDragOp::Make(Index, Name()));
		})
		.OnCanAcceptDrop_Lambda([](const FDragDropEvent& Event, EItemDropZone Zone, TSharedPtr<int32>)
		{
			const TSharedPtr<FChiffonRowDragOp> Operation = Event.GetOperationAs<FChiffonRowDragOp>();
			return Operation.IsValid() && !Operation->bSwing
				? TOptional<EItemDropZone>(Zone == EItemDropZone::OntoItem ? EItemDropZone::BelowItem : Zone) : TOptional<EItemDropZone>();
		})
		.OnAcceptDrop_Lambda([this, Index](const FDragDropEvent& Event, EItemDropZone Zone, TSharedPtr<int32>)
		{
			const TSharedPtr<FChiffonRowDragOp> Operation = Event.GetOperationAs<FChiffonRowDragOp>();
			if (Operation.IsValid() && !Operation->bSwing)
			{
				MoveLayer(Operation->Index, Zone == EItemDropZone::AboveItem ? Index : Index + 1);
				return FReply::Handled();
			}
			return FReply::Unhandled();
		})
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2, 0, 4, 0)
			[
				SNew(SImage).Image(FAppStyle::GetBrush(TEXT("Icons.DragHandle"))).ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.ToolTipText(LOCTEXT("LayerDragTip", "Drag to change the order of the layers."))
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), TEXT("SimpleButton")).ContentPadding(FMargin(2))
				.ToolTipText(LOCTEXT("LayerSoloTip", "Shows only this layer's own value in the preview. Click again to go back to the final mask."))
				.OnClicked_Lambda([this, Index]() { ToggleSolo(Index); return FReply::Handled(); })
				[
					SNew(SImage)
					.Image_Lambda([this, Index]() { return FAppStyle::GetBrush(View == EChiffonMaskView::Layer && SoloLayer == Index ? TEXT("Icons.Visible") : TEXT("Icons.Hidden")); })
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2, 0)
			[
				SNew(SCheckBox)
				.ToolTipText(LOCTEXT("LayerEnabledTip", "Off = this layer is skipped."))
				.IsChecked_Lambda([Layer]() { const FChiffonMaskLayer* Found = Layer(); return Found && Found->bEnabled ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this, Layer](ECheckBoxState State)
				{
					if (FChiffonMaskLayer* Found = Layer())
					{
						const FScopedTransaction Transaction(LOCTEXT("SetLayerEnabled", "Turn Chiffon Pin Layer On Or Off"));
						Setting->Modify();
						Found->bEnabled = State == ECheckBoxState::Checked;
						NotifySettingEdited();
					}
				})
			]
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(4, 0)
			[
				SNew(STextBlock).Text_Lambda(Name)
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SBox).WidthOverride(120.0f)
				[
					SNew(SEnumComboBox, StaticEnum<EChiffonMaskBlend>())
					.ToolTipText(LOCTEXT("LayerBlendTip", "How this layer combines with the result of the layers above it. Multiply: pins add up. Minimum: only pins more. Maximum: only frees more. Replace: this layer alone."))
					.CurrentValue_Lambda([Layer]() { const FChiffonMaskLayer* Found = Layer(); return Found ? int32(Found->Blend) : 0; })
					.OnEnumSelectionChanged_Lambda([this, Layer](int32 Value, ESelectInfo::Type)
					{
						FChiffonMaskLayer* Found = Layer();
						if (!Found || int32(Found->Blend) == Value)
						{
							return;
						}
						const FScopedTransaction Transaction(LOCTEXT("SetPresetBlend", "Change Chiffon Mask Combine"));
						Setting->Modify();
						Found->Blend = EChiffonMaskBlend(Value);
						NotifySettingEdited();
					})
				]
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), TEXT("SimpleButton")).ContentPadding(FMargin(2))
				.ToolTipText(LOCTEXT("LayerRemoveTip", "Removes this layer. Ctrl+Z brings it back."))
				.OnClicked_Lambda([this, Index]() { RemoveLayer(Index); return FReply::Handled(); })
				[
					SNew(SImage).Image(FAppStyle::GetBrush(TEXT("Icons.Delete"))).ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
		];
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildAddLayerMenu()
{
	FMenuBuilder Menu(true, nullptr);
	const UEnum* Sources = StaticEnum<EChiffonMaskSource>();
	Menu.BeginSection(NAME_None, LOCTEXT("AddLayerSection", "Add Layer"));
	for (const EChiffonMaskSource Source : { EChiffonMaskSource::Height, EChiffonMaskSource::PieceRoot, EChiffonMaskSource::BoundaryDistance, EChiffonMaskSource::BoneDistance,
		EChiffonMaskSource::SkinWeight, EChiffonMaskSource::BodyDistance, EChiffonMaskSource::Section, EChiffonMaskSource::VertexColor })
	{
		Menu.AddMenuEntry(Sources->GetDisplayNameTextByValue(int64(Source)), Sources->GetToolTipTextByIndex(Sources->GetIndexByValue(int64(Source))), FSlateIcon(),
			FUIAction(FExecuteAction::CreateSP(this, &FChiffonSettingEditor::AddLayer, Source)));
	}
	Menu.EndSection();
	return Menu.MakeWidget();
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildBrushPanel()
{
	return SNew(SVerticalBox)
		.Visibility_Lambda([this]() { return IsPaintLayerSelected() ? EVisibility::Visible : EVisibility::Collapsed; })
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 4)[MakeHeading(LOCTEXT("BrushHeading", "Paint"))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(SCheckBox)
			.IsEnabled_Lambda([this]() { return bMeshValid && !IsMotionPreview(); })
			.ToolTipText(LOCTEXT("PaintModeTip", "Left drag in the preview paints the selected layer. Painting works in the reference pose."))
			.IsChecked_Lambda([this]() { return bPaintMode ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bPaintMode = State == ECheckBoxState::Checked; RedrawPreview(); })
			[SNew(STextBlock).Text(LOCTEXT("PaintMode", "Paint in the preview"))]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(SSegmentedControl<EChiffonBrushMode>)
			.Value_Lambda([this]() { return BrushMode; })
			.OnValueChanged_Lambda([this](EChiffonBrushMode Mode) { BrushMode = Mode; })
			+ SSegmentedControl<EChiffonBrushMode>::Slot(EChiffonBrushMode::Paint).Text(LOCTEXT("BrushPaint", "Paint"))
				.ToolTip(LOCTEXT("BrushPaintTip", "Moves values toward Brush Value."))
			+ SSegmentedControl<EChiffonBrushMode>::Slot(EChiffonBrushMode::Smooth).Text(LOCTEXT("BrushSmooth", "Smooth"))
				.ToolTip(LOCTEXT("BrushSmoothTip", "Averages values with neighboring vertices."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)[MakeSpinRow(LOCTEXT("BrushValue", "Brush Value"),
			LOCTEXT("BrushValueTip", "0 = pinned, 1 = free. Hold Shift to paint the opposite value."), 0.0f, 1.0f, &BrushValue)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)[MakeSpinRow(LOCTEXT("BrushRadius", "Brush Radius (cm)"),
			LOCTEXT("BrushRadiusTip", "Radius in reference-pose centimeters. [ and ] change it in the preview."), 0.2f, 200.0f, &BrushRadius)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)[MakeSpinRow(LOCTEXT("BrushStrength", "Brush Strength"),
			LOCTEXT("BrushStrengthTip", "How much one dab moves the value."), 0.0f, 1.0f, &BrushStrength)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 2)
		[
			SNew(SWrapBox).UseAllottedSize(true)
			+ SWrapBox::Slot().Padding(FMargin(0, 2, 4, 2))
			[
				SNew(SButton).Text(LOCTEXT("Fill", "Fill With Brush Value")).OnClicked_Raw(this, &FChiffonSettingEditor::FillPaint)
			]
			+ SWrapBox::Slot().Padding(FMargin(0, 2, 4, 2))
			[
				SNew(SButton).Text(LOCTEXT("ResetNeutral", "Reset To Neutral"))
				.ToolTipText(LOCTEXT("ResetNeutralTip", "Sets every painted value so that painting has no effect (1 for Multiply and Minimum, 0 for Maximum; a Replace layer is switched to Multiply). The mask becomes the preset result."))
				.OnClicked_Raw(this, &FChiffonSettingEditor::ResetPaintToNeutral)
			]
			+ SWrapBox::Slot().Padding(FMargin(0, 2, 4, 2))
			[
				SNew(SButton).Text(LOCTEXT("FromPresets", "Start From Presets"))
				.ToolTipText(LOCTEXT("FromPresetsTip", "Copies the preset result into the painted values and sets the painted layer to Replace, so you can touch up the preset shape by hand."))
				.IsEnabled_Lambda([this]() { return bPreviewValid; })
				.OnClicked_Raw(this, &FChiffonSettingEditor::StartPaintFromPresets)
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(SHorizontalBox)
			.ToolTipText(LOCTEXT("ImportPaintTip", "Replaces the painted values of this layer with one channel of the mesh's vertex colors (black = pinned, white = free), for values painted in another tool."))
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 4, 0)
			[
				SNew(SButton).Text(LOCTEXT("ImportPaint", "Import From Vertex Colors"))
				.IsEnabled_Lambda([this]() { return bMeshValid && CookMesh.bHasColors; })
				.OnClicked_Raw(this, &FChiffonSettingEditor::ImportPaintFromVertexColors)
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SBox).WidthOverride(90.0f)
				[
					SNew(SEnumComboBox, StaticEnum<EChiffonColorChannel>())
					.CurrentValue_Lambda([this]() { return int32(ImportChannel); })
					.OnEnumSelectionChanged_Lambda([this](int32 Value, ESelectInfo::Type) { ImportChannel = EChiffonColorChannel(Value); })
				]
			]
		];
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildPinPanel()
{
	FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	FDetailsViewArgs Args;
	Args.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	Args.bHideSelectionTip = true;
	Args.bAllowSearch = false;
	Args.bShowOptions = false;
	LayerDetails = PropertyModule.CreateDetailView(Args);
	LayerDetails->RegisterInstancedCustomPropertyLayout(UChiffonSetting::StaticClass(), FOnGetDetailCustomizationInstance::CreateLambda([this]()
	{
		return MakeShared<FChiffonLayerDetails>([this]() { return SelectedLayer; });
	}));
	LayerDetails->SetObject(Setting);

	SAssignNew(LayerList, SListView<TSharedPtr<int32>>)
		.ListItemsSource(&LayerItems)
		.SelectionMode(ESelectionMode::Single)
		.OnGenerateRow_Raw(this, &FChiffonSettingEditor::MakeLayerRow)
		.OnSelectionChanged_Lambda([this](TSharedPtr<int32> Item, ESelectInfo::Type Info)
		{
			if (Info != ESelectInfo::Direct && Item)
			{
				SelectLayer(*Item);
			}
		});
	RefreshLayerList();

	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)[MakeHeading(LOCTEXT("LayersHeading", "Pin Layers"))]
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 4, 0)
			[
				SNew(SComboButton)
				.IsEnabled_Lambda([this]() { return Setting != nullptr; })
				.ToolTipText(LOCTEXT("TemplateButtonTip", "Replaces the start value and all preset layers with a template. Painted layers are kept, except that a Replace painted layer is reset to neutral. Ctrl+Z undoes it."))
				.ButtonContent()[SNew(STextBlock).Text(LOCTEXT("TemplateButton", "Reset To Template"))]
				.OnGetMenuContent_Raw(this, &FChiffonSettingEditor::BuildTemplateMenu)
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SComboButton)
				.IsEnabled_Lambda([this]() { return Setting != nullptr; })
				.ButtonContent()[SNew(STextBlock).Text(LOCTEXT("AddLayerButton", "Add Layer"))]
				.OnGetMenuContent_Raw(this, &FChiffonSettingEditor::BuildAddLayerMenu)
			]
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SBorder).BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.DarkGroupBorder"))).Padding(2.0f)[LayerList.ToSharedRef()]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
		[
			SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Text(LOCTEXT("LayerOrderHint", "Layers combine from top to bottom, starting from the start value. Painted layers always come after the others. 0 = pinned, 1 = free."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 0)[LayerDetails.ToSharedRef()]
		+ SVerticalBox::Slot().AutoHeight()[BuildBrushPanel()];
}

#undef LOCTEXT_NAMESPACE
