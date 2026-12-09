#pragma once

// Shared by the ChiffonSettingEditor*.cpp files only.
#include "ChiffonSettingEditor.h"
#include "MeshAdapter.h"
#include "Spatial/MeshAABBTree3.h"
#include "Spatial/PointHashGrid3.h"
#include "ChiffonAutomationLibrary.h"
#include "ChiffonDeformerInstance.h"
#include "AdvancedPreviewScene.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Animation/AnimationAsset.h"
#include "Animation/Skeleton.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "CanvasTypes.h"
#include "CanvasItem.h"
#include "ChiffonCookCache.h"
#include "ChiffonDeformer.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "IDetailCustomization.h"
#include "Input/DragAndDrop.h"
#include "PropertyHandle.h"
#include "ChiffonSetting.h"
#include "ContentBrowserModule.h"
#include "IContentBrowserSingleton.h"
#include "ChiffonSettingDetails.h"
#include "Components/SkeletalMeshComponent.h"
#include "Editor.h"
#include "EditorViewportClient.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkinnedAssetCommon.h"
#include "IDetailsView.h"
#include "ImageUtils.h"
#include "Misc/FileHelper.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionVertexColor.h"
#include "MeshDescription.h"
#include "Misc/MessageDialog.h"
#include "Misc/SecureHash.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "PrimitiveDrawingUtils.h"
#include "ProceduralMeshComponent.h"
#include "PropertyCustomizationHelpers.h"
#include "PropertyEditorModule.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "SEditorViewport.h"
#include "ToolMenus.h"
#include "ViewportToolbar/UnrealEdViewportToolbar.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Widgets/SOverlay.h"
#include "EditorFontGlyphs.h"
#include "SceneView.h"
#include "ScopedTransaction.h"
#include "SkeletalMeshTypes.h"
#include "StaticMeshAttributes.h"
#include "Styling/AppStyle.h"
#include "UObject/UObjectIterator.h"
#include "Widgets/Docking/SDockTab.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "SEnumCombo.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Input/SSlider.h"
#include "Application/ThrottleManager.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/Views/STableRow.h"
#include "Widgets/SWindow.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/SInlineEditableTextBlock.h"
#include "Widgets/Text/STextBlock.h"

/** 0 = pinned (blue) ... 1 = free (red), through cyan, green and yellow. */
inline FLinearColor MaskColor(float Value)
{
	const float Hue = (1.0f - FMath::Clamp(Value, 0.0f, 1.0f)) * 240.0f;
	return FLinearColor(Hue, 0.85f, 1.0f).HSVToLinearRGB();
}

class FChiffonSettingViewportClient : public FEditorViewportClient
{
public:
	FChiffonSettingViewportClient(TWeakPtr<FChiffonSettingEditor> InEditor, FAdvancedPreviewScene* InScene, const TWeakPtr<SEditorViewport>& InWidget)
		: FEditorViewportClient(nullptr, InScene, InWidget)
		, Editor(InEditor)
	{
		SetRealtime(true);
		ViewFOV = FOVAngle = 45.0f;
		// Front three-quarter view for models facing +X as well as +Y.
		SetViewLocation(FVector(250.0, 150.0, 100.0));
		SetViewRotation(FRotator(-10.0, -150.0, 0.0));
	}

	virtual void Tick(float DeltaSeconds) override
	{
		FEditorViewportClient::Tick(DeltaSeconds);
		// Like the static mesh editor: the preview world must tick so components send their render updates.
		if (!GIntraFrameDebuggingGameThread && PreviewScene)
		{
			const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin();
			if (Pinned)
			{
				Pinned->TickPreview(DeltaSeconds);
				if (PendingHover.IsSet())
				{
					const FIntPoint Pixel = PendingHover.GetValue();
					UpdateHover(Pixel.X, Pixel.Y);
				}
			}
			PreviewScene->GetWorld()->Tick(LEVELTICK_All, DeltaSeconds);
			// Play In Editor turns realtime off for every editor viewport; keep drawing while the preview moves.
			if (Pinned && Pinned->IsMotionPreview() && !IsRealtime())
			{
				Invalidate();
			}
		}
	}

