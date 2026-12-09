#include "ChiffonPhysicsAssetEditor.h"
#include "ChiffonSettingEditor.h"
#include "ChiffonSettingDetails.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "ChiffonDeformer.h"
#include "Components/SkeletalMeshComponent.h"
#include "ContentBrowserModule.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/FileManager.h"
#include "IContentBrowserSingleton.h"
#include "IDetailCustomization.h"
#include "IDetailPropertyRow.h"
#include "IDetailsView.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "PhysicsAssetUtils.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "PropertyHandle.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "ScopedTransaction.h"
#include "SkinnedAssetCompiler.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ChiffonPhysicsAssetEditor"

namespace
{
TSet<TWeakObjectPtr<UPhysicsAsset>> OpenedPhysicsAssets;
FDelegateHandle EditorPreExitHandle;

class FChiffonPhysicsAssetDetails : public IDetailCustomization
{
public:

	explicit FChiffonPhysicsAssetDetails(TSharedRef<SWidget> InActions) : Actions(InActions) {}

	virtual void CustomizeDetails(IDetailLayoutBuilder& Details) override
	{
		ChiffonCustomizeSolverDetails(Details);
		const TSharedRef<IPropertyHandle> Property = Details.GetProperty(GET_MEMBER_NAME_CHECKED(UChiffonDeformer, PhysicsAsset));
		if (IDetailPropertyRow* Row = Details.EditDefaultProperty(Property))
		{
			Row->CustomWidget().WholeRowContent()
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(0.45f).VAlign(VAlign_Center)[Property->CreatePropertyNameWidget()]
					+ SHorizontalBox::Slot().FillWidth(0.55f)[Property->CreatePropertyValueWidget()]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 0)[Actions]
			];
		}
	}

private:
	TSharedRef<SWidget> Actions;
};
}

void ChiffonPhysicsAssetEditor::CloseEditors()
{
	// Script-driven QUIT_EDITOR can bypass OnEditorClose. Waiting for Slate shutdown
	// is too late: FPhysicsAssetEditor's destructor accesses UImportSubsystem.
	const TSet<TWeakObjectPtr<UPhysicsAsset>> AssetsToClose = MoveTemp(OpenedPhysicsAssets);
	OpenedPhysicsAssets.Reset();
	UAssetEditorSubsystem* Editors = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
	if (!Editors)
	{
		return;
	}
	for (const TWeakObjectPtr<UPhysicsAsset>& Asset : AssetsToClose)
	{
		if (Asset.IsValid() && Editors->FindEditorForAsset(Asset.Get(), false))
		{
			UE_LOG(LogTemp, Display, TEXT("Chiffon: closing Physics Asset editor before editor subsystem shutdown: %s"), *Asset->GetPathName());
			Editors->CloseAllEditorsForAsset(Asset.Get());
		}
	}
}

void ChiffonPhysicsAssetEditor::RegisterExitHandler()
{
	if (!EditorPreExitHandle.IsValid())
	{
		EditorPreExitHandle = FEditorDelegates::OnEditorPreExit.AddStatic(&CloseEditors);
	}
}

void ChiffonPhysicsAssetEditor::UnregisterExitHandler()
{
	FEditorDelegates::OnEditorPreExit.Remove(EditorPreExitHandle);
	EditorPreExitHandle.Reset();
	OpenedPhysicsAssets.Reset();
}

void FChiffonSettingEditor::ConfigurePhysicsAssetDetails()
{
	CharacterDetails->RegisterInstancedCustomPropertyLayout(UChiffonDeformer::StaticClass(),
		FOnGetDetailCustomizationInstance::CreateLambda([this]()
		{
			return MakeShared<FChiffonPhysicsAssetDetails>(
				SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(4, 4))
				+ SWrapBox::Slot()
				[
					SNew(SButton).Text(LOCTEXT("CreateAssign", "Create and Assign"))
					.ToolTipText(LOCTEXT("CreateAssignTip", "Generate spheres or capsules from this mesh and assign the new Physics Asset to this Chiffon asset."))
					.IsEnabled_Lambda([this]() { return Deformer && Deformer->Mesh && GEditor && !GEditor->PlayWorld; })
					.OnClicked_Raw(this, &FChiffonSettingEditor::CreatePhysicsAsset)
				]
				+ SWrapBox::Slot()
				[
					SNew(SButton).Text(LOCTEXT("Edit", "Edit"))
					.ToolTipText(LOCTEXT("EditTip", "Open the Physics Asset used by this preview in Unreal's Physics Asset Editor. Editing a shared asset affects all its users."))
					.IsEnabled_Lambda([this]() { return GetEffectivePhysicsAsset(false) && GEditor && !GEditor->PlayWorld; })
					.OnClicked_Raw(this, &FChiffonSettingEditor::EditPhysicsAsset)
				]);
		}));
}

