#include "ChiffonFrameProbe.h"

#if WITH_EDITOR
#include "Animation/AnimSequence.h"
#include "Animation/MorphTarget.h"
#include "ChiffonSetting.h"
#include "ChiffonCookCache.h"
#include "ChiffonDeformerInstance.h"
#include "Animation/SkeletalMeshActor.h"
#include "Camera/CameraActor.h"
#include "ChiffonDeformer.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/DirectionalLight.h"
#include "Engine/SceneCapture2D.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/KismetRenderingLibrary.h"
#include "Materials/MaterialInterface.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Rendering/SkeletalMeshRenderData.h"

namespace
{
constexpr int32 Width = 96;
constexpr int32 Height = 64;

struct FFrameOrderFixture
{
	TWeakObjectPtr<UWorld> World;
	TWeakObjectPtr<USkeletalMeshComponent> Cloth;
	TArray<TWeakObjectPtr<USceneCaptureComponent2D>> Cameras;
	FDelegateHandle TickHandle;
	int32 Step = 0;
	bool bSkinProbe = false;
	TWeakObjectPtr<UChiffonDeformer> EarlyFixture;
	FName MorphName;
	bool bExecutionTest = false, bTimingTest = false;
	int32 Failed = 0, Checked = 0;

	void AddCamera(ESceneCaptureSource Source, bool bTopDown, AActor* Floor)
	{
		UWorld* W = World.Get();
		const FVector Location = bTopDown ? FVector(0,-75,240) : FVector(0,300,70);
		auto* Camera = W->SpawnActor<ASceneCapture2D>(Location, FRotator(bTopDown ? -90 : 0,-90,0))->GetCaptureComponent2D();
		Camera->bCaptureEveryFrame = false;
		Camera->bCaptureOnMovement = false;
		Camera->bAlwaysPersistRenderingState = true;
		Camera->ProjectionType = ECameraProjectionMode::Orthographic;
		Camera->OrthoWidth = 270.f;
		Camera->CaptureSource = Source;
		Camera->PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList;
		Camera->ShowOnlyActorComponents(Cloth->GetOwner());
		if (bTopDown) Camera->ShowOnlyActorComponents(Floor);
		Camera->TextureTarget = UKismetRenderingLibrary::CreateRenderTarget2D(W, Width, Height, RTF_RGBA32f);
		if (Source == SCS_FinalColorHDR)
		{
			Camera->AddOrUpdateBlendable(LoadObject<UMaterialInterface>(nullptr,TEXT("/Engine/BufferVisualization/Velocity.Velocity")),1.f);
		}
		Cameras.Add(Camera);
	}

