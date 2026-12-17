# Project Alex: drip-feed mechanism

This repository contains the core code of the audio drip-feed and the user-experience questionnaire for the paper *Project Alex*, submitted to IEEE Access. It is provided so the mechanism described in the paper can be inspected. It is **not** a complete application: the engine integration (actor, networking, sidecar, face setup) is left to the implementer.

## Contents

| File | What it does | Paper |
|---|---|---|
| `Source/AudioRingBuffer.h/.cpp` | Ring buffer (480,000 samples, 30 s at 16 kHz). Drops the oldest samples on overflow. `ReleaseForTick` releases N = 16000·Δt samples per tick, carrying the fractional remainder. | Sec. III-B, Algorithm 3 |
| `Source/AudioRingBufferTests.cpp` | Unreal automation tests for the ring buffer and release rule | Sec. III-B |
| `Source/AlexVoiceSoundWave.h/.cpp` | Engine-native playback: a `USoundWaveProcedural` subclass with no third-party audio plugin. It fills each mixer request completely, plays 10 ms of silence when idle, and counts the gaps actually played. | Sec. III-A, III-C3, Algorithm 4 |
| `Source/DripFeedRelease.cpp` | Excerpt from the bridge actor, copied unchanged from the measured build:<br>• audio-message handling, including naive direct forwarding for the ablation;<br>• the hand-off of the same samples to playback and lip sync;<br>• the per-tick release with the 150 ms audio lead and underrun counting;<br>• the interruption flush. | Sec. III-B, III-C, Table 3, Algorithms 2–3 |
| `Questionnaire/questionnaire.md` | The full 45-item questionnaire and demographics used in the user study | Sec. IV, Appendix B |

`DripFeedRelease.cpp` is an excerpt and does not compile on its own. Its header comment lists the members it relies on.

## Not included

- The rest of the bridge actor, the Python sidecar, the measurement scripts, and the Unreal project files.
- **Third-party components:**
  - the *Runtime MetaHuman Lip Sync* plugin (Georgy Dev): commercial, available on Fab;
  - MetaHuman assets (Epic Games).
- **Blueprint and animation assets:** the blink and idle animation layers.

## Dependencies

- Unreal Engine 5.6. `AlexVoiceSoundWave` needs the `AudioExtensions` module.
- Any lip-sync solver that accepts raw PCM. The paper uses Runtime MetaHuman Lip Sync (Realistic model, default *Highly Optimized* configuration).

## Measurement switches referenced in the excerpt

| Switch | Effect |
|---|---|
| `-AlexBypassRingBuffer` | Naive direct forwarding: each network chunk goes straight to both consumers (ablation, Table 3) |
| `-AlexAudioLead=<seconds>` | Audio lead (default 0.15; 0 disables it), Paper uses 0|