	virtual void Draw(const FSceneView* View, FPrimitiveDrawInterface* PDI) override
	{
		FEditorViewportClient::Draw(View, PDI);
		if (const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin())
		{
			Pinned->DrawOverlay(PDI);
		}
	}

	virtual void DrawCanvas(FViewport& InViewport, FSceneView& View, FCanvas& Canvas) override
	{
		FEditorViewportClient::DrawCanvas(InViewport, View, Canvas);
		if (const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin())
		{
			Pinned->DrawHud(Canvas, InViewport);
		}
	}

	virtual bool InputKey(const FInputKeyEventArgs& EventArgs) override
	{
		const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin();
		if (Pinned && Pinned->IsRangeStrokeActive())
		{
			if (EventArgs.Key == EKeys::LeftMouseButton && EventArgs.Event == IE_Released)
			{
				TraceRangeStroke(Viewport->GetMouseX(), Viewport->GetMouseY());
				Pinned->EndRangeStroke();
				return true;
			}
			if (IsAltPressed() || EventArgs.Key == EKeys::RightMouseButton) Pinned->EndRangeStroke();
		}
		const bool bWheel = EventArgs.Key == EKeys::MouseScrollUp || EventArgs.Key == EKeys::MouseScrollDown;
		if (bWheel && EventArgs.Event == IE_Pressed)
			bWindWheel = Pinned && Pinned->IsWindArrowVisible() && !IsAltPressed() && !Viewport->KeyState(EKeys::RightMouseButton);
		if (bWheel && bWindWheel) return true;
		const bool bReleaseDrag = WindDragPixel.IsSet() && EventArgs.Key == EKeys::LeftMouseButton && EventArgs.Event == IE_Released;
		const bool bEscapeWind = Pinned && Pinned->IsWindArrowVisible() && EventArgs.Key == EKeys::Escape && EventArgs.Event == IE_Pressed;
		if (bReleaseDrag || bEscapeWind)
		{
			if (bReleaseDrag) UpdateWindDrag(Viewport->GetMouseX(), Viewport->GetMouseY());
			if (WindDragPixel.IsSet()) Viewport->CaptureMouse(false);
			WindDragPixel.Reset();
			if (Pinned) Pinned->SetWindEditing(false);
			return true;
		}
		if (Pinned && Pinned->IsWindArrowVisible() && EventArgs.Key == EKeys::LeftMouseButton && EventArgs.Event == IE_Pressed &&
			!IsAltPressed() && !Viewport->KeyState(EKeys::RightMouseButton))
		{
			WindDragPixel = FIntPoint(Viewport->GetMouseX(), Viewport->GetMouseY());
			Viewport->CaptureMouse(true);
			return true;
		}
		if (Pinned && Pinned->IsPickingRange())
		{
			if (EventArgs.Key == EKeys::Escape && EventArgs.Event == IE_Pressed)
			{
				Pinned->CancelRangePick();
				return true;
			}
			if (EventArgs.Key == EKeys::LeftMouseButton && !IsAltPressed() && !Viewport->KeyState(EKeys::RightMouseButton))
			{
				if (EventArgs.Event == IE_Pressed)
				{
					const FIntPoint Pixel(Viewport->GetMouseX(), Viewport->GetMouseY());
					Pinned->BeginRangeStroke(Pixel, IsShiftPressed());
					TraceRangeStroke(Pixel.X, Pixel.Y);
				}
				return true;
			}
		}
		if (Pinned && Pinned->IsGrabbingCloth())
		{
			if (!IsAltPressed() && (EventArgs.Key == EKeys::MouseScrollUp || EventArgs.Key == EKeys::MouseScrollDown))
			{
				if (EventArgs.Event == IE_Pressed) Pinned->AdjustGrabRadius(EventArgs.Key == EKeys::MouseScrollUp ? 1.f : -1.f);
				return true;
			}
			const bool bReleased = EventArgs.Key == EKeys::LeftMouseButton && EventArgs.Event == IE_Released;
			const bool bEscape = EventArgs.Key == EKeys::Escape && EventArgs.Event == IE_Pressed;
			if (bReleased || bEscape || IsAltPressed() || EventArgs.Key == EKeys::RightMouseButton)
			{
				Pinned->EndClothGrab();
				if (bReleased || bEscape) return true;
			}
		}
		if (Pinned && Pinned->IsGrabToolActive() && EventArgs.Key == EKeys::LeftMouseButton && EventArgs.Event == IE_Pressed &&
			!IsAltPressed() && !IsCtrlPressed() && !IsShiftPressed() && !Viewport->KeyState(EKeys::RightMouseButton))
		{
			FVector Origin, Direction, ViewNormal;
			if (GetMouseRay(Viewport->GetMouseX(), Viewport->GetMouseY(), Origin, Direction, ViewNormal) &&
				Pinned->BeginClothGrab(Origin, Direction, ViewNormal))
			{
				Viewport->CaptureMouse(true);
				return true;
			}
		}
		if (Pinned && Pinned->CanPlaceSoftRegion() && IsCtrlPressed() && !IsAltPressed() &&
			EventArgs.Key == EKeys::LeftMouseButton && EventArgs.Event == IE_Pressed)
		{
			UpdateHover(Viewport->GetMouseX(), Viewport->GetMouseY());
			Pinned->PlaceSoftRegionAtHover();
			return true;
		}
		if (Pinned && Pinned->IsBonePickEnabled() && EventArgs.Key == EKeys::LeftMouseButton && EventArgs.Event == IE_Pressed && !IsAltPressed())
		{
			// A click beside the mesh still moves the camera.
			UpdateHover(Viewport->GetMouseX(), Viewport->GetMouseY());
			if (Pinned->PickHoverBone(IsShiftPressed()))
			{
				return true;
			}
		}
		if (Pinned && Pinned->IsPaintEnabled())
		{
			if (EventArgs.Key == EKeys::LeftMouseButton && !IsAltPressed())
			{
				if (EventArgs.Event == IE_Pressed)
				{
					UpdateHover(Viewport->GetMouseX(), Viewport->GetMouseY());
					if (Pinned->BeginStroke(IsShiftPressed()))
					{
						return true;
					}
				}
				else if (EventArgs.Event == IE_Released && Pinned->IsStroking())
				{
					Pinned->EndStroke();
					return true;
				}
			}
			if (EventArgs.Event == IE_Pressed && EventArgs.Key == EKeys::LeftBracket)
			{
				Pinned->ScaleBrush(1.0f / 1.25f);
				return true;
			}
			if (EventArgs.Event == IE_Pressed && EventArgs.Key == EKeys::RightBracket)
			{
				Pinned->ScaleBrush(1.25f);
				return true;
			}
		}
		return FEditorViewportClient::InputKey(EventArgs);
	}

