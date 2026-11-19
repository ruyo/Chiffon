#include "ChiffonAutomationLibrary.h"
#include "ChiffonDeformer.h"
#include "ChiffonDiagnostics.h"
#include "ChiffonSetting.h"
#include "Editor.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS
BEGIN_DEFINE_SPEC(FChiffonAutomationSpec, "Chiffon.Editor.Automation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FChiffonAutomationSpec)

void FChiffonAutomationSpec::Define()
{
	Describe("Swings", [this]()
	{
		It("preserves collision identities through move, remove, undo and redo", [this]()
		{
			UChiffonDeformer* Deformer = NewObject<UChiffonDeformer>(GetTransientPackage(), NAME_None, RF_Transactional);
			UChiffonSetting* A = UChiffonAutomationLibrary::AddSwing(Deformer, TEXT("Same name"));
			UChiffonSetting* B = UChiffonAutomationLibrary::AddSwing(Deformer, TEXT("Same name"));
			UChiffonSetting* C = UChiffonAutomationLibrary::AddSwing(Deformer, TEXT("Third"));
			A->CollisionGroups = {1, 2};
			B->CollisionGroups = {0, 2};
			C->CollisionGroups = {0, 1};
			UChiffonAutomationLibrary::MoveSwing(Deformer, A, 2);
			TestTrue(TEXT("Final zero-based index"), Deformer->Settings[2] == A && Deformer->Settings[0] == B);
			TestTrue(TEXT("A still targets B and C"), A->CollisionGroups == TArray<int32>({0, 1}));
			TestTrue(TEXT("B still targets A and C"), B->CollisionGroups == TArray<int32>({2, 1}));
			TestTrue(TEXT("Undo move"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo restores order and targets"), Deformer->Settings[0] == A && B->CollisionGroups == TArray<int32>({0, 2}));
			TestTrue(TEXT("Redo move"), GEditor->RedoTransaction());
			TestTrue(TEXT("Redo restores order and targets"), Deformer->Settings[2] == A && B->CollisionGroups == TArray<int32>({2, 1}));
			UChiffonAutomationLibrary::RemoveSwing(Deformer, B);
			TestTrue(TEXT("Remove retains C target"), A->CollisionGroups == TArray<int32>({0}));
			TestTrue(TEXT("Remove retains A target"), C->CollisionGroups == TArray<int32>({1}));
			TestTrue(TEXT("Undo remove"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo restores deleted references"), Deformer->Settings[0] == B && A->CollisionGroups == TArray<int32>({0, 1}));
			// A no-op must not create an undo record or mutate references.
			UChiffonAutomationLibrary::MoveSwing(Deformer, A, 2);
			TestTrue(TEXT("No-op keeps targets"), A->CollisionGroups == TArray<int32>({0, 1}));
		});
		It("duplicates painted layers independently and permits an empty list", [this]()
		{
			UChiffonDeformer* Deformer = NewObject<UChiffonDeformer>();
			UChiffonSetting* Source = UChiffonAutomationLibrary::AddSwing(Deformer, TEXT("Cloth"));
			FChiffonMaskLayer& Layer = Source->MaskLayers.AddDefaulted_GetRef();
			Layer.Source = EChiffonMaskSource::VertexColor;
			Layer.PaintValues = {0, 0.5f, 1};
			Layer.PaintPositions = {FVector3f(1, 2, 3), FVector3f(4, 5, 6), FVector3f(7, 8, 9)};
			UChiffonSetting* Copy = UChiffonAutomationLibrary::DuplicateSwing(Deformer, Source);
			TestTrue(TEXT("Independent owned reference"), Copy != Source && Copy->GetOuter() == Deformer);
			TestTrue(TEXT("Values and positions preserved"), Copy->MaskLayers[0].PaintValues == Layer.PaintValues && Copy->MaskLayers[0].PaintPositions == Layer.PaintPositions);
			Copy->MaskLayers[0].PaintValues[0] = 1;
			TestEqual(TEXT("Paint edits do not affect source"), Layer.PaintValues[0], 0.f);
			UChiffonAutomationLibrary::RemoveSwing(Deformer, Source);
			UChiffonAutomationLibrary::RemoveSwing(Deformer, Copy);
			TestTrue(TEXT("Last swing can be removed"), Deformer->Settings.IsEmpty());
		});
	});
	Describe("Diagnostics", [this]()
	{
		It("reports effective masks and missing pins after priority and disabled filtering", [this]()
		{
			FChiffonCookMesh Mesh;
			for (const FVector3f Position : {FVector3f(0, 0, 0), FVector3f(2, 0, 0), FVector3f(0, 2, 0), FVector3f(10, 0, 0), FVector3f(12, 0, 0), FVector3f(10, 2, 0)})
			{
				FChiffonCookVertex& Vertex = Mesh.Vertices.AddDefaulted_GetRef();
				Vertex.Position = Position;
			}
			Mesh.Triangles = {FIntVector(0, 1, 2), FIntVector(3, 4, 5)};
			UChiffonSetting* First = NewObject<UChiffonSetting>();
			First->Selection = EChiffonSelection::ManualVertices;
			First->SelectedVertices = {0};
			First->InitialMask = 0;
			UChiffonSetting* Second = NewObject<UChiffonSetting>();
			Second->StitchDistance = 0;
			FChiffonMaskLayer& Layer = Second->MaskLayers.AddDefaulted_GetRef();
			Layer.Source = EChiffonMaskSource::VertexColor;
			Layer.PaintValues = {0, 0.5f, 1, 0, 1, 1};
			for (const FChiffonCookVertex& Vertex : Mesh.Vertices) Layer.PaintPositions.Add(Vertex.Position);
			FChiffonDiagnostics Result;
			FString Error;
			if (!TestTrue(TEXT("Diagnose overlap"), BuildChiffonDiagnostics(Mesh, nullptr, {First, Second}, 0, Result, Error))) return;
			const FChiffonSwingDiagnostics& Stats = Result.Swings[1];
			TestEqual(TEXT("Requested vertices"), Stats.SelectedVertices, 6);
			TestEqual(TEXT("Overridden vertices"), Stats.OverriddenVertices, 1);
			TestEqual(TEXT("Effective vertices"), Stats.EffectiveVertices, 5);
			TestEqual(TEXT("Pinned vertices"), Stats.PinnedVertices, 1);
			TestEqual(TEXT("Partial vertices"), Stats.PartialVertices, 1);
			TestEqual(TEXT("Free vertices"), Stats.FreeVertices, 3);
			TestEqual(TEXT("Weighted render mask mean"), Stats.MaskMean, 0.7f);
			TestEqual(TEXT("Two disconnected pieces"), Stats.Pieces, 2);
			TestEqual(TEXT("Priority removed one piece's only pin"), Stats.UnpinnedPieces, 1);
			First->bEnabled = false;
			TestTrue(TEXT("Diagnose disabled priority"), BuildChiffonDiagnostics(Mesh, nullptr, {First, Second}, 0, Result, Error));
			TestEqual(TEXT("Disabled range still inspectable"), Result.Swings[0].SelectedVertices, 1);
			TestEqual(TEXT("Disabled swing claims nothing"), Result.Swings[0].EffectiveVertices, 0);
			TestEqual(TEXT("Second acquires all vertices"), Result.Swings[1].EffectiveVertices, 6);
			TestEqual(TEXT("Both pins restored"), Result.Swings[1].UnpinnedPieces, 0);
			Second->bEnabled = false;
			TestTrue(TEXT("All disabled"), BuildChiffonDiagnostics(Mesh, nullptr, {First, Second}, 0, Result, Error));
			TestEqual(TEXT("Empty effective range has zero mask"), Result.Swings[1].MaskMean, 0.f);
			TestTrue(TEXT("No swings"), BuildChiffonDiagnostics(Mesh, nullptr, {}, 0, Result, Error));
			TestTrue(TEXT("Empty diagnostic list"), Result.Swings.IsEmpty());
			TestFalse(TEXT("Invalid swing rejected"), BuildChiffonDiagnostics(Mesh, nullptr, {nullptr}, 0, Result, Error));
			First->SelectedVertices = {999};
			TestFalse(TEXT("Invalid selection rejected"), BuildChiffonDiagnostics(Mesh, nullptr, {First}, 0, Result, Error));
			TestTrue(TEXT("Error identifies group"), Error.Contains(TEXT("Group 0")));
		});
	});
}
#endif
