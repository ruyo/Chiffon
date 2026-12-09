#include "ChiffonCompatCommandlet.h"
#include "ChiffonCookCache.h"
#include "ChiffonCooker.h"
#include "ChiffonDeformer.h"
#include "ChiffonMotionPreset.h"
#include "ChiffonSetting.h"
#include "Dom/JsonObject.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "Serialization/CustomVersion.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"

DEFINE_LOG_CATEGORY_STATIC(LogChiffonCompat, Log, All);

namespace ChiffonCompat
{
using FValues = TMap<FString, FString>;
constexpr int64 MaxSampleBytes = 200 * 1024;
const TCHAR* const MeshPath = TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube");
const TCHAR* const SampleNames[] = { TEXT("Character_Default"), TEXT("Character_Changed"), TEXT("Preset_Default"), TEXT("Preset_Changed") };

FString GetRoot()
{
	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("Chiffon"));
	return Plugin ? FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir() / TEXT("Tests/Compat")) : FString();
}

/** The samples live outside Content, so they neither show up in the Content Browser nor get packaged. */
struct FMount
{
	FString Root, Directory;
	FMount(const TCHAR* InRoot, const FString& InDirectory) : Root(InRoot), Directory(InDirectory / TEXT(""))
	{
		FPackageName::RegisterMountPoint(Root, Directory);
	}
	~FMount()
	{
		FPackageName::UnRegisterMountPoint(Root, Directory);
	}
};

bool IsSaved(const FProperty* Property)
{
	// The cook cache is rebuilt from the settings, so its format is not covered.
	return !Property->HasAnyPropertyFlags(CPF_Transient) && Property->GetFName() != GET_MEMBER_NAME_CHECKED(UChiffonDeformer, CookCaches);
}

bool IsOurs(const UField* Type)
{
	return Type && Type->GetOutermost()->GetFName() == TEXT("/Script/Chiffon");
}

void DumpStruct(const UStruct* Struct, const void* Data, const FString& Prefix, FValues& Out);

void DumpValue(const FProperty* Property, const void* Value, const FString& Key, FValues& Out)
{
	if (const FStructProperty* Struct = CastField<FStructProperty>(Property))
	{
		DumpStruct(Struct->Struct, Value, Key + TEXT("."), Out);
	}
	else if (const FArrayProperty* Array = CastField<FArrayProperty>(Property))
	{
		FScriptArrayHelper Helper(Array, Value);
		Out.Add(Key + TEXT(".Num"), LexToString(Helper.Num()));
		for (int32 I = 0; I < Helper.Num(); ++I)
		{
			DumpValue(Array->Inner, Helper.GetRawPtr(I), FString::Printf(TEXT("%s[%d]"), *Key, I), Out);
		}
	}
	else if (const FObjectPropertyBase* Object = CastField<FObjectPropertyBase>(Property))
	{
		const UObject* Target = Object->GetObjectPropertyValue(Value);
		if (const UChiffonSetting* Setting = Cast<UChiffonSetting>(Target))
		{
			Out.Add(Key, Setting->GetName());
			DumpStruct(Setting->GetClass(), Setting, Key + TEXT("."), Out);
		}
		else
		{
			Out.Add(Key, GetNameSafe(Target));
		}
	}
	else
	{
		FString Text;
		Property->ExportTextItem_Direct(Text, Value, nullptr, nullptr, PPF_None);
		Out.Add(Key, Text);
	}
}

void DumpStruct(const UStruct* Struct, const void* Data, const FString& Prefix, FValues& Out)
{
	const bool bClass = Struct->IsA<UClass>();
	for (TFieldIterator<FProperty> It(Struct, bClass ? EFieldIteratorFlags::ExcludeSuper : EFieldIteratorFlags::IncludeSuper); It; ++It)
	{
		if (IsSaved(*It))
		{
			DumpValue(*It, It->ContainerPtrToValuePtr<void>(Data), Prefix + It->GetName(), Out);
		}
	}
}

FValues Dump(const UObject* Object)
{
	FValues Out;
	DumpStruct(Object->GetClass(), Object, FString(), Out);
	return Out;
}

