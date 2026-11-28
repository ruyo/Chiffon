#include "ChiffonCooker.h"
#include "ChiffonSetting.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonProxyTest,"Chiffon.Cook.Proxy",EAutomationTestFlags::EditorContext|EAutomationTestFlags::EngineFilter)
bool FChiffonProxyTest::RunTest(const FString& Parameters)
{
	FChiffonCookMesh Mesh;
	constexpr int32 Side=16;
	for (int32 Sheet=0; Sheet<2; ++Sheet)
	{
		const int32 Base=Mesh.Vertices.Num();
		for (int32 Z=0; Z<Side; ++Z) for (int32 X=0; X<Side; ++X)
		{
			FChiffonCookVertex V; V.Position=FVector3f(X*.5f,Sheet*.1f,Z*.5f); V.MaterialSlot=TEXT("Cloth"); V.Weights.Emplace(0,1.f); Mesh.Vertices.Add(V);
		}
		for (int32 Z=0; Z+1<Side; ++Z) for (int32 X=0; X+1<Side; ++X)
		{
			const int32 A=Base+Z*Side+X; Mesh.Triangles.Emplace(A,A+Side,A+1); Mesh.Triangles.Emplace(A+1,A+Side,A+Side+1);
		}
	}
	Mesh.BoneNames.Add(TEXT("root")); Mesh.BonePositions.Add(FVector3f::ZeroVector);
	UChiffonSetting* Setting=NewObject<UChiffonSetting>(); Setting->MaskLayers.Reset(); Setting->StitchDistance=0;
	FChiffonMaskLayer Layer; Layer.Source=EChiffonMaskSource::Height; Layer.RangeMin=0; Layer.RangeMax=2; Setting->MaskLayers.Add(Layer);
	FChiffonCookedData Full,Reduced,Again; FString Error;
	TestEqual(TEXT("Reduction defaults to 25 percent"),Setting->SimulationReductionPercent,25.f);
	Setting->bEnableReduction=false;
	if (!TestTrue(TEXT("Original cooks"),FChiffonCooker::Cook(Mesh,nullptr,{Setting},0,Full,Error))) { AddError(Error); return false; }
	TestTrue(TEXT("Reduction off has no binding overhead"),Full.RenderBindingParticles.IsEmpty());
	Setting->bEnableReduction=true;
	Setting->SimulationReductionPercent=50;
	if (!TestTrue(TEXT("Reduced cooks"),FChiffonCooker::Cook(Mesh,nullptr,{Setting},0,Reduced,Error))) { AddError(Error); return false; }
	TestTrue(TEXT("Interior particles reduced"),Reduced.Particles.Num()<Full.Particles.Num());
	TestEqual(TEXT("Full render mesh preserved"),Reduced.RenderTriangles.Num(),Full.RenderTriangles.Num());
	TestEqual(TEXT("Original particle count retained"),Reduced.OriginalParticleCount,Full.Particles.Num());
	for (int32 V=0; V<Mesh.Vertices.Num(); ++V)
	{
		const int32 Old=Full.RenderToParticle[V]; const auto& Binding=Reduced.RenderBindingParticles[V];
		for (int32 K=0; K<3; ++K)
			if (!TestTrue(TEXT("Nearby disconnected layers never cross-bind"),FMath::Abs(Reduced.Particles[Binding[K]].Position.Y-Mesh.Vertices[V].Position.Y)<1.e-5f)) return false;
		if (Full.Particles[Old].Mask==0)
		{
			const auto& P=Reduced.Particles[Reduced.RenderToParticle[V]];
			TestEqual(TEXT("Pinned mask retained"),P.Mask,0.f);
			TestEqual(TEXT("Pinned clearance retained"),P.PinDistance,0.f);
			TestTrue(TEXT("Pinned location retained"),P.Position.Equals(Full.Particles[Old].Position,1.e-6f));
		}
	}
	TestTrue(TEXT("Reduced cache validates"),FChiffonCooker::Validate(Reduced,Error));
	TestTrue(TEXT("Repeat reduction cooks"),FChiffonCooker::Cook(Mesh,nullptr,{Setting},0,Again,Error));
	TestTrue(TEXT("Reduction deterministic"),FChiffonCookedData::StaticStruct()->CompareScriptStruct(&Reduced,&Again,0));
	if (!Again.RenderBindingParticles.IsEmpty()) { Again.RenderBindingParticles[0].X=999999; TestFalse(TEXT("Invalid bindings rejected"),FChiffonCooker::Validate(Again,Error)); }
	AddInfo(FString::Printf(TEXT("Proxy particles %d -> %d, faces %d -> %d"),Full.Particles.Num(),Reduced.Particles.Num(),Full.Triangles.Num(),Reduced.Triangles.Num()));
	// Percentage is a per-swing target, with the same pin and topology protections.
	Setting->SimulationReductionPercent = 0;
	TestTrue(TEXT("Zero percent cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Again, Error));
	TestTrue(TEXT("Zero percent keeps full mesh"), FChiffonCookedData::StaticStruct()->CompareScriptStruct(&Full, &Again, 0));
	Setting->SimulationReductionPercent = 100;
	Setting->bEnableReduction = false;
	TestTrue(TEXT("Reduction off cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Again, Error));
	TestTrue(TEXT("Reduction off ignores the kept percentage"), FChiffonCookedData::StaticStruct()->CompareScriptStruct(&Full, &Again, 0));
	Setting->bEnableReduction = true;
	int32 PreviousCount = Full.Particles.Num();
	for (float Percent : {25.f, 50.f, 100.f})
	{
		Setting->SimulationReductionPercent = Percent;
		if (!TestTrue(TEXT("Percentage cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Reduced, Error))) return false;
		TestTrue(TEXT("Percentage cache validates"), FChiffonCooker::Validate(Reduced, Error));
		TestTrue(TEXT("Increasing reduction does not increase particle count"), Reduced.Particles.Num() <= PreviousCount);
		TestTrue(TEXT("Target never overshot"), Reduced.Particles.Num() >= FMath::Max(1, FMath::CeilToInt(Full.Particles.Num() * (1.0 - double(Percent) / 100.0))));
		if (Percent == 25.f) TestEqual(TEXT("Reachable percentage target reached"), Reduced.Particles.Num(), Full.Particles.Num() * 3 / 4);
		PreviousCount = Reduced.Particles.Num();
		TestEqual(TEXT("Percentage retains original count"), Reduced.OriginalParticleCount, Full.Particles.Num());
		TestEqual(TEXT("Percentage preserves render detail"), Reduced.RenderTriangles.Num(), Full.RenderTriangles.Num());
		for (int32 V = 0; V < Mesh.Vertices.Num(); ++V)
		{
			const auto& Old = Full.Particles[Full.RenderToParticle[V]];
			const auto& Current = Reduced.Particles[Reduced.RenderToParticle[V]];
			const FVector3f Position = Old.Position;
			if (Old.Mask == 0 || Position.X == 0 || Position.X == (Side - 1) * .5f || Position.Z == 0 || Position.Z == (Side - 1) * .5f)
				TestTrue(TEXT("Pins and boundaries preserved by percentage"), Position.Equals(Current.Position, 1.e-6f));
			if (!Reduced.RenderBindingParticles.IsEmpty()) for (int32 K = 0; K < 3; ++K)
				TestTrue(TEXT("Percentage does not bind across sheets"), FMath::Abs(Reduced.Particles[Reduced.RenderBindingParticles[V][K]].Position.Y - Position.Y) < 1.e-5f);
		}
		TestTrue(TEXT("Percentage repeat cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Again, Error));
		TestTrue(TEXT("Percentage deterministic"), FChiffonCookedData::StaticStruct()->CompareScriptStruct(&Reduced, &Again, 0));
		AddInfo(FString::Printf(TEXT("Target %.0f%%: %d / %d particles"), Percent, Reduced.Particles.Num(), Full.Particles.Num()));
	}
	UChiffonSetting* Other = DuplicateObject<UChiffonSetting>(Setting, GetTransientPackage());
	Setting->Selection = Other->Selection = EChiffonSelection::ManualVertices;
	for (int32 V = 0; V < Side * Side; ++V) { Setting->SelectedVertices.Add(V); Other->SelectedVertices.Add(V + Side * Side); }
	Setting->SimulationReductionPercent = 25;
	Other->bEnableReduction = false;
	TestTrue(TEXT("Mixed reduction cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Setting, Other}, 0, Reduced, Error));
	TestTrue(TEXT("Mixed reduction validates"), FChiffonCooker::Validate(Reduced, Error));
	TestEqual(TEXT("First swing reaches its own target"), Reduced.GroupParticleCounts[0], Side * Side * 3 / 4);
	TestEqual(TEXT("Disabled second swing stays full"), Reduced.GroupParticleCounts[1], Side * Side);

	// Vary a smooth pin mask, keeping fixed vertices and sheet boundaries protected.
	Setting->Selection = EChiffonSelection::MaterialSections;
	Setting->SelectedVertices.Reset();
	Setting->MaskLayers[0].RangeMax = 7.5f;
	{
		Setting->SimulationReductionPercent = 100;
		Setting->SimulationMaskTolerancePercent = 0;
		TestTrue(TEXT("Protected gradient cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Full, Error));
		Setting->SimulationMaskTolerancePercent = 100;
		TestTrue(TEXT("Relaxed gradient cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Reduced, Error));
		TestTrue(TEXT("Relaxing mask tolerance reduces gradient mesh further"), Reduced.Particles.Num() < Full.Particles.Num());
		TestTrue(TEXT("Relaxed topology validates"), FChiffonCooker::Validate(Reduced, Error));
		for (int32 V = 0; V < Mesh.Vertices.Num(); ++V)
		{
			const FVector3f Position = Mesh.Vertices[V].Position;
			if (Position.X == 0 || Position.X == (Side - 1) * .5f || Position.Z == 0 || Position.Z == (Side - 1) * .5f)
				TestTrue(TEXT("Relaxation retains pins and boundaries"), Reduced.Particles[Reduced.RenderToParticle[V]].Position.Equals(Position, 1.e-6f));
		}
		Setting->SimulationMaskTolerancePercent = 0;
		TestTrue(TEXT("Restored protection cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Again, Error));
		TestTrue(TEXT("Zero restores original protected result"), FChiffonCookedData::StaticStruct()->CompareScriptStruct(&Full, &Again, 0));
		AddInfo(FString::Printf(TEXT("Mask tolerance: 0%% = %d, 100%% = %d particles"), Full.Particles.Num(), Reduced.Particles.Num()));
	}

	// Remesh: an even, coarser mesh on each sheet. The render mesh is rebuilt exactly at rest, and switching back to
	// Collapse Edges gives the earlier result again.
	{
		Setting->SimulationReductionPercent = 75;
		FChiffonCookedData Collapsed, Remeshed, Repeat, Unreduced;
		Setting->bEnableReduction = false;
		TestTrue(TEXT("Unreduced gradient cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Unreduced, Error));
		Setting->bEnableReduction = true;
		TestTrue(TEXT("Collapse cooks before remesh"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Collapsed, Error));
		TestTrue(TEXT("Collapse cook has no remesh data"), Collapsed.ParticleSkinVertices.IsEmpty() && Collapsed.RenderBindingOffsets.IsEmpty());
		Setting->ReductionMethod = EChiffonReductionMethod::Remesh;
		if (!TestTrue(TEXT("Remesh cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Remeshed, Error))) { AddError(Error); return false; }
		TestTrue(TEXT("Remesh validates"), FChiffonCooker::Validate(Remeshed, Error));
		const int32 All = Unreduced.Particles.Num();
		TestTrue(TEXT("Remesh lands near its target"), Remeshed.Particles.Num() > All * 15 / 100 && Remeshed.Particles.Num() < All * 40 / 100);
		TestEqual(TEXT("Remesh keeps the original count"), Remeshed.OriginalParticleCount, All);
		TestEqual(TEXT("Remesh keeps the render mesh"), Remeshed.RenderTriangles.Num(), Unreduced.RenderTriangles.Num());
		if (!TestTrue(TEXT("Remesh data sizes"), Remeshed.ParticleSkinVertices.Num() == Remeshed.Particles.Num() && Remeshed.ParticleSkinWeights.Num() == Remeshed.Particles.Num()
			&& Remeshed.RenderBindingOffsets.Num() == Mesh.Vertices.Num() && Remeshed.RenderBindingParticles.Num() == Mesh.Vertices.Num())) return false;
		float WorstSkin = 0, WorstRest = 0;
		for (int32 I = 0; I < Remeshed.Particles.Num(); ++I)
		{
			const FIntVector& V = Remeshed.ParticleSkinVertices[I]; const FVector3f& W = Remeshed.ParticleSkinWeights[I];
			const FVector3f Blend = Mesh.Vertices[V.X].Position * W.X + Mesh.Vertices[V.Y].Position * W.Y + Mesh.Vertices[V.Z].Position * W.Z;
			WorstSkin = FMath::Max(WorstSkin, (Blend - Remeshed.Particles[I].Position).Size());
		}
		for (int32 V = 0; V < Mesh.Vertices.Num(); ++V)
		{
			const FIntVector& B = Remeshed.RenderBindingParticles[V]; const FVector4f& W = Remeshed.RenderBindingWeights[V]; const FVector4f& D = Remeshed.RenderBindingOffsets[V];
			const FVector3f A = Remeshed.Particles[B.X].Position, Bp = Remeshed.Particles[B.Y].Position, C = Remeshed.Particles[B.Z].Position;
			for (int32 K = 0; K < 3; ++K)
				if (!TestTrue(TEXT("Remesh does not bind across sheets"), FMath::Abs(Remeshed.Particles[B[K]].Position.Y - Mesh.Vertices[V].Position.Y) < 1.e-4f)) return false;
			const FVector3f E = (Bp - A).GetSafeNormal(), N = FVector3f::CrossProduct(Bp - A, C - A).GetSafeNormal(), Across = FVector3f::CrossProduct(N, E);
			const FVector3f Rest = A * W.X + Bp * W.Y + C * W.Z + E * D.X + Across * D.Y + N * D.Z;
			WorstRest = FMath::Max(WorstRest, (Rest - Mesh.Vertices[V].Position).Size());
			if (Unreduced.Particles[Unreduced.RenderToParticle[V]].Mask == 0) TestEqual(TEXT("Pinned render vertices stay on the skin"), W.W, 0.f);
		}
		TestTrue(TEXT("Particles lie on their skin source"), WorstSkin < 1.e-4f);
		TestTrue(TEXT("Bindings rebuild every render vertex at rest"), WorstRest < 1.e-3f);
		TestTrue(TEXT("Remesh repeat cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Repeat, Error));
		TestTrue(TEXT("Remesh deterministic"), FChiffonCookedData::StaticStruct()->CompareScriptStruct(&Remeshed, &Repeat, 0));
		Setting->ReductionMethod = EChiffonReductionMethod::Collapse;
		TestTrue(TEXT("Collapse cooks after remesh"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Repeat, Error));
		TestTrue(TEXT("Switching back restores the collapse result"), FChiffonCookedData::StaticStruct()->CompareScriptStruct(&Collapsed, &Repeat, 0));
		// One swing remeshed next to one collapsed.
		Setting->ReductionMethod = EChiffonReductionMethod::Remesh;
		Setting->Selection = Other->Selection = EChiffonSelection::ManualVertices;
		Setting->SelectedVertices.Reset();
		for (int32 V = 0; V < Side * Side; ++V) Setting->SelectedVertices.Add(V);
		Other->bEnableReduction = true; Other->SimulationReductionPercent = 50;
		TestTrue(TEXT("Mixed methods cook"), FChiffonCooker::Cook(Mesh, nullptr, {Setting, Other}, 0, Repeat, Error));
		TestTrue(TEXT("Mixed methods validate"), FChiffonCooker::Validate(Repeat, Error));
		TestTrue(TEXT("Remeshed swing is coarse, collapsed swing reaches its target"), Repeat.GroupParticleCounts[0] < Side * Side * 40 / 100 && Repeat.GroupParticleCounts[1] == Side * Side / 2);
		for (int32 I = 0; I < Repeat.Particles.Num(); ++I) if (Repeat.Particles[I].Group == 1)
			TestTrue(TEXT("Collapsed particles keep their own skin"), Repeat.ParticleSkinVertices[I] == FIntVector(Repeat.Particles[I].RenderVertex) && Repeat.ParticleSkinWeights[I] == FVector3f(1, 0, 0));
		Setting->ReductionMethod = EChiffonReductionMethod::Collapse;
		AddInfo(FString::Printf(TEXT("Remesh: %d -> %d particles (collapse %d), rest error %.6f cm"), All, Remeshed.Particles.Num(), Collapsed.Particles.Num(), WorstRest));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonMaskPriorityTest, "Chiffon.Cook.MaskPreviewPriority", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonMaskPriorityTest::RunTest(const FString& Parameters)
{
	FChiffonCookMesh Mesh;
	for (const FVector3f& Point : { FVector3f(0, 0, 0), FVector3f(1, 0, 0), FVector3f(0, 1, 0),
		FVector3f(3, 0, 0), FVector3f(4, 0, 0), FVector3f(3, 1, 0) })
	{
		Mesh.Vertices.AddDefaulted_GetRef().Position = Point;
	}
	Mesh.Triangles = { FIntVector(0, 1, 2), FIntVector(3, 4, 5) };
	auto* First = NewObject<UChiffonSetting>();
	auto* Second = NewObject<UChiffonSetting>();
	First->Selection = EChiffonSelection::ManualVertices;
	First->SelectedVertices = {0, 1, 2};
	Second->Selection = EChiffonSelection::ManualVertices;
	Second->SelectedVertices = {0, 1, 2, 3, 4, 5};
	Second->MaskLayers.Reset();
	First->MaskLayers.Reset();
	Second->InitialMask = 0.4f;
	TArray<TObjectPtr<UChiffonSetting>> Swings{First, Second};
	FString Error;
	for (bool bFirstEnabled : {true, false})
	{
		First->bEnabled = bFirstEnabled;
		FChiffonCookedData Cooked;
		FChiffonMaskPreview Preview;
		if (!TestTrue(TEXT("Cook overlapping swings"), FChiffonCooker::Cook(Mesh, nullptr, {First, Second}, 0, Cooked, Error)) ||
			!TestTrue(TEXT("Preview second swing"), FChiffonCooker::ComputePreview(Mesh, nullptr, Second, 0, Preview, Error, INDEX_NONE, Swings))) return false;
		for (int32 Vertex = 0; Vertex < Mesh.Vertices.Num(); ++Vertex)
		{
			const int32 Id = Cooked.RenderToParticle[Vertex];
			if (!TestTrue(TEXT("Cooked particle"), Cooked.Particles.IsValidIndex(Id))) return false;
			const FChiffonParticle& Particle = Cooked.Particles[Id];
			TestEqual(TEXT("Selected group matches cook"), bool(Preview.Selected[Vertex]), Particle.Group == 1);
			if (Particle.Group == 1) TestEqual(TEXT("Preview mask matches cook"), Preview.Final[Vertex], Particle.Mask);
		}
	}
	return true;
}
#endif
