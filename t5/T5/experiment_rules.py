"""CSSO 2026–2027 · Assignment 5 · the experiment checker's rules (used by Kit/check_experiments.py).

E1 — the time to first token versus the read strategy (the `slow` scenario, `t5 experiment ttft`)

The checks compare experiments.tsv with the simulated server's journal (server\\journal.jsonl): the reported
repetitions must match the requests that the server actually received. The "expected" results
are not encoded here: they are the subject of the prediction in EXPERIMENTS.md.
"""
from __future__ import annotations

import datetime as dt
import json
from pathlib import Path

import experiment_common as ec

ASSIGNMENT = "T5"
DEFAULT_DIR = r"C:\Faculty\CSSO\T5"
EXPERIMENTS = {
    "E1": "Time to first token and read strategy",
}
E1_CONFIG = [{"read": "available"},
             {"read": "direct", "buffer_b": "64"},
             {"read": "direct", "buffer_b": "1024"},
             {"read": "direct", "buffer_b": "65536"}]
REPETITION_TOLERANCE = 20  # WinHTTP creates its internal threads gradually, in the process's first requests
DRIFT_TOLERANCE = 16       # a real leak grows with every repetition; WinHTTP grows its internal threads by itself (≈ +10 observed)
E1_REPETITIONS = 5


def cleanup(r: ec.Report, code: str, lines: list[dict], text: str) -> None:
    """The T5 criterion: each repetition ≤ REPETITION_TOLERANCE and no drift between the first and the last repetition."""
    pairs = []
    for x in sorted(lines, key=lambda x: (x["run"], ec.integer(x["repetition"]) or 0)):
        a, b = ec.integer(x["handles_before"]), ec.integer(x["handles_after"])
        if a is not None and b is not None:
            pairs.append((a, b))
    ok = len(pairs) >= 2 and all(b - a <= REPETITION_TOLERANCE for a, b in pairs) \
        and pairs[-1][1] - pairs[0][1] <= DRIFT_TOLERANCE
    detail = ", ".join(f"{a}→{b}" for a, b in pairs[:6]) or "no handles_before/handles_after values"
    r.test(code, f"{text}: each repetition ≤ +{REPETITION_TOLERANCE} handles, drift first→last ≤ {DRIFT_TOLERANCE}",
           ok, detail)


def _time(s: str) -> dt.datetime | None:
    try:
        return dt.datetime.fromisoformat(s.replace("Z", "+00:00"))
    except (TypeError, ValueError, AttributeError):
        return None


def _journal(d: Path) -> list[dict]:
    path = d / "server" / "journal.jsonl"
    res = []
    if path.exists():
        with open(path, encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if line:
                    try:
                        res.append(json.loads(line))
                    except json.JSONDecodeError:
                        pass
    return res


def _attempts(journal: list[dict], label: str, after: dt.datetime) -> list[dict]:
    """The finished attempts (the "end" records) with the given label, started after the moment `after`."""
    res = []
    for e in journal:
        if e.get("experiment") != label or e.get("event") != "end":
            continue
        m = _time(e.get("time", ""))
        if m is not None and m >= after:
            res.append(e)
    return res


def _rep(x: dict) -> int:
    v = ec.integer(x["repetition"])
    return -1 if v is None else v


def check(r: ec.Report, rows: list[dict], d: Path) -> None:
    journal = _journal(d)
    r.test("T5.E0c", "the server journal (server\\journal.jsonl) exists", bool(journal),
           f"missing {d / 'server' / 'journal.jsonl'} — run the experiment with the Kit/T5 server running")

    for cfg in E1_CONFIG:
        label = ";".join(f"{k}={v}" for k, v in cfg.items())
        values: dict[str, dict[int, float]] = {}
        for measure in ("ttft", "total"):
            lines = ec.select(rows, "E1", measure=measure, **cfg)
            reps = [x for x in lines if _rep(x) >= 1]
            ok = any(_rep(x) == 0 for x in lines) and len(reps) >= E1_REPETITIONS and \
                all((ec.number(x["value"]) or 0) > 0 and x["unit"] == "ms" for x in lines)
            r.test("T5.E1a", f"E1 {label}, measure={measure}: warm-up + at least {E1_REPETITIONS} positive measurements in ms",
                   ok, f"{len(lines)} lines, {len(reps)} measurements")
            values[measure] = {_rep(x): float(x["value"]) for x in lines}
        common = [k for k in values["ttft"] if k in values["total"]]
        r.test("T5.E1b", f"E1 {label}: ttft ≤ total on each repetition",
               bool(common) and all(values["ttft"][k] <= values["total"][k] + 1 for k in common))
        lines = ec.select(rows, "E1", measure="ttft", **cfg)
        start = _time(lines[0]["run"]) if lines else None
        if start is not None:
            inc = [e for k in common for e in _attempts(journal, f"E1;{label};rep={k}", start - dt.timedelta(seconds=1))]
            ok = len(inc) >= len(common) and all(e.get("scenario") == "slow" and e.get("status") == 200 for e in inc)
            r.test("T5.E1c", f"E1 {label}: the repetitions appear in the journal, on the slow scenario, with status 200", ok,
                   f"{len(inc)} records for {len(common)} repetitions")
        else:
            r.test("T5.E1c", f"E1 {label}: the repetitions appear in the journal", False, "no E1 line for the configuration")
        cleanup(r, "T5.E1d", [x for x in lines if _rep(x) >= 1], f"E1 {label}: cleanup")
