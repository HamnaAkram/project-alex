// Project Alex - drip-feed release: excerpt from the bridge actor (ElevenLabsBridge.cpp)
//
// These functions are copied unchanged from the build used for the measurements in the paper.
// The rest of the actor (TCP receiver thread, sidecar process management, Blueprint events,
// face setup and CSV logging) is omitted, so this file does not compile on its own.
// "[...]" marks omitted code.
//
// Members used here:
//   RingBuffer   FAudioRingBuffer, 480,000 samples: network audio waiting to be released
//   HeardLine    FAudioRingBuffer: samples already given to playback, not yet given to lip sync
//   SoundWave    UAlexVoiceSoundWave (engine-native playback, AlexVoiceSoundWave.h)
//   LipSyncGenerator   the lip-sync solver (Runtime MetaHuman Lip Sync, Realistic model)
//   AudioLeadSeconds   0.15 by default (-AlexAudioLead=<s>); LipSyncDelaySeconds 0 by default
//   bBypassRingBuffer  naive direct forwarding for the ablation (-AlexBypassRingBuffer)
//   bVendorPlaybackLipSync / ALEX_WITH_RAI   vendor-comparison path, off and not compiled by
//                      default; not used for any result in the paper
//   CurrentUtterance   per-reply statistics (FUtteranceStats)
//
// ReleaseAudio(DeltaSeconds) is called once per engine tick, after HandleMessage has run for
// every message dequeued that tick.

// ---------------------------------------------------------------------------------------------
// 1. Message 0x01 (audio PCM): write into the ring buffer, or forward directly (ablation)
// ---------------------------------------------------------------------------------------------
void AElevenLabsBridge::HandleMessage(const FBridgeMessage& Message)
{
	[...]
	case MsgAudioPcm:
	{
		const int32 NumSamples = Message.Payload.Num() / 2;
		OnAudioMessageForStats(Message, FPlatformTime::Seconds(), NumSamples);

		if (bBypassRingBuffer || bVendorPlaybackLipSync)
		{
			// Ablation / vendor pattern: no rate matching. The whole network chunk goes to the
			// sound wave now; in the ablation it also goes to lip sync now, in the vendor pattern
			// lip sync follows playback through OnGeneratePCMData.
			TopUpSamples.SetNumUninitialized(NumSamples);
			const uint8* B = Message.Payload.GetData();
			for (int32 i = 0; i < NumSamples; ++i)
			{
				TopUpSamples[i] = static_cast<int16>(static_cast<uint16>(B[2 * i]) | (static_cast<uint16>(B[2 * i + 1]) << 8));
			}
			SendToSoundWave(TopUpSamples.GetData(), NumSamples);
			if (!bVendorPlaybackLipSync)
			{
				SendToLipSync(TopUpSamples.GetData(), NumSamples);
			}
			break;
		}

		const int32 Dropped = RingBuffer->WriteBytes(Message.Payload.GetData(), Message.Payload.Num());
		if (Dropped > 0)
		{
			UE_LOG(LogAlexBridge, Warning, TEXT("Ring buffer full: dropped %d oldest samples"), Dropped);
		}
		if (CurrentUtterance)
		{
			CurrentUtterance->RingDroppedSamples += Dropped;
			CurrentUtterance->RingPeakSeconds = FMath::Max(CurrentUtterance->RingPeakSeconds, (double)RingBuffer->GetBufferedSeconds());
		}
		break;
	}
	[...] // other message types: text, transcript, interruption (FlushAgentSpeech, below), lifecycle
}

