#include "ChiffonSettingEditorPrivate.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingEditor"

UChiffonDeformerInstance* FChiffonSettingEditor::GetPreviewDeformerInstance() const
{
	UMeshDeformerInstance* Instance = PreviewComponent ? PreviewComponent->GetMeshDeformerInstanceForLOD(LOD) : nullptr;
	return Instance ? Cast<UChiffonDeformerInstance>(Instance->GetInstanceForSourceDeformer()) : nullptr;
}

void FChiffonSettingEditor::UpdatePreviewGuard()
{
	UChiffonDeformerInstance* Instance = GetPreviewDeformerInstance();
	if (!bAutoDisableHeavyCloth || ClothPreview == EChiffonClothPreview::Off || !Instance)
	{
		PreviewGuard.Reset();
		GuardSource.Reset();
		return;
	}
	if (GuardSource.Get() != Instance)
	{
		PreviewGuard.Reset();
		GuardSource = Instance;
	}
	if (PreviewGuard.Observe(Instance->GetPreviewPerformance(), FPlatformTime::Seconds()))
	{
		PreviewGuardWarning = LOCTEXT("ClothAutoDisabledWarning", "Cloth preview was turned off: its average GPU time stayed at or above 1 second for 5 seconds. Reduce the load, then enable With Cloth to retry. Auto Disable Heavy Cloth can be unchecked to bypass this protection.");
		ClothPreview = EChiffonClothPreview::Off;
		bClothInNormalView = false;
		UpdateMotionPreview();
		RedrawPreview();
	}
}

FReply FChiffonSettingEditor::ToggleSolverComparison()
{
	if (Comparison.Active())
	{
		StopComparison(TEXT("Comparison cancelled"));
		return FReply::Handled();
	}
	auto* Instance = GetPreviewDeformerInstance();
	const auto Client = Viewport ? Viewport->GetClient() : nullptr;
	if (!Instance || !Client || !Client->Viewport || !bShowPerformance || View != EChiffonMaskView::Model) return FReply::Handled();
	Comparison = {};
	if (!Comparison.Prepare(CookMesh.Vertices.Num())) return FReply::Handled();
	Comparison.Run = GFrameCounter + 1;
	Comparison.Step = 0;
	Comparison.Instance = Instance;
	Comparison.Camera = Client->GetViewLocation();
	Comparison.Rotation = Client->GetViewRotation();
	Comparison.ViewSize = Client->Viewport->GetSizeXY();
	Comparison.SavedFOV = Client->ViewFOV;
	Comparison.Animation = PreviewAnimation;
	Comparison.AnimationStart = GetAnimationPosition();
	Comparison.SwayStart = SwayTime;
	Comparison.bPlaying = bAnimationPlaying;
	Comparison.bReference = bReferencePose;
	Comparison.PlaySpeed = AnimationSpeed;
	Comparison.SwaySpeed = SwayPeriod;
	Comparison.SwayAmount = SwayAmplitude;
	Comparison.RequestedMode = Deformer->SolverMode;
	Comparison.RequestedQueue = Deformer->AsyncCompute;
	return FReply::Handled();
}

void FChiffonSettingEditor::StopComparison(const FString& Message, bool bRestoreStart)
{
	if (auto* Instance = Comparison.Instance.Get()) Instance->SetPreviewComparison(0, INDEX_NONE);
	Comparison.Step = INDEX_NONE;
	Comparison.Status = Message;
	if (bRestoreStart)
	{
		SwayTime = Comparison.SwayStart;
		if (PreviewAnimation == Comparison.Animation.Get() && PreviewComponent)
			if (auto* Single = PreviewComponent->GetSingleNodeInstance()) Single->SetPosition(Comparison.AnimationStart, false);
	}
	UpdatePreviewPlayback();
}

