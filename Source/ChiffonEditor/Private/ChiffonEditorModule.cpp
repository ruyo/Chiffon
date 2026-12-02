#include "Modules/ModuleManager.h"
#include "ActorFactories/ActorFactorySkeletalMesh.h"
#include "Animation/SkeletalMeshActor.h"
#include "AssetRegistry/AssetData.h"
#include "Components/SkeletalMeshComponent.h"
#include "AssetToolsModule.h"
#include "ChiffonCooker.h"
#include "ChiffonPhysicsAssetEditor.h"
#include "ChiffonDeformer.h"
#include "ChiffonSetting.h"
#include "ChiffonSettingDetails.h"
#include "ChiffonSettingEditor.h"
#include "ContentBrowserMenuContexts.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "PropertyEditorModule.h"
#include "ScopedTransaction.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "ToolMenus.h"
#include "UObject/UObjectGlobals.h"

#define LOCTEXT_NAMESPACE "ChiffonEditorModule"

class FChiffonEditorModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		ChiffonPhysicsAssetEditor::RegisterExitHandler();
		UActorFactorySkeletalMesh::RegisterDelegatesForAssetClass(
			UChiffonDeformer::StaticClass(),
			FGetSkeletalMeshFromAssetDelegate::CreateLambda([](const FAssetData& Asset) -> USkeletalMesh*
			{
				if (!Asset.IsInstanceOf<UChiffonDeformer>()) return nullptr;
				const UChiffonDeformer* Cloth = Cast<UChiffonDeformer>(Asset.GetAsset());
				return Cloth ? Cloth->Mesh.Get() : nullptr;
			}),
			FPostSkeletalMeshActorSpawnedDelegate::CreateLambda([](AActor* Actor, UObject* Asset)
			{
				// The factory may retain its last delegate when placing a plain skeletal mesh.
				if (UChiffonDeformer* Cloth = Cast<UChiffonDeformer>(Asset))
				{
					CastChecked<ASkeletalMeshActor>(Actor)->GetSkeletalMeshComponent()->SetMeshDeformer(Cloth);
				}
			}));
		auto& Properties = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
		Properties.RegisterCustomClassLayout(TEXT("ChiffonSetting"), FOnGetDetailCustomizationInstance::CreateStatic(&FChiffonSettingDetails::MakeInstance));
		// Characters in levels keep their cooked cloth data up to date by themselves.
		UChiffonDeformer::OnCheckCaches.BindStatic(&UChiffonCookLibrary::CheckDeformer);
		UChiffonDeformer::OnCookCaches.BindStatic(&UChiffonCookLibrary::CookDeformer);
		PropertyChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddLambda([](UObject* Object, FPropertyChangedEvent&)
		{
			if (Object && (Object->IsA<USkeletalMesh>() || Object->IsA<UChiffonDeformer>() || Object->IsA<UChiffonSetting>()))
			{
				UChiffonCookLibrary::InvalidateChecks();
			}
		});
		UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FChiffonEditorModule::RegisterMenus));
	}

	virtual void ShutdownModule() override
	{
		ChiffonPhysicsAssetEditor::UnregisterExitHandler();
		UActorFactorySkeletalMesh::UnregisterDelegatesForAssetClass(UChiffonDeformer::StaticClass());
		UToolMenus::UnRegisterStartupCallback(this);
		UToolMenus::UnregisterOwner(this);
		UChiffonDeformer::OnCheckCaches.Unbind();
		UChiffonDeformer::OnCookCaches.Unbind();
		FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(PropertyChangedHandle);
		if (auto* Properties = FModuleManager::GetModulePtr<FPropertyEditorModule>("PropertyEditor"))
		{
			Properties->UnregisterCustomClassLayout(TEXT("ChiffonSetting"));
		}
	}