// ---------------------------------------------------------------------------------------------
// 2. Hand-off: the same samples go to playback and to the lip-sync solver
// ---------------------------------------------------------------------------------------------
void AElevenLabsBridge::SendToSoundWave(const int16* Samples, int32 Num)
{
	if (!SoundWave || Num <= 0)
	{
		return;
	}
	ReleasedBytes.SetNumUninitialized(Num * sizeof(int16));
	for (int32 i = 0; i < Num; ++i)
	{
		const uint16 S = static_cast<uint16>(Samples[i]);
		ReleasedBytes[2 * i] = static_cast<uint8>(S & 0xFF); // little-endian, as on the wire
		ReleasedBytes[2 * i + 1] = static_cast<uint8>(S >> 8);
	}
#if ALEX_WITH_RAI
	if (UStreamingSoundWave* Streaming = Cast<UStreamingSoundWave>(SoundWave))
	{
		Streaming->AppendAudioDataFromRAW(ReleasedBytes, ERuntimeRAWAudioFormat::Int16, AlexBridge::SampleRate, 1);
	}
	else
#endif
	{
		CastChecked<UAlexVoiceSoundWave>(SoundWave)->PushSamples(Samples, Num);
	}
	bSoundWaveHasAudio = true;
	const double Now = FPlatformTime::Seconds();
	SoundWavePlaysUntil = FMath::Max(SoundWavePlaysUntil, Now) + static_cast<double>(Num) / AlexBridge::SampleRate;
	if (CurrentUtterance)
	{
		if (CurrentUtterance->ResponseStartTime < 0.0)
		{
			CurrentUtterance->ResponseStartTime = Now;
		}
		CurrentUtterance->AudioEndTime = SoundWavePlaysUntil;
	}

	if (AudioComponent && !AudioComponent->IsPlaying())
	{
		AudioComponent->Play();
	}
}