	// Passive hover in this preview uses our mesh ray query. The generic cursor path
	// queries GPU hit proxies and may synchronously read back the viewport.
	virtual EMouseCursor::Type GetCursor(FViewport* InViewport, int32 X, int32 Y) override
	{
		const auto Pinned = Editor.Pin();
		if (WindDragPixel.IsSet() || (Pinned && Pinned->IsGrabbingCloth())) return EMouseCursor::GrabHandClosed;
		if (!IsTracking() && !InViewport->HasMouseCapture() && InViewport->IsCursorVisible())
		{
			return EMouseCursor::Default;
		}
		return FEditorViewportClient::GetCursor(InViewport, X, Y);
	}

	virtual void MouseMove(FViewport* InViewport, int32 X, int32 Y) override
	{
		if (UpdateWindDrag(X, Y)) return;
		if (TraceRangeStroke(X, Y)) return;
		if (UpdateClothDrag(X, Y)) return;
		FEditorViewportClient::MouseMove(InViewport, X, Y);
		const auto Pinned = Editor.Pin();
		if (Pinned && !Pinned->IsMotionPreview()) PendingHover = FIntPoint(X, Y);
	}

	virtual void CapturedMouseMove(FViewport* InViewport, int32 X, int32 Y) override
	{
		const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin();
		if (UpdateWindDrag(X, Y)) return;
		if (TraceRangeStroke(X, Y)) return;
		if (UpdateClothDrag(X, Y)) return;
		if (Pinned && Pinned->IsStroking())
		{
			UpdateHover(X, Y);
			Pinned->ContinueStroke();
			return;
		}
		PendingHover.Reset();
		FEditorViewportClient::CapturedMouseMove(InViewport, X, Y);
	}

