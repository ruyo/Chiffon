#pragma once

#include "ChiffonExecution.h"
#include "Misc/ScopeLock.h"

struct FChiffonStepPlan
{
	static constexpr double NominalStep = 1.0 / 60.0;
	int32 Count = 0;
	float Step = float(NominalStep);
	float FirstVelocityScale = 1;
	double FrameDelta = 0;
	double Remainder = 0;

	float PoseFraction(int32 Completed) const
	{
		if (Completed == 0) return 0;
		return float(FMath::Clamp(1.0 - (Remainder + (Count - Completed) * double(Step)) / FrameDelta, 0.0, 1.0));
	}

	float InterpolationAlpha() const
	{
		return float(FMath::Clamp(Remainder / Step, 0.0, 1.0));
	}
};

struct FChiffonStepClock
{
	double Remainder = 0;
	float LastStep = float(FChiffonStepPlan::NominalStep);

	FChiffonStepPlan Advance(float DeltaSeconds, int32 MaxUpdates)
	{
		constexpr double Nominal = FChiffonStepPlan::NominalStep;
		constexpr double Tolerance = 0.0005; // Keep the 60 Hz step through small frame-to-frame jitter.
		constexpr double MaxStep = 0.020;
		const int32 Limit = ClampChiffonMaxUpdatesPerFrame(MaxUpdates);
		FChiffonStepPlan Plan;
		Plan.Step = LastStep;
		Plan.Remainder = Remainder;
		if (!FMath::IsFinite(DeltaSeconds) || DeltaSeconds <= 0) return Plan;

		// Discard time beyond the frame budget here so a hitch cannot build a backlog.
		const double Budget = Limit * MaxStep;
		Plan.FrameDelta = FMath::Min(double(DeltaSeconds), Budget);
		const double Available = DeltaSeconds > Budget ? Budget : Remainder + Plan.FrameDelta;
		double Step = Nominal;
		if (DeltaSeconds < Nominal - Tolerance)
		{
			// At high frame rates, interpolate between nominal ticks instead of solving every draw.
			Plan.Count = FMath::Clamp(FMath::FloorToInt((Available + 1.e-8) / Nominal), 0, Limit);
		}
		else
		{
			// Choose the workload from this frame's duration. A leftover fraction from
			// a fast frame can be absorbed over subsequent ticks without adding a tick.
			Plan.Count = FMath::Clamp(FMath::CeilToInt((Plan.FrameDelta - 1.e-8) / MaxStep), 1, Limit);
			if (FMath::Abs(Available - Plan.Count * Nominal) > Tolerance)
			{
				Step = FMath::Min(MaxStep, Available / Plan.Count);
			}
		}
		Remainder = Available - Plan.Count * Step;
		Plan.Remainder = Remainder;
		if (Plan.Count > 0)
		{
			Plan.Step = float(Step);
			Plan.FirstVelocityScale = Plan.Step / LastStep;
			LastStep = Plan.Step;
		}
		return Plan;
	}
};

// A finalized pose can be superseded after its early job has started. CPU and
// render-thread attempts for that same instance and frame share one tick budget.
struct FChiffonFrameUpdateBudget
{
	FChiffonStepPlan Advance(FChiffonStepClock& Clock, float Delta, int32 Limit)
	{
		FScopeLock Lock(&Mutex);
		const int32 Remaining = ClampChiffonMaxUpdatesPerFrame(Limit) - Used;
		const auto Plan = Clock.Advance(Remaining > 0 ? Delta : 0.f, Remaining);
		Used += Plan.Count;
		return Plan;
	}
private:
	FCriticalSection Mutex;
	int32 Used = 0;
};