void AElevenLabsBridge::SendToLipSync(const int16* Samples, int32 Num)
{
	if (!LipSyncGenerator || Num <= 0)
	{
		return;
	}
	if (CurrentUtterance)
	{
		const double Now = FPlatformTime::Seconds();
		if (CurrentUtterance->FirstReleaseTime < 0.0)
		{
			CurrentUtterance->FirstReleaseTime = Now;
		}
		// These samples are being heard during this tick; the last one ends Num samples from now.
		CurrentUtterance->LipSyncEndTime = Now + static_cast<double>(Num) / AlexBridge::SampleRate;
	}
	ReleasedFloats.SetNumUninitialized(Num);
	for (int32 i = 0; i < Num; ++i)
	{
		ReleasedFloats[i] = static_cast<float>(Samples[i]) / 32768.f;
	}
	LipSyncGenerator->ProcessAudioData(ReleasedFloats, AlexBridge::SampleRate, 1);
}
// ---------------------------------------------------------------------------------------------
// 3. Per-tick release: N = 16000 * dt with the 150 ms audio lead, and underrun counting
// ---------------------------------------------------------------------------------------------
void AElevenLabsBridge::ReleaseAudio(float DeltaSeconds)
{
	using namespace AlexBridge;

	if (!RingBuffer || !HeardLine)
	{
		return;
	}

	const int32 LeadSamples = FMath::RoundToInt(AudioLeadSeconds * SampleRate);
	const int32 DelaySamples = FMath::RoundToInt(LipSyncDelaySeconds * SampleRate);
	int32 Released = 0;

	if (LeadSamples <= 0)
	{
		// The paper's scheme: both consumers get the same N = 16000 * dt samples each tick.
		// Note: the audio mixer then receives only a few ms per request, which can sound choppy.
		Released = RingBuffer->ReleaseForTick(DeltaSeconds, ReleasedSamples);
		SendToSoundWave(ReleasedSamples.GetData(), Released);
		SendToLipSync(ReleasedSamples.GetData(), Released);
	}
	else
	{
		// Stage 1 - audio lead. Start an utterance once a full lead is buffered (bursty cloud TTS
		// usually delivers that at once), or once the first audio has waited one lead period.
		if (!bUtteranceActive)
		{
			if (RingBuffer->IsEmpty())
			{
				UtteranceWaitSeconds = 0.f;
			}
			else
			{
				UtteranceWaitSeconds += DeltaSeconds;
				if (RingBuffer->Num() >= LeadSamples || UtteranceWaitSeconds >= AudioLeadSeconds)
				{
					bUtteranceActive = true;
					UtteranceWaitSeconds = 0.f;
					if (DelaySamples > 0)
					{
						// Optional extra lip-sync delay: silence in front of the heard line.
						TopUpSamples.SetNumZeroed(DelaySamples);
						HeardLine->Write(TopUpSamples.GetData(), DelaySamples);
					}
				}
			}
		}

		if (bUtteranceActive)
		{
			// Keep the sound wave LeadSamples ahead of what is being heard. In steady state this
			// moves N = 16000 * dt samples per tick, like the drip-feed, just ahead of playback.
			const int32 TopUp = FMath::Max(0, LeadSamples + DelaySamples - HeardLine->Num());
			if (TopUp > 0)
			{
				TopUpSamples.SetNumUninitialized(TopUp);
				const int32 Got = RingBuffer->Read(TopUpSamples.GetData(), TopUp);
				SendToSoundWave(TopUpSamples.GetData(), Got);
				HeardLine->Write(TopUpSamples.GetData(), Got);
			}
		}

		// Stage 2 - drip-feed lip sync with N = 16000 * dt: the samples being heard right now.
		Released = HeardLine->ReleaseForTick(DeltaSeconds, ReleasedSamples);
		SendToLipSync(ReleasedSamples.GetData(), Released);

		if (bUtteranceActive && RingBuffer->IsEmpty() && HeardLine->IsEmpty())
		{
			bUtteranceActive = false; // the next audio starts a new utterance and rebuilds the lead
		}
	}

	// Underrun detection: once a reply has started, a tick that hands out fewer than N samples
	// (one sample of slack for the fractional carry) means both consumers ran dry. It only counts
	// if playback of the same reply resumes later; the gap lasts until that resumption (which,
	// with an audio lead, includes rebuilding the lead). Running dry at the end is not counted.
	if (CurrentUtterance && CurrentUtterance->FirstReleaseTime >= 0.0 && !bBypassRingBuffer && !bVendorPlaybackLipSync)
	{
		FUtteranceStats& U = *CurrentUtterance;
		if (U.StarvedSince >= 0.0 && Released > 0)
		{
			U.Underruns++;
			U.UnderrunSeconds += FMath::Max(0.0, FPlatformTime::Seconds() - U.StarvedSince);
			U.StarvedSince = -1.0;
		}
		const int32 Wanted = FMath::FloorToInt(DeltaSeconds * SampleRate);
		const bool bDry = RingBuffer->IsEmpty() && (LeadSamples <= 0 || HeardLine->IsEmpty());
		if (Released < Wanted - 1 && bDry)
		{
			if (CurrentUtterance->StarvedSince < 0.0)
			{
				// The gap starts when the last released sample finishes playing.
				CurrentUtterance->StarvedSince = FPlatformTime::Seconds() + static_cast<double>(Released) / SampleRate;
			}
		}
	}
	[...] // speaking-state events, debug logging and sound-wave recycling
}

// ---------------------------------------------------------------------------------------------
// 4. Interruption (0x04, only when interruptions are enabled): flush both buffers
// ---------------------------------------------------------------------------------------------
void AElevenLabsBridge::FlushAgentSpeech()
{
	if (RingBuffer)
	{
		RingBuffer->Flush();
	}
	if (HeardLine)
	{
		HeardLine->Flush();
	}
	bUtteranceActive = false;
	UtteranceWaitSeconds = 0.f;
	if (bSoundWaveHasAudio)
	{
		CreateSoundWave(); // silences anything already handed to the audio device
	}
	ResetLipSync();
	if (bAgentSpeaking)
	{
		bAgentSpeaking = false;
		OnAgentFinishedSpeaking.Broadcast();
	}
}