void AddSchema(const UStruct* Struct, TSet<const UField*>& Seen, FValues& Out);

void AddSchemaOf(const FProperty* Property, TSet<const UField*>& Seen, FValues& Out)
{
	if (const FArrayProperty* Array = CastField<FArrayProperty>(Property))
	{
		AddSchemaOf(Array->Inner, Seen, Out);
	}
	else if (const FStructProperty* Struct = CastField<FStructProperty>(Property))
	{
		if (IsOurs(Struct->Struct))
		{
			AddSchema(Struct->Struct, Seen, Out);
		}
	}
	else if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
	{
		const UEnum* Enum = EnumProperty->GetEnum();
		if (!IsOurs(Enum) || Seen.Contains(Enum))
		{
			return;
		}
		Seen.Add(Enum);
		for (int32 I = 0; I < Enum->NumEnums() - (Enum->ContainsExistingMax() ? 1 : 0); ++I)
		{
			Out.Add(FString::Printf(TEXT("enum.%s.%s"), *Enum->GetName(), *Enum->GetNameStringByIndex(I)), LexToString(Enum->GetValueByIndex(I)));
		}
	}
}

void AddSchema(const UStruct* Struct, TSet<const UField*>& Seen, FValues& Out)
{
	if (Seen.Contains(Struct))
	{
		return;
	}
	Seen.Add(Struct);
	for (TFieldIterator<FProperty> It(Struct, EFieldIteratorFlags::ExcludeSuper); It; ++It)
	{
		if (!IsSaved(*It))
		{
			continue;
		}
		FString Extended;
		const FString Type = It->GetCPPType(&Extended);
		Out.Add(FString::Printf(TEXT("type.%s.%s"), *Struct->GetName(), *It->GetName()), Type + Extended);
		AddSchemaOf(*It, Seen, Out);
	}
	const FString Prefix = FString::Printf(TEXT("default.%s."), *Struct->GetName());
	if (const UClass* Class = Cast<UClass>(Struct))
	{
		DumpStruct(Class, Class->GetDefaultObject(), Prefix, Out);
	}
	else if (const UScriptStruct* Script = Cast<UScriptStruct>(Struct))
	{
		const FStructOnScope Defaults(Script);
		DumpStruct(Script, Defaults.GetStructMemory(), Prefix, Out);
	}
}

/** Everything that decides how an asset is read: property names and types, defaults (omitted on disk), enums and versions. */
FValues GetSchema()
{
	FValues Out;
	TSet<const UField*> Seen;
	AddSchema(UChiffonDeformer::StaticClass(), Seen, Out);
	AddSchema(UChiffonSetting::StaticClass(), Seen, Out);
	AddSchema(UChiffonMotionPreset::StaticClass(), Seen, Out);
	const FCustomVersionContainer Registered = FCurrentCustomVersions::GetAll();
	for (const FCustomVersion& Version : Registered.GetAllVersions())
	{
		const FString Name = Version.GetFriendlyName().ToString();
		if (Name.StartsWith(TEXT("Chiffon")))
		{
			Out.Add(TEXT("version.") + Name, FString::Printf(TEXT("%s %d"), *Version.Key.ToString(), Version.Version));
		}
	}
	return Out;
}

TSharedPtr<FJsonObject> ToJson(FValues Values)
{
	Values.KeySort(TLess<FString>());
	TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	for (const auto& Pair : Values)
	{
		Json->SetStringField(Pair.Key, Pair.Value);
	}
	return Json;
}

FValues FromJson(const TSharedPtr<FJsonObject>& Json)
{
	FValues Out;
	if (Json)
	{
		for (const auto& Pair : Json->Values)
		{
			Out.Add(FString(*Pair.Key), Pair.Value->AsString());
		}
	}
	return Out;
}

TSharedPtr<FJsonObject> ReadJson(const FString& File)
{
	FString Text;
	TSharedPtr<FJsonObject> Json;
	if (FFileHelper::LoadFileToString(Text, *File))
	{
		FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Json);
	}
	return Json;
}

