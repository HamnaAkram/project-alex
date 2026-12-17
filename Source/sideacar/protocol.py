"""Sidecar <-> engine wire protocol (paper Section III-A).

Every message is:

    +----------------------+-----------+------------------------+
    | length: uint32 (LE)  | type: u8  | payload (length-1 B)   |
    +----------------------+-----------+------------------------+

`length` counts the type byte plus the payload, so an empty message has length 1.
Text payloads are UTF-8. Audio payloads are raw signed 16-bit little-endian mono PCM
at 16 kHz, regardless of provider (the sidecar resamples before sending).
"""

from __future__ import annotations

import struct
from enum import IntEnum

HEADER = struct.Struct("<IB")          # length, type
HEADER_SIZE = HEADER.size              # 5 bytes
MAX_MESSAGE_SIZE = 16 * 1024 * 1024    # sanity bound on `length`

ENGINE_SAMPLE_RATE = 16000
ENGINE_SAMPLE_WIDTH = 2                # bytes (int16)
ENGINE_CHANNELS = 1


class MsgType(IntEnum):
    AUDIO_PCM = 0x01        # PCM16 LE mono 16 kHz -> engine ring buffer
    AGENT_TEXT = 0x02       # agent response text (subtitles / log)
    USER_TRANSCRIPT = 0x03  # ASR transcript of the user's speech
    INTERRUPTION = 0x04     # user barged in: flush ring buffer, reset lip-sync
    SESSION_START = 0x05    # provider session is live (payload: JSON info, may be empty)
    SESSION_END = 0x06      # provider session ended (payload: reason, UTF-8)
    ERROR = 0x07            # error description, UTF-8
    # Measurement only (not in the paper): when the user stopped speaking, sent just before the
    # first audio chunk of the agent's reply. Payload: UTF-8 "<perf_counter seconds> <source>".
    # On Windows, time.perf_counter() == FPlatformTime::Seconds() - 16777216.
    USER_SPEECH_END = 0x08


def encode(msg_type: MsgType | int, payload: bytes = b"") -> bytes:
    length = 1 + len(payload)
    if length > MAX_MESSAGE_SIZE:
        raise ValueError(f"message too large: {length} bytes")
    return HEADER.pack(length, int(msg_type)) + payload


def encode_text(msg_type: MsgType | int, text: str) -> bytes:
    return encode(msg_type, text.encode("utf-8"))


class Decoder:
    """Incremental decoder: feed() arbitrary byte chunks, get back complete messages."""

    def __init__(self) -> None:
        self._buf = bytearray()

    def feed(self, data: bytes) -> list[tuple[int, bytes]]:
        self._buf += data
        out: list[tuple[int, bytes]] = []
        while len(self._buf) >= HEADER_SIZE:
            length, msg_type = HEADER.unpack_from(self._buf, 0)
            if length < 1 or length > MAX_MESSAGE_SIZE:
                raise ValueError(f"invalid message length {length}")
            total = 4 + length
            if len(self._buf) < total:
                break
            out.append((msg_type, bytes(self._buf[HEADER_SIZE:total])))
            del self._buf[:total]
        return out
