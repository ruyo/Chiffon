#include "ChiffonCooker.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "ChiffonDeformer.h"
#include "ChiffonSoftBodyTest.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Serialization/ObjectReader.h"
#include "Serialization/ObjectWriter.h"

bool VerifyChiffonSoftPackage(UChiffonDeformer& Source, FString& Error);

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSoftCookTest, "Chiffon.SoftBody.Cook",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FChiffonSoftCookTest::RunTest(const FString& Parameters)
{
	FChiffonCookMesh Mesh;
	for (const FVector3f P : {FVector3f(0,0,0), FVector3f(4,0,0), FVector3f(4,4,0), FVector3f(0,4,0)})
	{
		auto& V = Mesh.Vertices.AddDefaulted_GetRef();
		V.Position = P;
		V.Normal = FVector3f(0,0,1);
	}
	Mesh.Triangles = {FIntVector(0,1,2), FIntVector(0,2,3)};
	auto* Card = NewObject<UChiffonSetting>();
	Card->Mode = EChiffonCardMode::SoftBody;
	Card->SoftBodyDepth = 2.f;
	Card->bEnableReduction = false;
	FChiffonCookedData Data;
	FString Error;
	if (!FChiffonCooker::Cook(Mesh, nullptr, {Card}, 0, Data, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("Two three-tet layers per triangle"), Data.SoftTets.Num(), 12);
	float Volume = 0;
	for (const auto& Tet : Data.SoftTets) Volume += Tet.Row0.W;
	TestTrue(TEXT("Tets fill a 4 x 4 x 2 cm patch"), FMath::IsNearlyEqual(Volume, 32.f, 1.e-4f));
	TestTrue(TEXT("Backing under skin"), Data.SoftBacking[0].Equals(FVector4f(0,0,-2,-1)));
	Data.SoftTets[0].Nodes.Y = Data.SoftTets[0].Nodes.X;
	TestFalse(TEXT("Conflicting or repeated nodes rejected"), Data.ValidateSoftBody());
	Card->Mode = EChiffonCardMode::Simulate;
	Data = {};
	if (!FChiffonCooker::Cook(Mesh, nullptr, {Card}, 0, Data, Error)) { AddError(Error); return false; }
	TestTrue(TEXT("Cloth allocates no volumetric data"), Data.SoftTets.IsEmpty() && Data.SoftBacking.IsEmpty());
	return true;
}

namespace
{
void AddPatch(FChiffonCookMesh& Mesh, FName Slot, float Z, float NormalZ)
{
	const int32 Base = Mesh.Vertices.Num();
	for (int32 Y=0; Y<3; ++Y)
		for (int32 X=0; X<3; ++X)
		{
			auto& V = Mesh.Vertices.AddDefaulted_GetRef();
			V.Position = FVector3f((X-1)*2,(Y-1)*2,Z);
			V.Normal = FVector3f(0,0,NormalZ);
			V.MaterialSlot = Slot;
		}
	for (int32 Y=0; Y<2; ++Y)
		for (int32 X=0; X<2; ++X)
		{
			const int32 A = Base+Y*3+X;
			Mesh.Triangles.Emplace(A,A+1,A+4);
			Mesh.Triangles.Emplace(A,A+4,A+3);
		}
}

bool BakeFixture(UChiffonDeformer& Asset, const FChiffonCookMesh& Mesh, FString& Error)
{
	auto* Cache = NewObject<UChiffonCookCache>(&Asset);
	TArray<UChiffonSetting*> Cards;
	for (UChiffonSetting* S : Asset.Settings) Cards.Add(S);
	if (!FChiffonCooker::Cook(Mesh,nullptr,Cards,0,Cache->Data,Error)) return false;
	for (const auto& V : Mesh.Vertices)
	{
		auto& Skin = Cache->Data.CpuSkin;
		Skin.Positions.Add(V.Position);
		Skin.Ranges.Emplace(Skin.Influences.Num(),V.Weights.Num());
		for (const auto& W : V.Weights) Skin.Influences.Add((uint32(W.Key)<<16) | uint32(FMath::RoundToInt(W.Value*65535.f)));
	}
	Cache->FormatVersion = UChiffonCookCache::CurrentFormatVersion;
	Cache->Fingerprint = TEXT("TransientSoftBodyFixture");
	Cache->BuiltSettings = Asset.Settings;
	Cache->Mesh = Asset.Mesh;
	Cache->LOD = 0;
	Asset.CookCaches = {Cache};
	return true;
}

UChiffonSetting* AddCard(UChiffonDeformer& Asset, FName Slot, EChiffonCardMode Mode)
{
	auto* Card = NewObject<UChiffonSetting>(&Asset);
	Card->Mode = Mode;
	Card->MaterialSlots = {Slot};
	Card->bEnableReduction = false;
	Card->SoftBodyDepth = 2;
	Card->Damping = .3f;
	Card->Gravity = FVector::ZeroVector;
	Card->CollisionThickness = .6f;
	Card->Stiffness = 0.5f;
	Card->ShapeStiffness = 0;
	Card->bUseTethers = false;
	Asset.Settings.Add(Card);
	return Card;
}

TArray<FChiffonSoftTestStep> StepsAtRest(const FChiffonCookMesh& Mesh, int32 Frames)
{
	TArray<FChiffonSoftTestStep> Steps;
	Steps.SetNum(Frames);
	for (auto& Step : Steps) for (const auto& V : Mesh.Vertices) Step.Skin.Emplace(V.Position,1);
	return Steps;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSoftPressTest, "Chiffon.SoftBody.PressRelease",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonSoftPressTest::RunTest(const FString& Parameters)
{
	FChiffonCookMesh Mesh;
	AddPatch(Mesh,TEXT("Skin"),0,1);
	auto* Asset = NewObject<UChiffonDeformer>();
	Asset->SolverIterations = 5;
	Asset->SolverMode = EChiffonSolverMode::CPUAsync;
	auto* SkinCard = AddCard(*Asset,TEXT("Skin"),EChiffonCardMode::SoftBody);
	SkinCard->CollisionThickness = .03f;
	// Keep the class defaults for cloth stretch limiting to verify soft body cards ignore cloth tethers/strain limits.
	SkinCard->bUseTethers = true;
	SkinCard->MaxStretch = 0.f;
	FString Error;
	if (!BakeFixture(*Asset,Mesh,Error)) { AddError(Error); return false; }
	auto Steps = StepsAtRest(Mesh,35);
	for (int32 I=3; I<10; ++I)
	{
		Steps[I].PressGroup = 0;
		Steps[I].Sphere = FVector4f(0,0,.8f,1.2f);
	}
	// Sub-tick movement, an abrupt stop and a component teleport use the production clock and reset detection.
	for (int32 I=25; I<34; ++I)
	{
		Steps[I].DeltaSeconds = 1.f/120;
		Steps[I].ComponentLocation.X = FMath::Min(I-25,3) * .025;
	}
	Steps.Last().ComponentLocation.X = 1000;
	TArray<FChiffonSoftTestReadback> Frames;
	if (!TestTrue(TEXT("GPU readback complete"),RunChiffonSoftBodyFixture(*Asset,*NewObject<USkeletalMeshComponent>(),Steps,Frames))) return false;
	AddInfo(FString::Printf(TEXT("Rest %s, release %s, reset %s, reset volume error %.6f"), *Frames[2].Surface[4].ToString(), *Frames[33].Surface[4].ToString(), *Frames.Last().Surface[4].ToString(), Frames.Last().MaxVolumeError));
	TestTrue(TEXT("Stationary soft tissue remains at rest"), Frames[2].Surface[4].IsNearlyZero(.002f));
	const FVector3f Pressed = Frames[9].Surface[4];
	const float ContactGap = FVector3f::Distance(Pressed,FVector3f(Steps[9].Sphere)) - Steps[9].Sphere.W;
	AddInfo(FString::Printf(TEXT("Contact point %s, sphere gap %.5f cm"),*Pressed.ToString(),ContactGap));
	TestTrue(TEXT("Press indents the skin and resolves sphere overlap"), Pressed.Z < -.05f && ContactGap >= -.02f);
	TestTrue(TEXT("Released skin recovers"), Frames[33].Surface[4].Size() < .08f);
	TestTrue(TEXT("Reset restores interior and surface"), Frames.Last().MaxVolumeError < .001f && Frames.Last().Surface[4].IsNearlyZero(.001f));
	float MinJ=1, ErrorMax=0;
	for (const auto& F : Frames) { MinJ = FMath::Min(MinJ,F.MinJacobian); ErrorMax=FMath::Max(ErrorMax,F.MaxVolumeError); }
	TestTrue(TEXT("No inverted tetrahedra"), MinJ>0);
	if (FParse::Param(FCommandLine::Get(),TEXT("ChiffonTestDedicatedQueue")))
	{
		TArray<FVector3f> NativeOutput;
		Steps.SetNum(10);
		if (!RunChiffonSoftQueueFixture(*Asset,*NewObject<USkeletalMeshComponent>(),Steps,NativeOutput))
		{ AddError(TEXT("Dedicated compute queue output unavailable")); return false; }
		float Difference=0;
		for (int32 V=0; V<NativeOutput.Num(); ++V) Difference=FMath::Max(Difference,FVector3f::Distance(NativeOutput[V],Frames[9].Surface[V]));
		TestTrue(TEXT("Dedicated queue press matches RDG"),Difference<.01f);
		AddInfo(FString::Printf(TEXT("Dedicated D3D12 output vs RDG: maximum vertex difference %.6f cm"),Difference));
	}
	AddInfo(FString::Printf(TEXT("Press z=%.4f cm, release z=%.4f cm, min J=%.4f, max |J-1|=%.4f, GPU %.3f ms"),Frames[9].Surface[4].Z,Frames[33].Surface[4].Z,MinJ,ErrorMax,Frames[9].GpuMilliseconds));
	{
		// Dual-bone 90-degree split weights must preserve backing thickness instead of shrinking by cos(45 deg).
		FChiffonCookMesh WeightedMesh = Mesh;
		WeightedMesh.BoneNames = {TEXT("BoneA"), TEXT("BoneB")};
		WeightedMesh.BonePositions = {FVector3f::ZeroVector, FVector3f::ZeroVector};
		WeightedMesh.BoneParents = {INDEX_NONE, 0};
		for (auto& V : WeightedMesh.Vertices) V.Weights = {{0, 0.5f}, {1, 0.5f}};
		auto* JointAsset = NewObject<UChiffonDeformer>();
		AddCard(*JointAsset, TEXT("Skin"), EChiffonCardMode::SoftBody);
		if (!BakeFixture(*JointAsset, WeightedMesh, Error)) { AddError(Error); return false; }
		auto JointSteps = StepsAtRest(WeightedMesh, 4);
		const FQuat4f QA(FVector3f::RightVector, FMath::DegreesToRadians(-45.f));
		const FQuat4f QB(FVector3f::RightVector, FMath::DegreesToRadians(45.f));
		for (auto& Step : JointSteps)
		{
			for (const FQuat4f& Q : {QA, QB})
			{
				const FVector3f X = Q.RotateVector(FVector3f::ForwardVector);
				const FVector3f Y = Q.RotateVector(FVector3f::RightVector);
				const FVector3f Z = Q.RotateVector(FVector3f::UpVector);
				for (int32 Axis = 0; Axis < 3; ++Axis) Step.BoneRows.Emplace(X[Axis], Y[Axis], Z[Axis], 0.f);
			}
		}
		TArray<FChiffonSoftTestReadback> JointFrames;
		if (!RunChiffonSoftBodyFixture(*JointAsset, *NewObject<USkeletalMeshComponent>(), JointSteps, JointFrames))
		{ AddError(TEXT("Dual-bone backing readback failed")); return false; }
		TestTrue(TEXT("Dual-bone split weights preserve backing volume"), JointFrames.Last().MinJacobian > 0.95f);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSoftContactTest,"Chiffon.SoftBody.ContactDirections",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonSoftContactTest::RunTest(const FString& Parameters)
{
	FChiffonCookMesh Mesh;
	AddPatch(Mesh,TEXT("Body"),0,1);
	AddPatch(Mesh,TEXT("Other"),1,-1);
	auto Steps = StepsAtRest(Mesh,16);
	for (int32 I=0; I<Steps.Num(); ++I)
		for (int32 V=9; V<18; ++V) Steps[I].Skin[V].Z -= .85f * FMath::Clamp((I-2)/5.f,0.f,1.f);
	for (bool bCloth : {false,true})
	{
		auto* Asset = NewObject<UChiffonDeformer>();
		Asset->SolverIterations = 4;
		Asset->bLightweightMode = true;
		auto* Body = AddCard(*Asset,TEXT("Body"),EChiffonCardMode::SoftBody);
		auto* Other = AddCard(*Asset,TEXT("Other"),bCloth ? EChiffonCardMode::Simulate : EChiffonCardMode::SoftBody);
		if (bCloth)
		{
			// Sew the corners to their skin pose, so contact develops garment tension.
			auto& Pins = Other->MaskLayers.AddDefaulted_GetRef();
			Pins.Source = EChiffonMaskSource::VertexColor;
			Pins.Blend = EChiffonMaskBlend::Override;
			for (const auto& V : Mesh.Vertices)
			{
				Pins.PaintPositions.Add(V.Position);
				Pins.PaintValues.Add(FMath::Abs(V.Position.X)>1.f && FMath::Abs(V.Position.Y)>1.f ? 0.f : 1.f);
			}
			Other->Stiffness = 1.f;
			Steps = StepsAtRest(Mesh,16);
			for (int32 I=0; I<Steps.Num(); ++I)
				for (int32 V=0; V<9; ++V) Steps[I].Skin[V].Z += .85f*FMath::Clamp((I-2)/5.f,0.f,1.f);
		}
		Body->Substeps = Other->Substeps = 3;
		FString Error;
		if (!BakeFixture(*Asset,Mesh,Error)) { AddError(Error); return false; }
		auto* Component = NewObject<USkeletalMeshComponent>();
		TArray<FChiffonSoftTestReadback> Baseline, One, Both;
		if (!RunChiffonSoftBodyFixture(*Asset,*Component,Steps,Baseline)) { AddError(TEXT("No baseline GPU output")); return false; }
		Other->CollisionGroups = {0};
		if (!RunChiffonSoftBodyFixture(*Asset,*Component,Steps,One)) { AddError(TEXT("No one-way GPU output")); return false; }
		Body->CollisionGroups = {1};
		if (!RunChiffonSoftBodyFixture(*Asset,*Component,Steps,Both)) { AddError(TEXT("No two-way GPU output")); return false; }
		const float BaselineZ=Baseline.Last().Surface[4].Z, OneZ=One.Last().Surface[4].Z, BothZ=Both.Last().Surface[4].Z;
		TestTrue(TEXT("One-way leaves body at rest"), FMath::Abs(OneZ-BaselineZ)<.005f);
		TestTrue(TEXT("Receiver responds to target surface"), One.Last().Surface[13].Z > Baseline.Last().Surface[13].Z+.005f);
		float PeakReaction = 0;
		for (int32 I=0; I<Both.Num(); ++I)
			for (int32 V=0; V<9; ++V) PeakReaction=FMath::Max(PeakReaction,One[I].Surface[V].Z-Both[I].Surface[V].Z);
		TestTrue(TEXT("Two-way pushes back on the body during contact"), PeakReaction > .002f);
		AddInfo(FString::Printf(TEXT("Maximum additional body indentation from contact %.4f cm"),PeakReaction));
		TestTrue(TEXT("Two-way preserves positive material volume"),Both.Last().MinJacobian>0);
		if (!bCloth)
		{
			auto Fast = StepsAtRest(Mesh,40);
			for (int32 I=2; I<10; ++I)
				for (int32 V=9; V<18; ++V) Fast[I].Skin[V].Z -= .85f;
			TArray<FChiffonSoftTestReadback> Response;
			Asset->bLightweightMode = false;
			if (!RunChiffonSoftBodyFixture(*Asset,*Component,Fast,Response)) { AddError(TEXT("Fast arm sequence produced no GPU output")); return false; }
			float Crossing=0, MinJ=1;
			for (const auto& F : Response)
			{
				MinJ=FMath::Min(MinJ,F.MinJacobian);
				for (int32 V=0; V<9; ++V) Crossing=FMath::Max(Crossing,F.Surface[V].Z-F.Surface[9+V].Z);
			}
			TestTrue(TEXT("Fast approach retains surface order and positive volume"),Crossing < .05f && MinJ>0);
			TestTrue(TEXT("Body recovers after separation"),Response.Last().Surface[4].Size()<.12f);
			AddInfo(FString::Printf(TEXT("Rapid approach, hold and release: maximum sampled surface crossing %.5f cm, min J %.4f, residual %.4f cm"), Crossing,MinJ,Response.Last().Surface[4].Size()));
		}
		else
		{
			auto* ClothOnlyAsset = NewObject<UChiffonDeformer>();
			ClothOnlyAsset->SolverIterations = Asset->SolverIterations;
			auto* Shirt = DuplicateObject<UChiffonSetting>(Other,ClothOnlyAsset);
			Shirt->CollisionGroups.Reset();
			ClothOnlyAsset->Settings.Add(Shirt);
			if (!BakeFixture(*ClothOnlyAsset,Mesh,Error)) { AddError(Error); return false; }
			TArray<FChiffonSoftTestReadback> ShirtOnly;
			if (!RunChiffonSoftBodyFixture(*ClothOnlyAsset,*Component,Steps,ShirtOnly)) { AddError(TEXT("Cloth timing baseline unavailable")); return false; }
			auto MedianMs = [](const TArray<FChiffonSoftTestReadback>& Samples)
			{
				TArray<double> Times;
				for (int32 I=3; I<Samples.Num(); ++I) Times.Add(Samples[I].GpuMilliseconds);
				Times.Sort();
				return Times[Times.Num()/2];
			};
			AddInfo(FString::Printf(TEXT("Median GPU ms, shirt only %.3f, shirt plus tissue %.3f, one-way %.3f, two-way %.3f"),MedianMs(ShirtOnly),MedianMs(Baseline),MedianMs(One),MedianMs(Both)));
		}
		AddInfo(FString::Printf(TEXT("%s: body z baseline/one/both %.4f / %.4f / %.4f, receiver %.4f / %.4f / %.4f cm"), bCloth ? TEXT("Cloth") : TEXT("Soft body"),
			BaselineZ,OneZ,BothZ,Baseline.Last().Surface[13].Z,One.Last().Surface[13].Z,Both.Last().Surface[13].Z));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSoftGarmentBudget,"Chiffon.SoftBody.GarmentBudget",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonSoftGarmentBudget::RunTest(const FString& Parameters)
{
	if (!FParse::Param(FCommandLine::Get(),TEXT("ChiffonTestSoftBudget")))
	{
		AddInfo(TEXT("Supply -ChiffonTestSoftBudget to time a 10,000-vertex garment."));
		return true;
	}
	FChiffonCookMesh Mesh;
	AddPatch(Mesh,TEXT("Skin"),0,1);
	const int32 First=Mesh.Vertices.Num();
	constexpr int32 Side=100;
	for (int32 Y=0; Y<Side; ++Y)
		for (int32 X=0; X<Side; ++X)
		{
			const int32 P=Mesh.Vertices.Num();
			auto& V=Mesh.Vertices.AddDefaulted_GetRef();
			V.Position=FVector3f((X-49.5f)*.5f,(Y-49.5f)*.5f,1.f);
			V.Normal=FVector3f::UpVector;
			V.MaterialSlot=TEXT("Shirt");
			if (X && Y)
			{
				Mesh.Triangles.Emplace(P-Side-1,P-Side,P);
				Mesh.Triangles.Emplace(P-Side-1,P,P-1);
			}
		}
	auto Steps=StepsAtRest(Mesh,16);
	for (int32 I=0; I<Steps.Num(); ++I)
		for (int32 P=0; P<First; ++P) Steps[I].Skin[P].Z+=.85f*FMath::Clamp((I-2)/6.f,0.f,1.f);
	for (int32 Case=0; Case<4; ++Case)
	{
		auto* Asset=NewObject<UChiffonDeformer>();
		auto* Shirt=AddCard(*Asset,TEXT("Shirt"),EChiffonCardMode::Simulate);
		Shirt->Substeps=2;
		if (Case>0)
		{
			auto* Body=AddCard(*Asset,TEXT("Skin"),EChiffonCardMode::SoftBody);
			Body->Substeps=2;
			if (Case>=2) Shirt->CollisionGroups={1};
			if (Case>=3) Body->CollisionGroups={0};
		}
		FString Error;
		if (!BakeFixture(*Asset,Mesh,Error)) { AddError(Error); return false; }
		TestEqual(TEXT("Full garment is simulated"),Asset->CookCaches[0]->Data.GroupParticleCounts[0],Side*Side);
		TArray<FChiffonSoftTestReadback> Frames;
		if (!RunChiffonSoftBodyFixture(*Asset,*NewObject<USkeletalMeshComponent>(),Steps,Frames)) { AddError(TEXT("Garment GPU timing unavailable")); return false; }
		TArray<double> Times;
		for (int32 I=4; I<Frames.Num(); ++I) Times.Add(Frames[I].GpuMilliseconds);
		Times.Sort();
		const double Median=Times[Times.Num()/2];
		TestTrue(TEXT("GPU timestamps available"),Median>0);
		AddInfo(FString::Printf(TEXT("10k cloth, 2 substeps / 2 iterations, case %d (cloth / plus tissue / one-way / two-way), median %.3f ms"),Case,Median));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSoftRegionTest,"Chiffon.SoftBody.Regions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonSoftRegionTest::RunTest(const FString& Parameters)
{
	FChiffonCookMesh Mesh;
	AddPatch(Mesh,TEXT("Skin"),0,1);
	AddPatch(Mesh,TEXT("Skin"),0,1);
	for (int32 I=0; I<Mesh.Vertices.Num(); ++I) Mesh.Vertices[I].Position.Y += I < 9 ? -4.f : 4.f;
	auto* Asset = NewObject<UChiffonDeformer>();
	auto* Left = AddCard(*Asset,TEXT("Skin"),EChiffonCardMode::SoftBody);
	auto* Right = AddCard(*Asset,TEXT("Skin"),EChiffonCardMode::SoftBody);
	auto Preset = FChiffonTuningPreset();
	Preset.SoftBodySoftness = .72f;
	Preset.VolumePreservation = .85f;
	UChiffonCookLibrary::ApplyTuningPreset(*Left,Preset);
	TestTrue(TEXT("Material preset updates both soft body controls"),Left->SoftBodySoftness==.72f && Left->VolumePreservation==.85f);
	Left->bLimitSoftRegion = Right->bLimitSoftRegion = true;
	Left->SoftRegionRadii = Right->SoftRegionRadii = FVector(4);
	Left->SoftRegionCenter = FVector(0,-4,0);
	Right->SoftRegionCenter = FVector(0,4,0);
	Right->bSoftCapsuleRegion = true;
	Right->SoftCapsuleHalfAxis = FVector(2,0,0);
	Right->SoftCapsuleRadius = 2.01f;
	Left->CollisionGroups = {1}; Right->CollisionGroups = {0};
	TArray<uint8> Bytes;
	FObjectWriter Write(Left, Bytes);
	auto* Reloaded = NewObject<UChiffonSetting>(Asset);
	FObjectReader Read(Reloaded,Bytes);
	TestTrue(TEXT("Soft settings survive serialization"), Reloaded->Mode == Left->Mode && Reloaded->SoftRegionCenter == Left->SoftRegionCenter &&
		Reloaded->SoftRegionRadii == Left->SoftRegionRadii && Reloaded->bLimitSoftRegion && Reloaded->CollisionGroups == Left->CollisionGroups);
	FString Error;
	if (!BakeFixture(*Asset,Mesh,Error)) { AddError(Error); return false; }
	TestEqual(TEXT("Left region without a breast bone"), Asset->CookCaches[0]->Data.GroupVertexCounts[0],9);
	TestEqual(TEXT("Right region without a breast bone"), Asset->CookCaches[0]->Data.GroupVertexCounts[1],9);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSoftCharacterTest,"Chiffon.SoftBody.Character",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonSoftCharacterTest::RunTest(const FString& Parameters)
{
	FString Path;
	if (!FParse::Value(FCommandLine::Get(), TEXT("ChiffonSoftMesh="), Path))
	{
		AddInfo(TEXT("Supply -ChiffonSoftMesh=<skeletal mesh> -ChiffonSoftArm=<bone> -ChiffonSoftChest=<bone> for a character check."));
		return true;
	}
	FString ArmName, ChestName;
	FParse::Value(FCommandLine::Get(), TEXT("ChiffonSoftArm="), ArmName);
	FParse::Value(FCommandLine::Get(), TEXT("ChiffonSoftChest="), ChestName);
	auto* SkeletalMesh = LoadObject<USkeletalMesh>(nullptr,*Path);
	if (!SkeletalMesh) { AddError(TEXT("Requested skeletal mesh could not be loaded")); return false; }
	FChiffonCookMesh Mesh;
	FString Error;
	if (!FChiffonCooker::ReadMesh(SkeletalMesh,0,Mesh,Error)) { AddError(Error); return false; }
	auto* Asset = NewObject<UChiffonDeformer>();
	Asset->Mesh = SkeletalMesh;
	TArray<FString> Regions = {ArmName, ChestName};
	FString OtherChest = ChestName.Replace(TEXT("Left"),TEXT("Right"),ESearchCase::CaseSensitive);
	if (OtherChest != ChestName && Mesh.BoneNames.Contains(FName(*OtherChest))) Regions.Add(OtherChest);
	for (const FString& Name : Regions)
	{
		const int32 Bone = Mesh.BoneNames.IndexOfByKey(FName(*Name));
		if (Bone == INDEX_NONE) { AddError(FString::Printf(TEXT("Missing bone %s"),*Name)); return false; }
		TMap<FName,float> Weights;
		for (const auto& V : Mesh.Vertices) if (V.bEnabled)
			for (const auto& W : V.Weights) if (W.Key == Bone) Weights.FindOrAdd(V.MaterialSlot) += W.Value;
		FName Slot;
		float MaxWeight = 0;
		for (const auto& Pair : Weights) if (Pair.Value > MaxWeight) { MaxWeight = Pair.Value; Slot = Pair.Key; }
		if (Slot.IsNone()) { AddError(TEXT("Bone has no weighted surface")); return false; }
		auto* Card = AddCard(*Asset,Slot,EChiffonCardMode::SoftBody);
		Card->SwingName = Name;
		Card->SelectionBones = {FName(*Name)};
		Card->MinSelectionWeight = .2f;
		Card->SoftBodyDepth = 1.f;
		Card->CollisionThickness = .03f;
		if (Name == ArmName)
		{
			auto& Border = Card->MaskLayers.AddDefaulted_GetRef();
			Border.Source = EChiffonMaskSource::BoundaryDistance;
			Border.RangeMin = .1f;
			Border.RangeMax = 2.f;
		}
		else
		{
			// Back this region towards the rib cage; a single direction also handles overlapping skin folds.
			FVector3f Outward = FVector3f::ZeroVector;
			for (const auto& V : Mesh.Vertices) if (V.bEnabled && V.MaterialSlot == Slot)
				for (const auto& W : V.Weights) if (W.Key == Bone) Outward += W.Value * V.Normal;
			Card->SoftBackingDirection = -FVector(Outward.GetSafeNormal());
		}
		Card->bEnableReduction = true;
		Card->SimulationReductionPercent = 60;
		Card->bPhysicsAssetCollision = false;
		AddInfo(FString::Printf(TEXT("Bone %s selected material %s"),*Name,*Slot.ToString()));
	}
	if (!BakeFixture(*Asset,Mesh,Error)) { AddError(Error); return false; }
	auto* Component = NewObject<USkeletalMeshComponent>();
	Component->SetSkeletalMesh(SkeletalMesh);
	const auto& Cook = Asset->CookCaches[0]->Data;
	if (Cook.GroupParticleCounts.Contains(0)) { AddError(TEXT("Empty arm or chest region")); return false; }
	auto Steps = StepsAtRest(Mesh, 4 * Regions.Num() + 4);
	for (int32 G=0; G<Regions.Num(); ++G)
	{
		const auto* P=Cook.Particles.FindByPredicate([G](const auto& Particle){return Particle.Group==G && Particle.Mask>.5f;});
		if (!P) { AddError(TEXT("No movable surface particle")); return false; }
		const auto N=Mesh.Vertices[P->RenderVertex].Normal;
		for (int32 I=2+4*G; I<5+4*G; ++I)
		{
			Steps[I].PressGroup=G;
			Steps[I].Sphere=FVector4f(P->Position+N*.8f,1.2f);
		}
	}
	TArray<FChiffonSoftTestReadback> Frames;
	if (!RunChiffonSoftBodyFixture(*Asset,*Component,Steps,Frames)) { AddError(TEXT("Character GPU readback failed")); return false; }
	AddInfo(FString::Printf(TEXT("Character %s: %d render vertices, %d/%d arm/chest particles, %d tets, %d colors"),
		*Path,Mesh.Vertices.Num(),Cook.GroupParticleCounts[0],Cook.GroupParticleCounts[1],Cook.SoftTets.Num(),Cook.SoftColorOffsets.Num()-1));
	for (int32 G=0; G<Regions.Num(); ++G)
	{
		float Delta=0;
		const auto& Press=Frames[4+4*G];
		for (const auto& P : Cook.Particles) if (P.Group==G)
			Delta=FMath::Max(Delta,FVector3f::Distance(Press.Surface[P.RenderVertex],Mesh.Vertices[P.RenderVertex].Position));
		TestTrue(TEXT("Pressed region moves"),Delta>.005f);
		TestTrue(TEXT("Character tetrahedra retain orientation"),Press.MinJacobian>0);
		AddInfo(FString::Printf(TEXT("Group %d: displacement %.4f cm, min J %.4f, max volume error %.4f, GPU %.3f ms"),G,Delta,Press.MinJacobian,Press.MaxVolumeError,Press.GpuMilliseconds));
	}
	// Move the shoulder chain into the chest, hold, then return it to the reference pose.
	// Compare the same skinned targets with and without the arm/chest contact pair.
	const int32 Shoulder = Mesh.BoneNames.IndexOfByKey(FName(*ArmName));
	TArray<float> ArmWeights;
	ArmWeights.Init(0.f,Mesh.Vertices.Num());
	TArray<bool> ArmBones;
	for (int32 B=0; B<Mesh.BoneParents.Num(); ++B)
	{
		int32 Parent=B;
		while (Parent!=INDEX_NONE && Parent!=Shoulder) Parent=Mesh.BoneParents[Parent];
		ArmBones.Add(Parent==Shoulder);
	}
	for (int32 V=0; V<Mesh.Vertices.Num(); ++V)
		for (const auto& W : Mesh.Vertices[V].Weights) if (ArmBones[W.Key]) ArmWeights[V]+=W.Value;
	int32 ArmVertex=INDEX_NONE, ChestVertex=INDEX_NONE;
	float Nearest=FLT_MAX;
	for (const auto& A : Cook.Particles) if (A.Group==0 && A.Mask>.5f && ArmWeights[A.RenderVertex]>.75f)
		for (const auto& B : Cook.Particles) if (B.Group==1 && B.Mask>.5f && ArmWeights[B.RenderVertex]<.02f)
		{
			const float D=FVector3f::DistSquared(A.Position,B.Position);
			if (D<Nearest) { Nearest=D; ArmVertex=A.RenderVertex; ChestVertex=B.RenderVertex; }
		}
	if (ArmVertex==INDEX_NONE) { AddError(TEXT("No facing arm and chest samples")); return false; }
	const FVector3f Travel = (Mesh.Vertices[ChestVertex].Position-Mesh.Vertices[ArmVertex].Position) /
		(ArmWeights[ArmVertex]-ArmWeights[ChestVertex]);
	auto Approach=StepsAtRest(Mesh,48);
	for (int32 I=0; I<Approach.Num(); ++I)
	{
		const float Alpha=FMath::Clamp(FMath::Min((I-2)/10.f,(30-I)/10.f),0.f,1.f);
		for (int32 V=0; V<Mesh.Vertices.Num(); ++V) Approach[I].Skin[V]+=FVector4f(Travel*(ArmWeights[V]*Alpha),0);
	}
	Asset->Settings[0]->CollisionThickness=Asset->Settings[1]->CollisionThickness=.5f;
	TArray<FChiffonSoftTestReadback> Free, Touching;
	if (!RunChiffonSoftBodyFixture(*Asset,*Component,Approach,Free)) { AddError(TEXT("Arm motion baseline unavailable")); return false; }
	Asset->Settings[0]->CollisionGroups={1};
	Asset->Settings[1]->CollisionGroups={0};
	if (!RunChiffonSoftBodyFixture(*Asset,*Component,Approach,Touching)) { AddError(TEXT("Character contact readback unavailable")); return false; }
	for (int32 G=0; G<2; ++G)
	{
		float Deflection=0, Residual=0;
		for (const auto& P : Cook.Particles) if (P.Group==G)
		{
			for (int32 I=4; I<24; ++I)
				Deflection=FMath::Max(Deflection,FVector3f::Distance(Free[I].Surface[P.RenderVertex],Touching[I].Surface[P.RenderVertex]));
			Residual=FMath::Max(Residual,FVector3f::Distance(Free.Last().Surface[P.RenderVertex],Touching.Last().Surface[P.RenderVertex]));
		}
		TestTrue(TEXT("Each VRM surface responds to the paired contact"),Deflection>.001f);
		AddInfo(FString::Printf(TEXT("VRM paired contact group %d: peak reaction %.4f cm, release difference %.4f cm"),G,Deflection,Residual));
	}
	if (!VerifyChiffonSoftPackage(*Asset,Error)) { AddError(Error); return false; }
	AddInfo(TEXT("VRM character package reloaded with all soft settings, reciprocal contacts and tetrahedra"));
	auto* BodyAsset=DuplicateObject(Asset,GetTransientPackage());
	auto* BodyCache=BodyAsset->CookCaches[0].Get();
	BodyCache->BodyMesh=BodyAsset->BodyMesh=SkeletalMesh;
	if (!UChiffonCookLibrary::BuildCache(BodyAsset,BodyCache,Error)) { AddError(Error); return false; }
	const int32 BodyFaces=BodyCache->Data.BodyTriangles.Num();
	TestTrue(TEXT("Overlapping original skin faces are replaced while other body faces remain"),BodyFaces>0 && BodyFaces<Mesh.Triangles.Num());
	AddInfo(FString::Printf(TEXT("Replaced %d coincident original body faces with simulated skin"),Mesh.Triangles.Num()-BodyFaces));
	// The source has a single atlas. Add a temporary sewn fabric swatch over the contacted chest surface.
	auto* Dressed=NewObject<UChiffonDeformer>();
	Dressed->Mesh=SkeletalMesh;
	for (UChiffonSetting* Card : Asset->Settings) Dressed->Settings.Add(DuplicateObject(Card,Dressed));
	FChiffonCookMesh DressedMesh=Mesh;
	const FName FabricSlot=TEXT("TestFabric");
	const int32 FabricStart=Mesh.Vertices.Num();
	AddPatch(DressedMesh,FabricSlot,0,1);
	const FVector3f Out=Mesh.Vertices[ChestVertex].Normal.GetSafeNormal();
	FVector3f Along, Across;
	Out.FindBestAxisVectors(Along,Across);
	for (int32 V=FabricStart; V<DressedMesh.Vertices.Num(); ++V)
	{
		auto& Vertex=DressedMesh.Vertices[V];
		Vertex.Position=Mesh.Vertices[ChestVertex].Position + Out*.25f + Along*Vertex.Position.X + Across*Vertex.Position.Y;
		Vertex.Normal=Out;
	}
	auto* Fabric=AddCard(*Dressed,FabricSlot,EChiffonCardMode::Simulate);
	auto& Seams=Fabric->MaskLayers.AddDefaulted_GetRef();
	Seams.Source=EChiffonMaskSource::VertexColor;
	Seams.Blend=EChiffonMaskBlend::Override;
	for (int32 V=0; V<DressedMesh.Vertices.Num(); ++V)
	{
		Seams.PaintPositions.Add(DressedMesh.Vertices[V].Position);
		const int32 Local=V-FabricStart;
		Seams.PaintValues.Add(Local>=0 && (Local%3!=1 && Local/3!=1) ? 0.f : 1.f);
	}
	Fabric->Stiffness=1.f;
	if (!BakeFixture(*Dressed,DressedMesh,Error)) { AddError(Error); return false; }
	auto GarmentMotion=Approach;
	for (auto& Step : GarmentMotion)
		for (int32 V=FabricStart; V<DressedMesh.Vertices.Num(); ++V) Step.Skin.Emplace(DressedMesh.Vertices[V].Position,1);
	TArray<FChiffonSoftTestReadback> ClothFree, ClothOne, ClothBoth;
	if (!RunChiffonSoftBodyFixture(*Dressed,*Component,GarmentMotion,ClothFree)) { AddError(TEXT("Uncoupled garment readback failed")); return false; }
	Fabric->CollisionGroups={0,1};
	if (!RunChiffonSoftBodyFixture(*Dressed,*Component,GarmentMotion,ClothOne)) { AddError(TEXT("One-way garment readback failed")); return false; }
	Dressed->Settings[1]->CollisionGroups.Add(Dressed->Settings.Num()-1);
	if (!RunChiffonSoftBodyFixture(*Dressed,*Component,GarmentMotion,ClothBoth)) { AddError(TEXT("Paired garment readback failed")); return false; }
	float ClothTravel=0, ChestReaction=0;
	for (int32 I=1; I<GarmentMotion.Num(); ++I)
	{
		for (int32 V=FabricStart; V<DressedMesh.Vertices.Num(); ++V)
			ClothTravel=FMath::Max(ClothTravel,FVector3f::Distance(ClothFree[I].Surface[V],ClothOne[I].Surface[V]));
		for (const auto& P : Cook.Particles) if (P.Group==1)
			ChestReaction=FMath::Max(ChestReaction,FVector3f::Distance(ClothBoth[I].Surface[P.RenderVertex],ClothOne[I].Surface[P.RenderVertex]));
	}
	TestTrue(TEXT("Fabric follows the VRM contact surface"),ClothTravel>.005f);
	TestTrue(TEXT("Fabric tension changes the contacted chest surface"),ChestReaction>.001f);
	AddInfo(FString::Printf(TEXT("VRM plus test fabric: peak fabric response %.4f cm, torso response to fabric %.4f cm"),ClothTravel,ChestReaction));
	Asset->Settings[0]->CollisionGroups.Reset();
	Asset->Settings[1]->CollisionGroups.Reset();
	const int32 Elbow = Mesh.BoneNames.IndexOfByKey(FName(*ArmName.Replace(TEXT("Arm"),TEXT("Elbow"))));
	if (Elbow != INDEX_NONE && Mesh.BonePositions.IsValidIndex(Elbow))
	{
		const FVector3f Pivot = Mesh.BonePositions[Elbow];
		TArray<bool> FollowsElbow;
		for (int32 B=0; B<Mesh.BoneNames.Num(); ++B)
		{
			int32 Ancestor=B;
			while (Ancestor!=INDEX_NONE && Ancestor!=Elbow) Ancestor=Mesh.BoneParents[Ancestor];
			FollowsElbow.Add(Ancestor==Elbow);
		}
		auto Bend = StepsAtRest(Mesh,16);
		for (int32 I=0; I<Bend.Num(); ++I)
		{
			auto& Step=Bend[I];
			const float Angle=FMath::DegreesToRadians(35.f)*FMath::Clamp((I-2)/8.f,0.f,1.f);
			const FQuat4f Rotation(FVector3f::UpVector,Angle);
			for (bool bBend : FollowsElbow)
			{
				const FQuat4f Q = bBend ? Rotation : FQuat4f::Identity;
				const FVector3f X=Q.RotateVector(FVector3f::ForwardVector), Y=Q.RotateVector(FVector3f::RightVector), Z=Q.RotateVector(FVector3f::UpVector);
				const FVector3f Translation=Pivot-Q.RotateVector(Pivot);
				for (int32 Axis=0; Axis<3; ++Axis) Step.BoneRows.Emplace(X[Axis],Y[Axis],Z[Axis],Translation[Axis]);
			}
			for (int32 V=0; V<Mesh.Vertices.Num(); ++V)
			{
				const auto& Vertex=Mesh.Vertices[V];
				float Weight=0;
				for (const auto& W : Vertex.Weights) if (FollowsElbow[W.Key]) Weight+=W.Value;
				Step.Skin[V]=FVector4f(Vertex.Position + Weight*(Rotation.RotateVector(Vertex.Position-Pivot)+Pivot-Vertex.Position),1);
			}
		}
		TArray<FChiffonSoftTestReadback> Bent;
		if (!RunChiffonSoftBodyFixture(*Asset,*Component,Bend,Bent)) { AddError(TEXT("Elbow pose readback unavailable")); return false; }
		int32 Pinned=0;
		float Worst=0;
		for (const auto& P : Cook.Particles) if (P.Group==0 && P.Mask==0)
		{
			++Pinned;
			Worst=FMath::Max(Worst,FVector3f::Distance(Bent.Last().Surface[P.RenderVertex],FVector3f(Bend.Last().Skin[P.RenderVertex])));
		}
		TestTrue(TEXT("Pinned upper arm boundary follows the bent elbow"),Pinned>0 && Worst<.05f);
		AddInfo(FString::Printf(TEXT("35 degree elbow pose, %d pinned samples, maximum boundary displacement %.5f cm"),Pinned,Worst));
	}
	return true;
}
// Sample the visible, skinned output of an authored asset during an unforced bounce and stop.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSoftMotionTest, "Chiffon.SoftBody.AuthoredMotion",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonSoftMotionTest::RunTest(const FString& Parameters)
{
	FString Paths;
	if (!FParse::Value(FCommandLine::Get(), TEXT("ChiffonMotionAssets="), Paths, false))
	{
		AddInfo(TEXT("Supply -ChiffonMotionAssets=<deformer>[,<deformer>] to check authored motion."));
		return true;
	}
	TArray<FString> AssetPaths;
	Paths.ParseIntoArray(AssetPaths, TEXT(","));
	for (const FString& Path : AssetPaths)
	{
		auto* Asset = LoadObject<UChiffonDeformer>(nullptr, *Path);
		if (!Asset || !Asset->Mesh || Asset->CookCaches.IsEmpty() || !Asset->CookCaches[0])
		{
			AddError(FString::Printf(TEXT("Missing mesh or cook cache for %s"), *Path));
			return false;
		}
		FChiffonCookMesh Mesh;
		FString Error;
		if (!FChiffonCooker::ReadMesh(Asset->Mesh, 0, Mesh, Error)) { AddError(Error); return false; }
		auto Steps = StepsAtRest(Mesh, 61);
		for (int32 Frame = 1; Frame < 31; ++Frame)
		{
			const float Height = 3.f * FMath::Sin(2.f * UE_PI * Frame / 30.f);
			for (auto& V : Steps[Frame].Skin) V.Z += Height;
		}
		auto* Component = NewObject<USkeletalMeshComponent>();
		Component->SetSkeletalMesh(Asset->Mesh);
		TArray<FChiffonSoftTestReadback> Readback;
		if (!RunChiffonSoftBodyFixture(*Asset, *Component, Steps, Readback)) { AddError(TEXT("Missing GPU readback")); return false; }
		float MinJ = 1;
		for (const auto& Sample : Readback) MinJ = FMath::Min(MinJ, Sample.MinJacobian);
		TestTrue(FString::Printf(TEXT("%s keeps positive tetrahedral volumes"), *Path), MinJ > 0);
		const auto& Cook = Asset->CookCaches[0]->Data;
		for (int32 G = 0; G < Asset->Settings.Num(); ++G)
		{
			const UChiffonSetting* Card = Asset->Settings[G];
			if (!Card || !Card->IsSimulated() || Card->Mode != EChiffonCardMode::SoftBody) continue;
			float PeakMedian = 0, Residual = 0, StopPeak = 0;
			for (int32 F = 1; F < Readback.Num(); ++F)
			{
				TArray<float> Travel;
				for (const auto& P : Cook.Particles)
					if (P.Group == G && P.Mask > .5f)
						Travel.Add(FMath::Abs(Readback[F].Surface[P.RenderVertex].Z - Steps[F].Skin[P.RenderVertex].Z));
				if (Travel.IsEmpty()) { AddError(TEXT("Soft group has no free samples")); return false; }
				Travel.Sort();
				const float Median = Travel[Travel.Num()/2];
				if (F < 31) PeakMedian = FMath::Max(PeakMedian, Median);
				else StopPeak = FMath::Max(StopPeak, Median);
				if (F == Readback.Num()-1) Residual = Median;
			}
			AddInfo(FString::Printf(TEXT("SoftMotion %s %s peakMedian=%.4f stopPeak=%.4f residual=%.4f minJ=%.4f cm"), *Asset->GetName(), *Card->SwingName, PeakMedian, StopPeak, Residual, MinJ));
		}
	}
	return true;
}
#endif
