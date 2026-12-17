// Project Alex - deterministic drip-feed ring buffer (paper Section III-B).

#include "AudioRingBuffer.h"
#include "Misc/ScopeLock.h"

FAudioRingBuffer::FAudioRingBuffer(int32 InSampleRate, int32 InCapacitySamples)
	: Capacity(FMath::Max(1, InCapacitySamples))
	, SampleRate(FMath::Max(1, InSampleRate))
{
	Storage.SetNumZeroed(Capacity);
}

int32 FAudioRingBuffer::Write(const int16* Samples, int32 NumSamples)
{
	if (!Samples || NumSamples <= 0)
	{
		return 0;
	}
	FScopeLock ScopeLock(&Lock);
	return WriteLocked(Samples, NumSamples);
}

int32 FAudioRingBuffer::WriteBytes(const uint8* Bytes, int32 NumBytes)
{
	if (!Bytes || NumBytes <= 0)
	{
		return 0;
	}

	FScopeLock ScopeLock(&Lock);

	// Decode little-endian int16 explicitly so this is correct on any host byte order.
	const int32 TotalBytes = NumBytes + (bHasPendingByte ? 1 : 0);
	const int32 NumSamples = TotalBytes / 2;

	TArray<int16, TInlineAllocator<2048>> Decoded;
	Decoded.SetNumUninitialized(NumSamples);

	int32 Src = 0;
	for (int32 i = 0; i < NumSamples; ++i)
	{
		uint8 Lo;
		if (i == 0 && bHasPendingByte)
		{
			Lo = PendingByte;
			bHasPendingByte = false;
		}
		else
		{
			Lo = Bytes[Src++];
		}
		const uint8 Hi = Bytes[Src++];
		Decoded[i] = static_cast<int16>(static_cast<uint16>(Lo) | (static_cast<uint16>(Hi) << 8));
	}

	if (Src < NumBytes)
	{
		PendingByte = Bytes[Src];
		bHasPendingByte = true;
	}

	return WriteLocked(Decoded.GetData(), NumSamples);
}

int32 FAudioRingBuffer::WriteLocked(const int16* Samples, int32 NumSamples)
{
	if (NumSamples <= 0)
	{
		return 0;
	}

	int32 Dropped = 0;

	// A single write larger than the whole buffer: keep only its newest Capacity samples.
	if (NumSamples >= Capacity)
	{
		Dropped = Count + (NumSamples - Capacity);
		FMemory::Memcpy(Storage.GetData(), Samples + (NumSamples - Capacity), Capacity * sizeof(int16));
		Head = 0;
		Count = Capacity;
		TotalDropped += Dropped;
		return Dropped;
	}

	// Overflow policy: discard the oldest samples to admit the new ones.
	const int32 Free = Capacity - Count;
	if (NumSamples > Free)
	{
		Dropped = NumSamples - Free;
		Head = (Head + Dropped) % Capacity;
		Count -= Dropped;
		TotalDropped += Dropped;
	}

	// Copy in at most two contiguous segments.
	const int32 Tail = (Head + Count) % Capacity;
	const int32 FirstPart = FMath::Min(NumSamples, Capacity - Tail);
	FMemory::Memcpy(Storage.GetData() + Tail, Samples, FirstPart * sizeof(int16));
	if (FirstPart < NumSamples)
	{
		FMemory::Memcpy(Storage.GetData(), Samples + FirstPart, (NumSamples - FirstPart) * sizeof(int16));
	}
	Count += NumSamples;

	return Dropped;
}

int32 FAudioRingBuffer::Read(int16* Out, int32 MaxSamples)
{
	if (!Out || MaxSamples <= 0)
	{
		return 0;
	}
	FScopeLock ScopeLock(&Lock);
	return ReadLocked(Out, MaxSamples);
}

int32 FAudioRingBuffer::ReadLocked(int16* Out, int32 MaxSamples)
{
	const int32 ToRead = FMath::Min(MaxSamples, Count);
	if (ToRead <= 0)
	{
		return 0;
	}

	const int32 FirstPart = FMath::Min(ToRead, Capacity - Head);
	FMemory::Memcpy(Out, Storage.GetData() + Head, FirstPart * sizeof(int16));
	if (FirstPart < ToRead)
	{
		FMemory::Memcpy(Out + FirstPart, Storage.GetData(), (ToRead - FirstPart) * sizeof(int16));
	}

	Head = (Head + ToRead) % Capacity;
	Count -= ToRead;
	if (Count == 0)
	{
		Head = 0;
	}
	return ToRead;
}

int32 FAudioRingBuffer::ReleaseForTick(float DeltaSeconds, TArray<int16>& Out)
{
	Out.Reset();
	if (DeltaSeconds <= 0.f)
	{
		return 0;
	}

	FScopeLock ScopeLock(&Lock);

	// N = SampleRate * dt, plus whatever fraction the previous tick could not release.
	const double Budget = ReleaseCarry + static_cast<double>(SampleRate) * static_cast<double>(DeltaSeconds);
	const int32 Wanted = static_cast<int32>(FMath::FloorToDouble(Budget));
	ReleaseCarry = Budget - Wanted;

	const int32 ToRelease = FMath::Min(Wanted, Count);
	if (ToRelease < Wanted)
	{
		// Underflow (normal end of utterance): release what is there and do not bank the
		// shortfall, otherwise the next utterance would start with a burst.
		ReleaseCarry = 0.0;
	}

	if (ToRelease > 0)
	{
		Out.SetNumUninitialized(ToRelease);
		ReadLocked(Out.GetData(), ToRelease);
	}
	return ToRelease;
}

void FAudioRingBuffer::Flush()
{
	FScopeLock ScopeLock(&Lock);
	Head = 0;
	Count = 0;
	ReleaseCarry = 0.0;
	bHasPendingByte = false;
	PendingByte = 0;
}

int32 FAudioRingBuffer::Num() const
{
	FScopeLock ScopeLock(&Lock);
	return Count;
}

float FAudioRingBuffer::GetBufferedSeconds() const
{
	FScopeLock ScopeLock(&Lock);
	return static_cast<float>(Count) / static_cast<float>(SampleRate);
}

int64 FAudioRingBuffer::GetTotalDroppedSamples() const
{
	FScopeLock ScopeLock(&Lock);
	return TotalDropped;
}
