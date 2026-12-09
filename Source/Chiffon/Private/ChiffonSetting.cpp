#include "ChiffonSetting.h"
#include "ChiffonMotionPreset.h"
#include "ChiffonDeformer.h"
#include "Serialization/CustomVersion.h"

namespace
{
const FGuid ChiffonSettingVersion(0xDDAE15C3, 0x94F74481, 0xA5840239, 0x0C1A5BE7);
FCustomVersionRegistration RegisterChiffonSettingVersion(ChiffonSettingVersion, 7, TEXT("ChiffonSetting"));
}

void UChiffonSetting::Serialize(FArchive& Ar)
{
	Ar.UsingCustomVersion(ChiffonSettingVersion);
	if (Ar.IsLoading() && Ar.IsPersistent() && !Ar.IsTransacting() && Ar.CustomVer(ChiffonSettingVersion) < 1)
	{
		// Old packages omit properties equal to the old class defaults. Restore
		// those defaults before loading their explicitly saved overrides.
		Stiffness = 0.9f;
		BendStiffness = 0.35f;
		ShapeStiffness = 0.0f;
		Damping = 0.02f;
		Gravity = FVector(0, 0, -980);
	}
	else if (Ar.IsLoading() && Ar.IsPersistent() && !Ar.IsTransacting() && Ar.CustomVer(ChiffonSettingVersion) < 2)
	{
		// Version 1 used 0.05 as its default and may omit that value on disk.
		Damping = 0.05f;
	}
	if (Ar.IsLoading() && Ar.IsPersistent() && !Ar.IsTransacting() && Ar.CustomVer(ChiffonSettingVersion) < 3)
	{
		MaxDistance = 10.0f;
	}
	if (Ar.IsLoading() && Ar.IsPersistent() && !Ar.IsTransacting() && Ar.CustomVer(ChiffonSettingVersion) < 4)
	{
		// Preserve defaults omitted by existing assets; saved overrides load below.
		bSelfCollision = false;
		bContinuousCollisionDetection = true;
	}
	if (Ar.IsLoading() && Ar.IsPersistent() && !Ar.IsTransacting() && Ar.CustomVer(ChiffonSettingVersion) < 7)
	{
		// Rotation Inertia arrived in version 7 with a default of 0.5; older cards turned with the component.
		AngularInertia = 0.f;
	}
	Super::Serialize(Ar);
	if (Ar.IsLoading() && Ar.IsPersistent() && !Ar.IsTransacting() && Ar.CustomVer(ChiffonSettingVersion) < 5)
	{
		// Existing cards used the same value for both springs.
		SkinPositionStiffness = ShapeStiffness;
	}
	if (Ar.IsLoading() && Ar.IsPersistent() && !Ar.IsTransacting() && Ar.CustomVer(ChiffonSettingVersion) < 6 && Substeps == 2)
	{
		// Old cards at the former default can share the new solver default of two.
		Substeps = 0;
	}
}

void UChiffonMotionPreset::Serialize(FArchive& Ar)
{
	Ar.UsingCustomVersion(ChiffonSettingVersion);
	Super::Serialize(Ar);
	if (Ar.IsLoading() && Ar.IsPersistent() && !Ar.IsTransacting() && Ar.CustomVer(ChiffonSettingVersion) < 5)
	{
		Values.SkinPositionStiffness = Values.ShapeStiffness;
	}
}

int32 UChiffonSetting::GetEffectiveSubsteps() const
{
	const UChiffonDeformer* Owner = GetTypedOuter<UChiffonDeformer>();
	return (Owner ? Owner : GetDefault<UChiffonDeformer>())->ResolveSolverCounts(*this).Substeps;
}

void UChiffonSetting::AppendSolverParameters(TArray<FVector4f>& Out) const
{
	AppendSolverParameters(Out, GetEffectiveSubsteps());
}

void UChiffonSetting::AppendSolverParameters(TArray<FVector4f>& Out, int32 EffectiveSubsteps) const
{
	FVector4f Acceleration, Constraints;
	GetSolverParameters(Acceleration, Constraints, EffectiveSubsteps);
	Out.Add(Acceleration);
	Out.Add(Constraints);
}

void UChiffonSetting::GetSolverParameters(FVector4f& Acceleration, FVector4f& Constraints, int32 EffectiveSubsteps) const
{
	Acceleration = FVector4f(FVector3f(Gravity), FMath::Clamp(Damping, 0.f, 1.f));
	Constraints = FVector4f(FMath::Clamp(Stiffness, 0.f, 1.f), FMath::Clamp(BendStiffness, 0.f, 1.f),
		FMath::Max(0.f, MaxDistance), EffectiveSubsteps);
}
