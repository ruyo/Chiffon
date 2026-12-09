#if WITH_DEV_AUTOMATION_TESTS
#include "ChiffonSettingEditorPrivate.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonRangePickTest, "Chiffon.Editor.SelectOnModel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FChiffonRangePickTest::RunTest(const FString& Parameters)
{
	FChiffonSettingEditor Editor;
	Editor.Deformer = NewObject<UChiffonDeformer>(GetTransientPackage(), NAME_None, RF_Transactional);
	GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->NotifyAssetOpened(Editor.Deformer, &Editor);
	Editor.PreviewComponent = NewObject<USkeletalMeshComponent>();
	Editor.CompareComponent = NewObject<USkeletalMeshComponent>();
	Editor.OverlayComponent = NewObject<UProceduralMeshComponent>();
	Editor.bMeshValid = true;
	const FName Cloth(TEXT("Cloth")), Lining(TEXT("Lining"));
	auto Triangle = [&](FName Slot, float X, float Z)
	{
		const int32 First = Editor.CookMesh.Vertices.Num();
		for (FVector3f P : {FVector3f(X, 0, Z), FVector3f(X+2, 0, Z), FVector3f(X, 2, Z)})
		{
			auto& V = Editor.CookMesh.Vertices.AddDefaulted_GetRef();
			V.MaterialSlot = Slot;
			V.Position = P;
			Editor.OverlayPositions.Add(FVector(P));
			Editor.OverlayNormals.Add(FVector::UpVector);
			const int32 Id = Editor.WeldRoot.Num();
			Editor.WeldRoot.Add(Id);
			Editor.WeldMembers.Add(Id, {Id});
		}
		Editor.CookMesh.Triangles.Emplace(First, First+1, First+2);
	};
	Triangle(Cloth, 0, 0);
	Triangle(Cloth, 5, 0);
	Triangle(Lining, 0, -0.1f);
	Editor.BuildHoverMesh();
	auto Stroke = [&](int32 From, int32 To, bool bAdd = false)
	{
		auto Trace = [&](FIntPoint Pixel)
		{
			Editor.UpdateHover(FVector(Pixel.X + 0.1, 0.1, 10), -FVector::UpVector);
		};
		Editor.BeginRangeStroke(FIntPoint(From, 0), bAdd);
		Editor.UpdateRangeStroke(FIntPoint(From, 0), Trace);
		Editor.UpdateRangeStroke(FIntPoint(To, 0), Trace);
		Editor.EndRangeStroke();
	};
	auto Click = [&](int32 X, bool bAdd = false) { Stroke(X, X, bAdd); };
	Editor.BeginRangePick();
	Click(0);
	TestEqual(TEXT("Frontmost island without the lining or separate sleeve"), Editor.Pick.Count, 3);
	TestTrue(TEXT("Pick does not create an asset card"), Editor.Deformer->Settings.IsEmpty());
	Stroke(-2, 8);
	TestEqual(TEXT("One fast drag across empty space picks both visible islands"), Editor.Pick.Count, 6);
	TestFalse(TEXT("Dragging does not pick the lining through the front strand"), Editor.Pick.Selected[6]);
	Stroke(8, 4);
	TestEqual(TEXT("A plain drag starting in space replaces on first hit"), Editor.Pick.Count, 3);
	TestTrue(TEXT("The second strand was hit"), Editor.Pick.Selected[3]);
	Stroke(-3, -1);
	TestEqual(TEXT("An empty stroke preserves the selection"), Editor.Pick.Count, 3);
	Stroke(-2, 1, true);
	TestEqual(TEXT("Shift-drag adds to the previous stroke"), Editor.Pick.Count, 6);
	Editor.UpdateRangeStroke(FIntPoint(5, 0), [&](FIntPoint) { AddError(TEXT("Released stroke still samples")); });
	Click(0);
	Editor.Deformer->LODs.Add(1);
	Editor.RefreshPickedVertices();
	TestFalse(TEXT("Do not reuse first-LOD vertex IDs on a different LOD"), Editor.Pick.CanConfirm());
	Click(5, true);
	TestTrue(TEXT("An entire material slot is portable across LODs"), Editor.Pick.CanConfirm());
	Editor.Deformer->LODs.Remove(1);
	TestEqual(TEXT("Shift adds a second island"), Editor.Pick.Count, 6);
	Click(5);
	TestEqual(TEXT("Plain click replaces"), Editor.Pick.Count, 3);
	Editor.Pick.bAllMaterial = true;
	Editor.RefreshPickedVertices();
	TestEqual(TEXT("Whole slot includes the first island again"), Editor.Pick.Count, 6);
	Editor.Pick.bBrush = true;
	Editor.BrushRadius = 0.5f;
	Click(0);
	TestEqual(TEXT("Brush erases a vertex from the clicked island"), Editor.Pick.Count, 5);
	Editor.CancelRangePick();
	TestTrue(TEXT("Cancel restores original view and leaves the asset empty"),
		Editor.View == EChiffonMaskView::Model && Editor.Deformer->Settings.IsEmpty());

	UChiffonSetting* Old = NewObject<UChiffonSetting>(Editor.Deformer);
	Old->Selection = EChiffonSelection::ManualVertices;
	Old->SelectedVertices = {0, 1, 2};
	Editor.Deformer->Settings.Add(Old);
	Editor.BeginRangePick(EChiffonCardMode::SoftBody);
	Click(0);
	TestEqual(TEXT("Claimed vertices marked as overlap"), Editor.Pick.Overlap, 3);
	TestFalse(TEXT("Cannot create an entirely overridden swing by accident"), Editor.Pick.CanConfirm());
	Editor.Pick.bTakePriority = true;
	Editor.ConfirmRangePick();
	TestEqual(TEXT("Confirm creates exactly one card"), Editor.Deformer->Settings.Num(), 2);
	if (!TestNotNull(TEXT("New card selected"), Editor.Setting.Get())) return false;
	TestTrue(TEXT("Explicit takeover moves the new swing above the old one"), Editor.Deformer->Settings[0] == Editor.Setting && Editor.Deformer->Settings[1] == Old);
	TestTrue(TEXT("Partial slot persists as a manual range"), Editor.Setting->Selection == EChiffonSelection::ManualVertices && Editor.Setting->SelectedVertices == Old->SelectedVertices);
	TestTrue(TEXT("Pin step opened"), Editor.ActiveTab == 1 && Editor.View == EChiffonMaskView::FinalMask);
	TestTrue(TEXT("Cooked pin preview uses only the new front island"),
		Editor.bPreviewValid && Editor.Preview.Selected.Num() == 9 && Editor.Preview.Selected[0] && !Editor.Preview.Selected[3] && !Editor.Preview.Selected[6]);
	TestTrue(TEXT("Model selection creates a soft body"), Editor.Setting->Mode == EChiffonCardMode::SoftBody);
	TestEqual(TEXT("Picked soft body starts at 20 percent wind response"), Editor.Setting->WindResponse, 0.2f);
	TestEqual(TEXT("Cloth keeps its full wind response"), Old->WindResponse, 1.f);
	Editor.SwingFilter = int32(EChiffonCardMode::Simulate);
	Editor.RefreshSwingList();
	TestTrue(TEXT("Cloth category selects original cloth using its actual priority index"),
		Editor.SwingItems.Num() == 1 && *Editor.SwingItems[0] == 1 && Editor.Setting == Old);
	Editor.SwingFilter = int32(EChiffonCardMode::Follow);
	Editor.RefreshSwingList();
	TestTrue(TEXT("Empty category clears selection"), Editor.SwingItems.IsEmpty() && !Editor.Setting);
	Editor.AddSwing(INDEX_NONE, EChiffonCardMode::SoftBody);
	TestTrue(TEXT("Adding a soft body selects it in its own category"),
		Editor.SwingItems.Num() == 2 && Editor.SelectedSwing == 2 && Editor.Setting && Editor.Setting->Mode == EChiffonCardMode::SoftBody);
	if (!TestNotNull(TEXT("Empty soft body selected"), Editor.Setting.Get())) return false;
	TestEqual(TEXT("Empty soft body starts at 20 percent wind response"), Editor.Setting->WindResponse, 0.2f);
	Editor.Setting->WindResponse = 0.65f;
	Editor.DuplicateSwing(Editor.Setting.Get());
	if (!TestNotNull(TEXT("Copied soft body selected"), Editor.Setting.Get())) return false;
	TestEqual(TEXT("Copy retains the authored wind response"), Editor.Setting->WindResponse, 0.65f);
	return !HasAnyErrors();
}
#endif