	virtual bool InputAxis(const FInputKeyEventArgs& Args) override
	{
		const auto Pinned = Editor.Pin();
		if (bWindWheel && Args.Key == EKeys::MouseWheelAxis)
		{
			bWindWheel = false;
			if (Pinned) Pinned->ScrollWindSpeed(Args.AmountDepressed);
			return true;
		}
		if (WindDragPixel.IsSet() && (Args.Key == EKeys::MouseX || Args.Key == EKeys::MouseY)) return true;
		if (Pinned && Pinned->IsGrabbingCloth() && (Args.Key == EKeys::MouseX || Args.Key == EKeys::MouseY || Args.Key == EKeys::MouseWheelAxis)) return true;
		if (Pinned && Pinned->IsPickingRange() && !IsAltPressed() && Viewport->KeyState(EKeys::LeftMouseButton) &&
			!Viewport->KeyState(EKeys::RightMouseButton) && (Args.Key == EKeys::MouseX || Args.Key == EKeys::MouseY)) return true;
		return FEditorViewportClient::InputAxis(Args);
	}

	virtual void LostFocus(FViewport* InViewport) override
	{
		bWindWheel = false;
		if (const auto Pinned = Editor.Pin())
		{
			if (WindDragPixel.IsSet()) Pinned->SetWindEditing(false);
			Pinned->EndRangeStroke();
			Pinned->EndClothGrab();
		}
		WindDragPixel.Reset();
		FEditorViewportClient::LostFocus(InViewport);
	}

	virtual void MouseLeave(FViewport* InViewport) override
	{
		PendingHover.Reset();
		FEditorViewportClient::MouseLeave(InViewport);
		if (const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin())
		{
			if (!InViewport->HasMouseCapture())
			{
				Pinned->EndRangeStroke();
				Pinned->EndClothGrab();
			}
			Pinned->ClearHover();
		}
		if (!IsRealtime()) Invalidate(false, false);
	}

private:
	TOptional<FIntPoint> PendingHover;

	TOptional<FIntPoint> WindDragPixel;
	bool bWindWheel = false;

	bool UpdateWindDrag(int32 X, int32 Y)
	{
		if (!WindDragPixel.IsSet()) return false;
		FIntPoint Pixel(X, Y);
		Viewport->GetUnboundedMousePos(Pixel);
		if (const auto Pinned = Editor.Pin()) Pinned->DragWindDirection(Pixel - WindDragPixel.GetValue());
		WindDragPixel = Pixel;
		return true;
	}

