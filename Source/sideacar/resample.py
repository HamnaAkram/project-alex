"""Streaming PCM16 resampler to the 16 kHz engine rate.

Uses soxr's streaming API (soxr is librosa.resample's default backend). Unlike calling
librosa.resample on each network chunk independently, the stream keeps filter state
between chunks, so there are no clicks at chunk boundaries.
"""

from __future__ import annotations

import numpy as np
import soxr

from protocol import ENGINE_SAMPLE_RATE


class StreamingResampler:
    def __init__(self, in_rate: int, out_rate: int = ENGINE_SAMPLE_RATE) -> None:
        self.in_rate = in_rate
        self.out_rate = out_rate
        self._carry = b""  # odd trailing byte from a chunk that split a sample
        self._stream = None if in_rate == out_rate else self._new_stream()

    def _new_stream(self):
        return soxr.ResampleStream(self.in_rate, self.out_rate, 1, dtype="int16", quality="HQ")

    @property
    def passthrough(self) -> bool:
        return self._stream is None

    def process(self, pcm16: bytes) -> bytes:
        data = self._carry + pcm16
        if len(data) % 2:
            self._carry, data = data[-1:], data[:-1]
        else:
            self._carry = b""
        if self._stream is None or not data:
            return data
        x = np.frombuffer(data, dtype="<i2")
        return self._stream.resample_chunk(x, last=False).astype("<i2").tobytes()

    def flush(self) -> bytes:
        """End of an utterance: emit the filter tail and start a fresh stream."""
        self._carry = b""
        if self._stream is None:
            return b""
        tail = self._stream.resample_chunk(np.zeros(0, dtype="<i2"), last=True)
        self._stream = self._new_stream()
        return tail.astype("<i2").tobytes()

    def reset(self) -> None:
        """Interruption: drop any buffered state without emitting it."""
        self._carry = b""
        if self._stream is not None:
            self._stream = self._new_stream()
