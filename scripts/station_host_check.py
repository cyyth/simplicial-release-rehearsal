#!/usr/bin/env python3
"""usage: scripts/station_host_check.py --engine <simplicial-engine> --host <paperboat-station> --work <dir>

QA's stations (engine/bench/stations: MotorMSDLumped, MotorMSDPID) started as a user starts them, `simplicial-engine
run`, which runs a C++ station in Paperboat's station host from its module (paperboat#301), headless and live. Each
run's records must be the module's own, bit for bit: the digest engine/bench/identity.txt gives for that fixture and
solver, which paperboat_bench takes over the same flow in the run core under Wasmtime (FNV-1a 64 over every record's
node, port, time, index and value, a NaN canonical). Each station's module must be built and current in
<work>/<station>/build-wasm (scripts/test_station_host.sh builds them): nothing is built here, PAPERBOAT_BIN is
`false`, so a start that would build fails instead.

Each headless run also writes its results file (`--results`, simplicial#465), whose tables must hold every sample the
run sent, bit for bit. And the bench's kept results file, engine/bench/results/pid-position.pbr (pid-position on
MotorMSDLumped, rk4, 0.5 s: the run JulixBase.jl's cross-check makes with `simulate`), must be what this run writes:
the same tables' hashes. The run's own file is left at <work>/results/pid-position.pbr, to keep when it changes on
purpose."""
from __future__ import annotations

import argparse
import asyncio
import csv
import hashlib
import io
import json
import math
import os
import shutil
import socket
import struct
import subprocess
import sys
import time
import tomllib
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "protocol"))
from conformance import connect  # noqa: E402  the stdlib WebSocket client

FIXTURES = [("pid-position", "MotorMSDLumped"), ("modelica-pid", "MotorMSDPID")]
SOLVERS = ["rk4", "rk45", "cvode"]
DURATION = 3.0  # identity.txt's (paperboat_bench's kCheckDuration)
KEPT = ("pid-position", "MotorMSDLumped", "rk4", 0.5)  # the bench results file kept for JulixBase.jl's cross-check


