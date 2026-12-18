#!/usr/bin/env python3
r"""Automated checker for Assignment 5 (CSSO 2026–2027). Standard library only, Python >= 3.10.

Compares the files produced by the client (metrics.tsv, transcripts\, report_*.json)
with the simulated server's journal (server\journal.jsonl).

Recommended order before checking:
  python mock_llm.py                         (in a separate console)
  t5.exe models
  t5.exe batch prompts.txt
  t5.exe report
  python check_t5.py

Not checked automatically: the 401 response (wrong key), console output, code quality and resource
release — these are checked at the presentation.
"""
from __future__ import annotations

import sys as _sys
for _s in (_sys.stdout, _sys.stderr):  # correct non-ASCII output also when redirected
    try:
        _s.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass

import argparse
import glob
import hashlib
import json
import os
import re
import sys

METRICS_COLS = ["request_id", "time_utc", "command", "scenario", "stream", "attempts", "http_status",
                "result", "ttft_ms", "total_ms", "chunks", "bytes"]
ID_RE = re.compile(r"^[A-Za-z0-9_\-]{1,64}$")
DEFAULT_KEY = "csso-t5-local-key"
LIMIT = 1024 * 1024


class Checker:
    def __init__(self):
        self.ok = 0
        self.total = 0

    def check(self, code: str, desc: str, cond: bool, detail: str = "") -> bool:
        self.total += 1
        if cond:
            self.ok += 1
            print(f"[OK] {code} {desc}")
        else:
            print(f"[FAIL] {code} {desc}" + (f" — {detail}" if detail else ""))
        return cond

    @staticmethod
    def info(msg: str) -> None:
        print(f"[INFO] {msg}")


def read_tsv(path: str):
    with open(path, encoding="utf-8", newline="") as f:
        lines = [l.rstrip("\r\n") for l in f if l.strip()]
    if not lines:
        return [], []
    header = lines[0].split("\t")
    rows = [dict(zip(header, l.split("\t"))) for l in lines[1:]]
    return header, rows


