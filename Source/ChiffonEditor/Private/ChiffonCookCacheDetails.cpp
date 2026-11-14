#include "ChiffonCookCacheDetails.h"
#include "ChiffonCookCache.h"
#include "ChiffonCooker.h"
#include "ChiffonDeformer.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "IPropertyUtilities.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ChiffonCookCacheDetails"

namespace
{
int32 NumColors(const TArray<int32>& Offsets)
{
	return FMath::Max(0, Offsets.Num() - 1);
}

FText GetCacheState(UChiffonCookCache* Cache)
{
	UChiffonDeformer* Deformer = UChiffonCookLibrary::FindDeformerForCache(Cache);
	if (!Deformer)
	{
		return LOCTEXT("StateNoDeformer", "No deformer lists this cache, so it cannot be checked or rebuilt.");
	}
	FString Error;
	if (UChiffonCookLibrary::IsCacheCurrent(Deformer, Cache, Error))
	{
		return FText::Format(LOCTEXT("StateCurrent", "Up to date for {0}."), FText::FromString(Deformer->GetName()));
	}
	return FText::Format(LOCTEXT("StateStale", "Needs a rebuild for {0}: {1}"), FText::FromString(Deformer->GetName()), FText::FromString(Error));
}
}

TSharedRef<IDetailCustomization> FChiffonCookCacheDetails::MakeInstance()
{
	return MakeShared<FChiffonCookCacheDetails>();
}

void FChiffonCookCacheDetails::CustomizeDetails(IDetailLayoutBuilder& Layout)
{
	TArray<TWeakObjectPtr<UObject>> Objects;
	Layout.GetObjectsBeingCustomized(Objects);
	Layout.EditCategory("Cloth", LOCTEXT("ClothCategory", "Cloth"));
	Layout.EditCategory("Body", LOCTEXT("BodyCategory", "Body"));
	if (Objects.Num() != 1)
	{
		return;
	}
	const TWeakObjectPtr<UChiffonCookCache> Cache = Cast<UChiffonCookCache>(Objects[0].Get());
	if (!Cache.IsValid())
	{
		return;
	}

	// The cooked data itself is not editable; show what it contains instead of the raw arrays.
	IDetailCategoryBuilder& Result = Layout.EditCategory("Cook", LOCTEXT("ResultCategory", "Result"));
	const FChiffonCookedData& Data = Cache->Data;
	int32 SimulatedVertices = 0;
	for (const int32 Particle : Data.RenderToParticle)
	{
		SimulatedVertices += Particle != INDEX_NONE ? 1 : 0;
	}
	auto AddCount = [&Result](const FText& Label, const FText& Value)
	{
		Result.AddCustomRow(Label)
		.NameContent()[SNew(STextBlock).Text(Label).Font(IDetailLayoutBuilder::GetDetailFont())]
		.ValueContent()[SNew(STextBlock).Text(Value).Font(IDetailLayoutBuilder::GetDetailFont())];
	};
	AddCount(LOCTEXT("Groups", "Groups"), FText::AsNumber(Data.GroupParticleCounts.Num()));
	AddCount(LOCTEXT("Vertices", "Simulated Render Vertices"), FText::AsNumber(SimulatedVertices));
	AddCount(LOCTEXT("Particles", "Particles"), FText::AsNumber(Data.Particles.Num()));
	AddCount(LOCTEXT("Triangles", "Triangles"), FText::AsNumber(Data.Triangles.Num()));
	AddCount(LOCTEXT("Distances", "Distance Constraints (Colors)"),
		FText::Format(LOCTEXT("CountColors", "{0} ({1})"), FText::AsNumber(Data.Distances.Num()), FText::AsNumber(NumColors(Data.DistanceColorOffsets))));
	AddCount(LOCTEXT("Bends", "Bend Constraints (Colors)"),
		FText::Format(LOCTEXT("CountColors", "{0} ({1})"), FText::AsNumber(Data.Bends.Num()), FText::AsNumber(NumColors(Data.BendColorOffsets))));
	AddCount(LOCTEXT("Degenerate", "Degenerate Triangles"), FText::AsNumber(Data.DegenerateTriangles));
	AddCount(LOCTEXT("NonManifold", "Non-Manifold Edges"), FText::AsNumber(Data.NonManifoldEdges));
	{
		const FText Label = LOCTEXT("Unpinned", "Pieces Without A Pinned Vertex");
		const FText Value = Data.UnpinnedPieces > 0
			? FText::Format(LOCTEXT("UnpinnedValue", "{0} of {1} ({2} particles). They hang only from Max Swing Distance. Fix them in the setting's Mask tab."),
				FText::AsNumber(Data.UnpinnedPieces), FText::AsNumber(Data.Pieces), FText::AsNumber(Data.UnpinnedParticles))
			: FText::Format(LOCTEXT("UnpinnedNone", "0 of {0}"), FText::AsNumber(Data.Pieces));
		Result.AddCustomRow(Label)
		.NameContent()[SNew(STextBlock).Text(Label).Font(IDetailLayoutBuilder::GetDetailFont())]
		.ValueContent().MinDesiredWidth(250)
		[
			SNew(STextBlock).Text(Value).AutoWrapText(true).Font(IDetailLayoutBuilder::GetDetailFont())
			.ColorAndOpacity(Data.UnpinnedPieces > 0 ? FSlateColor(FLinearColor(1.0f, 0.75f, 0.3f)) : FSlateColor::UseForeground())
		];
	}

	// Checking reads the meshes, so it runs once per refresh rather than every frame.
	const TSharedRef<STextBlock> State = SNew(STextBlock).AutoWrapText(true).Font(IDetailLayoutBuilder::GetDetailFont()).Text(GetCacheState(Cache.Get()));
	const TSharedRef<IPropertyUtilities> Utilities = Layout.GetPropertyUtilities();
	Result.AddCustomRow(LOCTEXT("StateRow", "State"))
	.NameContent()[SNew(STextBlock).Text(LOCTEXT("StateRow", "State")).Font(IDetailLayoutBuilder::GetDetailFont())]
	.ValueContent().MinDesiredWidth(250)[State];
	Result.AddCustomRow(LOCTEXT("RebuildRow", "Rebuild"))
	.WholeRowContent()
	[
		SNew(SButton).Text(LOCTEXT("RebuildButton", "Rebuild Cache"))
		.ToolTipText(LOCTEXT("RebuildTooltip", "Rebuilds this cache with the settings of the first deformer that lists it. Save the cache afterwards."))
		.OnClicked_Lambda([Cache, State, Utilities]()
		{
			bool bBuilt = false;
			const FText Message = UChiffonCookLibrary::RebuildCacheWithItsDeformer(Cache.Get(), bBuilt);
			if (bBuilt)
			{
				Utilities->RequestForceRefresh();
			}
			else
			{
				State->SetText(Message);
			}
			return FReply::Handled();
		})
	];
}

#undef LOCTEXT_NAMESPACE
