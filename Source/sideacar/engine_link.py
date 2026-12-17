"""Localhost TCP link to Unreal Engine.

The sidecar listens on 127.0.0.1:<port> (12345 by default) and the engine's receiver
thread connects to it. One engine connection is served at a time. send_* methods are
thread-safe and never raise: provider callbacks run on SDK threads and must not crash
because the engine went away. Messages sent while no engine is connected are dropped.
"""

from __future__ import annotations

import json
import logging
import socket
import threading
from typing import Optional

from protocol import MsgType, encode, encode_text

log = logging.getLogger("sidecar.link")


class EngineLink:
    def __init__(self, host: str = "127.0.0.1", port: int = 12345) -> None:
        self.host = host
        self.port = port
        self._server: Optional[socket.socket] = None
        self._conn: Optional[socket.socket] = None
        self._send_lock = threading.Lock()
        self.disconnected = threading.Event()
        self.bytes_sent = 0

    # ---- connection -------------------------------------------------------------

    def listen(self) -> None:
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind((self.host, self.port))
        srv.listen(1)
        self._server = srv
        log.info("listening on %s:%d", self.host, self.port)

    def wait_for_engine(self, timeout: Optional[float] = None) -> bool:
        assert self._server is not None, "call listen() first"
        self._server.settimeout(timeout)
        try:
            conn, addr = self._server.accept()
        except socket.timeout:
            return False
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)  # small audio chunks, no Nagle delay
        self._conn = conn
        self.disconnected.clear()
        log.info("engine connected from %s:%d", *addr)
        threading.Thread(target=self._watch_socket, name="engine-watch", daemon=True).start()
        return True

    def _watch_socket(self) -> None:
        """The engine sends nothing today; a read returning b'' means it closed the socket."""
        conn = self._conn
        try:
            while conn is not None:
                if not conn.recv(4096):
                    break
        except OSError:
            pass
        log.info("engine disconnected")
        self.disconnected.set()

    def close(self) -> None:
        with self._send_lock:
            for s in (self._conn, self._server):
                if s is not None:
                    try:
                        s.close()
                    except OSError:
                        pass
            self._conn = None
            self._server = None
        self.disconnected.set()

    # ---- sending ----------------------------------------------------------------

    def _send(self, data: bytes) -> None:
        with self._send_lock:
            if self._conn is None:
                return
            try:
                self._conn.sendall(data)
                self.bytes_sent += len(data)
            except OSError as e:
                log.warning("send failed (%s); dropping engine connection", e)
                try:
                    self._conn.close()
                except OSError:
                    pass
                self._conn = None
                self.disconnected.set()

    def send_audio(self, pcm16_16k: bytes) -> None:
        if pcm16_16k:
            self._send(encode(MsgType.AUDIO_PCM, pcm16_16k))

    def send_agent_text(self, text: str) -> None:
        self._send(encode_text(MsgType.AGENT_TEXT, text))

    def send_user_transcript(self, text: str) -> None:
        self._send(encode_text(MsgType.USER_TRANSCRIPT, text))

    def send_interruption(self) -> None:
        self._send(encode(MsgType.INTERRUPTION))

    def send_session_start(self, info: Optional[dict] = None) -> None:
        self._send(encode_text(MsgType.SESSION_START, json.dumps(info or {})))

    def send_session_end(self, reason: str = "") -> None:
        self._send(encode_text(MsgType.SESSION_END, reason))

    def send_user_speech_end(self, perf_counter_seconds: float, source: str) -> None:
        self._send(encode_text(MsgType.USER_SPEECH_END, f"{perf_counter_seconds:.6f} {source}"))

    def send_error(self, message: str) -> None:
        self._send(encode_text(MsgType.ERROR, message))
