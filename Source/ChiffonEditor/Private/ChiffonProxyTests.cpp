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
	if (!TestTrue(TEXT("Original cooks"),FChiffonCooker::Cook(Mesh,nullptr,{Setting},0,Full,Error))) { AddError(Error); return false; }
	TestTrue(TEXT("Spacing zero has no binding overhead"),Full.RenderBindingParticles.IsEmpty());
	Setting->SimulationVertexSpacing=1.5f;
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
	return true;
}
#endif