class Digest:
    """paperboat_bench's (engine/bench/bench.cpp, Digest)"""

    def __init__(self) -> None:
        self.h = 14695981039346656037
        self.records = 0

    def bytes(self, data: bytes) -> None:
        for b in data:
            self.h = ((self.h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF

    def text(self, s: str) -> None:
        raw = s.encode()
        self.bytes(struct.pack("<Q", len(raw)) + raw)

    def number(self, v: float | None) -> None:  # a NaN is null in JSON: one value either way
        nan = v is None or math.isnan(v)
        self.bytes(struct.pack("<Q", 0x7FF8000000000000) if nan else struct.pack("<d", v))

    def sample(self, s: dict) -> None:
        self.records += 1
        self.text(s["node"])
        self.text(s.get("port", ""))
        self.number(s["t"])
        self.bytes(b"\x00")  # index: a time series' t is a time
        v = s["v"]
        if isinstance(v, list):
            for x in v:
                self.number(x)
        elif isinstance(v, str):
            self.text(v)
        else:
            self.number(v)

    def hex(self) -> str:
        return f"{self.h:016x}"


def samples(messages: list[dict]) -> list[dict]:
    out: list[dict] = []
    for m in messages:
        if m.get("type") == "signal":
            out.append(m)
        elif m.get("type") == "signals":
            out.extend(m["list"])
    return out


def digest_of(messages: list[dict]) -> str:
    d = Digest()
    for s in samples(messages):
        d.sample(s)
    return f"{d.hex()} {d.records}"


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def flow_file(work: Path, bench: Path, fixture: str, station: str, solver: str, duration: float = DURATION) -> Path:
    psf = json.loads((bench / "flows" / f"{fixture}.psf").read_text())
    psf["run"] = {**psf.get("run", {}), "solver": solver, "duration": duration}
    psf["station"] = {k: v for k, v in psf["station"].items() if k != "sha256"} | {"path": station}  # its copy, beside
    out = work / f"{fixture}-{solver}{'' if duration == DURATION else f'-{duration:g}s'}.psf"
    out.write_text(json.dumps(psf))
    return out


def headless(engine: Path, station: Path, psf: Path, env: dict, results: Path | None = None) -> list[dict]:
    # the flow file opened headless, as `paperboat open <flow> --run` does: its station found at its path
    asked = ["--results", str(results), "--verbose"] if results else []  # every message too: they are compared to the file
    r = subprocess.run([str(engine), "open", str(psf), "--run", *asked], env=env, cwd=station,
                       capture_output=True, text=True, timeout=600)
    if r.returncode != 0:
        raise SystemExit(f"FAIL: {station.name} headless exited {r.returncode}:\n{r.stdout[-2000:]}\n{r.stderr[-2000:]}")
    messages = []
    for line in r.stdout.splitlines():
        if line.startswith("[") and "] {" in line:  # the engine says each of the station's lines as "[<domain>] <line>"
            line = line[line.index("] {") + 2:]
        if line.startswith("{"):
            try:
                messages.append(json.loads(line))
            except ValueError:
                pass
    return messages


def bits(v) -> bytes:
    """a value as a sample compares: a number by its bits (any NaN, or JSON's null, one value), text as it is"""
    if isinstance(v, str):
        return v.encode()
    return struct.pack("<Q", 0x7FF8000000000000) if v is None or math.isnan(v) else struct.pack("<d", v)


def results_check(path: Path, messages: list[dict]) -> str | None:
    """why the results file at `path` isn't the run's: every sample in its tables, bit for bit; None when it is"""
    with zipfile.ZipFile(path) as z:
        if z.namelist()[0] != "manifest.toml":
            return "its manifest isn't its first entry"
        m = tomllib.loads(z.read("manifest.toml").decode())
        if m.get("kind") != "results" or m.get("state") != "complete":
            return f"kind {m.get('kind')}, state {m.get('state')}"
        for part in m.get("part", []):
            if hashlib.sha256(z.read(part["path"])).hexdigest() != part["sha256"]:
                return f"{part['path']}: its hash isn't the manifest's"
        text = {s["id"] for s in m["results"].get("signal", []) if s.get("type") == "text"}
        got: dict[str, list] = {}
        for table in m["results"].get("table", []):
            rows = list(csv.reader(io.StringIO(z.read(table["part"]).decode(), newline="")))
            if len(rows) - 1 != table.get("rows"):
                return f"{table['part']}: {len(rows) - 1} rows, the manifest says {table.get('rows')}"
            for row in rows[1:]:
                for col, cell in zip(rows[0][1:], row[1:]):
                    if cell != "":
                        got.setdefault(col, []).append(bits(float(row[0])) + bits(cell if col in text else float(cell)))
    want: dict[str, list] = {}
    for s in samples(messages):
        sid = s["node"] + (f".{s['port']}" if s.get("port") else "")
        v = s["v"]
        for col, x in ([(f"{sid}[{k}]", x) for k, x in enumerate(v, 1)] if isinstance(v, list) else [(sid, v)]):
            want.setdefault(col, []).append(bits(s["t"]) + bits(x))
    if got != want:
        wrong = sorted(k for k in set(got) | set(want) if got.get(k) != want.get(k))
        return f"its tables aren't the run's samples: {', '.join(wrong[:5])}"
    return None


def table_hashes(path: Path) -> dict[str, str]:
    with zipfile.ZipFile(path) as z:
        m = tomllib.loads(z.read("manifest.toml").decode())
    return {p["path"]: p["sha256"] for p in m.get("part", []) if p.get("role") == "table"}


async def live_run(port: int, flow: dict, settings: dict) -> list[dict]:
    deadline = time.monotonic() + 120
    while True:  # the host comes up once the start has checked its module
        try:
            async with connect("127.0.0.1", port) as ws:
                hello = json.loads(await ws.recv())
                if hello.get("type") != "hello":
                    raise SystemExit(f"FAIL: the station's first message isn't hello: {hello}")
                await ws.send(json.dumps({"type": "graph.run", "graph": flow, "settings": settings}))
                got: list[dict] = []
                while True:
                    m = json.loads(await asyncio.wait_for(ws.recv(), 120))
                    got.append(m)
                    if m.get("type") == "run.finished":
                        return got
        except (ConnectionError, OSError):
            if time.monotonic() > deadline:
                raise
            await asyncio.sleep(0.5)


def live(engine: Path, station: Path, psf: Path, env: dict) -> list[dict]:
    port = free_port()
    log = open(station.parent / f"{station.name}-live.log", "w")
    proc = subprocess.Popen([str(engine), "run", str(station), "--port", str(port)], env=env, cwd=station, stdout=log,
                            stderr=subprocess.STDOUT)
    try:
        doc = json.loads(psf.read_text())
        return asyncio.run(live_run(port, doc["flow"], doc["run"]))
    finally:
        proc.terminate()  # by its PID: the engine stops the host it started
        try:
            proc.wait(15)
        except subprocess.TimeoutExpired:
            proc.kill()
        log.close()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--engine", type=Path, required=True)
    ap.add_argument("--host", type=Path, required=True)
    ap.add_argument("--work", type=Path, required=True)
    a = ap.parse_args()
    bench = ROOT / "engine" / "bench"
    want = {}
    for line in (bench / "identity.txt").read_text().splitlines():
        if line and not line.startswith("#"):
            name, solver, digest, records = line.split()
            want[(name, solver)] = f"{digest} {records}"
    env = {**os.environ, "PAPERBOAT_STATION": str(a.host.resolve()), "PAPERBOAT_BIN": shutil.which("false") or "/bin/false",
           "PAPERBOAT_RUNTIME_DIR": str((a.work / "runtime").resolve())}
    bad = 0
    out = (a.work / "results").resolve()
    for fixture, name in FIXTURES:
        station = (a.work / name).resolve()
        for solver in SOLVERS:
            psf = flow_file(a.work.resolve(), bench, fixture, name, solver)
            pbr = out / f"{fixture}-{solver}.pbr"
            runs = [("headless", headless(a.engine, station, psf, env, pbr))]
            why = results_check(pbr, runs[0][1])
            bad += why is not None
            print(f"{'ok' if why is None else 'FAIL'}: {name} {fixture} {solver} results file"
                  + ("" if why is None else f": {why}"))
            if solver == "rk4":
                runs.append(("live", live(a.engine, station, psf, env)))
            for how, messages in runs:
                finished = [m for m in messages if m.get("type") == "run.finished"]
                got = digest_of(messages)
                ok = bool(finished) and finished[-1].get("status") == "done" and got == want[(fixture, solver)]
                bad += not ok
                print(f"{'ok' if ok else 'FAIL'}: {name} {fixture} {solver} {how}: {got}"
                      + ("" if ok else f", want {want[(fixture, solver)]}; finished {finished[-1:] or 'never'}"))
    # the kept bench results file: this run's tables, byte for byte
    fixture, name, solver, duration = KEPT
    psf = flow_file(a.work.resolve(), bench, fixture, name, solver, duration)
    made = out / f"{fixture}.pbr"
    why = results_check(made, headless(a.engine, (a.work / name).resolve(), psf, env, made))
    kept = bench / "results" / f"{fixture}.pbr"
    if why is None and not kept.is_file():
        why = f"no kept file: {made} is the one to keep as {kept.relative_to(ROOT)}"
    elif why is None and table_hashes(made) != table_hashes(kept):
        why = f"its tables aren't the kept file's: keep {made} as {kept.relative_to(ROOT)} if they changed on purpose"
    bad += why is not None
    print(f"{'ok' if why is None else 'FAIL'}: {name} {fixture} {solver} {duration:g} s, the kept results file"
          + ("" if why is None else f": {why}"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
