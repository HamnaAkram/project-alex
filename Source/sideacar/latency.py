"""Cloud-side latency logging for the sidecar (paper Section III-C3, Table 3).

Writes one CSV row per agent turn to Sidecar/logs/latency_<provider>_<time>.csv with:

  eos_to_first_audio_ms   end of the user's speech -> first agent audio chunk received by the
                          sidecar. "End of speech" comes from a simple energy detector on the
                          microphone (or the provider's own end-of-speech event when it has one).
                          This is the cloud contribution as the paper defines it in words:
                          uplink + ASR + LLM + TTS + network, measured end to end.
  provider_metric         the per-provider number the paper's protocol uses:
                            elevenlabs: last `latency_measurement` value from the SDK. NOTE: in
                              SDK 2.x this is the WebSocket ping round-trip (`ping_ms`), i.e.
                              network only, not ASR/LLM/TTS.
                            openai: response.created -> first response.output_audio.delta.
  speech_stopped_to_audio_ms  (openai) server end-of-speech event -> first audio delta.

All times use time.perf_counter() (QueryPerformanceCounter on Windows), the same clock as
FPlatformTime::Seconds() in the engine.
"""

from __future__ import annotations

import csv
import logging
import statistics
import threading
import time
from pathlib import Path
from typing import Optional

import numpy as np

log = logging.getLogger("sidecar.latency")

NEW_TURN_GAP_S = 0.8  # agent audio after this much silence starts a new turn


