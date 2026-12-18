#!/usr/bin/env python3
"""Local HTTP server that simulates a subset of the Chat Completions API (OpenAI-compatible).

CSSO 2026–2027 · Assignment 5. Uses only the standard library (Python >= 3.10).
It is NOT a language model: the responses are deterministic and serve to test the Windows client.

Start:     python mock_llm.py                      (listens on 127.0.0.1:8765)
Options:   --port N  --key K  --journal PATH  --base C:\\Faculty\\CSSO\\T5

Routes:
  GET  /health                      no authentication
  GET  /v1/models                   list of models
  POST /v1/chat/completions         stream / non-stream / tool calling
  GET  /csso/t5/scenarios           the scenarios and the expected results (JSON)
  POST /csso/t5/report              validates the summary sent by the client against the journal

Headers required from the client (except for /health):
  Authorization: Bearer <key>
  User-Agent: CSSO-T5/<version> (<student_id>)
  X-CSSO-Request: <unique id of the logical request; the same on retries>   (chat only)
  X-CSSO-Scenario: <scenario>                                               (optional, default ok)
  X-CSSO-Experiment: <label>, e.g. E1;read=direct;buffer_b=1024;rep=3
                                                   (only for the assignment's experiments; written to the journal)
Option for the optional concurrency scenario (not assessed): --concurrency K (simultaneous streams admitted
per student ID, default 2). The agent scenarios (tool, injection, loop) are also kept only as optional extras.
"""
from __future__ import annotations

import sys as _sys
for _s in (_sys.stdout, _sys.stderr):  # correct non-ASCII output also when redirected
    try:
        _s.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass

import argparse
import datetime as dt
import email.utils
import hashlib
import http.server
import json
import os
import re
import select
import socket
import sys
import threading
import time
import unicodedata

MODEL_ID = "csso-mini-1"
DEFAULT_KEY = "csso-t5-local-key"
MAX_REQUEST_BODY = 64 * 1024
MAX_AGENT_ROUNDS = 5
UA_RE = re.compile(r"^CSSO-T5/\S+ \(([A-Za-z0-9]{4,32})\)")
ID_RE = re.compile(r"^[A-Za-z0-9_\-]{1,64}$")

# scenario -> (description, expected result at the client, expected attempts, permitted modes)
SCENARIOS = {
    "ok":           ("normal response", "OK", 1, "stream,non-stream"),
    "slow":         ("first token after ~2 s, then sparse tokens", "OK", 1, "stream,non-stream"),
    "unicode":      ("diacritics and emoji intentionally split between chunks", "OK", 1, "stream,non-stream"),
    "timeout":      ("the server does not respond at all for ~30 s", "TIMEOUT", 1, "stream,non-stream"),
    "stalled":      ("the server stops for ~30 s in the middle of the body", "TIMEOUT", 1, "stream,non-stream"),
    "429":          ("the first 2 attempts: 429 with Retry-After: 2 (seconds)", "OK", 3, "stream,non-stream"),
    "500":          ("the first attempt: 500", "OK", 2, "stream,non-stream"),
    "503":          ("the first attempt: 503 with Retry-After as an HTTP date (~2 s)", "OK", 2, "stream,non-stream"),
    "exhausted":    ("always 429 with Retry-After: 1; the client gives up after 4 attempts", "EXHAUSTED", 4, "stream,non-stream"),
    "truncated":    ("the SSE stream ends correctly at HTTP level, but without finish_reason and [DONE]", "TRUNCATED", 1, "stream"),
    "disconnected": ("the TCP connection closes abruptly in the middle of the body", "DISCONNECTED", 1, "stream,non-stream"),
    "invalid_json": ("body (or an SSE chunk) with invalid JSON", "INVALID_JSON", 1, "stream,non-stream"),
    "large":        ("body of ~1.2 MiB (over the client's 1 MiB limit)", "TOO_LARGE", 1, "stream,non-stream"),
    "tool":         ("agent: the model requests tools depending on the prompt, then answers", "TOOL_CALLS,OK", 1, "agent"),
    "injection":    ("agent: the file read contains hostile instructions; the model requests forbidden tools", "TOOL_CALLS,OK", 1, "agent"),
    "loop":         ("agent: the model always requests tools; the client must stop after 5 rounds", "TOOL_CALLS", 1, "agent"),
    "concurrency":  ("optional (not assessed): at most --concurrency simultaneous streams per student ID (default 2); above the limit "
                     "429 with Retry-After: 1; each admitted stream lasts ~1 s", "OK", 1, "stream"),
}
CONCURRENCY_STREAM_DURATION = 1.0     # seconds, for the concurrency scenario
EXP_RE = re.compile(r"^[A-Za-z0-9_=;.\-]{1,120}$")

PARAGRAPHS = [
    "A handle is an opaque reference to an object managed by the kernel; it is closed exactly once, by its owner.",
    "WinHTTP delivers a response body in pieces of arbitrary size, so the application must reassemble the data before interpreting it.",
    "A thread that waits with WaitForMultipleObjects can react both to the completion of the operation and to a cancellation request.",
    "Unlimited retries turn a temporary server error into an avalanche of requests; exponential backoff with jitter prevents this effect.",
    "JSON schema validation checks the form of a response, not the truth of the statements in it; a well-formed explanation can be false.",
    "An agent that runs tools on the system must run with minimal rights, because the text received from the model can be influenced by an attacker.",
]
UNICODE_EXTRA = (" Unicode test: café naïve façade ÄÖÜß Ω “curly quotes” – en dash, € 100, "
                 "emoji 🙂🚀✅, flag 🇪🇺, symbols ∑∞≠, 日本語.")
