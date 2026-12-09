#include "ChiffonSettingEditor.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "ChiffonSettingEditorPrivate.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonPaintDabTest, "Chiffon.Editor.PaintDab",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonPaintDabTest::RunTest(const FString& Parameters)
{
	FChiffonSettingEditor Editor;
	Editor.Deformer = NewObject<UChiffonDeformer>();
	GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->NotifyAssetOpened(Editor.Deformer, &Editor);
	Editor.Setting = NewObject<UChiffonSetting>(Editor.Deformer);
	Editor.OverlayComponent = NewObject<UProceduralMeshComponent>();
	Editor.SelectedLayer = Editor.SoloLayer = 0;
	Editor.bMeshValid = Editor.bPreviewValid = true;
	Editor.View = EChiffonMaskView::Layer;
	FChiffonMaskLayer& Layer = Editor.Setting->MaskLayers.AddDefaulted_GetRef();
	Layer.Source = EChiffonMaskSource::VertexColor;
	constexpr int32 Side = 129;
	constexpr int32 Seam = 32 * Side + 12;
	constexpr int32 Duplicate = Side * Side;
	for (int32 V = 0; V <= Duplicate; ++V)
	{
		const int32 Root = V == Duplicate ? Seam : V;
		const FVector3f Position(Root % Side - 64, Root / Side - 64, 0);
		Editor.CookMesh.Vertices.AddDefaulted_GetRef().Position = Position;
		Editor.OverlayPositions.Add(FVector(Position));
		Editor.OverlayNormals.Add(FVector::UpVector);
		Editor.WeldRoot.Add(Root);
		Editor.WeldMembers.FindOrAdd(Root).Add(V);
		Editor.Neighbors.Add({FMath::Max(0, V - 1), FMath::Min(Duplicate, V + 1)});
		Layer.PaintValues.Add(float(V % 7) / 7.f);
		Layer.PaintPositions.Add(Position);
		if (V < Duplicate && V % Side && V >= Side)
		{
			Editor.CookMesh.Triangles.Emplace(V - Side - 1, V - Side, V);
			Editor.CookMesh.Triangles.Emplace(V - Side - 1, V, V - 1 == Seam ? Duplicate : V - 1);
		}
	}
	Editor.Preview.Selected.Init(true, Duplicate + 1);
	Editor.BuildHoverMesh();
	Editor.RebuildOverlayColors();
	if (!TestTrue(TEXT("Mesh split into independent sections"), Editor.OverlaySections.Num() > 1)) return false;
	const FVector3f Center = Layer.PaintPositions[Seam];
	Editor.BrushRadius = 2.f;
	Editor.BrushStrength = 0.7f;
	for (auto Mode : {EChiffonBrushMode::Paint, EChiffonBrushMode::Smooth})
	{
		Editor.BrushMode = Mode;
		Editor.bStrokeInvert = Mode == EChiffonBrushMode::Paint;
		const auto Before = Layer.PaintValues;
		Editor.ApplyDab(Center);
		const auto Fast = Layer.PaintValues;
		TestTrue(TEXT("Brush changes the seam"), Fast[Seam] != Before[Seam]);
		TestEqual(TEXT("Welded vertices agree"), Fast[Seam], Fast[Duplicate]);
		TestEqual(TEXT("Exact radius excluded"), Fast[Seam + 2], Before[Seam + 2]);
		bool bColorsMatch = true;
		for (int32 Index = 0; Index < Editor.OverlaySections.Num(); ++Index)
		{
			const auto& Section = Editor.OverlaySections[Index];
			const FProcMeshSection* MeshSection = Editor.OverlayComponent->GetProcMeshSection(Index);
			if (!TestNotNull(TEXT("Section exists"), MeshSection)) return false;
			for (int32 J = 0; J < Section.Colors.Num(); ++J)
			{
				bColorsMatch &= MeshSection->ProcVertexBuffer[J].Color == Editor.GetOverlayColor(Section.SourceVertices[J]);
			}
		}
		TestTrue(TEXT("Incremental colors match full recomputation including section boundaries"), bColorsMatch);
		auto Grid = MoveTemp(Editor.HoverMesh);
		Layer.PaintValues = Before;
		Editor.ApplyDab(Center);
		TestTrue(TEXT("Indexed and full scans produce identical values"), Layer.PaintValues == Fast);
		Editor.HoverMesh = MoveTemp(Grid);
	}

	// Compare vertex search and painting only, excluding the preview renderer and stroke-end cook.
	Editor.View = EChiffonMaskView::FinalMask;
	Editor.BrushMode = EChiffonBrushMode::Paint;
	auto Measure = [&]()
	{
		const double Start = FPlatformTime::Seconds();
		for (int32 I = 0; I < 256; ++I)
		{
			Editor.ApplyDab(FVector3f(I % 64 - 32, I / 64 - 2, 0));
		}
		return (FPlatformTime::Seconds() - Start) * 1.e6 / 256.;
	};
	const double Indexed = Measure();
	Editor.HoverMesh.Reset();
	const double Full = Measure();
	AddInfo(FString::Printf(TEXT("Paint dab %d vertices, radius 2 cm: grid %.2f us, full %.2f us"), Duplicate + 1, Indexed, Full));
	return !HasAnyErrors();
}
#endif