void FChiffonSettingEditor::AdvanceComparison()
{
	if (!Comparison.Active() || Comparison.LastTick == GFrameCounter) return;
	auto* Instance = GetPreviewDeformerInstance();
	auto Client = Viewport ? Viewport->GetClient() : nullptr;
	if (!bShowPerformance || View != EChiffonMaskView::Model || !Instance || Instance != Comparison.Instance.Get() ||
		!Client || !Client->Viewport || !Client->GetViewLocation().Equals(Comparison.Camera) ||
		!Client->GetViewRotation().Equals(Comparison.Rotation) || Comparison.ViewSize != Client->Viewport->GetSizeXY() ||
		Client->ViewFOV != Comparison.SavedFOV || Comparison.Animation.Get() != PreviewAnimation || bAnimationScrubbing ||
		Comparison.bPlaying != bAnimationPlaying || Comparison.bReference != bReferencePose || Comparison.PlaySpeed != AnimationSpeed ||
		Comparison.SwayAmount != SwayAmplitude || Comparison.SwaySpeed != SwayPeriod ||
		Comparison.RequestedMode != Deformer->SolverMode || Comparison.RequestedQueue != Deformer->AsyncCompute)
	{
		StopComparison(TEXT("Preview changed. Run comparison again."), false);
		return;
	}
	if (Comparison.LastTick != MAX_uint64 && Comparison.Step < Comparison.End()) ++Comparison.Step;
	Comparison.LastTick = GFrameCounter;
	if (Comparison.Step == Comparison.End())
	{
		Instance->SetPreviewComparison(0, INDEX_NONE);
		if (Comparison.StartedAt == 0) Comparison.StartedAt = FPlatformTime::Seconds();
		if (Comparison.Summarize())
		{
			StopComparison(TEXT("Complete"));
			UE_LOG(LogTemp, Display, TEXT("CHIFFON_COMPARE solver=%s async=%d pairs=%d off=%.4f on=%.4f delta=%.4f p95=%.4f band=%.4f wallDelta=%.4f"),
				*Comparison.ActualMode.ToString(), Comparison.bActualAsync, Comparison.Delta.Num(), Comparison.OffMedian, Comparison.OnMedian, Comparison.Median, Comparison.P95, Comparison.Noise, Comparison.WallDelta);
		}
		else if (FPlatformTime::Seconds() - Comparison.StartedAt > 3)
			StopComparison(TEXT("Missing matched frames or recording unavailable. Run comparison again."));
		return;
	}
	const int32 Slot = Comparison.Step % Comparison.Count;
	const float T = Comparison.bPlaying ? Slot / 60.f : 0;
	if (auto* Single = PreviewComponent->GetSingleNodeInstance())
	{
		Single->SetPlaying(false);
		const float Length = GetAnimationLength();
		if (Length > 0 && !bReferencePose)
			Single->SetPosition(FMath::Fmod(Comparison.AnimationStart + T * AnimationSpeed + Length, Length), false);
	}
	SwayTime = Comparison.SwayStart + T;
	Instance->SetPreviewComparison(Comparison.Run, Comparison.Step, Comparison.Count);
}

void FChiffonSettingEditor::UpdatePerformanceHistory()
{
	const double Now = FPlatformTime::Seconds();
	const int32 Expired = PerformanceHistory.IndexOfByPredicate([Now](const auto& P){ return P.UpdatedAt >= Now - PerformanceHistorySeconds; });
	if (Expired == INDEX_NONE) PerformanceHistory.Reset();
	else if (Expired) PerformanceHistory.RemoveAt(0, Expired, EAllowShrinking::No);
	if (PerformanceHistory.IsEmpty() || PerformanceHistory.Last().Frame != GFrameCounter)
	{
		double Elapsed = -1;
		if (!PerformanceHistory.IsEmpty() && (PerformanceHistory.Last().Frame + 1 == GFrameCounter || Now - PerformanceHistory.Last().UpdatedAt < 1.0))
			Elapsed = 1000 * (Now - PerformanceHistory.Last().UpdatedAt);
		auto& P = PerformanceHistory.AddDefaulted_GetRef();
		P.Frame = GFrameCounter;
		P.FrameMs = Elapsed;
		P.UpdatedAt = Now;
		P.Ticket = MarkChiffonViewportFrame();
	}
	auto* Instance = GetPreviewDeformerInstance();
	if (Instance)
	{
		TArray<FChiffonPreviewFrame> Returned;
		Instance->TakePreviewFrames(Returned);
		for (const auto& Result : Returned)
		{
			const int32 Index = PerformanceHistory.FindLastByPredicate([&](const auto& V){ return V.Frame == Result.Frame; });
			if (Index != INDEX_NONE) static_cast<FChiffonPreviewFrame&>(PerformanceHistory[Index]) = Result;
		}
	}
	for (auto& P : PerformanceHistory)
	{
		if (P.Ticket && P.Ticket->Ready.load(std::memory_order_acquire))
		{
			uint64 Cycles;
			const auto Result = P.Ticket->Cursor.PopFrameCycles(Cycles);
			if (Result == FRHIGPUFrameTimeHistory::EResult::Ok) P.GpuMs = FPlatformTime::ToMilliseconds64(Cycles);
			if (Result != FRHIGPUFrameTimeHistory::EResult::Empty) P.Ticket.Reset();
		}
		const int32 S = P.ComparisonStep;
		if (!Comparison.Active() || P.ComparisonRun != Comparison.Run || !Comparison.Gpu.IsValidIndex(S) ||
			P.GpuMs < 0 || P.FrameMs < 0 || P.bReplayed != (S >= Comparison.Count)) continue;
		if (S >= Comparison.Warmup && S < Comparison.Count)
		{
			if (Comparison.ActualMode.IsNone()) { Comparison.ActualMode = P.Solver; Comparison.bActualAsync = P.bAsync; }
			if (Comparison.ActualMode != P.Solver || Comparison.bActualAsync != P.bAsync || P.Solver == FName(TEXT("Skin only")))
			{
				StopComparison(TEXT("Solver route changed. Run comparison again."));
				break;
			}
		}
		Comparison.Gpu[S] = P.GpuMs;
		Comparison.Wall[S] = P.FrameMs;
	}
}