	bool Start(UWorld* W)
	{
		World = W;
		bSkinProbe = FParse::Param(FCommandLine::Get(),TEXT("ChiffonParticleSkinProbe"));
		auto* Mesh = LoadObject<USkeletalMesh>(nullptr,TEXT("/Game/NewFolder/NewFolder/SK_Sienna_vrm.SK_Sienna_vrm"));
		auto* Deformer = LoadObject<UChiffonDeformer>(nullptr,TEXT("/Game/NewFolder/NewFolder/CH_SK_Sienna_vrm1.CH_SK_Sienna_vrm1"));
		auto* Walk = LoadObject<UAnimSequence>(nullptr,TEXT("/Chiffon/Validation/Sienna_MF_Unarmed_Walk_Fwd.Sienna_MF_Unarmed_Walk_Fwd"));
		auto* Neutral = LoadObject<UMaterialInterface>(nullptr,TEXT("/Engine/EngineMaterials/DefaultMaterial.DefaultMaterial"));
		if (!Mesh || !Deformer || !Walk || !Neutral) return false;

		auto* A = W->SpawnActor<ASkeletalMeshActor>();
		auto* C = A->GetSkeletalMeshComponent();
		Cloth = C;
		bExecutionTest = FParse::Param(FCommandLine::Get(), TEXT("ChiffonExecutionValidation"));
		bTimingTest = FParse::Param(FCommandLine::Get(), TEXT("ChiffonCostValidation"));
		if (bTimingTest)
		{
			EarlyFixture = Deformer;
			Deformer->bAllowUnsimulatedMeshCollision = false;
			Deformer->bUseMorphTargetsForSimulation = false;
			for (auto& Setting : Deformer->Settings)
			{
				Setting->bEdgeCollision = false;
				Setting->bContinuousCollisionDetection = false;
			}
		}
		else if (bExecutionTest)
		{
			Deformer = DuplicateObject<UChiffonDeformer>(Deformer, GetTransientPackage());
			TSet<int32> Representatives;
			int32 MorphVertex = INDEX_NONE;
			for (const auto& Cache : Deformer->CookCaches)
				if (Cache && Cache->LOD == 0)
					for (const auto& Particle : Cache->Data.Particles) Representatives.Add(Particle.RenderVertex);
			float Best = 0;
			for (const auto& Target : Mesh->GetMorphTargets())
				for (const auto& D : Target->GetMorphTargetDeltas(0))
				{
					const float Score = D.PositionDelta.SizeSquared() * (Representatives.Contains(D.SourceIdx) ? 100000.f : 1.f);
					if (Score > Best) { Best = Score; MorphName = Target->GetFName(); MorphVertex = D.SourceIdx; }
				}
			// Sienna's facial morphs do not reach its skirt. Add one driven particle on the transient fixture only.
			for (const auto& Cache : Deformer->CookCaches)
			{
				if (!Cache || Cache->LOD != 0) continue;
				auto& Cook = Cache->Data;
				if (!Cook.RenderToParticle.IsValidIndex(MorphVertex) || Cook.RenderToParticle[MorphVertex] != INDEX_NONE) continue;
				FChiffonParticle Particle;
				Particle.RenderVertex = MorphVertex;
				Particle.Position = Mesh->GetResourceForRendering()->LODRenderData[0].StaticVertexBuffers.PositionVertexBuffer.VertexPosition(MorphVertex);
				Particle.Group = 0;
				const int32 P = Cook.Particles.Add(Particle);
				Cook.RenderToParticle[MorphVertex] = P;
				if (!Cook.RenderBindingParticles.IsEmpty())
				{
					Cook.RenderNormalGroups[MorphVertex] = Cook.OriginalParticleCount++;
					Cook.RenderBindingParticles[MorphVertex] = FIntVector(P);
					Cook.RenderBindingWeights[MorphVertex] = FVector4f(1,0,0,1);
				}
			}
			UE_LOG(LogTemp, Display, TEXT("EXECUTION_MORPH name=%s vertex=%d"), *MorphName.ToString(), MorphVertex);
			C->ComponentTags.Add(TEXT("ChiffonValidateExecution"));
			EarlyFixture = Deformer;
			Deformer->bAllowUnsimulatedMeshCollision = false;
			for (auto& Setting : Deformer->Settings)
			{
				Setting->bEdgeCollision = false;
				Setting->bContinuousCollisionDetection = false;
			}
		}
		else if (FParse::Param(FCommandLine::Get(), TEXT("ChiffonEarlyValidation")))
		{
			C->ComponentTags.Add(TEXT("ChiffonValidateEarly"));
			EarlyFixture = Deformer;
			Deformer->bUseMorphTargetsForSimulation = false;
			Deformer->bAllowUnsimulatedMeshCollision = false;
			for (auto& Setting : Deformer->Settings) Setting->bCollideWithBodySections = true;
			float Best = 0;
			for (const auto& Target : Mesh->GetMorphTargets())
			{
				for (const auto& D : Target->GetMorphTargetDeltas(0))
					if (D.PositionDelta.SizeSquared() > Best) { Best = D.PositionDelta.SizeSquared(); MorphName = Target->GetFName(); }
			}
			UE_LOG(LogTemp,Display,TEXT("EARLY_FIXTURE morph=%s maxRefDeltaCm=%.3f"), *MorphName.ToString(), FMath::Sqrt(Best));
		}
		else C->ComponentTags.Add(TEXT("ChiffonFrameProbe"));
		C->SetSkeletalMeshAsset(Mesh);
		C->SetMeshDeformer(Deformer);
		C->SetForcedLOD(1);
		C->SetBoundsScale(5);
		C->SetDisablePostProcessBlueprint(true);
		C->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
		C->PlayAnimation(Walk,true);
		for (int32 I = 0; I < C->GetNumMaterials(); ++I) C->SetMaterial(I,Neutral);
		UE_LOG(LogTemp,Display,TEXT("E1_FIXTURE lodCount=%d"),Mesh->GetResourceForRendering()->LODRenderData.Num());

		auto* Floor = W->SpawnActor<AStaticMeshActor>(FVector(0,0,-10),FRotator::ZeroRotator);
		auto* Receiver = Floor->GetStaticMeshComponent();
		Receiver->SetMobility(EComponentMobility::Movable);
		Receiver->SetStaticMesh(LoadObject<UStaticMesh>(nullptr,TEXT("/Engine/BasicShapes/Cube.Cube")));
		Floor->SetActorScale3D(FVector(8,8,0.1));
		auto* Sun = W->SpawnActor<ADirectionalLight>(FVector(0,0,250),FRotator(-45,-90,0));
		Sun->GetLightComponent()->SetMobility(EComponentMobility::Movable);
		Sun->SetActorRotation(FRotator(-45,-90,0));
		Sun->GetLightComponent()->SetIntensity(10);
		C->SetCastShadow(true);
		UE_LOG(LogTemp, Display, TEXT("E2_RIG sun=%s floor=%s actor=%s"),*Sun->GetActorForwardVector().ToString(),
			*Floor->GetActorLocation().ToString(),*A->GetActorLocation().ToString());
		auto* MainCamera = W->SpawnActor<ACameraActor>(FVector(0,300,70),FRotator(0,-90,0));
		if (auto* PC = W->GetFirstPlayerController()) PC->SetViewTarget(MainCamera);
		AddCamera(SCS_SceneDepth,false,Floor);
		AddCamera(SCS_BaseColor,false,Floor);
		AddCamera(SCS_FinalColorHDR,false,Floor);
		AddCamera(SCS_SceneColorHDR,true,Floor);
		TickHandle = FWorldDelegates::OnWorldPostActorTick.AddRaw(this,&FFrameOrderFixture::Tick);
		return true;
	}