/** Sample folders from oldest to newest. Folder names are v<major>_<minor>_<patch>, because package paths cannot hold dots. */
TArray<FString> GetVersions()
{
	TArray<FString> Out;
	IFileManager::Get().FindFiles(Out, *(GetRoot() / TEXT("*")), false, true);
	auto Parse = [](const FString& Name)
	{
		TArray<FString> Parts;
		Name.Mid(1).ParseIntoArray(Parts, TEXT("_"));
		int64 Key = 0;
		for (int32 I = 0; I < 3; ++I)
		{
			Key = Key * 100000 + (Parts.IsValidIndex(I) ? FCString::Atoi(*Parts[I]) : 0);
		}
		return Key;
	};
	Out.Sort([&](const FString& A, const FString& B) { return Parse(A) < Parse(B); });
	return Out;
}

TArray<FString> Compare(const FValues& Expected, const FValues& Actual, bool bReportNew)
{
	TArray<FString> Out;
	for (const auto& Pair : Expected)
	{
		const FString* Value = Actual.Find(Pair.Key);
		if (!Value)
		{
			Out.Add(FString::Printf(TEXT("%s: missing (was '%s')"), *Pair.Key, *Pair.Value));
		}
		else if (!Value->Equals(Pair.Value, ESearchCase::CaseSensitive))
		{
			Out.Add(FString::Printf(TEXT("%s: '%s' became '%s'"), *Pair.Key, *Pair.Value, **Value));
		}
	}
	if (bReportNew)
	{
		for (const auto& Pair : Actual)
		{
			if (!Expected.Contains(Pair.Key))
			{
				Out.Add(FString::Printf(TEXT("%s: new ('%s')"), *Pair.Key, *Pair.Value));
			}
		}
	}
	return Out;
}

void Change(const FProperty* Property, void* Value, UPackage* Package);

void ChangeAll(const UStruct* Struct, void* Data, UPackage* Package)
{
	for (TFieldIterator<FProperty> It(Struct, Struct->IsA<UClass>() ? EFieldIteratorFlags::ExcludeSuper : EFieldIteratorFlags::IncludeSuper); It; ++It)
	{
		if (IsSaved(*It) && It->GetFName() != GET_MEMBER_NAME_CHECKED(UChiffonDeformer, Settings))
		{
			Change(*It, It->ContainerPtrToValuePtr<void>(Data), Package);
		}
	}
}