double FChiffonSettingEditor::DrawPerformanceGraph(FCanvas& Canvas, double Y, const UFont* Font) const
{
	const auto Client = Viewport ? Viewport->GetClient() : nullptr;
	const double Width = Client && Client->Viewport ? FMath::Min(360.0, double(Client->Viewport->GetSizeXY().X) - 20.0) : 360.0;
	if (Width < 180.0) return 0.0;
	struct FSeries
	{
		const TCHAR* Label;
		FLinearColor Color;
		double FPerformancePoint::*Value;
	};
	const FSeries Series[] = {
		{TEXT("Frame"), FLinearColor(.35f,.95f,.55f), &FPerformancePoint::FrameMs},
		{TEXT("Whole GPU"), FLinearColor::White, &FPerformancePoint::GpuMs},
		{TEXT("Cloth GPU"), FLinearColor(.1f,.8f,1), &FPerformancePoint::ClothMs},
		{TEXT("Graphics wait"), FLinearColor(1,.78f,.25f), &FPerformancePoint::GraphicsWait},
		{TEXT("Compute wait"), FLinearColor(.8f,.53f,1), &FPerformancePoint::ComputeWait},
		{TEXT("CPU solver"), FLinearColor(.4f,.7f,1), &FPerformancePoint::CpuMs},
		{TEXT("Render wait"), FLinearColor(1,.43f,.46f), &FPerformancePoint::RenderWait},
	};
	const bool bHasCpu = PerformanceHistory.ContainsByPredicate([](const auto& P){ return P.CpuMs >= 0; });
	const int32 NumSeries = bShowWaits ? (bHasCpu ? 7 : 5) : 3;
	const int32 Columns = Width >= 338 ? 3 : Width >= 232 ? 2 : 1;
	// Late GPU/CPU samples must not move the graph or the HUD beneath it.
	const int32 Rows = FMath::DivideAndRoundUp(bShowWaits ? int32(UE_ARRAY_COUNT(Series)) : 3, Columns);
	const double Left = 56, Right = Width, Top = Y + 6 + Rows * 17, Bottom = Top + 90;
	const double Height = Bottom - Y + 24;
	// A docked controls tab can leave room for only one chart. Keep the comparison readable.
	if (!Comparison.Delta.IsEmpty() && Y + Height > Canvas.GetRenderTarget()->GetSizeXY().Y / Canvas.GetDPIScale()) return 0;
	const FLinearColor AxisColor(0.55f, 0.6f, 0.65f), TargetColor(0.9f, 0.85f, 0.35f);
	Canvas.DrawTile(10.0, Y, Width, Height, 0, 0, 1, 1, FLinearColor(0.015f, 0.02f, 0.03f, 0.8f));
	auto Label = [&](double X, double AtY, const FText& Text, const FLinearColor& Color)
	{
		Canvas.DrawShadowedString(X, AtY, Text.ToString(), Font, Color);
	};
	auto Segment = [&](FVector2D A, FVector2D B, const FLinearColor& Color)
	{
		FCanvasLineItem Item(A, B);
		Item.SetColor(Color);
		Canvas.DrawItem(Item);
	};
	const double MaxMs = GraphRangeMs;
	for (int32 I = 0; I < NumSeries; ++I)
	{
		const auto& S = Series[I];
		Label(18 + (I % Columns) * ((Width - 16) / Columns), Y + 3 + (I / Columns) * 17, FText::FromString(S.Label), S.Color);
	}
	const double Now = FPlatformTime::Seconds();
	auto PlotY = [&](double Ms) { return Bottom - FMath::Clamp(Ms / MaxMs, 0.0, 1.0) * (Bottom - Top); };
	auto PlotX = [&](double Time) { return Right - FMath::Clamp((Now - Time) / PerformanceHistorySeconds, 0.0, 1.0) * (Right - Left); };
	Segment(FVector2D(Left, Top), FVector2D(Left, Bottom), AxisColor);
	Segment(FVector2D(Left, Bottom), FVector2D(Right, Bottom), AxisColor);
	Segment(FVector2D(Left, PlotY(1000./60)), FVector2D(Right, PlotY(1000./60)), TargetColor);
	constexpr double ClothTargetMs = 3.0;
	const double TargetY = PlotY(ClothTargetMs);
	Segment(FVector2D(Left, TargetY), FVector2D(Right, TargetY), TargetColor);
	const FText MsFormat = LOCTEXT("GraphMs", "{0} ms");
	Label(14.0, Top - 6.0, FText::Format(MsFormat, FText::AsNumber(MaxMs)), AxisColor);
	// Keep the target aligned with its line when the larger ranges crowd the labels.
	Label(12.0, FMath::Min(PlotY(1000./60), TargetY - 13.0) - 6.0, FText::FromString(TEXT("16.67")), TargetColor);
	Label(14.0, TargetY - 6.0, FText::Format(MsFormat, FText::AsNumber(ClothTargetMs)), TargetColor);
	Label(32.0, FMath::Max(Bottom, TargetY + 13.0) - 6.0, FText::AsNumber(0), AxisColor);
	Label(Left, Bottom + 5.0, LOCTEXT("GraphHistoryFive", "-5 s"), AxisColor);
	Label(Right - 26.0, Bottom + 5.0, LOCTEXT("GraphNow", "Now"), AxisColor);
	const FSeries* OverflowSeries = nullptr;
	double HighestMs = MaxMs;
	for (int32 Index = 0; Index < PerformanceHistory.Num(); ++Index)
	{
		const FPerformancePoint& Point = PerformanceHistory[Index];
		const double X = PlotX(Point.UpdatedAt);
		const FPerformancePoint* Prev = Index > 0 ? &PerformanceHistory[Index-1] : nullptr;
		for (int32 I = 0; I < NumSeries; ++I)
		{
			const auto& S = Series[I];
			if (Point.*S.Value < 0) continue;
			const double ValueY = PlotY(Point.*S.Value);
			if (Prev && Prev->Frame+1 == Point.Frame && (*Prev).*S.Value >= 0 && (I < 2 || (Prev->Solver == Point.Solver && Prev->bAsync == Point.bAsync)))
				Segment(FVector2D(PlotX(Prev->UpdatedAt), PlotY((*Prev).*S.Value)), FVector2D(X, ValueY), S.Color);
			if (Point.*S.Value > MaxMs)
			{
				Segment(FVector2D(X - 2, Top + 3), FVector2D(X, Top), S.Color);
				Segment(FVector2D(X, Top), FVector2D(X + 2, Top + 3), S.Color);
				if (Point.*S.Value > HighestMs)
				{
					HighestMs = Point.*S.Value;
					OverflowSeries = &S;
				}
			}
			else
			{
				Canvas.DrawTile(X - 1, ValueY - 1, 2, 2, 0, 0, 1, 1, S.Color);
			}
		}
	}
	if (OverflowSeries)
	{
		Label(Left + 28, Bottom + 5.0, FText::FromString(FString::Printf(TEXT("%s %.1f ms"), OverflowSeries->Label, HighestMs)), OverflowSeries->Color);
	}
	return Height + 4.0;
}