	void ReadImages()
	{
		TArray<FLinearColor> Z, Base, Velocity, Shadow;
		TArray<FLinearColor>* Images[] = { &Z, &Base, &Velocity, &Shadow };
		for (int32 I = 0; I < Cameras.Num(); ++I)
		{
			auto* C = Cameras[I].Get();
			C->CaptureScene();
			if (!UKismetRenderingLibrary::ReadRenderTargetRaw(World.Get(), C->TextureTarget, *Images[I], false)
				|| Images[I]->Num() != Width * Height) { ++Failed; return; }
		}
		if (Step == 102 || Step == 103 || Step == 122 || Step == 123)
		{
			TArray<float> Values;
			for (const FLinearColor& Pixel : Shadow) Values.Add(Pixel.R);
			auto Bytes = TArrayView<const uint8>(reinterpret_cast<const uint8*>(Values.GetData()),Values.Num()*sizeof(float));
			FFileHelper::SaveArrayToFile(Bytes,*(FPaths::ProjectPluginsDir() / FString::Printf(TEXT("Chiffon/Saved/ProbeShadow%d.f32"),Step)));
		}
		int32 DepthN=0, BaseN=0;
		float DepthX=0, BaseX=0, Left=0, Right=0;
		TArray<float> Velocities;
		for (int32 I=0; I < Z.Num(); ++I)
		{
			const int32 X = I % Width, Y = I / Width;
			if (Z[I].R > 10 && Z[I].R < 1000 && FMath::Abs(X-47.5f) > 8)
			{
				DepthX += X; ++DepthN;
				if (FMath::Abs(X-47.5f) > 17) Velocities.Add(Velocity[I].R);
			}
			if (FMath::Max3(Base[I].R,Base[I].G,Base[I].B) > .015f) { BaseX += X; ++BaseN; }
			if (Y>=18 && Y<46 && X>=9 && X<39) Left += Shadow[I].R;
			if (Y>=18 && Y<46 && X>=57 && X<87) Right += Shadow[I].R;
		}
		DepthX /= FMath::Max(1,DepthN); BaseX /= FMath::Max(1,BaseN);
		Left /= 840; Right /= 840;
		Velocities.Sort();
		const float V = Velocities.IsEmpty() ? -1 : Velocities[Velocities.Num()/2];
		const bool bHold = Step >= 107 && Step < 115;
		const bool bNoShadow = !bSkinProbe && Step >= 118;
		const float Sign = (bHold || (GFrameCounter & 1)) ? 1.f : -1.f;
		const bool bGeometry = DepthN>20 && BaseN>20 && Sign*(DepthX-47.5f)>12 && Sign*(BaseX-47.5f)>12;
		const bool bVelocity = (bHold || Step == 128) ? FMath::Abs(V-.5f)<.035f : Sign*(V-.5f)>.15f;
		const bool bShadow = bNoShadow ? FMath::Abs(Left-Right)<.025f : Sign*(Left-Right)>.03f;
		const bool bCheck = bSkinProbe ? (Step >= 370 && Step <= 381) : (Step>=54 && Step<=66) || (Step>=72 && Step<=80) || (Step>=85 && Step<=93)
			|| (Step>=98 && Step<=104) || (Step>=109 && Step<=113) || (Step>=120 && Step<=124) || (Step>=128 && Step<=130);
		if (bCheck) { ++Checked; if (!(bGeometry && bVelocity && bShadow)) ++Failed; }
		UE_LOG(LogTemp,Display,TEXT("E2_GAME step=%d gt=%llu n=%d depthX=%.3f baseX=%.3f velocityR=%.5f left=%.5f right=%.5f check=%d geometry=%d velocity=%d shadow=%d"),
			Step,GFrameCounter,DepthN,DepthX,BaseX,V,Left,Right,bCheck,bGeometry,bVelocity,bShadow);
	}