/** Sets a value that differs from the current one. Goes through reflection, so that new properties are never left out. */
void Change(const FProperty* Property, void* Value, UPackage* Package)
{
	if (const FBoolProperty* Bool = CastField<FBoolProperty>(Property))
	{
		Bool->SetPropertyValue(Value, !Bool->GetPropertyValue(Value));
	}
	else if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
	{
		const UEnum* Enum = EnumProperty->GetEnum();
		const FNumericProperty* Number = EnumProperty->GetUnderlyingProperty();
		const int32 Count = Enum->NumEnums() - (Enum->ContainsExistingMax() ? 1 : 0);
		const int32 Index = Enum->GetIndexByValue(Number->GetSignedIntPropertyValue(Value));
		Number->SetIntPropertyValue(Value, Enum->GetValueByIndex((Index + 1) % Count));
	}
	else if (const FNumericProperty* Number = CastField<FNumericProperty>(Property))
	{
		const bool bFloat = Number->IsFloatingPoint();
		const FString Max = Property->GetMetaData(TEXT("ClampMax"));
		const double Old = bFloat ? Number->GetFloatingPointPropertyValue(Value) : double(Number->GetSignedIntPropertyValue(Value));
		const double Step = bFloat ? 0.25 : 1;
		const double New = !Max.IsEmpty() && Old + Step > FCString::Atod(*Max) ? Old - Step : Old + Step;
		if (bFloat)
		{
			Number->SetFloatingPointPropertyValue(Value, New);
		}
		else
		{
			Number->SetIntPropertyValue(Value, int64(New));
		}
	}
	else if (const FStrProperty* String = CastField<FStrProperty>(Property))
	{
		String->SetPropertyValue(Value, TEXT("Changed_") + Property->GetName());
	}
	else if (const FNameProperty* Name = CastField<FNameProperty>(Property))
	{
		Name->SetPropertyValue(Value, *(TEXT("Changed_") + Property->GetName()));
	}
	else if (const FStructProperty* Struct = CastField<FStructProperty>(Property))
	{
		ChangeAll(Struct->Struct, Value, Package);
	}
	else if (const FArrayProperty* Array = CastField<FArrayProperty>(Property))
	{
		FScriptArrayHelper Helper(Array, Value);
		Helper.EmptyAndAddValues(2);
		for (int32 I = 0; I < 2; ++I)
		{
			Change(Array->Inner, Helper.GetRawPtr(I), Package);
		}
	}
	else if (const FObjectPropertyBase* Object = CastField<FObjectPropertyBase>(Property))
	{
		if (Object->PropertyClass == USkeletalMesh::StaticClass())
		{
			Object->SetObjectPropertyValue(Value, LoadObject<USkeletalMesh>(nullptr, MeshPath));
		}
		else if (Object->PropertyClass == UPhysicsAsset::StaticClass())
		{
			UPhysicsAsset* Physics = FindObject<UPhysicsAsset>(Package, TEXT("PhysicsFixture"));
			Object->SetObjectPropertyValue(Value, Physics ? Physics : NewObject<UPhysicsAsset>(Package, TEXT("PhysicsFixture"), RF_Public));
		}
		else
		{
			checkf(false, TEXT("No sample value for %s"), *Property->GetPathName());
		}
	}
	else
	{
		checkf(false, TEXT("No sample value for %s"), *Property->GetPathName());
	}
}

UObject* MakeSample(const FString& Name, UPackage* Package)
{
	constexpr EObjectFlags Flags = RF_Public | RF_Standalone;
	const bool bChanged = Name.EndsWith(TEXT("Changed"));
	if (Name.StartsWith(TEXT("Preset")))
	{
		UChiffonMotionPreset* Preset = NewObject<UChiffonMotionPreset>(Package, *Name, Flags);
		if (bChanged)
		{
			ChangeAll(Preset->GetClass(), Preset, Package);
		}
		return Preset;
	}
	UChiffonDeformer* Deformer = NewObject<UChiffonDeformer>(Package, *Name, Flags);
	auto Add = [Deformer]()
	{
		UChiffonSetting* Setting = NewObject<UChiffonSetting>(Deformer, *FString::Printf(TEXT("Swing%d"), Deformer->Settings.Num()));
		Deformer->Settings.Add(Setting);
		return Setting;
	};
	if (!bChanged)
	{
		Add();
		return Deformer;
	}
	ChangeAll(Deformer->GetClass(), Deformer, Package);
	ChangeAll(UChiffonSetting::StaticClass(), Add(), Package);
	UChiffonSetting* Layers = Add();
	const UEnum* Sources = StaticEnum<EChiffonMaskSource>();
	for (int32 I = 0; I < Sources->NumEnums() - 1; ++I)
	{
		FChiffonMaskLayer& Layer = Layers->MaskLayers.AddDefaulted_GetRef();
		Layer.Source = EChiffonMaskSource(Sources->GetValueByIndex(I));
		// Zero is the value most easily lost: it differs from the default but equals zeroed memory.
		Layer.Strength = I % 2 ? 1.f : 0.f;
		if (Layer.Source == EChiffonMaskSource::VertexColor)
		{
			for (int32 V = 0; V < 8; ++V)
			{
				Layer.PaintValues.Add(V / 8.f);
				Layer.PaintPositions.Emplace(V, -V, V * 0.5f);
			}
		}
	}
	return Deformer;
}

bool Save(UPackage* Package, UObject* Asset)
{
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	const FString File = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
	return UPackage::SavePackage(Package, Asset, *File, Args);
}
}

UChiffonCompatCommandlet::UChiffonCompatCommandlet()
{
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
}

