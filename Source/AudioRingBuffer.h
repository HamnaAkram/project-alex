// Project Alex - deterministic drip-feed ring buffer (paper Section III-B).

#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"

/**
 * Fixed-capacity ring buffer of 16-bit mono PCM samples with a drip-feed release.
 *
 *  Accumulation : PCM from 0x01 messages is appended as it arrives (Write / WriteBytes).
 *                 On overflow the OLDEST samples are discarded so the newest audio is kept,
 *                 memory stays bounded and the producer never blocks.
 *  Release      : once per engine tick, ReleaseForTick() hands out N = SampleRate * DeltaTime
 *                 samples (fewer if the buffer runs dry, which is the normal end-of-turn case).
 *  Interruption : Flush() drops every pending sample (0x04 message).
 *
 * Default capacity is 30 s of 16 kHz audio = 480,000 samples (960,000 bytes).
 * All public methods are guarded by a critical section, so the buffer is safe to share
 * between the receiver thread and the Game Thread, although the paper writes to it
 * from the Game Thread after draining the TQueue.
 */
class PROJECTALEX_V4_API FAudioRingBuffer
{
public:
	static constexpr int32 DefaultSampleRate = 16000;
	static constexpr int32 DefaultCapacitySeconds = 30;

	explicit FAudioRingBuffer(
		int32 InSampleRate = DefaultSampleRate,
		int32 InCapacitySamples = DefaultSampleRate * DefaultCapacitySeconds);

	/** Appends samples. Returns how many old samples were discarded to make room (0 normally). */
	int32 Write(const int16* Samples, int32 NumSamples);

	/**
	 * Appends raw little-endian int16 PCM bytes, as received in a 0x01 payload.
	 * An odd trailing byte is held back and joined with the first byte of the next call,
	 * so samples split across TCP messages are not corrupted.
	 * Returns how many old samples were discarded.
	 */
	int32 WriteBytes(const uint8* Bytes, int32 NumBytes);

	/** Removes up to MaxSamples from the front of the buffer into Out. Returns the count read. */
	int32 Read(int16* Out, int32 MaxSamples);

	/**
	 * Drip-feed release for one engine tick: N = SampleRate * DeltaSeconds.
	 * The fractional part of N is carried to the next tick, so at 60 FPS the buffer releases
	 * 267, 267, 266, ... and the long-run rate is exactly SampleRate (no drift).
	 * If fewer than N samples are buffered, only those are released and the carry is cleared.
	 * Out is reset and filled with the released samples. Returns the count released.
	 */
	int32 ReleaseForTick(float DeltaSeconds, TArray<int16>& Out);

	/** Discards all pending audio and the release carry (interruption, 0x04). */
	void Flush();

	int32 Num() const;
	int32 GetCapacity() const { return Capacity; }
	int32 GetSampleRate() const { return SampleRate; }
	bool IsEmpty() const { return Num() == 0; }
	float GetBufferedSeconds() const;

	/** Total samples discarded by the overflow policy since construction. */
	int64 GetTotalDroppedSamples() const;

private:
	int32 WriteLocked(const int16* Samples, int32 NumSamples);
	int32 ReadLocked(int16* Out, int32 MaxSamples);

	TArray<int16> Storage;
	const int32 Capacity;
	const int32 SampleRate;

	int32 Head = 0;   // index of the oldest sample
	int32 Count = 0;  // samples currently buffered

	double ReleaseCarry = 0.0;   // fractional samples owed to the next tick
	int64 TotalDropped = 0;

	bool bHasPendingByte = false;
	uint8 PendingByte = 0;

	mutable FCriticalSection Lock;
};
