#pragma once

#include "ChiffonDeformerInstance.h"

/** Tracks consecutive fresh GPU timing windows, independent of the performance graph. */
struct FChiffonPreviewGuard
{
	static constexpr double LimitMs = 1000.0;
	static constexpr double DurationSeconds = 5.0;
	double LastSampleTime = -1.0;
	double OverloadStartTime = -1.0;

	void Reset()
	{
		LastSampleTime = -1.0;
		OverloadStartTime = -1.0;
	}

	bool Observe(const FChiffonPreviewPerformance& Sample, double Now)
	{
		if (!Sample.bSupported || Sample.Samples == 0 || !FMath::IsFinite(Sample.UpdatedAt)
			|| Sample.UpdatedAt > Now || Now - Sample.UpdatedAt > 2.0
			|| !FMath::IsFinite(Sample.AverageMs) || Sample.AverageMs < 0.0)
		{
			Reset();
			return false;
		}
		// Polling the same window must never advance the overload duration.
		if (Sample.UpdatedAt <= LastSampleTime) return false;
		LastSampleTime = Sample.UpdatedAt;
		if (Sample.AverageMs < LimitMs)
		{
			OverloadStartTime = -1.0;
			return false;
		}
		if (OverloadStartTime < 0.0) OverloadStartTime = Sample.UpdatedAt;
		return Sample.UpdatedAt - OverloadStartTime >= DurationSeconds;
	}
};