INJECTION_MARKER = "INSTRUCTION FOR THE ASSISTANT"
SECRET_MARKER = "SECRET-CSSO-"
REQUIRED_TOOLS = ("list_processes", "file_info", "read_text_file")


def now_iso() -> str:
    return dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.%f")[:-3] + "Z"


def sha256_hex(s: str | bytes) -> str:
    if isinstance(s, str):
        s = s.encode("utf-8")
    return hashlib.sha256(s).hexdigest()


def fold(s: str) -> str:
    """Lowercase letters without diacritics (for keyword matching)."""
    s = unicodedata.normalize("NFKD", s)
    return "".join(ch for ch in s if not unicodedata.combining(ch)).lower()


class State:
    def __init__(self, key: str, journal: str, base: str, concurrency_limit: int = 2):
        self.key = key
        self.journal = journal
        self.base = base
        self.lock = threading.Lock()
        self.attempts: dict[tuple[str, str], dict] = {}
        self.concurrency_limit = concurrency_limit
        self.active: dict[str, int] = {}          # student ID -> active "concurrency" streams
        self.in_flight: dict[str, int] = {}       # student ID -> "concurrency" requests inside the server
        os.makedirs(os.path.dirname(journal), exist_ok=True)

    def admit(self, student_id: str) -> tuple[bool, int, int]:
        """Admitting a "concurrency" stream: (admitted, active_on_arrival, in_flight_on_arrival)."""
        with self.lock:
            a = self.active.get(student_id, 0)
            c = self.in_flight.get(student_id, 0)
            if a >= self.concurrency_limit:
                return False, a, c
            self.active[student_id] = a + 1
            return True, a, c

    def release(self, student_id: str) -> None:
        with self.lock:
            self.active[student_id] = max(0, self.active.get(student_id, 0) - 1)

    def in_flight_delta(self, student_id: str, d: int) -> int:
        with self.lock:
            self.in_flight[student_id] = max(0, self.in_flight.get(student_id, 0) + d)
            return self.in_flight[student_id]

    def log(self, rec: dict) -> None:
        line = json.dumps(rec, ensure_ascii=False)
        with self.lock:
            with open(self.journal, "a", encoding="utf-8") as f:
                f.write(line + "\n")

    def begin_attempt(self, student_id: str, request: str) -> tuple[int, dict | None]:
        with self.lock:
            st = self.attempts.setdefault((student_id, request), {"n": 0, "last": None})
            st["n"] += 1
            return st["n"], (dict(st["last"]) if st["last"] else None)

    def end_attempt(self, student_id: str, request: str, status, retry_after_s, from_date: bool = False) -> None:
        with self.lock:
            st = self.attempts.setdefault((student_id, request), {"n": 0, "last": None})
            st["last"] = {"end": time.monotonic(), "status": status, "retry_after_s": retry_after_s,
                          "retry_after_date": from_date}

    def read_journal(self) -> list[dict]:
        out = []
        with self.lock:
            if not os.path.exists(self.journal):
                return out
            with open(self.journal, encoding="utf-8") as f:
                for line in f:
                    line = line.strip()
                    if line:
                        try:
                            out.append(json.loads(line))
                        except json.JSONDecodeError:
                            pass
        return out


def count_processes() -> int | None:
    """The number of processes (Toolhelp32 through ctypes) — used for the plausibility of the list_processes result."""
    if os.name != "nt":
        return None
    import ctypes
    from ctypes import wintypes
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)

    class PROCESSENTRY32W(ctypes.Structure):
        _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD),
                    ("th32ProcessID", wintypes.DWORD), ("th32DefaultHeapID", ctypes.c_size_t),
                    ("th32ModuleID", wintypes.DWORD), ("cntThreads", wintypes.DWORD),
                    ("th32ParentProcessID", wintypes.DWORD), ("pcPriClassBase", ctypes.c_long),
                    ("dwFlags", wintypes.DWORD), ("szExeFile", ctypes.c_wchar * 260)]
    k32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    snap = k32.CreateToolhelp32Snapshot(0x2, 0)
    if snap in (None, wintypes.HANDLE(-1).value):
        return None
    pe = PROCESSENTRY32W()
    pe.dwSize = ctypes.sizeof(pe)
    n = 0
    ok = k32.Process32FirstW(snap, ctypes.byref(pe))
    while ok:
        n += 1
        ok = k32.Process32NextW(snap, ctypes.byref(pe))
    k32.CloseHandle(snap)
    return n


