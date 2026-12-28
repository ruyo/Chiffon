#include "ChiffonCooker.h"
#include "ChiffonProxy.h"
#include "ChiffonSetting.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "HAL/PlatformTime.h"
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonLocalBendScaleTest, "Chiffon.Cook.LocalBendScale", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonLocalBendScaleTest::RunTest(const FString& Parameters)
{
	FChiffonCookMesh Mesh;
	Mesh.BoneNames.Add(TEXT("root"));
	Mesh.BonePositions.Add(FVector3f::ZeroVector);
	for (FVector3f Position : {FVector3f(0,0,0), FVector3f(1,0,0), FVector3f(0,1,0), FVector3f(1,1,0)})
	{
		FChiffonCookVertex V;
		V.Position = Position;
		V.MaterialSlot = TEXT("Cloth");
		V.Weights.Emplace(0, 1.f);
		Mesh.Vertices.Add(V);
	}
	Mesh.Triangles = {FIntVector(0,1,2), FIntVector(2,1,3)};
	UChiffonSetting* Setting = NewObject<UChiffonSetting>();
	Setting->bEnableReduction = false;
	Setting->StitchDistance = 0;
	FChiffonMaskLayer Height;
	Height.Source = EChiffonMaskSource::Height;
	Height.RangeMin = 0;
	Height.RangeMax = 1;
	Height.Blend = EChiffonMaskBlend::Override;
	Setting->MaskLayers = {Height};
	FString Error;
	FChiffonCookedData Data;
	for (int32 Movable = 0; Movable < 4; ++Movable)
	{
		for (int32 I = 0; I < 4; ++I) Mesh.Vertices[I].Position.Z = I == Movable ? 1.f : 0.f;
		if (!FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Data, Error) || Data.Bends.Num() != 1)
		{
			AddError(TEXT("Expected a single cooked hinge. ") + Error);
			return false;
		}
		TestEqual(TEXT("Three pins, one free corner"), Data.Bends[0].LocalBendScale, 0.25f);
	}
	Mesh.Vertices[3].Position.Z = 0.5f;
	if (!FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Data, Error) || Data.Bends.Num() != 1) return false;
	TestEqual(TEXT("Three pins, one fading corner"), Data.Bends[0].LocalBendScale, 1.f);
	Mesh.Vertices[1].Position.Z = 1.f;
	if (!FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Data, Error) || Data.Bends.Num() != 1) return false;
	TestEqual(TEXT("Two pins keep full bend"), Data.Bends[0].LocalBendScale, 1.f);
	Data.Bends[0].LocalBendScale = -1.f;
	TestFalse(TEXT("Reject malformed scale"), FChiffonCooker::Validate(Data, Error));
	return true;
}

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
		TestEqual(TEXT("An all-gradient sheet keeps every particle"), Reduced.Particles.Num(), Mesh.Vertices.Num());
		TestEqual(TEXT("Mask tolerance cannot remove fade hinges"), Reduced.Bends.Num(), Full.Bends.Num());
		TestTrue(TEXT("Relaxed topology validates"), FChiffonCooker::Validate(Reduced, Error));
		for (int32 V = 0; V < Mesh.Vertices.Num(); ++V)
		{
			const FVector3f Position = Mesh.Vertices[V].Position;
			TestTrue(TEXT("Every fade sample retains its location"), Reduced.Particles[Reduced.RenderToParticle[V]].Position.Equals(Position, 1.e-6f));
		}
		Setting->ReductionMethod = EChiffonReductionMethod::Remesh;
		if (!TestTrue(TEXT("All-fade remesh cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Again, Error))) return false;
		TestTrue(TEXT("Remesh may remove fade samples"), Again.Particles.Num() < Full.Particles.Num());
		TestTrue(TEXT("Reduced fade validates"), FChiffonCooker::Validate(Again, Error));
		Setting->ReductionMethod = EChiffonReductionMethod::Collapse;
		Setting->SimulationMaskTolerancePercent = 0;
		TestTrue(TEXT("Restored protection cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Again, Error));
		TestTrue(TEXT("Zero restores original protected result"), FChiffonCookedData::StaticStruct()->CompareScriptStruct(&Full, &Again, 0));
		AddInfo(FString::Printf(TEXT("Mask tolerance: 0%% = %d, 100%% = %d particles"), Full.Particles.Num(), Reduced.Particles.Num()));
	}

	// Test the remesh fallback on its own. A small reduction fits in the free region,
	// while an all-fade interior forces the second pass to run even with no first-pass edits.
	{
		Setting->ReductionMethod = EChiffonReductionMethod::Remesh;
		Setting->SimulationReductionPercent = 25;
		for (float Range : {2.f, 7.5f})
		{
			Setting->MaskLayers[0].RangeMax = Range;
			Setting->bEnableReduction = false;
			if (!TestTrue(TEXT("Source for remesh fallback cooks"), FChiffonCooker::Cook(Mesh, nullptr, {Setting}, 0, Full, Error))) return false;
			Setting->bEnableReduction = true;
			Reduced = Full;
			if (!TestTrue(TEXT("Remesh proxy builds"), BuildChiffonProxy(Reduced, {Setting}, Error))) return false;
			if (!TestEqual(TEXT("Remesh fallback reaches a feasible target"), Reduced.Particles.Num(), Full.Particles.Num() * 3 / 4)) return false;
			if (!TestEqual(TEXT("Every vertex has a binding"), Reduced.RenderBindingWeights.Num(), Full.RenderToParticle.Num())) return false;
			int32 Lost = 0;
			for (const auto& P : Full.Particles)
			{
				if (P.Mask <= 0.f || P.Mask >= 1.f) continue;
				const int32 V = P.RenderVertex;
				if (Reduced.Particles[Reduced.RenderToParticle[V]].RenderVertex != V) ++Lost;
				TestEqual(TEXT("The render mask survives reduction"), Reduced.RenderBindingWeights[V].W, P.Mask);
			}
			if (Range == 2.f) TestEqual(TEXT("Free edges are used first"), Lost, 0);
			else TestTrue(TEXT("Fade edges are available when necessary"), Lost > 0);
		}
		Setting->ReductionMethod = EChiffonReductionMethod::Collapse;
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSurfaceBindingTest, "Chiffon.Cook.ProxySurfaceBinding",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonSurfaceBindingTest::RunTest(const FString& Parameters)
{
	// A single folded strip. Its two layers nearly touch in space, but the only
	// path between them goes through a pinned row. Each side has a mask ramp.
	constexpr int32 Width = 11, Fold = 18;
	FChiffonCookedData Data;
	for (int32 Y = 0; Y <= 2 * Fold; ++Y)
	{
		for (int32 X = 0; X < Width; ++X)
		{
			const int32 V = Data.Particles.Num();
			FChiffonParticle& P = Data.Particles.AddDefaulted_GetRef();
			P.Group = 0;
			P.RenderVertex = V;
			P.Position = FVector3f(X, FMath::Abs(Y - Fold), Y > Fold ? 0.01f : 0.f);
			P.Mask = FMath::Min(1.f, 0.2f * FMath::Abs(Y - Fold));
			Data.RenderToParticle.Add(V);
			if (X == 0 || Y == 0) continue;
			Data.Triangles.Emplace(V - Width - 1, V - Width, V - 1);
			Data.Triangles.Emplace(V - Width, V, V - 1);
		}
	}
	UChiffonSetting* Setting = NewObject<UChiffonSetting>();
	Setting->SimulationReductionPercent = 80.f;
	Setting->SimulationMaskTolerancePercent = 100.f;
	FChiffonCookedData Remesh = Data;
	const auto Original = Data.Particles;
	FString Error;
	if (!TestTrue(TEXT("Folded strip reduces"), BuildChiffonProxy(Data, {Setting}, Error))) return false;
	if (!TestTrue(TEXT("Surface weights generated"), Data.RenderBindingWeights.Num() == Original.Num())) return false;
	int32 Mixed = 0;
	for (int32 V = 0; V < Original.Num(); ++V)
	{
		const auto& Owner = Data.Particles[Data.RenderToParticle[V]];
		TestEqual(TEXT("Collapse never crosses a pin fade"), Owner.Mask, Original[V].Mask);
		if (Original[V].Mask > 0.f && Original[V].Mask < 1.f)
			TestEqual(TEXT("Partial pins remain independent"), Owner.RenderVertex, V);
		const FVector4f W = Data.RenderBindingWeights[V];
		TestTrue(TEXT("Translation preserved"), FMath::IsNearlyEqual(W.X + W.Y + W.Z, 1.f, 1.e-5f));
		if (W.Y > 0) ++Mixed;
		for (int32 K = 0; K < 3; ++K)
		{
			if (W[K] <= 0) continue;
			const int32 Source = Data.Particles[Data.RenderBindingParticles[V][K]].RenderVertex;
			if (V / Width == Fold || Owner.RenderVertex == V)
				TestEqual(TEXT("Pinned and retained vertices follow themselves"), Source, V);
			else
				TestTrue(TEXT("No binding jumps across the pinned fold"), (Source / Width - Fold) * (V / Width - Fold) > 0);
		}
	}
	TestTrue(TEXT("Removed vertices interpolate multiple surface neighbors"), Mixed > 0);
	// A continuous strip of triangles inside the fade must still carry its hinges.
	const int32 Center = (Fold + 2) * Width + Width / 2;
	const int32 A = Data.RenderToParticle[Center], B = Data.RenderToParticle[Center + Width];
	bool bFoundHinge = false;
	for (const auto& Hinge : Data.Bends)
		bFoundHinge |= (Hinge.A == A && Hinge.B == B) || (Hinge.A == B && Hinge.B == A);
	TestTrue(TEXT("Interior fade edge retains its bend constraint"), bFoundHinge);

	// Remesh can collapse the ramp. A pin can contribute zero displacement on either
	// side of the fold, but a moving source must stay on its own side.
	Setting->ReductionMethod = EChiffonReductionMethod::Remesh;
	Setting->SimulationReductionPercent = 95.f;
	if (!TestTrue(TEXT("Folded remesh proxy builds"), BuildChiffonProxy(Remesh, {Setting}, Error))) return false;
	if (!TestEqual(TEXT("Every folded vertex has weights"), Remesh.RenderBindingWeights.Num(), Original.Num())) return false;
	int32 Blended = 0;
	for (int32 V = 0; V < Original.Num(); ++V)
	{
		const FVector4f W = Remesh.RenderBindingWeights[V];
		const bool bRetained = Remesh.Particles[Remesh.RenderToParticle[V]].RenderVertex == V;
		TestEqual(TEXT("Render mask is unchanged"), W.W, Original[V].Mask);
		TestEqual(TEXT("Pin blend is normalized"), W.X + W.Y + W.Z, 1.f, 1.e-5f);
		float Mask = 0.f;
		bool bHasPin = false;
		for (int32 K = 0; K < 3; ++K)
		{
			TestTrue(TEXT("Nonnegative weight"), W[K] >= 0.f);
			if (W[K] <= 0.f) continue;
			const auto& Source = Remesh.Particles[Remesh.RenderBindingParticles[V][K]];
			if (bRetained) TestEqual(TEXT("Survivors still follow themselves"), Source.RenderVertex, V);
			if (Source.Mask == 0.f) bHasPin = true;
			else TestTrue(TEXT("No moving source across fold"), (Source.RenderVertex / Width - Fold) * (V / Width - Fold) > 0);
			Mask += W[K] * Source.Mask;
		}
		if (W.W <= 0.f) continue;
		if (bHasPin)
		{
			++Blended;
			TestTrue(TEXT("Only collapsed fade vertices use a pin"), !bRetained && W.W < 1.f);
			TestEqual(TEXT("Pin restores original mobility"), Mask, W.W, 1.e-5f);
		}
		if (W.W < 1.f) TestTrue(TEXT("Fade is not driven above its mask"), Mask <= W.W + 1.e-5f);
	}
	TestTrue(TEXT("Collapsed ramp actually interpolates a pin"), Blended > 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonPreparedPreviewTest, "Chiffon.Cook.PreparedPreview",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonPreparedPreviewTest::RunTest(const FString& Parameters)
{
	// A split UV seam down the middle. Only the first rows belong to this card.
	FChiffonCookMesh Mesh;
	constexpr int32 Side = 128;
	auto* Card = NewObject<UChiffonSetting>();
	Card->Selection = EChiffonSelection::ManualVertices;
	Card->MaskLayers.Reset();
	Card->MaskLayers.AddDefaulted_GetRef().Source = EChiffonMaskSource::Height;
	for (int32 Half = 0; Half < 2; ++Half)
	{
		for (int32 Y = 0; Y < Side; ++Y)
		{
			for (int32 X = 0; X < Side; ++X)
			{
				const int32 I = Mesh.Vertices.Num();
				Mesh.Vertices.AddDefaulted_GetRef().Position = FVector3f(X + Half * (Side - 1), 0, Y);
				if (Y < 8) Card->SelectedVertices.Add(I);
				if (X == 0 || Y == 0) continue;
				Mesh.Triangles.Emplace(I - Side - 1, I - Side, I - 1);
				Mesh.Triangles.Emplace(I - Side, I, I - 1);
			}
		}
	}
	FString Error;
	TArray<int32> Roots;
	if (!TestTrue(TEXT("Prepare mesh"), FChiffonCooker::BuildWeldMap(Mesh, 0, Roots, Error))) return false;
	TestEqual(TEXT("Two sides of seam share a root"), Roots[Side - 1], Roots[Side * Side]);
	FChiffonMaskPreview Fresh, Reused;
	double FreshTime = 0, ReusedTime = 0;
	for (int32 Iteration = 0; Iteration < 4; ++Iteration)
	{
		Card->InitialMask = 0.25f * (Iteration + 1);
		const int32 Solo = Iteration % 2 ? 0 : INDEX_NONE;
		const double Start = FPlatformTime::Seconds();
		if (!FChiffonCooker::ComputePreview(Mesh, nullptr, Card, 0.f, Fresh, Error, Solo)) { AddError(Error); return false; }
		const double Middle = FPlatformTime::Seconds();
		if (!FChiffonCooker::ComputePreviewWithRoots(Mesh, nullptr, Card, Roots, Reused, Error, Solo, {})) { AddError(Error); return false; }
		const double End = FPlatformTime::Seconds();
		FreshTime += Middle - Start;
		ReusedTime += End - Middle;
		TestTrue(TEXT("Prepared preview matches fresh selection, mask, warnings and solo layer"),
			Fresh.Selected == Reused.Selected && Fresh.Final == Reused.Final && Fresh.Preset == Reused.Preset &&
			Fresh.Unpinned == Reused.Unpinned && Fresh.Pieces == Reused.Pieces && Fresh.Solo == Reused.Solo &&
			Fresh.SkinWeight == Reused.SkinWeight && Fresh.UnpinnedPieces == Reused.UnpinnedPieces);
	}
	AddInfo(FString::Printf(TEXT("Preview vertices=%d mean fresh=%.3f ms reused=%.3f ms"), Mesh.Vertices.Num(), FreshTime * 250., ReusedTime * 250.));
	return !HasAnyErrors();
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
		TestTrue(TEXT("Full cook retains render data"), Cooked.RenderTriangles == Mesh.Triangles &&
			Cooked.RenderNormalSigns.Num() == Mesh.Vertices.Num() && Cooked.RenderUV.Num() == Mesh.Vertices.Num());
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
