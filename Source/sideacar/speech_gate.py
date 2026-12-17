"""Half-duplex gate: stops the user from cutting in while the MetaHuman is speaking.

The engine drip-feeds audio at exactly real time from the moment it arrives, so the
sidecar can track when the avatar will finish speaking without any message back from
the engine: every audio chunk sent pushes the expected end of playback forward by its
duration. While the avatar is speaking (plus a short tail for room echo and audio
device latency), the microphone stream sent to the cloud is replaced with silence of
the same length. The provider's voice detection then never hears the user, so it never
triggers an interruption, and the timing of the upstream audio stream is unchanged.
"""

from __future__ import annotations

import threading
import time

from protocol import ENGINE_SAMPLE_RATE, ENGINE_SAMPLE_WIDTH


class SpeechGate:
    def __init__(self, allow_interruptions: bool = False, tail_seconds: float = 0.4) -> None:
        self.allow_interruptions = allow_interruptions
        self.tail_seconds = tail_seconds
        self._playback_end = 0.0
        self._lock = threading.Lock()

    def on_agent_audio(self, num_bytes_16k: int) -> None:
        """Call for every agent audio chunk sent to the engine (16 kHz PCM16)."""
        if num_bytes_16k <= 0:
            return
        duration = num_bytes_16k / ENGINE_SAMPLE_WIDTH / ENGINE_SAMPLE_RATE
        with self._lock:
            self._playback_end = max(self._playback_end, time.monotonic()) + duration

    def agent_speaking(self) -> bool:
        with self._lock:
            return time.monotonic() < self._playback_end + self.tail_seconds

    def filter_mic(self, chunk: bytes) -> bytes:
        """Mic chunk to send upstream: unchanged, or silence while the avatar speaks."""
        if self.allow_interruptions or not self.agent_speaking():
            return chunk
        return bytes(len(chunk))

    def reset(self) -> None:
        """Agent audio was flushed (an interruption that was allowed through)."""
        with self._lock:
            self._playback_end = 0.0