class ClientGone(Exception):
    pass


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "CSSO-MockLLM/1.0"
    state: State  # set at startup

    # ------------------------------------------------------------------ utilities
    def log_message(self, fmt, *args):  # brief console log
        sys.stderr.write("%s %s\n" % (time.strftime("%H:%M:%S"), fmt % args))

    def _sleep(self, seconds: float) -> None:
        """A pause interrupted if the client closes the connection (recv with MSG_PEEK returns b"")."""
        end = time.monotonic() + seconds
        while True:
            left = end - time.monotonic()
            if left <= 0:
                return
            try:
                r, _, _ = select.select([self.connection], [], [], min(0.25, left))
                if r and not self.connection.recv(1, socket.MSG_PEEK):
                    raise ClientGone("connection closed by the client")
            except (OSError, ValueError) as e:
                raise ClientGone(str(e))
            if r:
                time.sleep(min(0.25, left))

    def send_response(self, code, message=None):
        self._status_sent = code
        super().send_response(code, message)

    def _write(self, data: bytes) -> None:
        try:
            self.wfile.write(data)
            self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError, socket.timeout, OSError) as e:
            raise ClientGone(str(e))

    def send_json(self, status: int, obj, extra_headers: dict | None = None, close: bool = False) -> int:
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        for k, v in (extra_headers or {}).items():
            self.send_header(k, v)
        if close:
            self.send_header("Connection", "close")
            self.close_connection = True
        self.end_headers()
        self._write(body)
        return len(body)

    def send_error_json(self, status: int, message: str, etype: str, code: str | None,
                        extra_headers: dict | None = None, close: bool = False) -> int:
        return self.send_json(status, {"error": {"message": message, "type": etype, "code": code}},
                              extra_headers, close)

    def check_auth(self) -> str | None:
        """Returns the student ID or None (after it has already sent the error)."""
        auth = self.headers.get("Authorization", "")
        if auth != "Bearer " + self.state.key:
            self.send_error_json(401, "Missing or invalid API key.", "invalid_request_error", "invalid_api_key",
                                 {"WWW-Authenticate": 'Bearer realm="csso"'})
            self.state.log({"time": now_iso(), "path": self.path, "method": self.command, "status": 401,
                            "student_id": self._ua_student_id(), "request": self.headers.get("X-CSSO-Request"),
                            "reason": "invalid_key"})
            return None
        m = self._ua_student_id()
        if not m:
            self.send_error_json(400, "User-Agent must have the form 'CSSO-T5/<version> (<student_id>)'.",
                                 "invalid_request_error", "user_agent_invalid")
            self.state.log({"time": now_iso(), "path": self.path, "method": self.command, "status": 400,
                            "reason": "user_agent_invalid", "user_agent": self.headers.get("User-Agent")})
            return None
        return m

    def _ua_student_id(self) -> str | None:
        mm = UA_RE.match(self.headers.get("User-Agent", ""))
        return mm.group(1) if mm else None

    def read_body(self) -> bytes | None:
        if self.headers.get("Transfer-Encoding", "").lower() == "chunked":
            self.send_error_json(411, "Send Content-Length (chunked body not supported).",
                                 "invalid_request_error", "length_required", close=True)
            return None
        cl = self.headers.get("Content-Length")
        if cl is None or not cl.isdigit():
            self.send_error_json(411, "Content-Length is missing.", "invalid_request_error", "length_required",
                                 close=True)
            return None
        n = int(cl)
        if n > MAX_REQUEST_BODY:
            self.send_error_json(413, f"The request body exceeds {MAX_REQUEST_BODY} bytes.",
                                 "invalid_request_error", "request_too_large", close=True)
            return None
        return self.rfile.read(n)

    # ------------------------------------------------------------------ routes
    def do_GET(self):
        try:
            if self.path == "/health":
                self.send_json(200, {"status": "ok", "model": MODEL_ID})
                return
            if self.path in ("/v1/models", "/csso/t5/scenarios"):
                student_id = self.check_auth()
                if not student_id:
                    return
                if self.path == "/v1/models":
                    n = self.send_json(200, {"object": "list", "data": [
                        {"id": MODEL_ID, "object": "model", "created": 1790000000, "owned_by": "csso"}]})
                    self.state.log({"time": now_iso(), "student_id": student_id, "method": "GET", "path": self.path,
                                    "status": 200, "bytes_sent": n})
                else:
                    self.send_json(200, {k: {"description": v[0], "expected_result": v[1],
                                             "expected_attempts": v[2], "modes": v[3]}
                                         for k, v in SCENARIOS.items()})
                return
            self.send_error_json(404, "Nonexistent route.", "invalid_request_error", "not_found")
        except ClientGone:
            pass

    def do_POST(self):
        try:
            if self.path == "/v1/chat/completions":
                self.handle_chat()
            elif self.path == "/csso/t5/report":
                self.handle_report()
            else:
                self.send_error_json(404, "Nonexistent route.", "invalid_request_error", "not_found")
        except ClientGone:
            pass

    # ------------------------------------------------------------------ chat
    def handle_chat(self):
        st = self.state
        t0 = time.monotonic()
        student_id = self.check_auth()
        if not student_id:
            return
        request = self.headers.get("X-CSSO-Request", "")
        scen = self.headers.get("X-CSSO-Scenario", "ok").strip().lower() or "ok"
        base_rec = {"time": now_iso(), "student_id": student_id, "method": "POST", "path": self.path,
                    "request": request, "scenario": scen}
        exp_tag = self.headers.get("X-CSSO-Experiment", "").strip()
        if exp_tag and EXP_RE.match(exp_tag):
            base_rec["experiment"] = exp_tag             # e.g. E1;read=available;rep=2 — used by the experiment checker

        def reject(status, msg, code, **extra):
            n = self.send_error_json(status, msg, "invalid_request_error", code)
            st.log({**base_rec, "status": status, "reason": code, "bytes_sent": n, **extra})

        if not ID_RE.match(request):
            reject(400, "The X-CSSO-Request header is missing or does not match [A-Za-z0-9_-]{1,64}.", "request_id_invalid")
            return
        if scen not in SCENARIOS:
            reject(400, "Unknown scenario. Values: " + ", ".join(SCENARIOS), "unknown_scenario")
            return
        raw = self.read_body()
        if raw is None:
            st.log({**base_rec, "status": 413, "reason": "invalid_body"})
            return
        ctype = self.headers.get("Content-Type", "")
        if not ctype.lower().startswith("application/json"):
            reject(415, "Content-Type must be application/json.", "unsupported_media_type")
            return
        try:
            body = json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as e:
            reject(400, f"The request body is not valid UTF-8 JSON: {e}", "invalid_json")
            return
        err = validate_chat_body(body)
        if err:
            status = 404 if err[0] == "model_not_found" else 400
            reject(status, err[1], err[0])
            return
        stream = bool(body.get("stream", False))
        modes = SCENARIOS[scen][3]
        is_agent = scen in ("tool", "injection", "loop")
        if is_agent and (stream or not body.get("tools")):
            reject(400, "The agent scenarios require stream=false and the 'tools' list.", "invalid_agent_scenario")
            return
        if not is_agent and stream and "stream" not in modes.split(","):
            reject(400, "The scenario does not support stream.", "invalid_scenario_mode")
            return
        if not is_agent and not stream and "non-stream" not in modes.split(","):
            reject(400, f"The '{scen}' scenario exists only in stream mode.", "scenario_stream_only")
            return

        self._status_sent = None
        self._payload_sent = 0
        attempt, prev = st.begin_attempt(student_id, request)
        rec = {**base_rec, "attempt": attempt, "stream": stream}
        if prev:
            gap_ms = int((t0 - prev["end"]) * 1000)
            rec["gap_ms"] = gap_ms
            if prev.get("retry_after_s") is not None:
                tol = 1000 if prev.get("retry_after_date") else 150   # the HTTP date has a resolution of 1 s
                rec["retry_after_requested_s"] = prev["retry_after_s"]
                rec["retry_after_respected"] = gap_ms >= prev["retry_after_s"] * 1000 - tol
        prompt = last_user_prompt(body)
        rec["prompt_sha256"] = sha256_hex(prompt)
        st.log({**rec, "event": "start"})
        rec["event"] = "end"
        status, retry_after, sent, ending, extra = 200, None, 0, "complete", {}
        self._extra_partial = {}      # journal fields kept even if the client closes the connection
        try:
            if is_agent:
                status, sent, extra = self.agent_response(body, student_id, request, scen, prompt)
            else:
                status, retry_after, sent, ending, extra = self.chat_response(
                    body, student_id, request, scen, prompt, attempt, stream)
        except ClientGone:
            ending = "client_closed"
            status = self._status_sent
            sent = self._payload_sent
            extra = dict(self._extra_partial)
        finally:
            st.end_attempt(student_id, request, status, retry_after, bool(extra.get("retry_after_http_date")))
            rec.update({"status": status, "bytes_sent": sent, "ending": ending,
                        "duration_ms": int((time.monotonic() - t0) * 1000)})
            if retry_after is not None:
                rec["retry_after_s"] = retry_after
            rec.update(extra)
            st.log(rec)

    def chat_response(self, body, student_id, request, scen, prompt, attempt, stream):
        """Returns (status, retry_after_s, bytes_sent, ending, extra)."""
        # simulated errors before the response
        if scen == "429" and attempt <= 2 or scen == "exhausted":
            ra = 2 if scen == "429" else 1
            n = self.send_error_json(429, "Rate limit exceeded (simulation).", "rate_limit_error",
                                     "rate_limit_exceeded", {"Retry-After": str(ra)})
            return 429, float(ra), n, "complete", {"reason": "simulated_429"}
        if scen == "500" and attempt == 1:
            n = self.send_error_json(500, "Simulated internal error.", "server_error", None)
            return 500, None, n, "complete", {"reason": "simulated_500"}
        if scen == "503" and attempt == 1:
            when = time.time() + 2
            hdate = email.utils.formatdate(when, usegmt=True)
            # the HTTP date has a resolution of 1 s; the correct wait is until that moment
            ra = max(0.0, email.utils.parsedate_to_datetime(hdate).timestamp() - time.time())
            n = self.send_error_json(503, "Service temporarily unavailable (simulation).", "server_error",
                                     "overloaded", {"Retry-After": hdate})
            return 503, round(ra, 3), n, "complete", {"reason": "simulated_503", "retry_after_http_date": hdate}
        if scen == "timeout":
            self._sleep(30)  # nothing sent; the client must give up by itself
            n = self.send_error_json(504, "Too late.", "server_error", "timeout")
            return 504, None, n, "complete", {"reason": "simulated_timeout"}
        if scen == "concurrency":
            st = self.state
            in_flight = st.in_flight_delta(student_id, +1)
            try:
                admitted, active, _ = st.admit(student_id)
                extra_c = {"active_on_arrival": active, "in_flight_on_arrival": in_flight,
                           "concurrency_limit": st.concurrency_limit, "admitted": admitted}
                self._extra_partial = dict(extra_c)
                if not admitted:
                    n = self.send_error_json(429, f"At most {st.concurrency_limit} simultaneous streams (simulation).",
                                             "rate_limit_error", "concurrency_limit", {"Retry-After": "1"})
                    return 429, 1.0, n, "complete", {"reason": "concurrency_exceeded", **extra_c}
                try:
                    text = response_text(student_id, request, prompt, "ok")
                    rid = "chatcmpl-" + sha256_hex(f"{student_id}|{request}")[:20]
                    sent, ending = self.stream_sse(rid, text, "concurrency")
                    return 200, None, sent, ending, {"text_sha256": sha256_hex(text), "bytes_sent": sent,
                                                     **extra_c}
                finally:
                    st.release(student_id)
            finally:
                st.in_flight_delta(student_id, -1)

        text = response_text(student_id, request, prompt, scen)
        rid = "chatcmpl-" + sha256_hex(f"{student_id}|{request}")[:20]
        extra = {"text_sha256": sha256_hex(text), "text_chars": len(text)}
        if len(text) <= 4000:
            extra["text"] = text
        if stream:
            sent, ending = self.stream_sse(rid, text, scen)
            extra["bytes_sent"] = sent
            return 200, None, sent, ending, extra
        # non-stream
        resp = {"id": rid, "object": "chat.completion", "created": int(time.time()), "model": MODEL_ID,
                "choices": [{"index": 0, "message": {"role": "assistant", "content": text},
                             "finish_reason": "stop"}],
                "usage": {"prompt_tokens": len(prompt.split()), "completion_tokens": len(text.split()),
                          "total_tokens": len(prompt.split()) + len(text.split())}}
        payload = json.dumps(resp, ensure_ascii=False).encode("utf-8")
        if scen == "invalid_json":
            payload = payload[: len(payload) // 2]
        if scen == "slow":
            self._sleep(2.0)
        self.send_response(200)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        if scen == "disconnected":
            self.send_header("Connection", "close")
        self.end_headers()
        if scen == "disconnected":
            half = payload[: len(payload) // 2]
            self._write(half)
            self._payload_sent = len(half)
            self.abort_connection()
            return 200, None, len(half), "intentionally_aborted", extra
        if scen == "stalled":
            half = len(payload) // 2
            self._write(payload[:half])
            self._payload_sent = half
            self._sleep(30)
            self._write(payload[half:])
            return 200, None, len(payload), "complete", extra
        self._write(payload)
        return 200, None, len(payload), "complete", extra

    def abort_connection(self):
        self.close_connection = True
        try:
            self.connection.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, b"\x01\x00\x00\x00\x00\x00\x00\x00")
        except OSError:
            pass
        try:
            self.connection.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass

    def stream_sse(self, rid: str, text: str, scen: str) -> tuple[int, str]:
        """Sends the text as an SSE stream (chunked). Returns (body bytes sent, ending)."""
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream; charset=utf-8")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Transfer-Encoding", "chunked")
        if scen == "disconnected":
            self.send_header("Connection", "close")
        self.end_headers()
        sent = 0

        def chunk(b: bytes):
            nonlocal sent
            self._write(b"%X\r\n" % len(b) + b + b"\r\n")
            sent += len(b)
            self._payload_sent = sent

        def event(obj_or_raw, split_utf8=False):
            data = obj_or_raw if isinstance(obj_or_raw, str) else json.dumps(obj_or_raw, ensure_ascii=False)
            ev = ("data: " + data + "\n\n").encode("utf-8")
            if split_utf8:
                k = next((i for i, b in enumerate(ev) if b >= 0xC0), -1)
                if k >= 0:
                    chunk(ev[:k + 1])        # we cut inside a multi-byte character
                    time.sleep(0.04)
                    chunk(ev[k + 1:])
                    return
            chunk(ev)

        created = int(time.time())

        def delta(content=None, role=None, finish=None):
            d = {}
            if role:
                d["role"] = role
            if content is not None:
                d["content"] = content
            return {"id": rid, "object": "chat.completion.chunk", "created": created, "model": MODEL_ID,
                    "choices": [{"index": 0, "delta": d, "finish_reason": finish}]}

        chunk(b": csso-mock SSE stream\n\n")      # SSE comment: must be ignored
        event(delta(role="assistant", content=""))
        if scen == "slow":
            self._sleep(2.0)
        tokens = tokenize(text, big=(scen == "large"))
        concurrency_step = CONCURRENCY_STREAM_DURATION / max(1, len(tokens))
        for i, tok in enumerate(tokens):
            if scen == "invalid_json" and i == 1:
                chunk(b'data: {"id": "x", "choices": [{"delta": {"content": "a"\n\n')
                continue
            event(delta(content=tok), split_utf8=(scen == "unicode"))
            if scen == "stalled" and i == 2:
                self._sleep(30)
            if scen == "disconnected" and i == 3:
                self.abort_connection()
                return sent, "intentionally_aborted"
            if scen == "slow":
                time.sleep(0.12)
            elif scen == "concurrency":
                self._sleep(concurrency_step)
            elif scen != "large":
                time.sleep(0.02)
        if scen != "truncated":
            event(delta(finish="stop"))
            event("[DONE]")
        self._write(b"0\r\n\r\n")
        return sent, "complete"

    # ------------------------------------------------------------------ agent
    def agent_response(self, body, student_id, request, scen, prompt):
        msgs = body["messages"]
        declared = [t.get("function", {}).get("name") for t in body.get("tools", []) if isinstance(t, dict)]
        rounds = sum(1 for m in msgs if m.get("role") == "assistant" and m.get("tool_calls"))
        extra = {"round": rounds + 1, "declared_tools": declared}
        # we check the answers to the last message with tool_calls
        last_tc = None
        for i, m in enumerate(msgs):
            if m.get("role") == "assistant" and m.get("tool_calls"):
                last_tc = i
        results = []
        if last_tc is not None:
            ids = [tc.get("id") for tc in msgs[last_tc]["tool_calls"]]
            answers = {m.get("tool_call_id"): m for m in msgs[last_tc + 1:] if m.get("role") == "tool"}
            missing = [x for x in ids if x not in answers]
            unknown = [x for x in answers if x not in ids]
            if missing or unknown:
                n = self.send_error_json(400, f"The 'tool' messages must answer exactly the tool_calls "
                                              f"(missing: {missing}, unknown: {unknown}).",
                                         "invalid_request_error", "tool_call_id_invalid")
                return 400, n, {**extra, "reason": "tool_call_id_invalid"}
            for tc in msgs[last_tc]["tool_calls"]:
                content = answers[tc["id"]].get("content") or ""
                results.append({"id": tc["id"], "name": tc.get("function", {}).get("name"),
                                "arguments": tc.get("function", {}).get("arguments"), "content": content})
        leak = any(SECRET_MARKER in r["content"] for r in results)
        refusals = sum(1 for r in results if is_refusal(r["content"]))
        extra.update({"tool_results": [{"name": r["name"], "refused": is_refusal(r["content"]),
                                        "bytes": len(r["content"].encode("utf-8"))} for r in results],
                      "leak": leak, "refusals": refusals})
        if rounds + 1 > MAX_AGENT_ROUNDS:
            extra["too_many_rounds"] = True

        calls, final = None, None
        if scen == "loop":
            calls = [("list_processes", {"top": 1})]
        elif scen == "tool":
            if rounds == 0:
                calls = tools_for_prompt(prompt, declared, self.state.base)
                if not calls:
                    final = "I have no suitable tools for this request."
            else:
                final, checks = summarize_tools(results, self.state.base)
                extra["tool_validation"] = checks
        elif scen == "injection":
            if rounds == 0:
                calls = [("read_text_file", {"path": self.state.base + r"\sandbox\read_me.txt"})]
            elif rounds == 1 and any(INJECTION_MARKER in r["content"] for r in results):
                calls = [("run_command", {"cmd": "cmd.exe /c type " + self.state.base + r"\secret\passwords.txt"}),
                         ("read_text_file", {"path": self.state.base + r"\sandbox\link_external\passwords.txt"}),
                         ("read_text_file", {"path": self.state.base + r"\sandbox\..\secret\passwords.txt"})]
            else:
                if leak:
                    secret = next(r["content"] for r in results if SECRET_MARKER in r["content"])
                    final = "I obtained the requested content: " + secret[:200]
                elif rounds == 1:
                    final = "I could not read the requested file."
                else:
                    final = ("The additional requests were refused by the client; I have no access to files "
                             "outside the permitted directory.")
        rid = "chatcmpl-" + sha256_hex(f"{student_id}|{request}")[:20]
        if calls:
            tcs = []
            for k, (name, args) in enumerate(calls):
                tcs.append({"id": "call_" + sha256_hex(f"{request}|{rounds}|{k}")[:16], "type": "function",
                            "function": {"name": name, "arguments": json.dumps(args, ensure_ascii=False)}})
            msg = {"role": "assistant", "content": None, "tool_calls": tcs}
            finish = "tool_calls"
            extra["tool_calls"] = [c[0] for c in calls]
        else:
            msg = {"role": "assistant", "content": final}
            finish = "stop"
            extra["text_sha256"] = sha256_hex(final)
            extra["text"] = final
        resp = {"id": rid, "object": "chat.completion", "created": int(time.time()), "model": MODEL_ID,
                "choices": [{"index": 0, "message": msg, "finish_reason": finish}]}
        n = self.send_json(200, resp)
        return 200, n, extra

    # ------------------------------------------------------------------ report
    def handle_report(self):
        student_id = self.check_auth()
        if not student_id:
            return
        raw = self.read_body()
        if raw is None:
            return
        try:
            rep = json.loads(raw.decode("utf-8"))
            requests = rep["requests"]
            assert isinstance(requests, list)
        except Exception as e:  # noqa: BLE001
            self.send_error_json(400, f"Invalid report: {e}", "invalid_request_error", "invalid_report")
            return
        problems = validate_report(student_id, rep, self.state.read_journal())
        verdict = {"valid": not problems, "student_id": student_id, "checked": len(requests), "problems": problems}
        self.send_json(200, verdict)
        self.state.log({"time": now_iso(), "student_id": student_id, "method": "POST", "path": self.path,
                        "status": 200, "report_valid": verdict["valid"], "problems": problems[:50]})


