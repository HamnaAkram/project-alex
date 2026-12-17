// Automation tests for FAudioRingBuffer. Run in the editor: Tools > Session Frontend > Automation,
// filter "ProjectAlex.AudioRingBuffer".

#include "AudioRingBuffer.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioRingBufferWrapTest, "ProjectAlex.AudioRingBuffer.WriteReadWrap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FAudioRingBufferWrapTest::RunTest(const FString& Parameters)
{
	FAudioRingBuffer Buffer(16000, 8);
	const int16 A[] = { 1, 2, 3, 4, 5, 6 };
	Buffer.Write(A, 6);

	int16 Out[8] = {};
	TestEqual(TEXT("read 4"), Buffer.Read(Out, 4), 4);
	TestEqual(TEXT("first sample"), Out[0], (int16)1);

	const int16 B[] = { 7, 8, 9, 10, 11 }; // wraps past the end of storage
	TestEqual(TEXT("no drop"), Buffer.Write(B, 5), 0);
	TestEqual(TEXT("count"), Buffer.Num(), 7);

	TestEqual(TEXT("read all"), Buffer.Read(Out, 8), 7);
	for (int32 i = 0; i < 7; ++i)
	{
		TestEqual(TEXT("order preserved"), Out[i], (int16)(5 + i));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioRingBufferOverflowTest, "ProjectAlex.AudioRingBuffer.OverflowDropsOldest",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FAudioRingBufferOverflowTest::RunTest(const FString& Parameters)
{
	FAudioRingBuffer Buffer(16000, 4);
	const int16 A[] = { 1, 2, 3 };
	const int16 B[] = { 4, 5, 6 };
	Buffer.Write(A, 3);
	TestEqual(TEXT("dropped 2 oldest"), Buffer.Write(B, 3), 2);

	int16 Out[4] = {};
	TestEqual(TEXT("full"), Buffer.Read(Out, 4), 4);
	TestEqual(TEXT("oldest kept is 3"), Out[0], (int16)3);
	TestEqual(TEXT("newest is 6"), Out[3], (int16)6);

	const int16 Big[] = { 10, 11, 12, 13, 14, 15 };
	Buffer.Write(Big, 6);
	Buffer.Read(Out, 4);
	TestEqual(TEXT("oversized write keeps tail"), Out[0], (int16)12);
	TestEqual(TEXT("total dropped"), Buffer.GetTotalDroppedSamples(), (int64)4);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioRingBufferBytesTest, "ProjectAlex.AudioRingBuffer.WriteBytesSplitSample",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FAudioRingBufferBytesTest::RunTest(const FString& Parameters)
{
	FAudioRingBuffer Buffer;
	// Samples 0x0201 and (int16)0xFFFE = -2, delivered with the second sample split across calls.
	const uint8 Part1[] = { 0x01, 0x02, 0xFE };
	const uint8 Part2[] = { 0xFF };
	Buffer.WriteBytes(Part1, 3);
	TestEqual(TEXT("one whole sample so far"), Buffer.Num(), 1);
	Buffer.WriteBytes(Part2, 1);

	int16 Out[2] = {};
	TestEqual(TEXT("two samples"), Buffer.Read(Out, 2), 2);
	TestEqual(TEXT("little-endian"), Out[0], (int16)0x0201);
	TestEqual(TEXT("split sample rejoined"), Out[1], (int16)-2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioRingBufferDripTest, "ProjectAlex.AudioRingBuffer.DripFeedRate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FAudioRingBufferDripTest::RunTest(const FString& Parameters)
{
	FAudioRingBuffer Buffer;
	TArray<int16> Burst;
	Burst.SetNumZeroed(16000 * 5); // 5 s delivered in one burst
	Buffer.Write(Burst.GetData(), Burst.Num());

	TArray<int16> Released;
	int32 Total = 0;
	for (int32 Tick = 0; Tick < 60; ++Tick) // one second at 60 FPS
	{
		const int32 N = Buffer.ReleaseForTick(1.f / 60.f, Released);
		TestTrue(TEXT("266 or 267 per tick"), N == 266 || N == 267);
		Total += N;
	}
	TestTrue(TEXT("one second releases 16000 samples"), FMath::Abs(Total - 16000) <= 1);

	// Underflow: only what's left comes out, and the carry is not banked.
	Buffer.Flush();
	const int16 Few[] = { 1, 2, 3 };
	Buffer.Write(Few, 3);
	TestEqual(TEXT("underflow releases remainder"), Buffer.ReleaseForTick(1.f / 60.f, Released), 3);
	TestEqual(TEXT("empty after"), Buffer.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioRingBufferFlushTest, "ProjectAlex.AudioRingBuffer.FlushOnInterrupt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FAudioRingBufferFlushTest::RunTest(const FString& Parameters)
{
	FAudioRingBuffer Buffer;
	TArray<int16> Data;
	Data.SetNumZeroed(4800);
	Buffer.Write(Data.GetData(), Data.Num());
	Buffer.Flush();

	TArray<int16> Released;
	TestTrue(TEXT("empty after flush"), Buffer.IsEmpty());
	TestEqual(TEXT("nothing released"), Buffer.ReleaseForTick(1.f / 60.f, Released), 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
