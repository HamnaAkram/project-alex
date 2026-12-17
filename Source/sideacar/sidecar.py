"""Project Alex sidecar: bridges a cloud conversational-AI provider to Unreal Engine.

Spawned by the engine (FPlatformProcess::CreateProc), e.g.

    Sidecar\\.venv\\Scripts\\python.exe Sidecar\\sidecar.py --provider elevenlabs

It listens on 127.0.0.1:12345, waits for the engine to connect, runs one provider
session, then exits when the session ends or the engine disconnects. The engine can
respawn it for the next session.
"""

from __future__ import annotations

import argparse
import importlib
import json
import logging
import signal
import sys
import threading
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from engine_link import EngineLink  # noqa: E402

PROVIDERS = {
    "elevenlabs": "providers.elevenlabs_provider",
    "openai": "providers.openai_provider",
    "test": "providers.test_provider",
}

log = logging.getLogger("sidecar")


def parse_args(argv=None) -> argparse.Namespace:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--provider", choices=sorted(PROVIDERS), default="elevenlabs")
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=12345)
    p.add_argument("--accept-timeout", type=float, default=60.0,
                   help="seconds to wait for the engine to connect (0 = forever)")
    p.add_argument("--mic-device", type=int, default=None, help="PyAudio input device index")
    p.add_argument("--list-devices", action="store_true", help="print microphone devices and exit")
    p.add_argument("--env-file", default=str(HERE / ".env"))
    p.add_argument("--log-level", default="INFO")
    p.add_argument("--allow-interruptions", action="store_true",
                   help="let the user cut in while the avatar speaks (default: off, mic is "
                        "replaced with silence until the avatar finishes)")
    # openai
    p.add_argument("--instructions-file", default=None, help="system prompt file (openai provider)")
    p.add_argument("--greeting", default=None,
                   help="openai: have the agent speak first, prompted with this instruction "
                        "(default: OPENAI_GREETING from .env; empty = wait for the user)")
    p.add_argument("--no-mic", action="store_true",
                   help="do not open the microphone (measurement probes)")
    # test provider
    p.add_argument("--pattern", choices=["elevenlabs", "openai", "dump"], default="elevenlabs")
    p.add_argument("--speedup", type=float, default=4.0)
    p.add_argument("--utterance-seconds", type=float, default=4.0)
    p.add_argument("--gap-seconds", type=float, default=1.5)
    p.add_argument("--turns", type=int, default=0, help="0 = until stopped")
    p.add_argument("--interrupt-after", type=float, default=0.0)
    p.add_argument("--wav", default=None, help="16-bit WAV to send instead of synthetic audio")
    p.add_argument("--fake-cloud-ms", type=float, default=0.0,
                   help="test provider: delay between the simulated user turn and the agent audio")
    p.add_argument("--no-latency-log", action="store_true", help="do not write Sidecar/logs/latency_*.csv")
    p.add_argument("--vad-threshold", type=float, default=500.0,
                   help="mic RMS (int16) above which the user counts as speaking, for latency logging")
    p.add_argument("--signal", choices=["speech", "tone"], default="speech",
                   help="synthetic signal: speech-like buzz (lip sync) or steady tone (audio dropouts)")
    return p.parse_args(argv)


def main(argv=None) -> int:
    args = parse_args(argv)
    logging.basicConfig(level=args.log_level.upper(), stream=sys.stderr,
                        format="%(asctime)s %(levelname)s %(name)s: %(message)s")

    if args.list_devices:
        from mic import list_input_devices
        list_input_devices()
        return 0

    try:
        from dotenv import load_dotenv
        load_dotenv(args.env_file)
    except ImportError:
        pass

    provider = importlib.import_module(PROVIDERS[args.provider])

    from latency import LatencyRecorder
    args.latency = LatencyRecorder(args.provider, HERE / "logs", args.vad_threshold,
                                   enabled=not args.no_latency_log)

    stop = threading.Event()
    signal.signal(signal.SIGINT, lambda *_: stop.set())
    if hasattr(signal, "SIGBREAK"):  # Windows console close / Ctrl+Break
        signal.signal(signal.SIGBREAK, lambda *_: stop.set())

    link = EngineLink(args.host, args.port)
    # Tell the engine when the user stopped speaking, right before the reply's first audio,
    # so it can time end-of-speech -> MetaHuman response start/end on one clock.
    args.latency.on_turn_eos = link.send_user_speech_end
    link.listen()
    try:
        # Poll accept() in short slices so Ctrl+C still works on Windows.
        waited = 0.0
        while not link.wait_for_engine(timeout=0.5):
            waited += 0.5
            if stop.is_set() or (args.accept_timeout and waited >= args.accept_timeout):
                log.error("engine did not connect")
                return 2

        # The engine going away ends the session too.
        threading.Thread(target=lambda: (link.disconnected.wait(), stop.set()),
                         name="engine-gone", daemon=True).start()

        try:
            reason = provider.run(link, args, stop)
        except Exception as e:
            log.exception("provider failed")
            link.send_error(f"{args.provider}: {e}")
            reason = json.dumps({"reason": "error", "message": str(e)})
            link.send_session_end(reason)
            return 1

        link.send_session_end(reason)
        log.info("session end: %s (sent %d bytes to engine)", reason, link.bytes_sent)
        return 0
    finally:
        args.latency.close()
        link.close()


if __name__ == "__main__":
    sys.exit(main())
