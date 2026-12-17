// Project Alex - engine-native playback of the drip-fed voice (no third-party audio plugin).

#include "AlexVoiceSoundWave.h"

UAlexVoiceSoundWave::UAlexVoiceSoundWave(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	SetSampleRate(SampleRateHz);
	NumChannels = 1;
	Duration = INDEFINITELY_LOOPING_DURATION;   // keeps playing (silence) between replies
	SoundGroup = SOUNDGROUP_Voice;
	bLooping = false;
}

void UAlexVoiceSoundWave::PushSamples(const int16* Samples, int32 Num)
{
	if (Num <= 0)
	{
		return;
	}
	FScopeLock Lock(&FifoLock);
	// Compact the consumed prefix once it dominates, so the array does not grow without bound.
	if (ReadPos > 0 && ReadPos >= Fifo.Num() / 2)
	{
		Fifo.RemoveAt(0, ReadPos, EAllowShrinking::No);
		ReadPos = 0;
	}
	Fifo.Append(Samples, Num);
}

int32 UAlexVoiceSoundWave::OnGeneratePCMAudio(TArray<uint8>& OutAudio, int32 NumSamples)
{
	if (NumSamples <= 0)
	{
		return 0;
	}

	int32 Got = 0;
	int16* Out = nullptr;
	{
		FScopeLock Lock(&FifoLock);
		const int32 Available = Fifo.Num() - ReadPos;
		if (Available <= 0)
		{
			// Nothing queued: hand over only a short block of silence. The mixer keeps up to three
			// blocks queued ahead of the device, so full-size (64 ms) silent blocks would put up to
			// ~190 ms of silence in front of the next reply's first sample.
			NumSamples = FMath::Min(NumSamples, IdleBlockSamples);
		}
		OutAudio.SetNumUninitialized(NumSamples * sizeof(int16));
		Out = reinterpret_cast<int16*>(OutAudio.GetData());
		Got = FMath::Min(NumSamples, Available);
		if (Got > 0)
		{
			FMemory::Memcpy(Out, Fifo.GetData() + ReadPos, Got * sizeof(int16));
			ReadPos += Got;
		}
	}
	if (Got < NumSamples)
	{
		FMemory::Memzero(Out + Got, (NumSamples - Got) * sizeof(int16));
	}

	// Gap accounting: speech -> silence -> speech within MaxGapSeconds is one playback gap.
	if (Got > 0)
	{
		if (bHadSpeech && PendingSilence > 0 && PendingSilence <= static_cast<int64>(MaxGapSeconds * SampleRateHz))
		{
			GapCount.fetch_add(1);
			GapSamples.fetch_add(PendingSilence);
		}
		PendingSilence = 0;
		bHadSpeech = true;
	}
	if (Got < NumSamples && bHadSpeech)
	{
		PendingSilence += NumSamples - Got;
	}
	return NumSamples;
}

int32 UAlexVoiceSoundWave::ConsumeGaps(int64& OutGapSamples)
{
	OutGapSamples = GapSamples.exchange(0);
	return GapCount.exchange(0);
}
