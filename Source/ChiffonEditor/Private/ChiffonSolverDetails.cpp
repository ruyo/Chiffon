#include "ChiffonSettingDetails.h"
#include "ChiffonDeformer.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "IDetailGroup.h"
#include "IDetailPropertyRow.h"
#include "PropertyHandle.h"
#include "ScopedTransaction.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ChiffonSolverDetails"

namespace
{
/** Iteration counts that Quality sets. UI only: the asset stores the counts, never the quality name. */
struct FChiffonSolverQuality
{
	FText Name;
	FText Tip;
	int32 Substeps;
	int32 SolverIterations;
	int32 ShapeIterations;
	int32 SkinPositionIterations;
	int32 LocalVolumeIterations;
	int32 MaxStretchIterations;
	int32 MeshPushOutIterations;
};

TConstArrayView<FChiffonSolverQuality> GetSolverQualities()
{
	// Medium is the default of a new character asset. Low halves the work, High roughly doubles it (not measured).
	static const FChiffonSolverQuality Qualities[] = {
		{ LOCTEXT("QualityLow", "Low"), LOCTEXT("QualityLowTip", "1 substep and 1 pass of each correction. Fastest; cloth stretches and passes through more."), 1, 1, 1, 1, 1, 1, 1 },
		{ LOCTEXT("QualityMedium", "Medium"), LOCTEXT("QualityMediumTip", "2 substeps and 2 passes of each correction. The default of new characters."), 2, 2, 2, 2, 2, 2, 1 },
		{ LOCTEXT("QualityHigh", "High"), LOCTEXT("QualityHighTip", "4 substeps and 4 passes of each correction, 2 mesh contact passes. Stiffer and steadier, slower."), 4, 4, 4, 4, 4, 4, 2 },
	};
	return Qualities;
}

const FName QualityFields[] = {
	GET_MEMBER_NAME_CHECKED(UChiffonDeformer, Substeps),
	GET_MEMBER_NAME_CHECKED(UChiffonDeformer, SolverIterations),
	GET_MEMBER_NAME_CHECKED(UChiffonDeformer, ShapeIterations),
	GET_MEMBER_NAME_CHECKED(UChiffonDeformer, SkinPositionIterations),
	GET_MEMBER_NAME_CHECKED(UChiffonDeformer, LocalVolumeIterations),
	GET_MEMBER_NAME_CHECKED(UChiffonDeformer, MaxStretchIterations),
	GET_MEMBER_NAME_CHECKED(UChiffonDeformer, MeshPushOutIterations),
};

int32 QualityValue(const FChiffonSolverQuality& Quality, int32 Field)
{
	const int32 Values[] = { Quality.Substeps, Quality.SolverIterations, Quality.ShapeIterations, Quality.SkinPositionIterations,
		Quality.LocalVolumeIterations, Quality.MaxStretchIterations, Quality.MeshPushOutIterations };
	return Values[Field];
}
}

void ChiffonCustomizeSolverDetails(IDetailLayoutBuilder& Layout)
{
	IDetailCategoryBuilder& Solver = Layout.EditCategory(TEXT("Solver"));
	TArray<TSharedRef<IPropertyHandle>> Handles;
	for (const FName Field : QualityFields)
	{
		Handles.Add(Layout.GetProperty(Field, UChiffonDeformer::StaticClass()));
	}

	// The quality whose counts all match, or none (Custom).
	auto FindQuality = [Handles]() -> int32
	{
		const TConstArrayView<FChiffonSolverQuality> Qualities = GetSolverQualities();
		for (int32 Index = 0; Index < Qualities.Num(); ++Index)
		{
			bool bMatch = true;
			for (int32 Field = 0; Field < Handles.Num() && bMatch; ++Field)
			{
				int32 Value = 0;
				bMatch = Handles[Field]->GetValue(Value) == FPropertyAccess::Success && Value == QualityValue(Qualities[Index], Field);
			}
			if (bMatch) return Index;
		}
		return INDEX_NONE;
	};

	Solver.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonDeformer, bLightweightMode), UChiffonDeformer::StaticClass());
	Solver.AddProperty(GET_MEMBER_NAME_CHECKED(UChiffonDeformer, bUseBendConstraints), UChiffonDeformer::StaticClass());
	Solver.AddCustomRow(LOCTEXT("QualityRow", "Quality"))
	.NameContent()
	[
		SNew(STextBlock).Text(LOCTEXT("QualityRow", "Quality")).Font(IDetailLayoutBuilder::GetDetailFont())
		.ToolTipText(LOCTEXT("QualityRowTip", "Sets the substeps and iteration counts below at once. Custom = the counts were changed by hand. Swings that override a count keep their own value."))
	]
	.ValueContent().MinDesiredWidth(140)
	[
		SNew(SComboButton)
		.ButtonContent()
		[
			SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFont()).Text_Lambda([FindQuality]()
			{
				const int32 Index = FindQuality();
				return Index == INDEX_NONE ? LOCTEXT("QualityCustom", "Custom") : GetSolverQualities()[Index].Name;
			})
		]
		.OnGetMenuContent_Lambda([Handles]()
		{
			FMenuBuilder Menu(true, nullptr);
			for (const FChiffonSolverQuality& Quality : GetSolverQualities())
			{
				Menu.AddMenuEntry(Quality.Name, Quality.Tip, FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([Handles, &Quality]()
				{
					const FScopedTransaction Transaction(LOCTEXT("SetQuality", "Set Chiffon Solver Quality"));
					for (int32 Field = 0; Field < Handles.Num(); ++Field)
					{
						Handles[Field]->SetValue(QualityValue(Quality, Field));
					}
				})));
			}
			return Menu.MakeWidget();
		})
	];

	// The counts themselves, for fine tuning. Changing one makes Quality read Custom.
	IDetailGroup& Iterations = Solver.AddGroup(TEXT("Iterations"), LOCTEXT("IterationsGroup", "Iterations"), false, false);
	for (const TSharedRef<IPropertyHandle>& Handle : Handles)
	{
		Iterations.AddPropertyRow(Handle);
	}
	const FName Extra[] = {
		GET_MEMBER_NAME_CHECKED(UChiffonDeformer, bCoarseToFineStretch),
		GET_MEMBER_NAME_CHECKED(UChiffonDeformer, CapsulePushOutIterations),
	};
	for (const FName Field : Extra)
	{
		Iterations.AddPropertyRow(Layout.GetProperty(Field, UChiffonDeformer::StaticClass()));
	}
}

#undef LOCTEXT_NAMESPACE