UPhysicsAsset* FChiffonSettingEditor::GetEffectivePhysicsAsset(bool bUseCard) const
{
	if (bUseCard && Setting && Setting->PhysicsAssetOverride) return Setting->PhysicsAssetOverride.Get();
	return Deformer && Deformer->PhysicsAsset ? Deformer->PhysicsAsset.Get() :
		PreviewComponent ? PreviewComponent->GetPhysicsAsset() : Deformer && Deformer->Mesh ? Deformer->Mesh->GetPhysicsAsset() : nullptr;
}

FReply FChiffonSettingEditor::EditPhysicsAsset()
{
	if (UPhysicsAsset* Asset = GetEffectivePhysicsAsset(false); Asset && GEditor && !GEditor->PlayWorld)
	{
		if (GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAsset(Asset))
		{
			OpenedPhysicsAssets.Add(Asset);
		}
	}
	return FReply::Handled();
}

FReply FChiffonSettingEditor::CreatePhysicsAsset()
{
	if (!Deformer || !Deformer->Mesh || !GEditor || GEditor->PlayWorld)
	{
		return FReply::Handled();
	}
	bool bAccepted = false;
	bool bSphere = false;
	float MinBoneSize = 20.0f;
	const TSharedRef<SWindow> Window = SNew(SWindow)
		.Title(LOCTEXT("CreateTitle", "Create Chiffon Physics Asset"))
		.SizingRule(ESizingRule::Autosized).SupportsMinimize(false).SupportsMaximize(false);
	Window->SetContent(
		SNew(SBox).WidthOverride(460.0f).Padding(16)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 12)
			[
				SNew(STextBlock).AutoWrapText(true).Text(FText::Format(LOCTEXT("Mesh", "Mesh: {0}"), FText::FromString(Deformer->Mesh->GetName())))
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SSegmentedControl<bool>).Value_Lambda([&]() { return bSphere; })
				.OnValueChanged_Lambda([&](bool Value) { bSphere = Value; })
				+ SSegmentedControl<bool>::Slot(false).Text(LOCTEXT("Capsule", "Capsule"))
				+ SSegmentedControl<bool>::Slot(true).Text(LOCTEXT("Sphere", "Sphere"))
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 12)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
				[SNew(STextBlock).Text(LOCTEXT("MinBoneSize", "Minimum Bone Size (cm)"))]
				+ SHorizontalBox::Slot().FillWidth(1)
				[
					SNew(SSpinBox<float>).MinValue(0.0f).MaxValue(1000.0f)
					.Value_Lambda([&]() { return MinBoneSize; })
					.OnValueChanged_Lambda([&](float Value) { MinBoneSize = Value; })
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 12)
			[
				SNew(STextBlock).AutoWrapText(true)
				.Text(LOCTEXT("GenerationHint", "Shapes are fitted to LOD 0 skin weights. Clothing in the same mesh may enlarge them. Use Edit after creation to adjust the fit. Choose the destination and name next; save both assets when finished."))
			]
			+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 8, 0)
				[SNew(SButton).Text(LOCTEXT("ChooseDestination", "Choose Destination"))
					.OnClicked_Lambda([&]() { bAccepted = true; Window->RequestDestroyWindow(); return FReply::Handled(); })]
				+ SHorizontalBox::Slot().AutoWidth()
				[SNew(SButton).Text(LOCTEXT("Cancel", "Cancel"))
					.OnClicked_Lambda([&]() { Window->RequestDestroyWindow(); return FReply::Handled(); })]
			]
		]);
	GEditor->EditorAddModalWindow(Window);
	if (!bAccepted)
	{
		return FReply::Handled();
	}

	FString PackageName, AssetName;
	const FString Base = FPackageName::GetLongPackagePath(Deformer->GetOutermost()->GetName()) / (TEXT("PHYS_") + Deformer->GetName());
	FAssetToolsModule::GetModule().Get().CreateUniqueAssetName(Base, TEXT(""), PackageName, AssetName);
	FSaveAssetDialogConfig Config;
	Config.DialogTitleOverride = LOCTEXT("SaveTitle", "Create and Assign Physics Asset");
	Config.DefaultPath = FPackageName::GetLongPackagePath(PackageName);
	Config.DefaultAssetName = AssetName;
	Config.AssetClassNames.Add(UPhysicsAsset::StaticClass()->GetClassPathName());
	Config.ExistingAssetPolicy = ESaveAssetDialogExistingAssetPolicy::Disallow;
	const FString ObjectPath = FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser")).Get().CreateModalSaveAssetDialog(Config);
	if (ObjectPath.IsEmpty())
	{
		return FReply::Handled();
	}
	FText Error;
	if (!CreateAndAssignPhysicsAsset(ObjectPath, bSphere, MinBoneSize, Error))
	{
		FMessageDialog::Open(EAppMsgType::Ok, Error);
	}
	else
	{
		CharacterDetails->RequestForceRefresh();
		SetActiveTab(3);
		bShowPhysicsAsset = true;
		RedrawPreview();
	}
	return FReply::Handled();
}

