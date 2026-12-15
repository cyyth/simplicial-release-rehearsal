"""Golden results for every example station: run each one's starter headless (`--run`) and
compare what it reports with the expected.json next to it.

The examples exist to prove the framework, so a framework change that alters any
example's result fails here. Every message is also checked against the protocol schema.

    python3 protocol/golden.py                 # every example with an expected.json
    python3 protocol/golden.py parts-cpp       # some of them
    python3 protocol/golden.py --examples DIR  # default: $PAPERBOAT_EXAMPLES_DIR, else ../paperboat-examples
                                               # (a checkout of it means its simplicial/ folder)
    python3 protocol/golden.py DIR --command '["paperboat-station", "--module", …]'
                                               # a C++ station run as given (simplicial check: its module in
                                               # the station host, as it starts), not its build/<run>

expected.json: {"run": "build/paperboat-parts" | "station.py" | "station.jl", "status": "done",
                "signals": {"node": value | [value, tolerance]},   # the node's last number
                "logs": ["text a log line contains", …]}
C++ examples must be built first (npm run station:<name> builds them; or cmake). Julia and Python
ones run through the engine ($PAPERBOAT_ENGINE, else engine/build/tools/simplicial-engine) and paperboatd.
"""

from __future__ import annotations  # macOS's own python3 is 3.9: `X | None` in a hint stays a string

import json
import os
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # beside us, even under -I or PYTHONSAFEPATH
from conformance import Validator


ROOT = Path(__file__).resolve().parent.parent
# The paperboat-examples repo: --examples DIR, else $PAPERBOAT_EXAMPLES_DIR, else a checkout next to this one.
EXAMPLES = Path(os.environ.get("PAPERBOAT_EXAMPLES_DIR") or ROOT.parent / "paperboat-examples")


def stations_of(p: Path) -> Path:
    """paperboat-examples groups its examples by app: Simplicial's stations are in simplicial/."""
    return p / "simplicial" if any((p / "simplicial").glob("*/station.toml")) else p


SCHEMA = json.loads((ROOT / "protocol" / "schema" / "paperboat-0.schema.json").read_text())
TO_UI = Validator(SCHEMA)


def run(example: Path, expected: dict, command: list[str] | None = None) -> list[str]:
    target = expected.get("run")
    if not target and (example / "station.toml").exists():
        try:
            try:
                import tomllib
            except ImportError:
                try:
                    import tomli as tomllib
                except ImportError:  # macOS's own python3 (3.9): its pip carries tomli
                    from pip._vendor import tomli as tomllib
            data = tomllib.loads((example / "station.toml").read_text(encoding="utf-8"))
            target = data.get("station", {}).get("run")
        except Exception:
            pass
    if command:
        cmd, env = [*command, "--run"], os.environ
        if "duration" in expected:
            cmd += ["--duration", str(expected["duration"])]
    elif not target:
        return ["no run target specified in expected.json or station.toml"]
    elif target.endswith((".py", ".jl")):
        # A Julia or Python station: the engine serves it, its code in a runtime from paperboatd.
        engine = os.environ.get("PAPERBOAT_ENGINE") or next(
            (str(p) for p in (ROOT / "engine" / "build" / "tools" / "simplicial-engine", ROOT / "bin" / "simplicial-engine") if p.exists()),
            "simplicial-engine")
        cmd, env = [engine, "host", str(example), "--run"], os.environ
        if "duration" in expected:
            cmd += ["--duration", str(expected["duration"])]
    else:
        if os.name == "nt" and not Path(target).suffix:  # a C++ station's run names it without .exe
            target += ".exe"
        if not (example / target).exists():
            return [f"not built: {target}"]
        cmd, env = [str(example / target), "--run"], os.environ
        if "duration" in expected:
            cmd += ["--duration", str(expected["duration"])]
    proc = subprocess.run(cmd, cwd=example, env=env, capture_output=True, text=True, timeout=300)
    msgs, problems = [], []
    for line in proc.stdout.splitlines():
        if not line.startswith("{"):
            continue
        msg = json.loads(line)
        msgs.append(msg)
        for err in TO_UI.iter_errors(msg):
            problems.append(f"{msg.get('type')} breaks the schema: {err.message[:120]}")
    if not msgs or msgs[-1].get("type") != "run.finished":
        return problems + [f"no run.finished (exit {proc.returncode}): {proc.stderr.strip()[-300:]}"]

    status = msgs[-1]["status"]
    if status != expected.get("status", "done"):
        errors = [m["text"] for m in msgs if m["type"] == "log" and m["level"] == "error"]
        problems.append(f"status {status}, expected {expected.get('status', 'done')}: {errors}")
    last = {}
    for m in msgs:
        if m["type"] == "signal" and isinstance(m["v"], (int, float)):
            last[m["node"]] = m["v"]
    for node, want in expected.get("signals", {}).items():
        value, tol = (want[0], want[1]) if isinstance(want, list) else (want, 1e-9)
        if node not in last:
            problems.append(f"no signal from {node}")
        elif abs(last[node] - value) > tol:
            problems.append(f"{node} = {last[node]:.6g}, expected {value:.6g} ± {tol:g}")
    logs = [m["text"] for m in msgs if m["type"] == "log"]
    for text in expected.get("logs", []):
        if not any(text in line for line in logs):
            problems.append(f"no log line contains {text!r} (last: {logs[-1:]})")
    return problems


def main() -> None:
    global EXAMPLES
    args = sys.argv[1:]
    command = None
    if "--command" in args:
        i = args.index("--command")
        command = json.loads(args[i + 1])
        if not isinstance(command, list) or not command or not all(isinstance(a, str) for a in command):
            sys.exit("--command takes a JSON list of strings: the program and its arguments")
        args = args[:i] + args[i + 2:]
    if "--examples" in args:
        i = args.index("--examples")
        EXAMPLES = Path(args[i + 1]).resolve()
        args = args[:i] + args[i + 2:]
    EXAMPLES = stations_of(EXAMPLES)
    names = args or sorted(p.parent.name for p in EXAMPLES.glob("*/expected.json"))
    if not names:
        sys.exit(f"no stations with an expected.json in {EXAMPLES} (pass --examples DIR)")
    failed = 0
    for name in names:
        p = Path(name)
        if p.is_dir() and (p / "expected.json").exists():
            example = p.resolve()
            display_name = example.name
        else:
            example = EXAMPLES / name
            display_name = name
        if not (example / "expected.json").exists():
            print(f"FAIL {display_name}\n      expected.json not found in {example}", flush=True)
            failed += 1
            continue
        expected = json.loads((example / "expected.json").read_text())
        problems = run(example, expected, command)
        print(f"{'ok  ' if not problems else 'FAIL'} {display_name}" + "".join(f"\n      {p}" for p in problems), flush=True)
        failed += bool(problems)
    print("PASS" if not failed else f"{failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