	void Tick(UWorld* W, ELevelTick, float)
	{
		if (W != World.Get()) return;
		++Step;
		if (bTimingTest)
		{
			constexpr int32 Length = 120;
			const int32 Case = (Step-1) / Length;
			if (Case >= 5)
			{
				FWorldDelegates::OnWorldPostActorTick.Remove(TickHandle);
				FPlatformMisc::RequestExitWithStatus(false, 0, TEXT("ChiffonCostValidation"));
				return;
			}
			if ((Step-1) % Length == 0)
			{
				EarlyFixture->SolverMode = Case < 2 ? EChiffonSolverMode::GPUNormal :
					Case < 4 ? EChiffonSolverMode::GPUEarly : EChiffonSolverMode::CPUAsync;
				EarlyFixture->AsyncCompute = Case % 2 ? EChiffonAsyncCompute::On : EChiffonAsyncCompute::Off;
				Cloth->SetPosition(0, false);
				UE_LOG(LogTemp, Display, TEXT("CHIFFON_COST_CASE case=%d frame=%llu"), Case, GFrameCounter);
			}
			if (auto* Instance = Cast<UChiffonDeformerInstance>(Cloth->GetMeshDeformerInstance()))
			{
				Instance->SetCollectPreviewPerformance(true);
				if (Step % Length == 0)
				{
					const auto Sample = Instance->GetPreviewPerformance();
					UE_LOG(LogTemp, Display, TEXT("CHIFFON_COST_UI samples=%u solver=%s async=%d gpuMs=%.4f"), Sample.Samples, *Sample.Solver.ToString(), Sample.bAsync, Sample.AverageMs);
				}
			}
			return;
		}
		if (bExecutionTest)
		{
			constexpr int32 FramesPerCase = 12;
			const int32 Case = (Step-1)/FramesPerCase;
			if (Case >= 25)
			{
				FWorldDelegates::OnWorldPostActorTick.Remove(TickHandle);
				FPlatformMisc::RequestExitWithStatus(false, 0, TEXT("ChiffonExecutionValidation"));
				return;
			}
			if ((Step-1)%FramesPerCase == 0)
			{
				EarlyFixture->SolverMode = Case == 24 ? EChiffonSolverMode::GPUAuto : EChiffonSolverMode(Case/6);
				Cloth->SetMorphTarget(MorphName, Case == 21 ? .5f : 1.f);
				EarlyFixture->bAllowUnsimulatedMeshCollision = Case == 19;
				if (Case == 24) SetInt(TEXT("chiffon.LogTiming"), 2);
				for (auto& Setting : EarlyFixture->Settings)
				{
					Setting->bCollideWithBodySections = Case == 19;
					Setting->bContinuousCollisionDetection = Case == 20 || Case == 22;
					Setting->bEdgeCollision = Case == 22;
					Setting->bEdgeContactsBordersOnly = Case == 22;
				}
				EarlyFixture->AsyncCompute = EChiffonAsyncCompute((Case/2)%3);
				EarlyFixture->bUseMorphTargetsForSimulation = Case%2 != 0;
			}
			if (Step%FramesPerCase == 0)
			{
				const auto* Instance = Cast<UChiffonDeformerInstance>(Cloth->GetMeshDeformerInstance());
				const FString Status = Instance ? Instance->GetExecutionStatus().Replace(TEXT("\n"),TEXT(" | ")) : TEXT("Missing");
				UE_LOG(LogTemp, Display, TEXT("EXECUTION_CASE case=%d status=%s"), Case, *Status);
			}
			return;
		}
		if (EarlyFixture.IsValid())
		{
			if (Step == 20) Cloth->SetMorphTarget(MorphName, 1.f);
			if (Step == 55 || Step == 155)
				EarlyFixture->bAllowUnsimulatedMeshCollision = Step == 55;
			if (Step == 105 || Step == 205) EarlyFixture->bUseMorphTargetsForSimulation = Step == 105;
			if (Step == 230)
			{
				FWorldDelegates::OnWorldPostActorTick.Remove(TickHandle);
				FPlatformMisc::RequestExitWithStatus(false, 0, TEXT("ChiffonEarlyValidation"));
			}
			return;
		}
		if (bSkinProbe)
		{
			const bool bReverse = FParse::Param(FCommandLine::Get(),TEXT("ChiffonReverseProbe"));
			if (Step == 32 || Step == 112 || Step == 192 || Step == 272)
			{
				const bool bMiddle = Step == 112 || Step == 192;
				SetInt(TEXT("chiffon.FrameProbeMode"), (bMiddle != bReverse) ? 4 : 0);
			}
			if (Step == 352)
			{
				SetInt(TEXT("chiffon.FrameProbeMode"),4);
				SetInt(TEXT("chiffon.ProbeValidateSkin"),1);
			}
			if (Step == 365)
			{
				SetInt(TEXT("chiffon.ProbeValidateSkin"),0);
				SetInt(TEXT("chiffon.FrameProbeMark"),1);
			}
			if (Step >= 366 && Step <= 381) ReadImages();
			if (Step == 390)
			{
				FWorldDelegates::OnWorldPostActorTick.Remove(TickHandle);
				UE_LOG(LogTemp,Display,TEXT("SKIN_FIXTURE_COMPLETE checked=%d failed=%d"),Checked,Failed);
				FPlatformMisc::RequestExitWithStatus(false, Failed ? 1 : 0,TEXT("ChiffonParticleSkinProbe"));
			}
			return;
		}
		// Changes below become solver inputs at the next ordinary animation tick.
		if (Step==24) SetInt(TEXT("chiffon.FrameProbeMode"),3);
		if (Step==50) SetInt(TEXT("chiffon.FrameProbeMark"),1);
		if (Step==68) SetInt(TEXT("chiffon.FrameProbeMode"),1);
		if (Step==42 || Step==94) SetInt(TEXT("chiffon.FrameProbeMode"),0);
		if (Step==81) SetInt(TEXT("chiffon.FrameProbeMode"),2);
		if (Step==94) Cloth->SetPlayRate(0);
		if (Step==106 || Step==114) SetInt(TEXT("chiffon.FrameProbeHold"),Step==106);
		if (Step==117) Cloth->SetCastShadow(false);
		if (Step==127) Cloth->GetOwner()->AddActorWorldOffset(FVector(0,6,0),false,nullptr,ETeleportType::TeleportPhysics);
		if (Step>=51 && Step<=130) ReadImages();
		if (Step==135)
		{
			FWorldDelegates::OnWorldPostActorTick.Remove(TickHandle);
			UE_LOG(LogTemp,Display,TEXT("E2_GAME_COMPLETE checked=%d failed=%d"),Checked,Failed);
			FPlatformMisc::RequestExitWithStatus(false, Failed ? 1 : 0, TEXT("ChiffonFrameProbe"));
		}
	}

	static void SetInt(const TCHAR* Name,int32 Value)
	{
		IConsoleManager::Get().FindConsoleVariable(Name)->Set(Value, ECVF_SetByConsole);
	}
};
static TUniquePtr<FFrameOrderFixture> Fixture;
FAutoConsoleCommandWithWorld RunFrameOrder(TEXT("chiffon.RunFrameOrder"),TEXT("Run the isolated E1/E2 game fixture."),
	FConsoleCommandWithWorldDelegate::CreateLambda([](UWorld* World)
	{
		if (!World || !World->IsGameWorld() || Fixture || !FParse::Param(FCommandLine::Get(),TEXT("ChiffonFrameProbe"))) return;
		Fixture = MakeUnique<FFrameOrderFixture>();
		if (!Fixture->Start(World)) FPlatformMisc::RequestExitWithStatus(false,2,TEXT("ChiffonFixtureSetup"));
	}));
}
#endif