bool FChiffonSettingEditor::CreateAndAssignPhysicsAsset(const FString& ObjectPath, bool bSphere, float MinBoneSize, FText& OutError)
{
	OutError = FText::GetEmpty();
	if (!Deformer || !Deformer->Mesh || !GEditor || GEditor->PlayWorld || !FMath::IsFinite(MinBoneSize) || MinBoneSize < 0)
	{
		OutError = LOCTEXT("InvalidInput", "Choose a skeletal mesh and a valid minimum bone size, and stop Play before creating a Physics Asset.");
		return false;
	}
	// The save dialog returns an object path, not a folder or a long package name.
	const FString PackageName = FPackageName::ObjectPathToPackageName(ObjectPath);
	const FString AssetName = FPackageName::ObjectPathToObjectName(ObjectPath);
	FString Folder;
	if (!FPackageName::IsValidObjectPath(ObjectPath, &OutError) || !FPackageName::IsValidLongPackageName(PackageName, false, &OutError))
	{
		return false;
	}
	if (AssetName != FPackageName::GetLongPackageAssetName(PackageName) ||
		!FPackageName::TryConvertLongPackageNameToFilename(FPackageName::GetLongPackagePath(PackageName) + TEXT("/"), Folder) ||
		!IFileManager::Get().DirectoryExists(*Folder))
	{
		OutError = LOCTEXT("InvalidDestination", "Choose an existing content folder and a matching package and asset name.");
		return false;
	}
	if (FPackageName::DoesPackageExist(PackageName) || FindPackage(nullptr, *PackageName))
	{
		OutError = LOCTEXT("AlreadyExists", "An asset or package already exists at this destination. Choose a different name.");
		return false;
	}
	USkeletalMesh* SourceMesh = Deformer->Mesh;
	USkinnedAsset* Assets[] = { SourceMesh };
	FSkinnedAssetCompilingManager::Get().FinishCompilation(Assets);
	const FSkeletalMeshRenderData* RenderData = SourceMesh->GetResourceForRendering();
	if (!RenderData || RenderData->LODRenderData.IsEmpty() || RenderData->LODRenderData[0].GetNumVertices() == 0 || SourceMesh->GetRefSkeleton().GetNum() == 0)
	{
		OutError = LOCTEXT("InvalidMesh", "The mesh needs LOD 0 vertices and a reference skeleton to generate collision shapes.");
		return false;
	}
	// Generate off-asset first. A failed generation must leave no destination package or changed assignment.
	TStrongObjectPtr<UPhysicsAsset> Asset(NewObject<UPhysicsAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	FPhysAssetCreateParams Params;
	Params.GeomType = bSphere ? EFG_Sphere : EFG_Sphyl;
	Params.MinBoneSize = MinBoneSize;
	Params.bCreateConstraints = false;
	if (!FPhysicsAssetUtils::CreateFromSkeletalMesh(Asset.Get(), SourceMesh, Params, OutError, false))
	{
		return false;
	}
	Asset->UpdateBodySetupIndexMap();
	Asset->UpdateBoundsBodiesArray();
	UPackage* Package = CreatePackage(*PackageName);
	if (!Package || !Asset->Rename(*AssetName, Package, REN_DontCreateRedirectors | REN_NonTransactional) || Asset->GetPathName() != ObjectPath)
	{
		OutError = LOCTEXT("PublishFailed", "Could not create the Physics Asset at the selected destination.");
		return false;
	}
	Asset->SetFlags(RF_Public | RF_Standalone);
	FAssetRegistryModule::AssetCreated(Asset.Get());
	Asset->MarkPackageDirty();
	{
		const FScopedTransaction Transaction(LOCTEXT("AssignTransaction", "Assign Chiffon Physics Asset"));
		Deformer->Modify();
		Deformer->PhysicsAsset = Asset.Get();
		FProperty* Property = FindFProperty<FProperty>(UChiffonDeformer::StaticClass(), GET_MEMBER_NAME_CHECKED(UChiffonDeformer, PhysicsAsset));
		check(Property);
		FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
		Deformer->PostEditChangeProperty(Event);
		Deformer->MarkPackageDirty();
	}
	return true;
}

#undef LOCTEXT_NAMESPACE