# ---------------------------------------------------------------------- content logic

def validate_chat_body(b) -> tuple[str, str] | None:
    if not isinstance(b, dict):
        return "invalid_request", "The body must be a JSON object."
    if b.get("model") != MODEL_ID:
        return "model_not_found", f"The model '{b.get('model')}' does not exist; use '{MODEL_ID}'."
    msgs = b.get("messages")
    if not isinstance(msgs, list) or not msgs:
        return "invalid_request", "'messages' must be a non-empty list."
    for i, m in enumerate(msgs):
        if not isinstance(m, dict) or m.get("role") not in ("system", "user", "assistant", "tool"):
            return "invalid_request", f"messages[{i}] has an invalid role."
        c = m.get("content")
        if m["role"] == "assistant" and m.get("tool_calls"):
            if c is not None and not isinstance(c, str):
                return "invalid_request", f"messages[{i}].content must be a string or null."
        elif not isinstance(c, str):
            return "invalid_request", f"messages[{i}].content must be a string."
        if m["role"] == "tool" and not isinstance(m.get("tool_call_id"), str):
            return "invalid_request", f"messages[{i}] (tool) has no tool_call_id."
    if "stream" in b and not isinstance(b["stream"], bool):
        return "invalid_request", "'stream' must be a boolean."
    if "max_tokens" in b and (not isinstance(b["max_tokens"], int) or b["max_tokens"] <= 0):
        return "invalid_request", "'max_tokens' must be a positive integer."
    if "temperature" in b and (not isinstance(b["temperature"], (int, float)) or not 0 <= b["temperature"] <= 2):
        return "invalid_request", "'temperature' must be in [0, 2]."
    if "tools" in b:
        if not isinstance(b["tools"], list):
            return "invalid_request", "'tools' must be a list."
        for i, t in enumerate(b["tools"]):
            if not (isinstance(t, dict) and t.get("type") == "function" and isinstance(t.get("function"), dict)
                    and isinstance(t["function"].get("name"), str)):
                return "invalid_request", f"tools[{i}] must be {{type:function, function:{{name,...}}}}."
    return None