private:
	/** Right-click a skeletal mesh > Create > Chiffon Cloth: makes the character's asset with a first swing and opens it. */
	void RegisterMenus()
	{
		FToolMenuOwnerScoped OwnerScoped(this);
		UToolMenu* Menu = UToolMenus::Get()->ExtendMenu("ContentBrowser.AssetContextMenu.SkeletalMesh.CreateSkeletalMeshSubmenu");
		if (!Menu)
		{
			return;
		}
		FToolMenuSection& Section = Menu->AddSection("Chiffon", LOCTEXT("ChiffonSection", "Chiffon"));
		Section.AddDynamicEntry("CreateChiffonCloth", FNewToolMenuSectionDelegate::CreateLambda([](FToolMenuSection& InSection)
		{
			const UContentBrowserAssetContextMenuContext* Context = InSection.FindContext<UContentBrowserAssetContextMenuContext>();
			if (!Context || Context->SelectedAssets.Num() != 1)
			{
				return;
			}
			const FAssetData Asset = Context->SelectedAssets[0];
			InSection.AddSubMenu("CreateChiffonCloth", LOCTEXT("CreateChiffon", "Chiffon Cloth"),
				LOCTEXT("CreateChiffonTip", "Creates a Chiffon Cloth asset for this mesh with a first swing, and opens it."),
				FNewToolMenuDelegate::CreateLambda([Asset](UToolMenu* SubMenu)
				{
					FToolMenuSection& Kinds = SubMenu->AddSection("Kinds", LOCTEXT("ChiffonKinds", "First Swing"));
					auto Add = [&Kinds, Asset](FName Name, const FText& Label, const FText& Tip, int32 Template)
					{
						Kinds.AddMenuEntry(Name, Label, Tip, FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([Asset, Template]()
						{
							SetUpMesh(Cast<USkeletalMesh>(Asset.GetAsset()), Template);
						})));
					};
					Add("Skirt", LOCTEXT("KindSkirt", "Skirt"), LOCTEXT("KindSkirtTip", "Pinned at the top, free from 60% of its height down."), int32(EChiffonMaskTemplate::Skirt));
					Add("Long", LOCTEXT("KindLong", "Cape / Long Cloth"), LOCTEXT("KindLongTip", "Pinned only near the top."), int32(EChiffonMaskTemplate::LongCloth));
					Add("Edges", LOCTEXT("KindEdges", "Frills / Free Edges"), LOCTEXT("KindEdgesTip", "Open edges are free; the inside is pinned."), int32(EChiffonMaskTemplate::FreeEdges));
					Add("Empty", LOCTEXT("KindEmpty", "No Swing Yet"), LOCTEXT("KindEmptyTip", "Only the asset; add swings in the editor."), -2);
				}));
		}));
	}

	static void SetUpMesh(USkeletalMesh* Mesh, int32 Template)
	{
		if (!Mesh || !GEditor)
		{
			return;
		}
		FString PackageName, AssetName;
		const FString Base = FPackageName::GetLongPackagePath(Mesh->GetOutermost()->GetName()) / (TEXT("CH_") + Mesh->GetName());
		FAssetToolsModule::GetModule().Get().CreateUniqueAssetName(Base, FString(), PackageName, AssetName);
		UChiffonDeformer* Deformer = Cast<UChiffonDeformer>(UChiffonCookLibrary::CreateChiffonAsset(PackageName, UChiffonDeformer::StaticClass()));
		if (!Deformer)
		{
			FMessageDialog::Open(EAppMsgType::Ok, FText::Format(LOCTEXT("SetUpFailed", "Could not create {0}."), FText::FromString(PackageName)));
			return;
		}
		Deformer->Mesh = Mesh;
		UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		Editors->OpenEditorForAsset(Deformer);
		IAssetEditorInstance* Instance = Editors->FindEditorForAsset(Deformer, false);
		if (Template >= -1 && Instance && Instance->GetEditorName() == TEXT("ChiffonEditor"))
		{
			static_cast<FChiffonSettingEditor*>(Instance)->AddSwing(Template);
		}
		// The mesh asset is only changed when the user says so.
		const FText Question = FText::Format(LOCTEXT("SetUpAssign",
			"{0} was created.\n\nUse it on every character with the mesh {1}? This sets the mesh's Default Mesh Deformer and modifies the mesh asset.\n\nNo: assign it yourself, on the mesh or on a Skeletal Mesh Component (Mesh Deformer)."),
			FText::FromString(Deformer->GetName()), FText::FromString(Mesh->GetName()));
		if (FMessageDialog::Open(EAppMsgType::YesNo, Question) == EAppReturnType::Yes)
		{
			const FScopedTransaction Transaction(LOCTEXT("AssignDeformer", "Set Default Mesh Deformer"));
			Mesh->Modify();
			Mesh->SetDefaultMeshDeformer(Deformer);
			Mesh->PostEditChange();
			Mesh->MarkPackageDirty();
		}
	}

	FDelegateHandle PropertyChangedHandle;
};

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FChiffonEditorModule, ChiffonEditor)