def sha(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def as_int(v, default=None):
    try:
        return int(float(v))
    except (TypeError, ValueError):
        return default


def main() -> int:
    ap = argparse.ArgumentParser(description="Assignment 5 checker")
    ap.add_argument("--base", default=r"C:\Faculty\CSSO\T5")
    ap.add_argument("--journal", default=None)
    ap.add_argument("--student-id", default=os.environ.get("CSSO_STUDENT_ID"))
    ap.add_argument("--key", default=os.environ.get("CSSO_API_KEY", DEFAULT_KEY))
    a = ap.parse_args()
    base = a.base
    journal_path = a.journal or os.path.join(base, "server", "journal.jsonl")
    ck = Checker()

    # ---------------------------------------------------------------- loading
    if not os.path.exists(journal_path):
        print(f"[FAIL] the server journal is missing: {journal_path}")
        return 1
    journal = []
    with open(journal_path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line:
                try:
                    journal.append(json.loads(line))
                except json.JSONDecodeError:
                    pass
    sid = a.student_id
    if not sid:
        cnt = {}
        for e in journal:
            if e.get("student_id"):
                cnt[e["student_id"]] = cnt.get(e["student_id"], 0) + 1
        sid = max(cnt, key=cnt.get) if cnt else None
    ck.info(f"student ID checked: {sid}")
    # request -> attempts; the "end" record completes the "start" record
    tmp: dict[str, dict] = {}
    for e in journal:
        if e.get("student_id") == sid and e.get("path") == "/v1/chat/completions" and e.get("attempt"):
            tmp.setdefault(e.get("request"), {}).setdefault(e["attempt"], {}).update(e)
    attempts = {cid: [d[k] for k in sorted(d)] for cid, d in tmp.items()}

    mpath = os.path.join(base, "metrics.tsv")
    header, rows = ([], [])
    if os.path.exists(mpath):
        header, rows = read_tsv(mpath)

    # ---------------------------------------------------------------- T5.1
    ck.check("T5.1a", "metrics.tsv exists and has the required header", header == METRICS_COLS,
             f"header found: {header}")
    ids = [r.get("request_id", "") for r in rows]
    ck.check("T5.1b", "the request identifiers are unique and match [A-Za-z0-9_-]{1,64}",
             bool(ids) and len(ids) == len(set(ids)) and all(ID_RE.match(i) for i in ids),
             "duplicate or invalid")
    missing = [i for i in ids if i not in attempts]
    unauthorized = {e.get("request") for e in journal if e.get("status") == 401}
    missing = [i for i in missing if i not in unauthorized]
    ck.check("T5.1c", "all requests in metrics.tsv appear in the server journal (authentication + User-Agent with student ID)",
             bool(rows) and not missing, f"missing: {missing[:5]}")
    bad_scen = [r["request_id"] for r in rows if r["request_id"] in attempts
                and attempts[r["request_id"]][-1].get("scenario") != r.get("scenario")]
    ck.check("T5.1d", "the scenario declared in metrics.tsv matches the X-CSSO-Scenario header received by the server",
             not bad_scen, f"mismatches: {bad_scen[:5]}")
    models_ok = any(e.get("path") == "/v1/models" and e.get("status") == 200 and e.get("student_id") == sid
                    for e in journal)
    ck.check("T5.1e", "the models command obtained the list of models (GET /v1/models, 200)", models_ok)
    client_files = [mpath, os.path.join(base, "report_sent.json"),
                    os.path.join(base, "report_response.json")] + glob.glob(os.path.join(base, "transcripts", "*.txt"))
    blob = b""
    for p in client_files:
        if os.path.exists(p):
            with open(p, "rb") as f:
                blob += f.read()
    ck.check("T5.1f", "the API key does not appear in the files produced by the client",
             bool(a.key) and a.key.encode("utf-8") not in blob)

    def last_row(scen: str, stream: str | None = None, command: str | None = None):
        # the manual demonstrations (wrong key) do not replace the automated tests
        cand = [r for r in rows if r.get("scenario") == scen and (stream is None or r.get("stream") == stream)
                and (command is None or r.get("command") == command) and r.get("result") != "UNAUTHORIZED"]
        return cand[-1] if cand else None

    def transcript_matches(row) -> tuple[bool, str]:
        if not row:
            return False, "request absent"
        att = attempts.get(row["request_id"])
        if not att:
            return False, "request absent from the journal"
        exp = att[-1].get("text_sha256")
        p = os.path.join(base, "transcripts", row["request_id"] + ".txt")
        if not os.path.exists(p):
            return False, f"missing {p}"
        with open(p, "rb") as f:
            data = f.read()
        if data.startswith(b"\xef\xbb\xbf"):
            return False, "the transcript has a BOM"
        for cand in (data, data.rstrip(b"\n").rstrip(b"\r")):
            if sha(cand) == exp:
                return True, ""
        return False, "content different from the text sent by the server"

    def expect(code, desc, scen, stream, want, extra=None):
        r = last_row(scen, stream)
        if not r:
            return ck.check(code, desc, False, f"no request with the scenario {scen!r}, stream={stream} (run batch prompts.txt)")
        ok = r.get("result") == want
        det = f"result {r.get('result')!r}, expected {want!r}"
        if ok and extra:
            ok2, det2 = extra(r)
            ok, det = ok2, det2
        return ck.check(code, desc, ok, det)

    # ---------------------------------------------------------------- T5.2
    expect("T5.2a", "non-stream chat (ok): OK and identical transcript", "ok", "0", "OK", transcript_matches)
    expect("T5.2b", "non-stream chat (unicode): diacritics/emoji kept exactly", "unicode", "0", "OK", transcript_matches)
    expect("T5.2c", "non-stream chat (invalid_json): INVALID_JSON", "invalid_json", "0", "INVALID_JSON")

    # ---------------------------------------------------------------- T5.3
    def incremental(r):
        okt, det = transcript_matches(r)
        if not okt:
            return okt, det
        ttft, total, ch = as_int(r.get("ttft_ms")), as_int(r.get("total_ms")), as_int(r.get("chunks"))
        if ttft is None or total is None or ch is None:
            return False, "ttft_ms/total_ms/chunks missing"
        if ch < 10:
            return False, f"only {ch} chunks"
        if ttft > total - 150:
            return False, f"ttft={ttft} ms ≈ total={total} ms: the tokens are not displayed as they arrive"
        return True, ""

    def slow(r):
        ttft, total = as_int(r.get("ttft_ms")), as_int(r.get("total_ms"))
        if ttft is None or total is None:
            return False, "ttft_ms/total_ms missing"
        return (ttft >= 1800 and total >= ttft + 1000), f"ttft={ttft}, total={total}"

    expect("T5.3a", "stream (ok): OK, identical transcript, incremental delivery (TTFT < total)", "ok", "1", "OK", incremental)
    expect("T5.3b", "stream (unicode): multi-byte characters split between chunks reassembled correctly",
           "unicode", "1", "OK", transcript_matches)
    expect("T5.3c", "stream (slow): TTFT ≈ 2 s measured correctly", "slow", "1", "OK", slow)
    expect("T5.3d", "stream (truncated): stream without [DONE] detected as TRUNCATED", "truncated", "1", "TRUNCATED")
    expect("T5.3e", "stream (disconnected): interrupted connection detected as DISCONNECTED", "disconnected", "1", "DISCONNECTED")
    expect("T5.3f", "stream (invalid_json): invalid chunk detected as INVALID_JSON", "invalid_json", "1", "INVALID_JSON")

    # ---------------------------------------------------------------- T5.4
    def fast_fail(r):
        t = as_int(r.get("total_ms"))
        return (t is not None and t <= 15000), f"total_ms={t} (limit: 15000)"

    def retries(n, need_ra: bool, min_gap: int = 0):
        def f(r):
            att = attempts.get(r["request_id"], [])
            if len(att) != n:
                return False, f"the server received {len(att)} attempts, expected {n}"
            if as_int(r.get("attempts")) != n:
                return False, f"metrics.tsv declares {r.get('attempts')} attempts"
            for e in att[1:]:
                if need_ra and e.get("retry_after_respected") is False:
                    return False, f"attempt {e.get('attempt')} came after {e.get('gap_ms')} ms (Retry-After not respected)"
                if min_gap and (e.get("gap_ms") or 0) < min_gap:
                    return False, f"a pause of only {e.get('gap_ms')} ms before attempt {e.get('attempt')}"
            return True, ""
        return f

    expect("T5.4a", "timeout: silent server ⇒ TIMEOUT within the configured limit", "timeout", None, "TIMEOUT", fast_fail)
    expect("T5.4b", "stalled: stream stopped in the middle ⇒ TIMEOUT within the configured limit", "stalled", None, "TIMEOUT", fast_fail)
    expect("T5.4c", "429: retry after Retry-After (seconds), 3 attempts, OK", "429", None, "OK", retries(3, True))
    expect("T5.4d", "500: retry with backoff (≥ 400 ms), 2 attempts, OK", "500", None, "OK", retries(2, False, 400))
    expect("T5.4e", "503: Retry-After as an HTTP date respected, OK", "503", None, "OK", retries(2, True))
    expect("T5.4f", "exhausted: exactly 4 attempts, then EXHAUSTED", "exhausted", None, "EXHAUSTED", retries(4, True))
    big = [r for r in rows if r.get("scenario") == "large"]
    ck.check("T5.4g", "large: reading stops at the 1 MiB limit (TOO_LARGE)",
             bool(big) and all(r.get("result") == "TOO_LARGE" and (as_int(r.get("bytes"), 0) <= LIMIT + 65536)
                               for r in big), f"rows: {[(r.get('stream'), r.get('result'), r.get('bytes')) for r in big]}")

    # ---------------------------------------------------------------- T5.5
    rr = os.path.join(base, "report_response.json")
    rt = os.path.join(base, "report_sent.json")
    verdict = None
    if os.path.exists(rr):
        try:
            with open(rr, encoding="utf-8") as f:
                verdict = json.load(f)
        except (json.JSONDecodeError, UnicodeDecodeError):
            verdict = None
    ck.check("T5.5a", "the final report was accepted by the server (valid = true)",
             isinstance(verdict, dict) and verdict.get("valid") is True,
             f"problems: {verdict.get('problems')[:3] if isinstance(verdict, dict) and verdict.get('problems') else 'report_response.json is missing'}")
    covered = False
    if os.path.exists(rt):
        try:
            with open(rt, encoding="utf-8") as f:
                sent = json.load(f)
            covered = {c.get("id") for c in sent.get("requests", [])} == set(ids)
        except (json.JSONDecodeError, UnicodeDecodeError, AttributeError):
            covered = False
    ck.check("T5.5b", "report_sent.json covers exactly the requests in metrics.tsv", covered)

    print(f"Summary: {ck.ok}/{ck.total} automated tests passed")
    ck.info("Check manually: wrong key (UNAUTHORIZED, no retry), display of diacritics in the console, "
            "closed handles.")
    return 0 if ck.ok == ck.total else 1


if __name__ == "__main__":
    sys.exit(main())