	bool TraceRangeStroke(int32 X, int32 Y)
	{
		const auto Pinned = Editor.Pin();
		if (!Pinned || !Pinned->IsRangeStrokeActive() || !Viewport) return false;
		if (IsAltPressed() || Viewport->KeyState(EKeys::RightMouseButton))
		{
			Pinned->EndRangeStroke();
			return false;
		}
		PendingHover.Reset();
		FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(Viewport, GetScene(), EngineShowFlags).SetRealtimeUpdate(IsRealtime()));
		if (const FSceneView* View = CalcSceneView(&ViewFamily))
		{
			const FIntPoint Size = Viewport->GetSizeXY();
			Pinned->UpdateRangeStroke(FIntPoint(X, Y), [&](FIntPoint Pixel)
			{
				if (Pixel.X < 0 || Pixel.X >= Size.X || Pixel.Y < 0 || Pixel.Y >= Size.Y)
				{
					Pinned->ClearHover();
					return;
				}
				const FViewportCursorLocation Cursor(View, this, Pixel.X, Pixel.Y);
				Pinned->UpdateHover(Cursor.GetOrigin(), Cursor.GetDirection());
			});
		}
		if (!IsRealtime()) Invalidate(false, false);
		return true;
	}

	bool UpdateClothDrag(int32 X, int32 Y)
	{
		const auto Pinned = Editor.Pin();
		if (!Pinned || !Pinned->IsGrabbingCloth()) return false;
		FVector Origin, Direction, ViewNormal;
		if (GetMouseRay(X, Y, Origin, Direction, ViewNormal)) Pinned->DragCloth(Origin, Direction);
		return true;
	}

	bool GetMouseRay(int32 X, int32 Y, FVector& Origin, FVector& Direction, FVector& ViewNormal)
	{
		if (!Viewport) return false;
		FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(Viewport, GetScene(), EngineShowFlags).SetRealtimeUpdate(IsRealtime()));
		const FSceneView* View = CalcSceneView(&ViewFamily);
		if (!View) return false;
		const FViewportCursorLocation Cursor(View, this, X, Y);
		Origin = Cursor.GetOrigin();
		Direction = Cursor.GetDirection();
		ViewNormal = View->GetViewDirection();
		return true;
	}

	void UpdateHover(int32 X, int32 Y)
	{
		const TSharedPtr<FChiffonSettingEditor> Pinned = Editor.Pin();
		PendingHover.Reset();
		if (!Pinned || !Viewport || Pinned->IsMotionPreview())
		{
			return;
		}
		FVector Origin, Direction, ViewNormal;
		if (GetMouseRay(X, Y, Origin, Direction, ViewNormal)) Pinned->UpdateHover(Origin, Direction);
		if (!IsRealtime()) Invalidate(false, false);
	}

	TWeakPtr<FChiffonSettingEditor> Editor;
};

class SChiffonSettingViewport : public SEditorViewport
{
public:
	SLATE_BEGIN_ARGS(SChiffonSettingViewport) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, TWeakPtr<FChiffonSettingEditor> InEditor, TSharedPtr<FAdvancedPreviewScene> InScene)
	{
		Editor = InEditor;
		Scene = InScene;
		SEditorViewport::Construct(SEditorViewport::FArguments());
	}

	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override
	{
		SEditorViewport::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
		if (!FSlateThrottleManager::Get().IsAllowingExpensiveTasks())
		{
			// During UI interaction the engine only ticks and draws clients with a pending redraw.
			const TSharedPtr<FChiffonSettingEditor> Owner = Editor.Pin();
			if (Owner && Owner->IsMotionPreview())
			{
				Client->Invalidate(false, false);
			}
		}
	}

	TSharedPtr<FChiffonSettingViewportClient> GetClient() const { return Client; }

protected:
	virtual TSharedPtr<SWidget> BuildViewportToolbar() override
	{
		const FName MenuName(TEXT("Chiffon.ViewportToolbar"));
		if (!UToolMenus::Get()->IsMenuRegistered(MenuName))
		{
			UToolMenu* Menu = UToolMenus::Get()->RegisterMenu(MenuName, NAME_None, EMultiBoxType::SlimHorizontalToolBar);
			Menu->StyleName = "ViewportToolbar";
			FToolMenuSection& Section = Menu->AddSection("View");
			Section.Alignment = EToolMenuSectionAlign::Last;
			Section.AddEntry(UE::UnrealEd::CreateCameraSubmenu(UE::UnrealEd::FViewportCameraMenuOptions().ShowAll()));
			Section.AddEntry(UE::UnrealEd::CreateViewModesSubmenu());
		}
		FToolMenuContext Context;
		Context.AppendCommandList(GetCommandList());
		Context.AddObject(UE::UnrealEd::CreateViewportToolbarDefaultContext(SharedThis(this)));
		return UToolMenus::Get()->GenerateWidget(MenuName, Context);
	}

	virtual void PopulateViewportOverlays(TSharedRef<SOverlay> Overlay) override
	{
		if (const TSharedPtr<FChiffonSettingEditor> Owner = Editor.Pin())
		{
			Overlay->AddSlot().HAlign(HAlign_Right).VAlign(VAlign_Bottom).Padding(8.0f)
			[
				Owner->BuildPostProcessNotification()
			];
		}
	}

	virtual TSharedRef<FEditorViewportClient> MakeEditorViewportClient() override
	{
		Client = MakeShared<FChiffonSettingViewportClient>(Editor, Scene.Get(), SharedThis(this));
		return Client.ToSharedRef();
	}