double FChiffonSettingEditor::DrawComparison(FCanvas& Canvas, double Y, const UFont* Font) const
{
	if (Comparison.Active() || Comparison.Delta.IsEmpty()) return 0;
	const double Right = FMath::Min(360., double(Canvas.GetRenderTarget()->GetSizeXY().X) - 10.);
	if (Right < 180) return 0;
	constexpr double Left = 52, HalfHeight = 25;
	const double Zero = Y + 56;
	const FLinearColor Ink(.25f,.9f,1), White = FLinearColor::White;
	Canvas.DrawTile(10,Y,Right,110,0,0,1,1,FLinearColor(.015f,.02f,.03f,.84f));
	Canvas.DrawShadowedString(16,Y+2,FString::Printf(TEXT("GPU delta   median %+.2f   P95 %+.2f ms"),Comparison.Median,Comparison.P95),Font,White);
	Canvas.DrawShadowedString(16,Y+16,FString::Printf(TEXT("OFF repeat band  +/− %.2f ms"),Comparison.Noise),Font,White);
	double Range = FMath::Max(.1, Comparison.Noise);
	for (double D : Comparison.Delta) Range = FMath::Max(Range, FMath::Abs(D));
	const double Band = Comparison.Noise / Range * HalfHeight;
	Canvas.DrawTile(Left,Zero-Band,Right-Left,FMath::Max(1.,2*Band),0,0,1,1,FLinearColor(.19f,.27f,.37f,.82f));
	Canvas.DrawTile(Left,Zero,Right-Left,1,0,0,1,1,FLinearColor(.6f,.65f,.7f));
	Canvas.DrawShadowedString(14,Zero-7,TEXT("0 ms"),Font,White);
	Canvas.DrawShadowedString(14,Zero-HalfHeight-6,FString::Printf(TEXT("+%.1f"),Range),Font,White);
	const TCHAR* Interpretation = Comparison.Median > Comparison.Noise ? TEXT("Median above OFF variation") :
		Comparison.P95 > Comparison.Noise ? TEXT("P95 above OFF variation") :
		Comparison.Median < -Comparison.Noise ? TEXT("Median below OFF variation") : TEXT("Within OFF variation (median and P95)");
	Canvas.DrawShadowedString(16,Y+90,Interpretation,Font,White);
	FVector2D Prev;
	for (int32 I = 0; I < Comparison.Delta.Num(); ++I)
	{
		const FVector2D V(Left+(Right-Left)*I/(Comparison.Delta.Num()-1), Zero-HalfHeight*Comparison.Delta[I]/Range);
		if (I) { FCanvasLineItem Line(Prev,V); Line.SetColor(Ink); Canvas.DrawItem(Line); }
		Prev = V;
	}
	return 115;
}

