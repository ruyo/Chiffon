#include "ChiffonValidateCommandlet.h"
#include "ChiffonCooker.h"
#include "ChiffonDeformer.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/Parse.h"
#include "Misc/FileHelper.h"
#include "HAL/FileManager.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "StaticMeshAttributes.h"
#include "MeshDescription.h"
#include "AssetCompilingManager.h"

DEFINE_LOG_CATEGORY_STATIC(LogChiffonValidation, Log, All);

UChiffonValidateCommandlet::UChiffonValidateCommandlet()
{
	IsClient = false; IsServer = false; IsEditor = true; LogToConsole = true;
}

int32 UChiffonValidateCommandlet::Main(const FString& Params)
{
	int32 Failures = 0, Checks = 0;
	auto Test = [&](bool bPass, const TCHAR* Name)
	{
		++Checks;
		if (!bPass) { ++Failures; UE_LOG(LogChiffonValidation, Error, TEXT("FAIL: %s"), Name); }
		else UE_LOG(LogChiffonValidation, Display, TEXT("PASS: %s"), Name);
	};
	FString Error;
	// Two triangles of a square split at a UV seam (six render vertices, four particles).
	FChiffonCookMesh Mesh;
	for (FVector3f P : { FVector3f(0,0,0), FVector3f(1,0,0), FVector3f(0,0,1), FVector3f(0,0,1), FVector3f(1,0,0), FVector3f(1,0,1) })
	{
		FChiffonCookVertex V; V.Position = P; V.MaterialSlot = TEXT("Cloth"); V.Color = FColor(128,64,255,255); V.Weights.Emplace(0, 0.25f); Mesh.Vertices.Add(V);
	}
	Mesh.Triangles = { FIntVector(0,1,2), FIntVector(3,4,5) };
	Mesh.BoneNames.Add(TEXT("root")); Mesh.BonePositions.Add(FVector3f::ZeroVector); Mesh.bHasColors = true;
	UChiffonSetting* Setting = NewObject<UChiffonSetting>();
	FChiffonCookedData Data, Again;
	auto Cook = [&]()
	{
		Error.Reset();
		for (FChiffonMaskLayer& PaintLayer : Setting->MaskLayers)
		{
			if (PaintLayer.Source != EChiffonMaskSource::VertexColor) continue;
			if (Mesh.bHasColors) FChiffonCooker::ImportPaintFromColors(Mesh, PaintLayer.Channel, PaintLayer);
			else { PaintLayer.PaintValues.Reset(); PaintLayer.PaintPositions.Reset(); }
		}
		const bool bOK = FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Data, Error); if (!bOK) UE_LOG(LogChiffonValidation, Display, TEXT("Cook diagnostic: %s"), *Error); return bOK; };
	Test(Cook(), TEXT("seam fixture cooks"));
	Test(Data.Particles.Num() == 4 && Data.Distances.Num() == 5 && Data.Bends.Num() == 1, TEXT("square topology has 4 particles / 5 edges / 1 hinge"));
	if (Data.Particles.Num() != 4) return 1;
	Test(Data.RenderToParticle[1] == Data.RenderToParticle[4] && Data.RenderToParticle[2] == Data.RenderToParticle[3], TEXT("both UV seam pairs welded"));
	Test(FMath::IsNearlyZero(Data.Bends[0].RestAngle), TEXT("planar hinge rest angle is zero"));
	Again = Data; Test(Cook() && FChiffonCookedData::StaticStruct()->CompareScriptStruct(&Again, &Data, 0), TEXT("repeat cook deterministic including color order"));
	Data.Distances[0].B = Data.Distances[0].A;
	Test(!FChiffonCooker::Validate(Data, Error), TEXT("validator rejects conflicting constraint vertices"));

	FChiffonMaskLayer Height; Height.Source = EChiffonMaskSource::Height; Height.RangeMax = 1; Height.Blend = EChiffonMaskBlend::Override;
	FChiffonMaskLayer Paint; Paint.Source = EChiffonMaskSource::VertexColor; Paint.Blend = EChiffonMaskBlend::Multiply;
	// Paint deliberately appears first: cooker must still apply it after presets.
	Setting->MaskLayers = { Paint, Height };
	Test(Cook() && FMath::IsNearlyEqual(Data.Particles[Data.RenderToParticle[2]].Mask, 128.0f / 255) && Data.Particles[0].Mask == 0, TEXT("height followed by painted red mask regardless of array placement"));
	Mesh.Vertices[3].Color.R = 0;
	Test(Cook() && Data.Particles[Data.RenderToParticle[2]].Mask == 0, TEXT("weld minimum preserves pinned seam"));
	Setting->WeldMask = EChiffonWeldMask::Average;
	Test(Cook() && FMath::IsNearlyEqual(Data.Particles[Data.RenderToParticle[2]].Mask, 64.0f / 255), TEXT("weld average is explicit and correct"));
	Setting->WeldMask = EChiffonWeldMask::Maximum;
	Test(Cook() && FMath::IsNearlyEqual(Data.Particles[Data.RenderToParticle[2]].Mask, 128.0f / 255), TEXT("weld maximum is explicit and correct"));
	Setting->WeldMask = EChiffonWeldMask::Minimum;
	Mesh.bHasColors = false;
	Test(Cook() && Data.Particles[Data.RenderToParticle[2]].Mask == 1, TEXT("an unpainted layer leaves the presets unchanged"));
	Mesh.bHasColors = true; Mesh.Vertices[3].Color.R = 128;
	Setting->InitialMask = 0.4f;
	for (EChiffonMaskBlend Blend : { EChiffonMaskBlend::Multiply, EChiffonMaskBlend::Minimum, EChiffonMaskBlend::Maximum, EChiffonMaskBlend::Override })
	{
		Paint.Blend = Blend; Paint.Strength = 0.5f; Paint.Channel = EChiffonColorChannel::Green; Setting->MaskLayers = {Paint};
		const float V = 64.0f / 255;
		const float Expected = 0.5f * (0.4f + (Blend == EChiffonMaskBlend::Multiply ? 0.4f * V : Blend == EChiffonMaskBlend::Maximum ? 0.4f : V));
		Test(Cook() && FMath::IsNearlyEqual(Data.Particles[0].Mask, Expected), TEXT("layer blend and strength numeric expectation"));
	}
	Setting->InitialMask = 1;
	FChiffonMaskLayer Layer; Layer.Blend = EChiffonMaskBlend::Override; Layer.RangeMax = 1; Layer.BoneNames = {TEXT("root")};
	Layer.Source = EChiffonMaskSource::SkinWeight; Setting->MaskLayers = {Layer};
	Test(Cook() && FMath::IsNearlyEqual(Data.Particles[0].Mask, 0.25f), TEXT("skin weight mask uses named bone weights"));
	Layer.Source = EChiffonMaskSource::BoneDistance; Setting->MaskLayers = {Layer};
	Test(Cook() && Data.Particles[0].Mask == 0 && Data.Particles[1].Mask == 1, TEXT("bone distance uses component reference pose"));
	Layer.Source = EChiffonMaskSource::Section; Layer.MaterialSlots = {TEXT("Cloth")}; Setting->MaskLayers = {Layer};
	Test(Cook() && Data.Particles[0].Mask == 1, TEXT("section preset selects named material slot"));
	Layer.bInvert = true; Setting->MaskLayers = {Layer};
	Test(Cook() && Data.Particles[0].Mask == 0, TEXT("inverted section mask"));
	Layer.bInvert = false;
	// 3x3 planar grid: center's boundary geodesic distance is exactly one centimeter.
	const auto SeamMesh = Mesh; Mesh.Vertices.Reset(); Mesh.Triangles.Reset();
	for (int32 Z = 0; Z < 3; ++Z) for (int32 X = 0; X < 3; ++X)
	{ FChiffonCookVertex V; V.Position = FVector3f(X,0,Z); V.MaterialSlot = TEXT("Cloth"); Mesh.Vertices.Add(V); }
	for (int32 Z = 0; Z < 2; ++Z) for (int32 X = 0; X < 2; ++X)
	{ const int32 A = Z * 3 + X; Mesh.Triangles.Emplace(A,A+1,A+3); Mesh.Triangles.Emplace(A+3,A+1,A+4); }
	Layer.Source = EChiffonMaskSource::BoundaryDistance; Setting->MaskLayers = {Layer};
	Test(Cook() && Data.Particles[Data.RenderToParticle[4]].Mask == 1 && Data.Particles[0].Mask == 0, TEXT("boundary geodesic distinguishes interior from boundary"));
	Mesh = SeamMesh;
	FChiffonCookMesh Body = Mesh;
	for (auto& V : Body.Vertices) V.Position.Y = -0.5f;
	FChiffonCookVertex Interior; Interior.Position = FVector3f(0.3f,0,0.3f); Interior.MaterialSlot = TEXT("Cloth"); Mesh.Vertices.Add(Interior);
	Layer.Source = EChiffonMaskSource::BodyDistance; Setting->MaskLayers = {Layer};
	Test(FChiffonCooker::Cook(Mesh, &Body, {Setting}, 0, Data, Error) && FMath::IsNearlyEqual(Data.Particles.Last().Mask, 0.5f), TEXT("body triangle interior distance, not nearest vertex"));
	Test(!Cook(), TEXT("missing body mesh rejected"));
	{
		// Two separate unit quads. Piece A: bottom skinned to the root bone, top to its child (a piece rising from its root).
		// Piece B: only the child bone, which sits at B's upper left corner.
		const auto SavedMesh = Mesh; Mesh.Vertices.Reset(); Mesh.Triangles.Reset();
		for (int32 Piece = 0; Piece < 2; ++Piece) for (int32 Z = 0; Z < 2; ++Z) for (int32 X = 0; X < 2; ++X)
		{
			FChiffonCookVertex V; V.Position = FVector3f(X + Piece * 10, 0, Z + Piece * 5); V.MaterialSlot = TEXT("Cloth");
			V.Weights.Emplace(Piece == 0 && Z == 0 ? 0 : 1, 1.0f); Mesh.Vertices.Add(V);
		}
		Mesh.Triangles = { FIntVector(0,1,2), FIntVector(2,1,3), FIntVector(4,5,6), FIntVector(6,5,7) };
		Mesh.BoneNames = { TEXT("root"), TEXT("child") }; Mesh.BonePositions = { FVector3f::ZeroVector, FVector3f(10,0,6) }; Mesh.BoneParents = { INDEX_NONE, 0 };
		auto MaskOf = [&](int32 Vertex) { return Data.Particles[Data.RenderToParticle[Vertex]].Mask; };
		Setting->MaskLayers.Reset();
		Test(Cook() && Data.Pieces == 2 && Data.UnpinnedPieces == 2 && Data.UnpinnedParticles == 8, TEXT("pieces without mask 0 are counted"));
		FChiffonMaskLayer Root; Root.Source = EChiffonMaskSource::PieceRoot; Root.RangeMin = 0; Root.RangeMax = 1;
		Root.PieceRoot = EChiffonPieceRoot::Top; Setting->MaskLayers = {Root};
		Test(Cook() && MaskOf(2) == 0 && MaskOf(0) == 1 && MaskOf(6) == 0 && MaskOf(4) == 1 && Data.UnpinnedPieces == 0, TEXT("piece root top pins the top of each piece"));
		Root.PieceRoot = EChiffonPieceRoot::RootBone; Setting->MaskLayers = {Root};
		Test(Cook() && MaskOf(0) == 0 && MaskOf(1) == 0 && MaskOf(2) == 1 && MaskOf(6) == 0 && MaskOf(4) == 1 && MaskOf(7) == 1,
			TEXT("piece root bone pins where the root bone weight is, and nearest to the bone for single-bone pieces"));
		FChiffonMaskLayer Base; Base.Source = EChiffonMaskSource::Height; Base.RangeMin = 0; Base.RangeMax = 10; Base.Blend = EChiffonMaskBlend::Override;
		Root.PieceRoot = EChiffonPieceRoot::MostPinned; Root.Blend = EChiffonMaskBlend::Minimum; Setting->MaskLayers = {Base, Root};
		Test(Cook() && MaskOf(4) == 0 && FMath::IsNearlyEqual(MaskOf(6), 0.6f) && MaskOf(0) == 0, TEXT("piece root most pinned starts where the other layers pin most"));
		// 3x3 grid whose two lower rows are skinned to the root bone: only the open edge is the root, not the interior.
		Mesh.Vertices.Reset(); Mesh.Triangles.Reset();
		for (int32 Z = 0; Z < 3; ++Z) for (int32 X = 0; X < 3; ++X)
		{ FChiffonCookVertex V; V.Position = FVector3f(X, 0, Z); V.MaterialSlot = TEXT("Cloth"); V.Weights.Emplace(Z < 2 ? 0 : 1, 1.0f); Mesh.Vertices.Add(V); }
		for (int32 Z = 0; Z < 2; ++Z) for (int32 X = 0; X < 2; ++X)
		{ const int32 A = Z * 3 + X; Mesh.Triangles.Emplace(A,A+1,A+3); Mesh.Triangles.Emplace(A+3,A+1,A+4); }
		Root.PieceRoot = EChiffonPieceRoot::RootBone; Root.Blend = EChiffonMaskBlend::Multiply; Setting->MaskLayers = {Root};
		Test(Cook() && MaskOf(1) == 0 && MaskOf(3) == 0 && MaskOf(4) == 1, TEXT("piece root bone uses the open edge, not the weighted interior"));
		Mesh = SavedMesh; Setting->MaskLayers.Reset();
	}
	Mesh = SeamMesh;
	Setting->MaskLayers.Reset();
	UChiffonSetting* Second = NewObject<UChiffonSetting>();
	Test(FChiffonCooker::Cook(Mesh, nullptr, {Setting, Second}, 0, Data, Error) && Data.GroupVertexCounts[0] == 6 && Data.GroupVertexCounts[1] == 0, TEXT("overlapping settings obey first-group priority"));
	Setting->bEnabled = false;
	Test(FChiffonCooker::Cook(Mesh, nullptr, {Setting, Second}, 0, Data, Error) && Data.GroupVertexCounts[0] == 0 && Data.GroupVertexCounts[1] == 6, TEXT("a swing that is off gives its vertices to the next swing"));
	Second->bEnabled = false;
	Test(FChiffonCooker::Cook(Mesh, nullptr, {Setting, Second}, 0, Data, Error) && Data.Particles.IsEmpty() && Data.GroupParticleCounts.Num() == 2, TEXT("all swings off cooks to no particles and keeps the groups"));
	Test(FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Data, Error, true) && Data.GroupVertexCounts[0] == 6, TEXT("the preview of a swing that is off still shows its range"));
	Setting->bEnabled = true; Second->bEnabled = true;
	for (int32 I = 3; I < 6; ++I) Mesh.Vertices[I].MaterialSlot = TEXT("Other");
	Setting->MaterialSlots = {TEXT("Cloth")}; Second->MaterialSlots = {TEXT("Other")};
	Test(FChiffonCooker::Cook(Mesh, nullptr, {Setting, Second}, 0, Data, Error) && Data.Particles.Num() == 6 && Data.GroupParticleCounts[0] == 3 && Data.GroupParticleCounts[1] == 3, TEXT("coincident vertices in distinct groups stay distinct"));
	Mesh = SeamMesh; Setting->MaterialSlots.Reset();
	Setting->Selection = EChiffonSelection::MaskConnectedComponent; Setting->ConnectedComponent = 0;
	Test(Cook() && Data.Particles.Num() == 4, TEXT("mask connectivity crosses UV seam"));
	Mesh.bHasColors = false; Test(!Cook(), TEXT("mask selection fails without colors")); Mesh = SeamMesh;
	Setting->ConnectedComponent = 1; Test(!Cook(), TEXT("missing connected component rejected"));
	Setting->Selection = EChiffonSelection::ManualVertices; Setting->SelectedVertices = {0,1,2};
	USkeletalMesh* Identity = NewObject<USkeletalMesh>(); Mesh.Identity = Identity;
	Test(Cook() && Data.Particles.Num() == 3, TEXT("manual mesh-specific vertex selection"));
	Setting->SelectedVertices = {0,1};
	Test(Cook() && Data.Distances.Num() == 1 && Data.Triangles.IsEmpty(), TEXT("partial selection retains edge with two selected endpoints"));
	Setting->SelectedVertices.Add(999); Test(!Cook(), TEXT("manual out-of-range vertex rejected"));
	Setting->SelectedVertices.Reset(); Setting->Selection = EChiffonSelection::MaterialSections;
	Mesh = SeamMesh; Mesh.Vertices[4].Position.X += 0.0001f;
	Test(FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0.001f, Data, Error) && Data.Particles.Num() == 4, TEXT("tolerance weld searches across spatial cell boundaries"));
	Mesh = SeamMesh; Mesh.Vertices[3].Position.X = -0.0f;
	Test(Cook() && Data.Particles.Num() == 4, TEXT("positive and negative zero weld identically"));
	Mesh = SeamMesh;
	FChiffonCookVertex Extra; Extra.Position = FVector3f(0,1,0); Extra.MaterialSlot = TEXT("Cloth"); Mesh.Vertices.Add(Extra);
	Mesh.Triangles.Add(FIntVector(1,2,6));
	// The seam stays unwelded (three faces would meet), so the extra face only meets the first one, flipped: a warning, no bend.
	Test(Cook() && Data.Triangles.Num() == 3 && Data.Bends.IsEmpty(), TEXT("a flipped third face on a seam keeps the seam apart and gets no bend"));
	Mesh = SeamMesh; Mesh.Triangles[1] = FIntVector(3,5,4);
	Test(Cook() && Data.Particles.Num() == 6 && Data.Bends.IsEmpty(), TEXT("same-direction seam stays separate instead of creating a winding error"));
	Mesh = SeamMesh; Mesh.Triangles[1] = FIntVector(1,2,5);
	Test(Cook() && Data.Triangles.Num() == 2 && Data.Bends.IsEmpty(),
		TEXT("inconsistent winding already present in source indices cooks with a warning and no bend on that edge"));
	Mesh = SeamMesh; Mesh.Triangles[1] = FIntVector(2,1,5);
	Mesh.Vertices.Add(Extra); Mesh.Triangles.Add(FIntVector(1,2,6));
	Test(Cook() && Data.NonManifoldEdges == 1 && Data.Triangles.Num() == 3 && Data.Bends.IsEmpty(),
		TEXT("non-manifold edge already present in source indices cooks with a warning and no bend on that edge"));
	Mesh = SeamMesh; Mesh.Vertices.Add(Extra); Mesh.Triangles.Add(FIntVector(2,1,6));
	Test(Cook() && Data.Particles.Num() == 7 && Data.NonManifoldEdges == 0 && Data.Triangles.Num() == 3,
		TEXT("ambiguous three-sided positional edge is not welded or discarded"));
	Mesh = SeamMesh;
	for (int32 I = 0; I < 3; ++I) Mesh.Vertices[I+3] = Mesh.Vertices[I];
	Mesh.Triangles[1] = FIntVector(5,4,3);
	Test(Cook() && Data.Particles.Num() == 6 && Data.Triangles.Num() == 2 && Data.Bends.IsEmpty(),
		TEXT("coincident opposite-facing sheets retain their own vertices and faces"));
	Mesh = SeamMesh; Mesh.Vertices[3].Position = Mesh.Vertices[0].Position;
	Mesh.Vertices[4].Position = FVector3f(-1,0,0); Mesh.Vertices[5].Position = FVector3f(0,0,-1);
	Test(Cook() && Data.Particles.Num() == 6 && Data.RenderToParticle[0] != Data.RenderToParticle[3],
		TEXT("pieces touching only at one vertex are not welded"));
	Mesh = SeamMesh;
	Mesh.Vertices[3].Position = FVector3f(1,0,0.01f);
	Mesh.Vertices[4].Position = FVector3f(0,0,0.01f);
	Mesh.Vertices[5].Position = FVector3f(0.5f,0,0);
	Test(FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0.02f, Data, Error) && Data.Particles.Num() == 6 && Data.Triangles.Num() == 2,
		TEXT("tolerance seam weld rolls back both ends when it would flatten a face"));
	Mesh = SeamMesh;
	TArray<int32> Roots;
	Test(FChiffonCooker::BuildWeldMap(Mesh, 0, Roots, Error) && Cook() && Roots[1] == Roots[4] && Roots[2] == Roots[3],
		TEXT("editor and cooker share the safe UV seam map"));
	Mesh = SeamMesh;
	const int32 Base = Mesh.Vertices.Num();
	for (int32 I = 0; I < 3; ++I) { auto V = Mesh.Vertices[I]; V.Position.X += 10; Mesh.Vertices.Add(V); }
	Mesh.Triangles.Add(FIntVector(Base, Base+1, Base+2));
	Setting->Selection = EChiffonSelection::MaskConnectedComponent; Setting->ConnectedComponent = 1;
	Test(Cook() && Data.Particles.Num() == 3 && Data.RenderToParticle[0] == INDEX_NONE, TEXT("specific disconnected mask island selected deterministically"));
	Setting->Selection = EChiffonSelection::MaterialSections;
	Mesh = SeamMesh; Mesh.Triangles.Add(FIntVector(0,1,2)); Test(Cook() && Data.DegenerateTriangles == 1, TEXT("duplicate face is removed before hinge construction"));
	Mesh.Triangles.Add(FIntVector(99,0,1)); Test(!Cook(), TEXT("invalid topology rejected before access"));
	if (Failures) return 1;

	FString FixturePath;
	if (FParse::Value(*Params, TEXT("WeldFixture="), FixturePath))
	{
		FString Text;
		Test(FFileHelper::LoadFileToString(Text, *FixturePath), TEXT("read captured weld regression fixture"));
		FChiffonCookMesh Captured;
		UChiffonSetting* Selection = NewObject<UChiffonSetting>();
		Selection->Selection = EChiffonSelection::ManualVertices;
		Selection->StitchDistance = 0;
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines);
		for (const FString& Line : Lines)
		{
			TArray<FString> Fields;
			Line.ParseIntoArray(Fields, TEXT(","));
			if (Fields.Num() == 5 && Fields[0] == TEXT("v"))
			{
				FChiffonCookVertex V;
				V.Position = FVector3f(FCString::Atof(*Fields[1]), FCString::Atof(*Fields[2]), FCString::Atof(*Fields[3]));
				const int32 I = Captured.Vertices.Add(V);
				if (Fields[4] == TEXT("1")) Selection->SelectedVertices.Add(I);
			}
			else if (Fields.Num() == 4 && Fields[0] == TEXT("t"))
			{
				Captured.Triangles.Emplace(FCString::Atoi(*Fields[1]), FCString::Atoi(*Fields[2]), FCString::Atoi(*Fields[3]));
			}
			else Test(false, TEXT("fixture row has a known format"));
		}
		Test(!Captured.Vertices.IsEmpty() && !Captured.Triangles.IsEmpty(), TEXT("fixture contains geometry"));
		const bool bOK = FChiffonCooker::Cook(Captured, nullptr, {Selection}, 0, Data, Error);
		Test(bOK, TEXT("captured live selection cooks with safe welding"));
		if (!bOK) UE_LOG(LogChiffonValidation, Error, TEXT("Fixture cook: %s"), *Error);
		Test(bOK && Data.NonManifoldEdges == 0 && Data.GroupVertexCounts[0] == Selection->SelectedVertices.Num(),
			TEXT("fixture keeps every selected vertex without non-manifold edges"));
		UE_LOG(LogChiffonValidation, Display, TEXT("WELD_FIXTURE vertices=%d selected=%d particles=%d triangles=%d nonManifold=%d"),
			Captured.Vertices.Num(), Selection->SelectedVertices.Num(), Data.Particles.Num(), Data.Triangles.Num(), Data.NonManifoldEdges);
		Again = Data;
		Test(bOK && FChiffonCooker::Cook(Captured, nullptr, {Selection}, 0, Data, Error)
			&& FChiffonCookedData::StaticStruct()->CompareScriptStruct(&Again, &Data, 0), TEXT("captured fixture cooks deterministically"));
	}
	if (FParse::Param(*Params, TEXT("TopologyOnly")))
	{
		UE_LOG(LogChiffonValidation, Display, TEXT("TOPOLOGY_VALIDATION checks=%d failures=%d"), Checks, Failures);
		return Failures ? 1 : 0;
	}
	if (Failures) return 1;

	// Integration: real render buffers, named material/bone mapping and serialized cache assets.
	USkeletalMesh* Quinn = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Characters/Mannequins/Meshes/SKM_Quinn_Simple.SKM_Quinn_Simple"));
	Test(Quinn != nullptr, TEXT("load real Quinn mesh")); if (!Quinn) return 1;
	FChiffonCookMesh Real;
	Test(FChiffonCooker::ReadMesh(Quinn, 0, Real, Error), TEXT("read real skeletal render buffers"));
	if (Real.Vertices.IsEmpty()) return 1;
	UChiffonDeformer* Deformer = NewObject<UChiffonDeformer>();
	UChiffonCookCache* Cache = NewObject<UChiffonCookCache>(); Cache->Mesh = Quinn;
	Setting = NewObject<UChiffonSetting>();
	Height.RangeMin = 0; Height.RangeMax = 180; Paint.Strength = 1; Paint.Channel = EChiffonColorChannel::Red; Paint.Blend = EChiffonMaskBlend::Multiply;
	Setting->MaskLayers = {Height, Paint}; Deformer->Settings = {Setting};
	const bool bBuilt = UChiffonCookLibrary::BuildCache(Deformer, Cache, Error);
	Test(bBuilt, TEXT("real Quinn cache cooks")); if (!bBuilt) { UE_LOG(LogChiffonValidation, Error, TEXT("%s"), *Error); return 1; }
	Test(UChiffonCookLibrary::IsCacheCurrent(Deformer, Cache, Error), TEXT("fresh cache fingerprint matches"));
	Setting->InitialMask = 0.7f;
	Test(!UChiffonCookLibrary::IsCacheCurrent(Deformer, Cache, Error), TEXT("changed setting invalidates fingerprint")); Setting->InitialMask = 1;
	Cache->LOD = 1;
	Test(!UChiffonCookLibrary::IsCacheCurrent(Deformer, Cache, Error), TEXT("changed LOD invalidates fingerprint")); Cache->LOD = 0;
	const auto Previous = Cache->Data; Setting->MaterialSlots = {TEXT("NonexistentSlot")};
	Test(!UChiffonCookLibrary::BuildCache(Deformer, Cache, Error) && FChiffonCookedData::StaticStruct()->CompareScriptStruct(&Previous, &Cache->Data, 0), TEXT("failed cook preserves last successful cache")); Setting->MaterialSlots.Reset();
	if (Failures) return 1;

	// One asset per character: the deformer owns its swings and its cooked data.
	{
		UChiffonDeformer* Character = NewObject<UChiffonDeformer>();
		Character->Mesh = Quinn;
		UChiffonSetting* Swing = NewObject<UChiffonSetting>(Character);
		Swing->MaskLayers = { Height };
		Character->Settings = { Swing };
		Test(UChiffonCookLibrary::BuildDeformer(Character, true, Error) && Character->CookCaches.Num() == 1 && Character->CookCaches[0]->GetOuter() == Character
			&& Character->CookCaches[0]->LOD == 0, TEXT("a deformer cooks its own cache for LOD 0"));
		Test(UChiffonCookLibrary::CheckDeformer(Character, false).IsEmpty(), TEXT("freshly cooked deformer has nothing to report"));
		Swing->InitialMask = 0.5f;
		Test(!UChiffonCookLibrary::CheckDeformer(Character, false).IsEmpty(), TEXT("an edited swing is reported as out of date"));
		UChiffonCookLibrary::InvalidateChecks();
		Test(UChiffonCookLibrary::CheckDeformer(Character, true).IsEmpty() && UChiffonCookLibrary::CheckDeformer(Character, false).IsEmpty(), TEXT("the check rebuilds what is out of date"));
		UChiffonCookCache* First = Character->CookCaches[0];
		Character->LODs = { 0, 1 };
		Test(UChiffonCookLibrary::BuildDeformer(Character, true, Error) && Character->CookCaches.Num() == 2 && Character->CookCaches[0] == First, TEXT("adding a LOD adds a cache and keeps the first"));
		Character->Settings.Reset();
		Test(UChiffonCookLibrary::BuildDeformer(Character, true, Error) && Character->CookCaches.IsEmpty(), TEXT("no swings, no cooked data"));
	}
	// Painted values move to the nearest vertex when the mesh changes.
	{
		FChiffonCookMesh Old = SeamMesh, New = SeamMesh;
		FChiffonMaskLayer Painted; Painted.Source = EChiffonMaskSource::VertexColor;
		FChiffonCooker::ImportPaintFromColors(Old, EChiffonColorChannel::Red, Painted);
		for (int32 I = 0; I < Painted.PaintValues.Num(); ++I) Painted.PaintValues[I] = I / 10.0f;
		// Vertices 1 and 4 share a position (UV seam): they are painted alike.
		Painted.PaintValues[4] = Painted.PaintValues[1];
		New.Vertices.Swap(0, 5);
		New.Vertices[1].Position.X += 0.2f;
		FChiffonCookVertex Far; Far.Position = FVector3f(500, 0, 0); New.Vertices.Add(Far);
		TArray<float> Values; int32 Unmatched = 0;
		Test(FChiffonCooker::ResolvePaint(New, Painted, Values, Unmatched) && Values.Num() == New.Vertices.Num() && FMath::IsNearlyEqual(Values[0], 0.5f) && FMath::IsNearlyEqual(Values[5], 0.0f)
			&& FMath::IsNearlyEqual(Values[1], 0.1f) && Values.Last() == 1.0f && Unmatched == 1, TEXT("painted values follow reordered and moved vertices; far ones are counted"));
		FChiffonMaskLayer Unpainted; Unpainted.Source = EChiffonMaskSource::VertexColor;
		Test(!FChiffonCooker::ResolvePaint(New, Unpainted, Values, Unmatched), TEXT("an unpainted layer has no values"));
	}
	UE_LOG(LogChiffonValidation, Display, TEXT("M2_VALIDATION checks=%d failures=%d"), Checks, Failures);
	return Failures ? 1 : 0;
}