private:
	TWeakPtr<FChiffonSettingEditor> Editor;
	/** Shared so the scene outlives the viewport client even if the tab outlives the toolkit. */
	TSharedPtr<FAdvancedPreviewScene> Scene;
	TSharedPtr<FChiffonSettingViewportClient> Client;
};

/** Drag of one row of a reorderable list (swings, pin layers). */
class FChiffonRowDragOp : public FDragDropOperation
{
public:
	DRAG_DROP_OPERATOR_TYPE(FChiffonRowDragOp, FDragDropOperation)

	int32 Index = INDEX_NONE;
	FText Label;
	/** A row of the swing list (else of the pin layer list). */
	bool bSwing = false;

	static TSharedRef<FChiffonRowDragOp> Make(int32 InIndex, const FText& InLabel, bool bInSwing = false)
	{
		const TSharedRef<FChiffonRowDragOp> Operation = MakeShared<FChiffonRowDragOp>();
		Operation->Index = InIndex;
		Operation->Label = InLabel;
		Operation->bSwing = bInSwing;
		Operation->Construct();
		return Operation;
	}

	virtual TSharedPtr<SWidget> GetDefaultDecorator() const override
	{
		return SNew(SBorder).BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder"))).Padding(FMargin(8, 4))[SNew(STextBlock).Text(Label)];
	}
};

struct FChiffonSettingEditor::FHoverMesh
{
	using FAdapter = UE::Geometry::TIndexVectorMeshArrayAdapter<FIntVector, double>;
	FAdapter Mesh;
	UE::Geometry::TMeshAABBTree3<FAdapter> Tree;

	static constexpr float PaintCellCm = 4.f;
	UE::Geometry::TPointHashGrid3f<int32> PaintGrid{PaintCellCm, INDEX_NONE};

	FHoverMesh(const TArray<FVector>& Positions, const TArray<FIntVector>& Triangles)
		: Mesh(&Positions, &Triangles), Tree(&Mesh)
	{
		PaintGrid.Reserve(Positions.Num());
		for (int32 I = 0; I < Positions.Num(); ++I)
		{
			PaintGrid.InsertPointUnsafe(I, FVector3f(Positions[I]));
		}
	}
};

inline TSharedRef<SWidget> MakeHeading(const FText& Text)
{
	return SNew(STextBlock).Text(Text).Font(FAppStyle::GetFontStyle(TEXT("DetailsView.CategoryFontStyle")));
}

/** Label and spin box editing an editor-only value (not part of the asset). */
inline TSharedRef<SWidget> MakeSpinRow(const FText& Label, const FText& ToolTip, float Min, float Max, float* Value)
{
	return SNew(SHorizontalBox).ToolTipText(ToolTip)
		+ SHorizontalBox::Slot().FillWidth(0.45f).VAlign(VAlign_Center)[SNew(STextBlock).Text(Label)]
		+ SHorizontalBox::Slot().FillWidth(0.55f)
		[
			SNew(SSpinBox<float>).MinValue(Min).MaxValue(Max).Delta(0.01f)
			.Value_Lambda([Value]() { return *Value; })
			.OnValueChanged_Lambda([Value](float NewValue) { *Value = NewValue; })
		];
}

// Only the two-line font sample participates in layout. The live status can change
// every draw, including while a slider below it has mouse capture.
inline TSharedRef<SWidget> MakeChiffonExecutionStatus(const TAttribute<FText>& Status)
{
	return SNew(SOverlay)
	+ SOverlay::Slot()
	[
		SNew(STextBlock).Visibility(EVisibility::Hidden).Text(FText::FromString(TEXT("M\nM")))
	]
	+ SOverlay::Slot()
	[
		SNew(SBox).WidthOverride(0).HeightOverride(0).Clipping(EWidgetClipping::ClipToBounds)
		.ToolTipText(Status)
		[
			SNew(STextBlock).Text(Status).AutoWrapText(false).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
		]
	];
}

inline TSharedRef<SWidget> MakePanel(const TSharedRef<SWidget>& Content)
{
	return SNew(SScrollBox) + SScrollBox::Slot().Padding(8.0f)[Content];
}