int32 UChiffonCompatCommandlet::Main(const FString& Params)
{
	using namespace ChiffonCompat;
	FString Version;
	if (!FParse::Value(*Params, TEXT("Version="), Version) || !Version.StartsWith(TEXT("v")) || Version.Contains(TEXT(".")))
	{
		UE_LOG(LogChiffonCompat, Error, TEXT("Pass -Version=v0_1_0 (underscores)"));
		return 1;
	}
	const FString Directory = GetRoot() / Version;
	if (IFileManager::Get().DirectoryExists(*Directory))
	{
		UE_LOG(LogChiffonCompat, Error, TEXT("%s already exists. Samples are never regenerated."), *Directory);
		return 1;
	}
	const FValues Schema = GetSchema();
	const TArray<FString> Versions = GetVersions();
	if (!Versions.IsEmpty())
	{
		const TSharedPtr<FJsonObject> Last = ReadJson(GetRoot() / Versions.Last() / TEXT("expected.json"));
		const TSharedPtr<FJsonObject>* LastSchema = nullptr;
		if (Last && Last->TryGetObjectField(TEXT("schema"), LastSchema) && Compare(FromJson(*LastSchema), Schema, true).IsEmpty())
		{
			UE_LOG(LogChiffonCompat, Error, TEXT("The saved format is the same as %s. No new sample is needed."), *Versions.Last());
			return 1;
		}
	}
	IFileManager::Get().MakeDirectory(*Directory, true);
	const FMount Mount(TEXT("/ChiffonCompat/"), GetRoot());
	TSharedPtr<FJsonObject> Assets = MakeShared<FJsonObject>();
	bool bOK = true;
	for (const TCHAR* Name : SampleNames)
	{
		UPackage* Package = CreatePackage(*FString::Printf(TEXT("/ChiffonCompat/%s/%s"), *Version, Name));
		UObject* Asset = MakeSample(Name, Package);
		bOK &= Save(Package, Asset);
		Assets->SetObjectField(Name, ToJson(Dump(Asset)));
	}
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetObjectField(TEXT("schema"), ToJson(Schema));
	Json->SetObjectField(TEXT("assets"), Assets);
	FString Text;
	const auto Writer = TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&Text);
	bOK &= FJsonSerializer::Serialize(Json, Writer);
	Text.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
	bOK &= FFileHelper::SaveStringToFile(Text, *(Directory / TEXT("expected.json")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	TArray<FString> Files;
	IFileManager::Get().FindFiles(Files, *(Directory / TEXT("*")), true, false);
	int64 Size = 0;
	for (const FString& File : Files)
	{
		Size += IFileManager::Get().FileSize(*(Directory / File));
	}
	UE_LOG(LogChiffonCompat, Display, TEXT("COMPAT_SAMPLE %s files=%d bytes=%lld"), *Version, Files.Num(), Size);
	if (bOK && Size <= MaxSampleBytes)
	{
		return 0;
	}
	UE_LOG(LogChiffonCompat, Error, TEXT("Sample removed: saved=%d, bytes=%lld (limit %lld)"), bOK, Size, MaxSampleBytes);
	// Only the files written above; the directory did not exist before.
	for (const FString& File : Files)
	{
		IFileManager::Get().Delete(*(Directory / File));
	}
	IFileManager::Get().DeleteDirectory(*Directory);
	return 1;
}

#if WITH_DEV_AUTOMATION_TESTS
bool VerifyChiffonSoftPackage(UChiffonDeformer& Source, FString& Error)
{
	using namespace ChiffonCompat;
	const FString Directory = IPluginManager::Get().FindPlugin(TEXT("Chiffon"))->GetBaseDir() / TEXT("Saved/SoftBodyRoundTrip");
	IFileManager::Get().MakeDirectory(*Directory,true);
	const FMount Mount(TEXT("/ChiffonSoftTest/"),FPaths::ConvertRelativePathToFull(Directory));
	const FString TempName = TEXT("/ChiffonSoftTest/Soft") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* Package = CreatePackage(*TempName);
	auto* Copy = DuplicateObject(&Source,Package,TEXT("Character"));
	Copy->SetFlags(RF_Public | RF_Standalone);
	const bool bSaved = Save(Package, Copy);
	ResetLoaders(Package);
	Copy->ClearFlags(RF_Public | RF_Standalone);
	Package->Rename(*MakeUniqueObjectName(nullptr, UPackage::StaticClass(), TEXT("/Temp/ChiffonSoftTest")).ToString(),nullptr,REN_DontCreateRedirectors | REN_NonTransactional);
	Package->ClearDirtyFlag();
	auto* Again = bSaved ? LoadObject<UChiffonDeformer>(nullptr,*(TempName + TEXT(".Character"))) : nullptr;
	if (!Again || Again==Copy || Again->Settings.Num()!=Source.Settings.Num()) Error=TEXT("Soft body character package did not round-trip");
	if (Again)
	{
		for (int32 G=0; Error.IsEmpty() && G<Source.Settings.Num(); ++G)
		{
			const auto Differences=Compare(Dump(Source.Settings[G]),Dump(Again->Settings[G]),false);
			if (!Differences.IsEmpty()) Error=Differences[0];
		}
		if (Again->CookCaches.IsEmpty() || !Again->CookCaches[0]->Data.ValidateSoftBody() || Again->CookCaches[0]->Data.SoftTets.Num()!=Source.CookCaches[0]->Data.SoftTets.Num())
			Error = TEXT("Serialized tetrahedra did not round-trip");
		ResetLoaders(Again->GetPackage());
		Again->ClearFlags(RF_Public | RF_Standalone);
	}
	IFileManager::Get().Delete(*FPackageName::LongPackageNameToFilename(TempName,FPackageName::GetAssetPackageExtension()));
	return Error.IsEmpty();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCompatFormatTest, "Chiffon.Compat.Format", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonCompatFormatTest::RunTest(const FString& Parameters)
{
	using namespace ChiffonCompat;
	const TArray<FString> Versions = GetVersions();
	if (!TestFalse(TEXT("Samples exist"), Versions.IsEmpty()))
	{
		return false;
	}
	const TSharedPtr<FJsonObject> Json = ReadJson(GetRoot() / Versions.Last() / TEXT("expected.json"));
	const TSharedPtr<FJsonObject>* Schema = nullptr;
	if (!TestTrue(TEXT("Sample format is readable"), Json && Json->TryGetObjectField(TEXT("schema"), Schema)))
	{
		return false;
	}
	FValues Expected = FromJson(*Schema);
	// During development pin individually reviewed additions and version transitions to the latest
	// released sample. A new sample automatically retires this file. The release commandlet always
	// compares against the unmodified sample, so it still detects when a new fixture is needed.
	const FString PendingFile = GetRoot() / (TEXT("pending-") + Versions.Last() + TEXT(".json"));
	if (IFileManager::Get().FileExists(*PendingFile))
	{
		const TSharedPtr<FJsonObject> Pending = ReadJson(PendingFile);
		const TSharedPtr<FJsonObject>* Added = nullptr;
		const TSharedPtr<FJsonObject>* Transitions = nullptr;
		if (!TestTrue(TEXT("Pending schema delta is readable"), Pending &&
			Pending->TryGetObjectField(TEXT("added"), Added) && Pending->TryGetObjectField(TEXT("versions"), Transitions)))
		{
			return false;
		}
		for (const auto& Pair : FromJson(*Added))
		{
			if (!TestTrue(TEXT("Pending additions must be new fields or enum entries: ") + Pair.Key,
				!Expected.Contains(Pair.Key) && (Pair.Key.StartsWith(TEXT("type.")) ||
				Pair.Key.StartsWith(TEXT("default.")) || Pair.Key.StartsWith(TEXT("enum.")))))
			{
				return false;
			}
			Expected.Add(Pair.Key, Pair.Value);
		}
		for (const auto& Pair : (*Transitions)->Values)
		{
			const FString Key(*Pair.Key);
			const TSharedPtr<FJsonObject>* Change = nullptr;
			FString From, To;
			FString* Previous = Expected.Find(Key);
			if (!TestTrue(TEXT("Version transition must match the released version: ") + Key,
				Key.StartsWith(TEXT("version.")) && Previous && Pair.Value->TryGetObject(Change) &&
				(*Change)->TryGetStringField(TEXT("from"), From) && (*Change)->TryGetStringField(TEXT("to"), To) &&
				Previous->Equals(From, ESearchCase::CaseSensitive) && !To.IsEmpty()))
			{
				return false;
			}
			*Previous = To;
		}
		AddInfo(FString::Printf(TEXT("Pending since %s: %d additions, %d version transitions. Generate the new sample before release."),
			*Versions.Last(), (*Added)->Values.Num(), (*Transitions)->Values.Num()));
	}
	const TArray<FString> Differences = Compare(Expected, GetSchema(), true);
	for (const FString& Difference : Differences)
	{
		AddError(FString::Printf(TEXT("Unexpected saved format change since %s: %s"), *Versions.Last(), *Difference));
	}
	if (!Differences.IsEmpty())
	{
		AddError(TEXT("Review the change and migration. Record intended additions in the pending delta and generate the next sample before release (-run=ChiffonCompat)."));
	}
	return Differences.IsEmpty();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonCompatLoadTest, "Chiffon.Compat.Load", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonCompatLoadTest::RunTest(const FString& Parameters)
{
	using namespace ChiffonCompat;
	const TArray<FString> Versions = GetVersions();
	if (!TestFalse(TEXT("Samples exist"), Versions.IsEmpty()))
	{
		return false;
	}
	const FMount Mount(TEXT("/ChiffonCompat/"), GetRoot());
	const FMount TempMount(TEXT("/ChiffonCompatTemp/"), FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("ChiffonCompat")));
	int32 NumValues = 0;
	for (const FString& Version : Versions)
	{
		const TSharedPtr<FJsonObject> Json = ReadJson(GetRoot() / Version / TEXT("expected.json"));
		const TSharedPtr<FJsonObject>* Assets = nullptr;
		if (!TestTrue(Version + TEXT(" expected values are readable"), Json && Json->TryGetObjectField(TEXT("assets"), Assets)))
		{
			continue;
		}
		TestTrue(Version + TEXT(" has samples"), !(*Assets)->Values.IsEmpty());
		// Intended conversions: { asset: { "old key": null (removed) or { "key": "new key", "value": "new value" } } }
		const TSharedPtr<FJsonObject> Converted = ReadJson(GetRoot() / Version / TEXT("converted.json"));
		for (const auto& Entry : (*Assets)->Values)
		{
			const FString Name(*Entry.Key);
			FValues Expected = FromJson(Entry.Value->AsObject());
			const TSharedPtr<FJsonObject>* Changes = nullptr;
			if (Converted && Converted->TryGetObjectField(Name, Changes))
			{
				for (const auto& Conversion : (*Changes)->Values)
				{
					const FString OldKey(*Conversion.Key);
					TestTrue(FString::Printf(TEXT("%s/%s converts a saved value: %s"), *Version, *Name, *OldKey), Expected.Remove(OldKey) == 1);
					const TSharedPtr<FJsonObject>* New = nullptr;
					if (Conversion.Value->TryGetObject(New))
					{
						Expected.Add((*New)->GetStringField(TEXT("key")), (*New)->GetStringField(TEXT("value")));
					}
				}
			}
			// v0.0.1 omitted angular inertia. Version 7 must keep the old behavior even though new cards default to 0.5.
			if (Version == TEXT("v0_0_1") && Name.StartsWith(TEXT("Character_")))
			{
				const int32 Count = FCString::Atoi(*Expected.FindRef(TEXT("Settings.Num")));
				for (int32 Index = 0; Index < Count; ++Index)
				{
					Expected.Add(FString::Printf(TEXT("Settings[%d].AngularInertia"), Index), TEXT("0.000000"));
				}
			}
			UObject* Asset = LoadObject<UObject>(nullptr, *FString::Printf(TEXT("/ChiffonCompat/%s/%s.%s"), *Version, *Name, *Name));
			if (!TestNotNull(*FString::Printf(TEXT("%s loads %s"), *Version, *Name), Asset))
			{
				continue;
			}
			auto Check = [&](const TCHAR* What, const UObject* Object)
			{
				for (const FString& Difference : Compare(Expected, Dump(Object), false))
				{
					AddError(FString::Printf(TEXT("%s/%s %s: %s"), *Version, *Name, What, *Difference));
				}
			};
			Check(TEXT("loaded"), Asset);
			NumValues += Expected.Num();

			// Save with the current code, forget the copy in memory, and read the new file.
			const FString TempName = FString::Printf(TEXT("/ChiffonCompatTemp/%s_%s"), *Version, *Name);
			UPackage* Package = CreatePackage(*TempName);
			UObject* Copy = DuplicateObject(Asset, Package, *Name);
			Copy->SetFlags(RF_Public | RF_Standalone);
			const bool bSaved = Save(Package, Copy);
			TestTrue(FString::Printf(TEXT("%s saves %s"), *Version, *Name), bSaved);
			ResetLoaders(Package);
			Copy->ClearFlags(RF_Public | RF_Standalone);
			Package->Rename(*MakeUniqueObjectName(nullptr, UPackage::StaticClass(), TEXT("/Temp/ChiffonCompat")).ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
			Package->ClearDirtyFlag();
			UObject* Again = bSaved ? LoadObject<UObject>(nullptr, *FString::Printf(TEXT("%s.%s"), *TempName, *Name)) : nullptr;
			if (TestNotNull(*FString::Printf(TEXT("%s loads the saved %s"), *Version, *Name), Again))
			{
				TestTrue(Name + TEXT(" was read from the file"), Again != Copy);
				Check(TEXT("saved again"), Again);
				ResetLoaders(Again->GetPackage());
				Again->ClearFlags(RF_Public | RF_Standalone);
			}
			IFileManager::Get().Delete(*FPackageName::LongPackageNameToFilename(TempName, FPackageName::GetAssetPackageExtension()));

			if (Name != TEXT("Character_Default"))
			{
				continue;
			}
			// An old cook cache is rejected and rebuilt without touching the settings.
			UChiffonDeformer* Deformer = DuplicateObject(CastChecked<UChiffonDeformer>(Asset), GetTransientPackage());
			const FValues Before = Dump(Deformer);
			Deformer->Mesh = LoadObject<USkeletalMesh>(nullptr, MeshPath);
			FString Error;
			if (!TestTrue(TEXT("Cook cache builds"), UChiffonCookLibrary::BuildDeformer(Deformer, true, Error) && !Deformer->CookCaches.IsEmpty()))
			{
				AddError(Error);
				continue;
			}
			UChiffonCookCache* Cache = Deformer->CookCaches[0];
			const int32 Particles = Cache->Data.Particles.Num();
			Cache->FormatVersion = UChiffonCookCache::CurrentFormatVersion - 1;
			Cache->Data = FChiffonCookedData();
			TestFalse(TEXT("Old cook cache is reported"), UChiffonCookLibrary::CheckDeformer(Deformer, false).IsEmpty());
			TestTrue(TEXT("Old cook cache is rebuilt"), UChiffonCookLibrary::BuildDeformer(Deformer, true, Error) && UChiffonCookLibrary::CheckDeformer(Deformer, false).IsEmpty());
			TestTrue(TEXT("Rebuilt cook cache has the same particles"), Particles > 0 && Deformer->CookCaches[0]->Data.Particles.Num() == Particles);
			Deformer->Mesh = CastChecked<UChiffonDeformer>(Asset)->Mesh;
			TestTrue(TEXT("Settings survive the rebuild"), Compare(Before, Dump(Deformer), true).IsEmpty());
		}
	}
	AddInfo(FString::Printf(TEXT("COMPAT versions=%d values=%d"), Versions.Num(), NumValues));
	return !HasAnyErrors();
}
#endif
