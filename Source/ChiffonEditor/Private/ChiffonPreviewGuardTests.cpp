#include "ChiffonPreviewGuard.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonPreviewGuardTest, "Chiffon.Editor.PreviewGuard", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChiffonPreviewGuardTest::RunTest(const FString& Parameters)
{
	FChiffonPreviewGuard Guard;
	FChiffonPreviewPerformance Sample;
	Sample.Samples = 1;
	Sample.AverageMs = 1000.0;
	Sample.PeakMs = 1000.0;
	auto Observe = [&](double Time, double Ms)
	{
		Sample.UpdatedAt = Time;
		Sample.AverageMs = Ms;
		return Guard.Observe(Sample, Time);
	};
	TestFalse(TEXT("One expensive window cannot trip"), Observe(10.0, 1000.0));
	TestFalse(TEXT("Same window is not counted again"), Guard.Observe(Sample, 11.0));
	for (double Time = 11.0; Time < 15.0; Time += 1.0)
	{
		TestFalse(TEXT("Less than five seconds cannot trip"), Observe(Time, 1000.0));
	}
	TestTrue(TEXT("Exactly 1000 ms for five seconds trips"), Observe(15.0, 1000.0));
	Guard.Reset();
	TestFalse(TEXT("Retry starts a new interval"), Observe(20.0, 1500.0));
	TestFalse(TEXT("Recovery breaks consecutive overload"), Observe(24.0, 999.0));
	TestFalse(TEXT("Old overload duration cannot leak"), Observe(25.0, 1000.0));
	TestFalse(TEXT("New interval still below duration"), Observe(29.0, 1000.0));
	TestTrue(TEXT("New interval reaches five seconds"), Observe(30.0, 1000.0));
	Guard.Reset();
	Observe(40.0, 2000.0);
	TestFalse(TEXT("Stale data cannot trigger a stop"), Guard.Observe(Sample, 46.0));
	TestFalse(TEXT("Fresh sample after stale data restarts"), Observe(47.0, 2000.0));
	Sample.bSupported = false;
	TestFalse(TEXT("Unsupported GPU timing cannot trigger"), Observe(52.0, 2000.0));
	Sample.bSupported = true;
	TestFalse(TEXT("Support recovery restarts"), Observe(53.0, 2000.0));
	Sample.Samples = 0;
	TestFalse(TEXT("Empty window cannot trigger"), Observe(58.0, 2000.0));
	Sample.Samples = 1;
	TestFalse(TEXT("Empty window broke the interval"), Observe(59.0, 2000.0));
	Sample.UpdatedAt = 70.0;
	TestFalse(TEXT("Future timestamps are rejected"), Guard.Observe(Sample, 65.0));
	TestFalse(TEXT("Rejected timestamp broke the interval"), Observe(66.0, 2000.0));
	return true;
}
#endif