class LatencyRecorder:
    def __init__(self, provider: str, out_dir: Path, vad_threshold: float = 500.0, enabled: bool = True) -> None:
        self.provider = provider
        self.enabled = enabled
        self.vad_threshold = vad_threshold
        self._lock = threading.Lock()
        self._last_voice_end: Optional[float] = None      # mic energy detector
        self._explicit_eos: Optional[float] = None        # provider / test end-of-speech event
        self._last_agent_audio: Optional[float] = None
        self._turn_metrics: dict[str, float] = {}
        self._last_ping_ms: Optional[float] = None
        self._turn = 0
        self._rows: list[dict] = []
        # Called with (end_of_speech_perf_counter, source) when a reply starts, before its
        # first audio chunk is forwarded. sidecar.py points this at the engine link.
        self.on_turn_eos = None
        self._file = None
        self._writer = None
        if enabled:
            out_dir.mkdir(parents=True, exist_ok=True)
            path = out_dir / f"latency_{provider}_{time.strftime('%Y%m%d_%H%M%S')}.csv"
            self._file = open(path, "w", newline="", encoding="utf-8")
            self._writer = csv.DictWriter(self._file, fieldnames=[
                "turn", "unix_time", "eos_source", "eos_to_first_audio_ms",
                "provider_metric", "provider_metric_ms", "speech_stopped_to_audio_ms", "last_ping_ms"])
            self._writer.writeheader()
            log.info("latency log: %s", path)

    # ---- inputs ---------------------------------------------------------------------

    def on_mic(self, chunk: bytes, sample_rate: int, agent_speaking: bool) -> None:
        """Energy-based end-of-speech tracking on the raw mic (before any gating).

        Mic chunks can be 250 ms long, so the chunk is split into 10 ms frames and the end of
        speech is placed at the end of the last voiced frame, counting back from now (the
        callback fires when the chunk has just been captured).
        """
        if not self.enabled or agent_speaking or not chunk:
            return
        now = time.perf_counter()
        x = np.frombuffer(chunk, dtype="<i2").astype(np.float32)
        frame = max(1, sample_rate // 100)
        n = x.size // frame
        if n == 0:
            return
        rms = np.sqrt(np.mean(x[: n * frame].reshape(n, frame) ** 2, axis=1))
        voiced = np.flatnonzero(rms > self.vad_threshold)
        if voiced.size:
            samples_after = x.size - (int(voiced[-1]) + 1) * frame
            with self._lock:
                self._last_voice_end = now - samples_after / sample_rate

    def mark_end_of_speech(self, t: Optional[float] = None) -> None:
        """Provider or test harness says the user's turn ended at time t (perf_counter)."""
        with self._lock:
            self._explicit_eos = t if t is not None else time.perf_counter()

    def set_metric(self, name: str, ms: float) -> None:
        with self._lock:
            self._turn_metrics[name] = ms

    def on_ping(self, ms: float) -> None:
        with self._lock:
            self._last_ping_ms = float(ms)

    def mark(self, name: str) -> None:
        """Remember a timestamp (e.g. response.created) for a later interval."""
        with self._lock:
            self._turn_metrics["_t_" + name] = time.perf_counter()

    def since(self, name: str) -> Optional[float]:
        with self._lock:
            t = self._turn_metrics.get("_t_" + name)
        return None if t is None else (time.perf_counter() - t) * 1000.0

    def on_agent_audio(self) -> None:
        """Call for every agent audio chunk; the first one after a gap closes a turn's row."""
        if not self.enabled:
            return
        now = time.perf_counter()
        with self._lock:
            new_turn = self._last_agent_audio is None or now - self._last_agent_audio > NEW_TURN_GAP_S
            prev_audio = self._last_agent_audio
            self._last_agent_audio = now
            if not new_turn:
                return
            self._turn += 1

            eos, src = None, ""
            if self._explicit_eos is not None and (prev_audio is None or self._explicit_eos > prev_audio):
                eos, src = self._explicit_eos, "provider"
            elif self._last_voice_end is not None and (prev_audio is None or self._last_voice_end > prev_audio):
                eos, src = self._last_voice_end, "mic_energy"

            metrics = self._turn_metrics
            if self.provider == "elevenlabs":
                pm_name, pm = "sdk_latency_measurement(ping_ms)", self._last_ping_ms
            elif self.provider == "openai":
                pm_name, pm = "response.created->first_audio", metrics.get("response_created_to_audio_ms")
            else:
                pm_name, pm = "", None

            row = {
                "turn": self._turn,
                "unix_time": f"{time.time():.3f}",
                "eos_source": src,
                "eos_to_first_audio_ms": f"{(now - eos) * 1000:.1f}" if eos is not None else "",
                "provider_metric": pm_name,
                "provider_metric_ms": f"{pm:.1f}" if pm is not None else "",
                "speech_stopped_to_audio_ms": f"{metrics['speech_stopped_to_audio_ms']:.1f}"
                if "speech_stopped_to_audio_ms" in metrics else "",
                "last_ping_ms": f"{self._last_ping_ms:.0f}" if self._last_ping_ms is not None else "",
            }
            self._turn_metrics = {}
            self._explicit_eos = None
            self._rows.append(row)
            if self._writer:
                self._writer.writerow(row)
                self._file.flush()
        if eos is not None and self.on_turn_eos is not None:
            self.on_turn_eos(eos, src)
        log.info("[latency] turn %d: end-of-speech->first audio %s ms (%s), %s %s ms",
                 row["turn"], row["eos_to_first_audio_ms"] or "n/a", src or "no eos",
                 pm_name or "provider metric", row["provider_metric_ms"] or "n/a")

    # ---- summary --------------------------------------------------------------------

    def close(self) -> None:
        if not self.enabled:
            return

        def stats(key: str) -> str:
            vals = [float(r[key]) for r in self._rows if r.get(key)]
            if not vals:
                return "n/a"
            sd = statistics.stdev(vals) if len(vals) > 1 else 0.0
            return f"{statistics.mean(vals):.1f} +/- {sd:.1f} ms (N={len(vals)})"

        log.info("[latency] summary: end-of-speech->first audio %s; provider metric %s",
                 stats("eos_to_first_audio_ms"), stats("provider_metric_ms"))
        if self._file:
            self._file.close()
            self._file = None
