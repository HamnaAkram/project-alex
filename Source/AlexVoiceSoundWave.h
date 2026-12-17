// Project Alex - engine-native playback of the drip-fed voice (no third-party audio plugin).

#pragma once

#include "CoreMinimal.h"
#include "Sound/SoundWaveProcedural.h"
#include "HAL/CriticalSection.h"
#include <atomic>
#include "AlexVoiceSoundWave.generated.h"

/**
 * 16 kHz mono procedural sound wave fed by the drip-feed.
 *
 * The stock USoundWaveProcedural hands the mixer whatever happens to be queued, so a queue that is
 * topped up a few milliseconds at a time gives the mixer fragments, and an empty queue makes it
 * insert 512 samples (32 ms) of silence. Speech then comes out choppy. This wave behaves like
 * a sound card instead: while speech is queued, every mixer pull gets exactly the number of samples
 * it asked for, speech first and silence only for what is really missing. When nothing is queued it
 * returns a short 10 ms block of silence, so that little silence is ever queued ahead of the next
 * reply (which would delay it).
 *
 * It also counts real playback gaps: a pull that ran out of speech, followed by speech again
 * within MaxGapSeconds. A gap's length is the silence played before speech resumed. Longer
 * silences are the pauses between replies and are not counted.
 */
UCLASS()
class PROJECTALEX_V4_API UAlexVoiceSoundWave : public USoundWaveProcedural
{
	GENERATED_BODY()

public:
	UAlexVoiceSoundWave(const FObjectInitializer& ObjectInitializer);

	/** Game thread. Appends samples for playback. */
	void PushSamples(const int16* Samples, int32 Num);

	/** Game thread. Returns the gaps counted since the last call and resets the counters. */
	int32 ConsumeGaps(int64& OutGapSamples);

	// USoundWaveProcedural (audio render thread)
	virtual int32 OnGeneratePCMAudio(TArray<uint8>& OutAudio, int32 NumSamples) override;
	virtual Audio::EAudioMixerStreamDataFormat::Type GetGeneratedPCMDataFormat() const override
	{
		return Audio::EAudioMixerStreamDataFormat::Int16;
	}

	static constexpr int32 SampleRateHz = 16000;
	static constexpr double MaxGapSeconds = 0.5;
	static constexpr int32 IdleBlockSamples = SampleRateHz / 100;   // 10 ms of silence when idle

private:
	FCriticalSection FifoLock;
	TArray<int16> Fifo;
	int32 ReadPos = 0;

	// Render thread only.
	int64 PendingSilence = 0;   // silence played since speech ran out
	bool bHadSpeech = false;

	std::atomic<int32> GapCount{0};
	std::atomic<int64> GapSamples{0};
};