FText FChiffonSettingEditor::GetPerformanceText() const
{
	auto Time = [](double Ms){return Ms >= 0 ? FString::Printf(TEXT("%.2f ms"),Ms) : FString(TEXT("—"));};
	const auto* Instance = GetPreviewDeformerInstance();
	const bool bCloth = Instance && ClothPreview != EChiffonClothPreview::Off;
	FString Text;
	if (!PerformanceHistory.IsEmpty())
	{
		const auto& Last = PerformanceHistory.Last();
		const int32 Index = bCloth ? PerformanceHistory.FindLastByPredicate([&](const auto& P){ return P.GpuMs >= 0 && P.ClothMs >= 0 && Last.UpdatedAt-P.UpdatedAt <= 1; }) : INDEX_NONE;
		const int32 GPU = Index != INDEX_NONE ? Index : PerformanceHistory.FindLastByPredicate([&](const auto& P){ return P.GpuMs >= 0 && Last.UpdatedAt-P.UpdatedAt <= 1; });
		Text = Last.FrameMs > 0 ? FString::Printf(TEXT("%.1f FPS  |  Frame %.2f ms"),1000/Last.FrameMs,Last.FrameMs) : TEXT("Waiting for preview frames");
		Text += FString::Printf(TEXT("\nWhole GPU %s  |  Cloth GPU %s"), *Time(GPU >= 0 ? PerformanceHistory[GPU].GpuMs : -1),
			*Time(Index >= 0 ? PerformanceHistory[Index].ClothMs : -1));
	}
	if (Text.IsEmpty()) Text = TEXT("Waiting for preview frames\nWhole GPU —  |  Cloth GPU —");
	const FString Execution = bCloth ? Instance->GetExecutionStatus() : TEXT("No active cloth instance");
	Text += TEXT("\n") + Execution;
	// The graph always starts below two timing rows and two execution rows.
	if (!Execution.Contains(TEXT("\n"))) Text += TEXT("\n ");
	if (Comparison.Active())
		Text += FString::Printf(TEXT("\nSolver ON/OFF 比較   %s   %d / %d"), Comparison.Step < Comparison.Count ? TEXT("ON") :
			Comparison.Step < Comparison.End() ? TEXT("OFF replay") : TEXT("Collecting"), FMath::Min(Comparison.Step+1,Comparison.End()),Comparison.End());
	else if (!Comparison.Delta.IsEmpty())
		Text += FString::Printf(TEXT("\nComparison: %s%s  |  OFF %.2f ms  |  ON %.2f ms\nViewport frame delta %+.2f ms  |  %d matched frames"), *Comparison.ActualMode.ToString(), Comparison.bActualAsync ? TEXT(" (Async Compute)") : TEXT(""), Comparison.OffMedian, Comparison.OnMedian, Comparison.WallDelta, Comparison.Delta.Num());
	else if (!Comparison.Status.IsEmpty()) Text += TEXT("\n") + Comparison.Status;
	return FText::FromString(Text);
}

#undef LOCTEXT_NAMESPACE
