#include "ChiffonCooker.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "ChiffonDeformer.h"
#include "ChiffonSoftBodyTest.h"
#include "ChiffonPreviewGrab.h"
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

	{
		// RootPlane projects a protruding mound down to its rim base plane so the whole mound shares one deep volume.
		FChiffonCookMesh Mound;
		for (const FVector3f P : {FVector3f(0,0,0), FVector3f(4,0,0), FVector3f(4,4,0), FVector3f(0,4,0), FVector3f(2,2,3)})
		{
			auto& V = Mound.Vertices.AddDefaulted_GetRef();
			V.Position = P;
			V.Normal = FVector3f(0,0,1);
		}
		Mound.Triangles = {FIntVector(0,1,4), FIntVector(1,2,4), FIntVector(2,3,4), FIntVector(3,0,4)};
		Card->Mode = EChiffonCardMode::SoftBody;
		Card->SoftBackingMode = EChiffonSoftBacking::RootPlane;
		Card->SoftBodyDepth = 2.f;
		FChiffonCookedData PlaneData;
		if (!FChiffonCooker::Cook(Mound, nullptr, {Card}, 0, PlaneData, Error)) { AddError(Error); return false; }
		const int32 ApexParticle = PlaneData.RenderToParticle[4];
		const int32 RimParticle = PlaneData.RenderToParticle[0];
		const float ApexBackZ = PlaneData.Particles[ApexParticle].Position.Z + PlaneData.SoftBacking[ApexParticle].Z;
		const float RimBackZ = PlaneData.Particles[RimParticle].Position.Z + PlaneData.SoftBacking[RimParticle].Z;
		TestTrue(TEXT("RootPlane thickens mound center down to the rim plane"),
			PlaneData.SoftBacking[ApexParticle].Z < -4.5f && FMath::IsNearlyEqual(ApexBackZ, RimBackZ, 1.e-3f));

		// BoneAxis projects limb skin radially 80% of the way toward the central bone segment.
		FChiffonCookMesh Limb;
		Limb.BoneNames = {TEXT("UpperArm"), TEXT("ForeArm")};
		Limb.BonePositions = {FVector3f(0,0,0), FVector3f(8,0,0)};
		Limb.BoneParents = {INDEX_NONE, 0};
		const float Angles[3] = {-30.f, 0.f, 30.f};
		for (float X : {2.f, 6.f})
		{
			for (float Deg : Angles)
			{
				const float Rad = FMath::DegreesToRadians(Deg);
				const FVector3f Radial(0.f, FMath::Sin(Rad), FMath::Cos(Rad));
				auto& V = Limb.Vertices.AddDefaulted_GetRef();
				V.Position = FVector3f(X, 0.f, 0.f) + Radial * 5.f;
				V.Normal = Radial;
				V.Weights = {{0, 1.f}};
			}
		}
		Limb.Triangles = {
			FIntVector(0,3,4), FIntVector(0,4,1),
			FIntVector(1,4,5), FIntVector(1,5,2)
		};
		Card->SoftBackingMode = EChiffonSoftBacking::BoneAxis;
		FChiffonCookedData LimbData;
		if (!FChiffonCooker::Cook(Limb, nullptr, {Card}, 0, LimbData, Error)) { AddError(Error); return false; }
		const int32 CenterLimb = LimbData.RenderToParticle[1];
		TestTrue(TEXT("BoneAxis projects deep toward bone axis"),
			FMath::IsNearlyEqual(FVector3f(LimbData.SoftBacking[CenterLimb]).Size(), 4.f, 0.15f)
			&& LimbData.SoftBacking[CenterLimb].Z < -3.8f);
	}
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonWholeBodySwingTest, "Chiffon.SoftBody.WholeBodySwing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonWholeBodySwingTest::RunTest(const FString& Parameters)
{
	// Two disconnected patches belong to the same card; a third patch is an independent control.
	FChiffonCookMesh Mesh;
	AddPatch(Mesh, TEXT("Moving"), 0, 1);
	AddPatch(Mesh, TEXT("Moving"), 10, 1);
	AddPatch(Mesh, TEXT("Control"), 20, 1);
	auto* Asset = NewObject<UChiffonDeformer>();
	auto* Card = AddCard(*Asset, TEXT("Moving"), EChiffonCardMode::SoftBody);
	AddCard(*Asset, TEXT("Control"), EChiffonCardMode::SoftBody);
	TestFalse(TEXT("Whole-body swing defaults to off"), Card->bSoftBodyLump);
	FString Error;
	if (!BakeFixture(*Asset, Mesh, Error)) { AddError(Error); return false; }
	auto& Cook = Asset->CookCaches[0]->Data;
	Cook.Particles[Cook.RenderToParticle[0]].Mask = 0.f;

	auto Steps = StepsAtRest(Mesh, 70);
	for (int32 F = 20; F < Steps.Num(); ++F)
	{
		for (auto& V : Steps[F].Skin) V.X += 3.f;
	}
	Steps[55].bReset = true;
	auto* Component = NewObject<USkeletalMeshComponent>();
	TArray<FChiffonSoftTestReadback> Off, Zero, On;
	if (!RunChiffonSoftBodyFixture(*Asset, *Component, Steps, Off)) { AddError(TEXT("Missing off baseline")); return false; }
	Card->bSoftBodyLump = true;
	Card->SoftLumpStrength = 0.f;
	if (!RunChiffonSoftBodyFixture(*Asset, *Component, Steps, Zero)) { AddError(TEXT("Missing zero strength output")); return false; }
	Card->SoftLumpStrength = 1.f;
	Card->SoftLumpMaxDistance = 0.75f;
	if (!RunChiffonSoftBodyFixture(*Asset, *Component, Steps, On)) { AddError(TEXT("Missing swing output")); return false; }
	{
		// The dedicated D3D12 queue (the runtime default) runs the same swing passes while the mass is moving.
		TArray<FChiffonSoftTestStep> Moving = Steps;
		Moving.SetNum(35);
		TArray<FVector3f> NativeOutput;
		if (!RunChiffonSoftQueueFixture(*Asset, *Component, Moving, NativeOutput)) { AddError(TEXT("Dedicated compute queue swing output unavailable")); return false; }
		float Difference = 0.f;
		for (int32 V = 0; V < NativeOutput.Num(); ++V) Difference = FMath::Max(Difference, FVector3f::Distance(NativeOutput[V], On[34].Surface[V]));
		TestTrue(TEXT("Dedicated queue swing matches RDG"), Difference < .01f);
		AddInfo(FString::Printf(TEXT("Swing: dedicated D3D12 output vs RDG maximum vertex difference %.6f cm"), Difference));
	}

	float SpringPeak = 0.f, SharedPeak = 0.f, ZeroError = 0.f, PinnedError = 0.f, ControlError = 0.f, ResetError = 0.f;
	for (int32 F = 0; F < Steps.Num(); ++F)
	{
		if (!TestTrue(TEXT("Enabled spring readback exists for each card"), On[F].SwingOffsets.Num() == Asset->Settings.Num()))
			return false;
		SpringPeak = FMath::Max(SpringPeak, On[F].SwingOffsets[0].Size());
		const auto& Base = Off[F].Surface;
		const auto& Swing = On[F].Surface;
		for (int32 V = 0; V < Base.Num(); ++V)
		{
			if (Swing[V].ContainsNaN() || Base[V].ContainsNaN() || Zero[F].Surface[V].ContainsNaN())
			{
				AddError(TEXT("Non-finite render position")); return false;
			}
			ZeroError = FMath::Max(ZeroError, FVector3f::Distance(Zero[F].Surface[V], Base[V]));
			if (V >= 18) ControlError = FMath::Max(ControlError, FVector3f::Distance(Swing[V], Base[V]));
			if (F >= 56) ResetError = FMath::Max(ResetError, FVector3f::Distance(Swing[V], Base[V]));
		}
		PinnedError = FMath::Max(PinnedError, FVector3f::Distance(Swing[0], FVector3f(Steps[F].Skin[0])));
		if (F >= 20 && F < 55)
		{
			const float A = Swing[4].X - Base[4].X, B = Swing[13].X - Base[13].X;
			if (A * B > 0.f) SharedPeak = FMath::Max(SharedPeak, FMath::Min(FMath::Abs(A), FMath::Abs(B)));
		}
	}
	TestTrue(TEXT("Acceleration drives the shared spring up to its authored limit"),
		FMath::IsNearlyEqual(SpringPeak, Card->SoftLumpMaxDistance, .015f));
	TestTrue(TEXT("Both disconnected centers respond in the same direction"), SharedPeak > .1f);
	TestTrue(TEXT("Zero strength reproduces disabled output"), ZeroError < .001f);
	TestTrue(TEXT("Pinned vertex follows the animated skin"), PinnedError < .001f);
	TestTrue(TEXT("Independent card reproduces its baseline"), ControlError < .001f);
	TestTrue(TEXT("Reset clears the previous swing at a stationary pose"), ResetError < .001f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonFollowPickTest, "Chiffon.Follow.PressThroughGarment",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonFollowPickTest::RunTest(const FString& Parameters)
{
	FChiffonCookMesh Mesh;
	AddPatch(Mesh, TEXT("Skin"), 0, 1);
	AddPatch(Mesh, TEXT("Garment"), .3f, 1);
	AddPatch(Mesh, TEXT("Outer"), .5f, 1);
	AddPatch(Mesh, TEXT("Blocker"), .1f, 1);
	auto* Asset = NewObject<UChiffonDeformer>();
	auto* Skin = AddCard(*Asset, TEXT("Skin"), EChiffonCardMode::SoftBody);
	AddCard(*Asset, TEXT("Garment"), EChiffonCardMode::Follow)->FollowTarget = 0;
	AddCard(*Asset, TEXT("Outer"), EChiffonCardMode::Follow)->FollowTarget = 0;
	FString Error;
	if (!BakeFixture(*Asset, Mesh, Error)) { AddError(Error); return false; }
	const auto& Data = Asset->CookCaches[0]->Data;
	TArray<FVector3f> Positions;
	for (const auto& V : Mesh.Vertices) Positions.Add(V.Position);
	const FRay3d Ray(FVector(.7, .2, 5), FVector(0, 0, -1));
	FVector Point;
	auto Pick = [&](bool bPress)
	{
		return PickChiffonGrabParticle(*Asset, Data, Mesh.Triangles, Positions, Ray, bPress, Point);
	};
	TestEqual(TEXT("Plain mesh between skin and garment blocks the press"), Pick(true), INDEX_NONE);
	for (int32 I = 27; I < 36; ++I) Positions[I].X += 10;
	TestEqual(TEXT("Pull mode cannot reach through Follow"), Pick(false), INDEX_NONE);
	const int32 Through = Pick(true);
	if (!TestTrue(TEXT("Press reaches the bound skin through both layers"), Data.Particles.IsValidIndex(Through))) return false;
	TestTrue(TEXT("Sphere starts at skin depth"), Point.Equals(FVector(.7, .2, 0), 1.e-5));
	Skin->Mode = EChiffonCardMode::Simulate;
	TestEqual(TEXT("Ordinary cloth is not a press target"), Pick(true), INDEX_NONE);
	Skin->Mode = EChiffonCardMode::SoftBody;
	for (int32 I = 9; I < 27; ++I) Positions[I].X += 10;
	TestEqual(TEXT("Direct press selects the same particle"), Pick(true), Through);
	TestTrue(TEXT("Direct press has the same contact point"), Point.Equals(FVector(.7, .2, 0), 1.e-5));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSoftFollowPressTest, "Chiffon.Follow.SoftPress",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)
bool FChiffonSoftFollowPressTest::RunTest(const FString& Parameters)
{
	FChiffonCookMesh Mesh;
	AddPatch(Mesh, TEXT("Skin"), 0, 1);
	AddPatch(Mesh, TEXT("Garment"), .02f, 1);
	auto* Asset = NewObject<UChiffonDeformer>();
	AddCard(*Asset, TEXT("Skin"), EChiffonCardMode::SoftBody)->CollisionThickness = .03f;
	auto* Garment = AddCard(*Asset, TEXT("Garment"), EChiffonCardMode::Follow);
	Garment->FollowTarget = 0;
	Garment->MinimumFollowClearance = .2f;
	auto Steps = StepsAtRest(Mesh, 20);
	for (int32 I = 3; I < 10; ++I)
	{
		Steps[I].PressGroup = 0;
		Steps[I].Sphere = FVector4f(0, 0, .8f, 1.2f);
	}
	for (bool bAnimated : {false, true})
	{
		Garment->bFollowAnimatedFit = bAnimated;
		FString Error;
		if (!BakeFixture(*Asset, Mesh, Error)) { AddError(Error); return false; }
		const auto& Bindings = Asset->CookCaches[0]->Data.Followers;
		if (!TestEqual(TEXT("All garment vertices have bindings"), Bindings.Num(), 9)) return false;
		TArray<FChiffonSoftTestReadback> Frames;
		if (!RunChiffonSoftBodyFixture(*Asset, *NewObject<USkeletalMeshComponent>(), Steps, Frames)) return false;
		TestTrue(TEXT("Press indents the driver"), Frames[9].Surface[4].Z < -.05f);
		float MinGap = FLT_MAX;
		for (const auto& Frame : Frames)
		{
			for (const auto& B : Bindings)
			{
				const auto& V = B.Vertices;
				if (!TestTrue(TEXT("Follow target is bound"), V.Y != INDEX_NONE)) return false;
				const auto& P = Frame.Surface;
				FVector3f N = FVector3f::CrossProduct(P[V.Z] - P[V.Y], P[V.W] - P[V.Y]).GetSafeNormal();
				if (N.Z < 0) N = -N;
				const float Gap = FVector3f::DotProduct(P[V.X] - P[V.Y], N);
				if (!TestTrue(TEXT("Finite signed distance"), FMath::IsFinite(Gap))) return false;
				MinGap = FMath::Min(MinGap, Gap);
			}
		}
		AddInfo(FString::Printf(TEXT("Animated fit %d: minimum gap during press and release %.5f cm"), bAnimated, MinGap));
		TestTrue(TEXT("The garment keeps its clearance throughout the press and release"), MinGap >= Garment->MinimumFollowClearance - .0001f);
	}
	return !HasAnyErrors();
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
	Preset.SoftBodyViscosity = .65f;
	UChiffonCookLibrary::ApplyTuningPreset(*Left,Preset);
	TestTrue(TEXT("Material preset updates soft body controls"),Left->SoftBodySoftness==.72f && Left->VolumePreservation==.85f && Left->SoftBodyViscosity==.65f);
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSoftWholeJiggleTest, "Chiffon.SoftBody.WholeJiggle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonSoftWholeJiggleTest::RunTest(const FString& Parameters)
{
	FChiffonCookMesh Mound;
	constexpr int32 Grid = 5;
	for (int32 Y = 0; Y < Grid; ++Y)
	{
		for (int32 X = 0; X < Grid; ++X)
		{
			const float FX = (X - 2) * 1.5f;
			const float FY = (Y - 2) * 1.5f;
			const float R2 = (FX * FX + FY * FY) / 9.f;
			auto& V = Mound.Vertices.AddDefaulted_GetRef();
			V.Position = FVector3f(FX, FY, 2.5f * FMath::Max(0.f, 1.f - R2));
			V.Normal = FVector3f(0.f, 0.f, 1.f);
			V.MaterialSlot = TEXT("Mound");
		}
	}
	for (int32 Y = 0; Y + 1 < Grid; ++Y)
	{
		for (int32 X = 0; X + 1 < Grid; ++X)
		{
			const int32 A = Y * Grid + X;
			Mound.Triangles.Emplace(A, A + 1, A + Grid + 1);
			Mound.Triangles.Emplace(A, A + Grid + 1, A + Grid);
		}
	}

	auto RunWithViscosity = [&](float Viscosity, TArray<FChiffonSoftTestReadback>& OutFrames)
	{
		auto* Asset = NewObject<UChiffonDeformer>();
		Asset->SolverIterations = 4;
		auto* Card = AddCard(*Asset, TEXT("Mound"), EChiffonCardMode::SoftBody);
		Card->SoftBackingMode = EChiffonSoftBacking::RootPlane;
		Card->SoftBodySoftness = 0.6f;
		Card->SoftBodyViscosity = Viscosity;
		Card->Damping = 0.05f;
		auto& Rim = Card->MaskLayers.AddDefaulted_GetRef();
		Rim.Source = EChiffonMaskSource::VertexColor;
		Rim.Blend = EChiffonMaskBlend::Override;
		for (int32 Y = 0; Y < Grid; ++Y)
		{
			for (int32 X = 0; X < Grid; ++X)
			{
				const bool bBorder = X == 0 || Y == 0 || X + 1 == Grid || Y + 1 == Grid;
				Rim.PaintPositions.Add(Mound.Vertices[Y * Grid + X].Position);
				Rim.PaintValues.Add(bBorder ? 0.f : 1.f);
			}
		}
		FString Error;
		if (!BakeFixture(*Asset, Mound, Error)) { AddError(Error); return false; }
		auto Steps = StepsAtRest(Mound, 18);
		// Induce a localized poke on one off-center vertex plus a whole-component drop so both ripple and whole-mound modes are excited.
		for (int32 F = 2; F < 5; ++F)
		{
			Steps[F].PressGroup = 0;
			Steps[F].Sphere = FVector4f(-1.5f, 0.f, Mound.Vertices[2 * Grid + 1].Position.Z + 0.55f, 0.95f);
			Steps[F].ComponentLocation.Z = -1.2f * (F - 1);
		}
		for (int32 F = 5; F < Steps.Num(); ++F) Steps[F].ComponentLocation.Z = -3.6f;
		return RunChiffonSoftBodyFixture(*Asset, *NewObject<USkeletalMeshComponent>(), Steps, OutFrames);
	};

	TArray<FChiffonSoftTestReadback> Unviscous, Viscous;
	if (!RunWithViscosity(0.f, Unviscous) || !RunWithViscosity(0.75f, Viscous))
	{
		AddError(TEXT("WholeJiggle GPU readback failed"));
		return false;
	}
	auto MeasureRoughness = [&](const TArray<FChiffonSoftTestReadback>& Samples, float& OutMinJ)
	{
		OutMinJ = 1.f;
		float Roughness = 0.f;
		for (int32 F = 6; F < Samples.Num(); ++F)
		{
			OutMinJ = FMath::Min(OutMinJ, Samples[F].MinJacobian);
			const float DzLeft = Samples[F].Surface[2 * Grid + 1].Z - Mound.Vertices[2 * Grid + 1].Position.Z;
			const float DzCenter = Samples[F].Surface[2 * Grid + 2].Z - Mound.Vertices[2 * Grid + 2].Position.Z;
			const float DzRight = Samples[F].Surface[2 * Grid + 3].Z - Mound.Vertices[2 * Grid + 3].Position.Z;
			Roughness += FMath::Abs((DzLeft - DzCenter) - (DzCenter - DzRight));
		}
		return Roughness;
	};
	float MinJ0 = 1.f, MinJ1 = 1.f;
	const float Rough0 = MeasureRoughness(Unviscous, MinJ0);
	const float Rough1 = MeasureRoughness(Viscous, MinJ1);
	AddInfo(FString::Printf(TEXT("WholeJiggle ripple curvature sum: viscosity 0.0 -> %.4f (minJ %.4f), viscosity 0.75 -> %.4f (minJ %.4f)"),
		Rough0, MinJ0, Rough1, MinJ1));
	TestTrue(TEXT("Positive tetrahedral volume maintained"), MinJ0 > 0.f && MinJ1 > 0.f);
	TestTrue(TEXT("Internal viscosity suppresses neighbor ripple roughness"), Rough1 < Rough0 * 0.85f);
	return true;
}
#endif
