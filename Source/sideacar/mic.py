"""Microphone capture via PyAudio (user -> cloud path). Playback never happens here:
all agent audio goes to the engine so lip-sync and speech share one buffer."""

from __future__ import annotations

import logging
import threading
from typing import Callable, Optional

import pyaudio

log = logging.getLogger("sidecar.mic")


class Microphone:
    def __init__(self, sample_rate: int, frames_per_buffer: int, device_index: Optional[int] = None) -> None:
        self.sample_rate = sample_rate
        self.frames_per_buffer = frames_per_buffer
        self.device_index = device_index
        self._pa: Optional[pyaudio.PyAudio] = None
        self._stream = None
        self._callback: Optional[Callable[[bytes], None]] = None
        self._muted = threading.Event()

    def start(self, on_chunk: Callable[[bytes], None]) -> None:
        """on_chunk receives PCM16 mono at `sample_rate`, called from PyAudio's thread."""
        self._callback = on_chunk
        self._pa = pyaudio.PyAudio()
        self._stream = self._pa.open(
            format=pyaudio.paInt16,
            channels=1,
            rate=self.sample_rate,
            input=True,
            input_device_index=self.device_index,
            frames_per_buffer=self.frames_per_buffer,
            stream_callback=self._on_audio,
        )
        log.info("microphone open: %d Hz, %d frames/buffer", self.sample_rate, self.frames_per_buffer)

    def _on_audio(self, in_data, frame_count, time_info, status):
        cb = self._callback
        if cb is not None and in_data and not self._muted.is_set():
            try:
                cb(in_data)
            except Exception:  # never let a provider error kill the audio thread
                log.exception("mic callback failed")
        return (None, pyaudio.paContinue)

    def stop(self) -> None:
        self._callback = None
        if self._stream is not None:
            try:
                self._stream.stop_stream()
                self._stream.close()
            except OSError:
                pass
            self._stream = None
        if self._pa is not None:
            self._pa.terminate()
            self._pa = None


def list_input_devices() -> None:
    pa = pyaudio.PyAudio()
    try:
        for i in range(pa.get_device_count()):
            info = pa.get_device_info_by_index(i)
            if info.get("maxInputChannels", 0) > 0:
                print(f"[{i}] {info['name']}  ({int(info['defaultSampleRate'])} Hz)")
    finally:
        pa.terminate()