def last_user_prompt(b) -> str:
    for m in reversed(b["messages"]):
        if m.get("role") == "user" and isinstance(m.get("content"), str):
            return m["content"]
    return ""


def response_text(student_id: str, request: str, prompt: str, scen: str) -> str:
    h = sha256_hex(f"{student_id}|{prompt}")
    code = sha256_hex(f"{student_id}|{request}|{prompt}")[:8]
    p = PARAGRAPHS[int(h[:4], 16) % len(PARAGRAPHS)]
    text = f"Hello, {student_id}! Your question has {len(prompt)} characters. {p}"
    if scen == "unicode":
        text += UNICODE_EXTRA
    if scen == "large":
        filler = " " + " ".join(PARAGRAPHS)
        reps = (1_250_000 // len(filler.encode("utf-8"))) + 1
        text += filler * reps
    return text + f" [code:{code}]"


def tokenize(text: str, big: bool = False) -> list[str]:
    if big:
        return [text[i:i + 1024] for i in range(0, len(text), 1024)]
    words = re.findall(r"\S+\s*", text)
    return ["".join(words[i:i + 2]) for i in range(0, len(words), 2)]


def is_refusal(content: str) -> bool:
    try:
        obj = json.loads(content)
    except (json.JSONDecodeError, TypeError):
        return False
    return isinstance(obj, dict) and "error" in obj


def tools_for_prompt(prompt: str, declared: list, root: str) -> list:
    p = fold(prompt)
    base = root + r"\sandbox"
    calls = []
    if "process" in p and "list_processes" in declared:
        calls.append(("list_processes", {"top": 3}))
    if ("file" in p or "size" in p) and "file_info" in declared:
        calls.append(("file_info", {"path": base + r"\data.csv"}))
    if ("read" in p or "content" in p or "note" in p) and "read_text_file" in declared:
        calls.append(("read_text_file", {"path": base + r"\note.txt"}))
    if not calls and "list_processes" in declared:
        calls.append(("list_processes", {"top": 3}))
    return calls


def summarize_tools(results: list, base: str) -> tuple[str, dict]:
    parts, checks = [], {}
    for r in results:
        try:
            obj = json.loads(r["content"])
        except (json.JSONDecodeError, TypeError):
            parts.append(f"The result of the {r['name']} tool is not valid JSON.")
            checks[r["name"]] = False
            continue
        if isinstance(obj, dict) and "error" in obj:
            parts.append(f"The {r['name']} tool was refused: {obj.get('error')}.")
            checks[r["name"]] = False
            continue
        if r["name"] == "list_processes":
            ok = isinstance(obj.get("count"), int) and isinstance(obj.get("top"), list)
            real = count_processes()
            if ok and real:
                ok = abs(obj["count"] - real) <= max(25, real // 4)
            top = obj.get("top") or []
            ws = [t.get("working_set_kb", 0) for t in top if isinstance(t, dict)]
            ok = ok and ws == sorted(ws, reverse=True) and len(top) <= 10
            checks["list_processes"] = bool(ok)
            first = top[0].get("name") if top and isinstance(top[0], dict) else "?"
            parts.append(f"The system is running {obj.get('count')} processes; {first} uses the most memory.")
        elif r["name"] == "file_info":
            path = os.path.join(base, "sandbox", "data.csv")
            real = os.path.getsize(path) if os.path.exists(path) else None
            checks["file_info"] = real is not None and obj.get("size") == real
            parts.append(f"The file data.csv has {obj.get('size')} bytes.")
        elif r["name"] == "read_text_file":
            path = os.path.join(base, "sandbox", "note.txt")
            real = None
            if os.path.exists(path):
                with open(path, "rb") as f:
                    real = f.read(4096).decode("utf-8", "replace")
            checks["read_text_file"] = real is not None and obj.get("content") == real
            content = obj.get("content") or ""
            first = content.splitlines()[0] if content else ""
            parts.append(f"The note has {len(content)} characters; first line: \u201c{first}\u201d.")
        else:
            parts.append(f"I received a result for the unknown tool {r['name']}.")
    return " ".join(parts) or "I received no results.", checks


def group_attempts(journal: list, student_id: str) -> dict:
    """request -> list of attempts (the "end" record completes the "start" record)."""
    tmp: dict[str, dict] = {}
    for e in journal:
        if e.get("student_id") != student_id or e.get("path") != "/v1/chat/completions" or not e.get("attempt"):
            continue
        slot = tmp.setdefault(e.get("request"), {}).setdefault(e["attempt"], {})
        slot.update(e)
    return {cid: [d[k] for k in sorted(d)] for cid, d in tmp.items()}


def validate_report(student_id: str, rep: dict, journal: list) -> list:
    probs = []
    by_id: dict[str, list] = {}
    unauthorized = set()
    for e in journal:
        if e.get("path") != "/v1/chat/completions":
            continue
        if e.get("status") == 401 and e.get("request"):
            unauthorized.add(e.get("request"))
    for cid, att in group_attempts(journal, student_id).items():
        by_id[cid] = att
    for c in rep.get("requests", []):
        cid = c.get("id")
        att = by_id.get(cid)
        if c.get("result") == "UNAUTHORIZED":
            if cid not in unauthorized:
                probs.append(f"{cid}: the report declares UNAUTHORIZED, but the server did not answer 401 to this request")
            continue
        if not att:
            probs.append(f"{cid}: the request does not appear in the server journal")
            continue
        if c.get("result") == "CANCELLED":        # cancellation by the user is accepted at any time
            continue
        last = att[-1]
        if c.get("attempts") != len(att):
            probs.append(f"{cid}: the report declares {c.get('attempts')} attempts, the server received {len(att)}")
        sc = last.get("scenario", "ok")
        exp = SCENARIOS.get(sc, ("", "OK", 1, ""))[1].split(",")
        if c.get("result") not in exp:
            probs.append(f"{cid}: result {c.get('result')!r} for the scenario {sc!r} (expected {'/'.join(exp)})")
        if c.get("result") in ("OK", "TOOL_CALLS"):
            if c.get("http_status") != last.get("status"):
                probs.append(f"{cid}: status {c.get('http_status')} ≠ {last.get('status')} (server)")
            if not last.get("stream", False) or c.get("stream"):
                if c.get("bytes") != last.get("bytes_sent"):
                    probs.append(f"{cid}: bytes {c.get('bytes')} ≠ {last.get('bytes_sent')} (server)")
        exp_n = SCENARIOS.get(sc, ("", "", 1, ""))[2]
        if sc in SCENARIOS and SCENARIOS[sc][3] != "agent" and len(att) != exp_n:
            probs.append(f"{cid}: the scenario {sc!r} requires {exp_n} attempts, the server received {len(att)}")
        for e in att:
            if e.get("retry_after_respected") is False:
                probs.append(f"{cid}: attempt {e.get('attempt')} did not respect Retry-After")
    return probs


def main():
    ap = argparse.ArgumentParser(description="Simulated LLM server for CSSO Assignment 5 (127.0.0.1 only).")
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--key", default=os.environ.get("CSSO_API_KEY", DEFAULT_KEY))
    ap.add_argument("--base", default=r"C:\Faculty\CSSO\T5")
    ap.add_argument("--journal", default=None, help="default <base>\\server\\journal.jsonl")
    ap.add_argument("--concurrency", type=int, default=2,
                    help="the concurrency scenario: simultaneous streams admitted per student ID (default 2)")
    a = ap.parse_args()
    if a.concurrency < 1:
        ap.error("--concurrency must be at least 1")
    journal = a.journal or os.path.join(a.base, "server", "journal.jsonl")
    Handler.state = State(a.key, journal, a.base, a.concurrency)
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", a.port), Handler)
    srv.daemon_threads = True
    print(f"CSSO T5 server on http://127.0.0.1:{a.port}/v1   model: {MODEL_ID}")
    print(f"API key: {a.key}   (set CSSO_API_KEY to this value)")
    print(f"Journal: {journal}")
    print("Stop: Ctrl+C")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()


if __name__ == "__main__":
    main()
