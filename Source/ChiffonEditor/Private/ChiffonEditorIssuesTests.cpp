#include "ChiffonSettingEditor.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "ChiffonCookCache.h"
#include "ChiffonDeformer.h"
#include "Editor.h"
#include "Layout/Children.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Widgets/Text/STextBlock.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonEditorIssuesTest, "Chiffon.Editor.IssueRules", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonEditorIssuesTest::RunTest(const FString& Parameters)
{
	FChiffonSettingEditor Editor;
	Editor.Deformer = NewObject<UChiffonDeformer>();
	GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->NotifyAssetOpened(Editor.Deformer, &Editor);
	Editor.Setting = NewObject<UChiffonSetting>(Editor.Deformer);
	Editor.Cache = NewObject<UChiffonCookCache>();
	Editor.Setting->Mode = EChiffonCardMode::Follow;
	Editor.bPreviewValid = Editor.bMeshValid = true;
	Editor.SelectedCount = 1;
	const auto Rules = Editor.BuildIssueRules();
	auto HasVisibleText = [](auto& Self, const TSharedRef<SWidget>& Widget, const FText& Text) -> bool
	{
		if (!Widget->GetVisibility().IsVisible()) return false;
		if (Widget->GetType() == TEXT("STextBlock") && StaticCastSharedRef<STextBlock>(Widget)->GetText().EqualTo(Text)) return true;
		FChildren* Children = Widget->GetChildren();
		for (int32 I = 0; Children && I < Children->Num(); ++I)
			if (Self(Self, Children->GetChildAt(I), Text)) return true;
		return false;
	};
	auto CheckRows = [&](const TCHAR* Scenario, int32 ExpectedRows, int32 ExpectedFixes)
	{
		const auto Bar = Editor.BuildIssuesBar();
		Bar->SlatePrepass(1.f);
		const FText NoProblems = NSLOCTEXT("ChiffonSettingEditor", "IssueNone", "No problems");
		TestEqual(TEXT("Summary agrees with visible warnings"), HasVisibleText(HasVisibleText, Bar, NoProblems), ExpectedRows == 0);
		int32 Rows = 0, Fixes = 0;
		for (const auto& Rule : Rules)
		{
			if (Rule.IsActive())
			{
				++Rows;
				if (Rule.Fix) ++Fixes;
				TestFalse(TEXT("Active issue has an explanation"), Rule.Message().IsEmpty());
				TestTrue(TEXT("Explanation is visible"), HasVisibleText(HasVisibleText, Bar, Rule.Message()));
				if (Rule.Fix) TestTrue(TEXT("Repair button is visible"), HasVisibleText(HasVisibleText, Bar, Rule.FixLabel));
			}
		}
		TestEqual(Scenario, Rows, ExpectedRows);
		TestEqual(TEXT("Applicable repair actions"), Fixes, ExpectedFixes);
	};

	CheckRows(TEXT("Fully bound follower has no warnings"), 0, 0);
	Editor.Cache->Data.DegenerateTriangles = 1;
	CheckRows(TEXT("Shared mesh warnings apply to a fully bound follower"), 1, 0);
	Editor.UnboundFollowVertices = 1;
	Editor.Preview.UnpinnedPieces = 1;
	Editor.Setting->MaxDistance = 5.f;
	CheckRows(TEXT("Unbound follower has its own warning and no pin repair"), 2, 0);
	Editor.Cache->Data.DegenerateTriangles = 0;
	Editor.Setting->Mode = EChiffonCardMode::Simulate;
	CheckRows(TEXT("Unpinned cloth offers pin repair"), 1, 1);
	Editor.bCacheProblem = true;
	Editor.CacheStatus = FText::FromString(TEXT("Cache failed"));
	CheckRows(TEXT("Cache failure also offers rebuild"), 2, 2);
	Editor.bCacheProblem = false;
	Editor.Preview.UnpinnedPieces = 0;
	Editor.SelectedCount = 0;
	CheckRows(TEXT("Empty range gives one warning"), 1, 0);
	Editor.SelectedCount = 1;
	Editor.PreviewGuardWarning = FText::FromString(TEXT("Preview guard stopped cloth"));
	CheckRows(TEXT("Overload warning stays outside Performance and suppresses the all-clear"), 1, 0);
	Editor.PreviewGuardWarning = FText::GetEmpty();
	CheckRows(TEXT("Warnings disappear after repair"), 0, 0);
	return !HasAnyErrors();
}
#endif
