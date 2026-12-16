"""Protocol smoke test for any Paperboat station.

Connects to a running station, checks the handshake, then runs the station's own starter
graph (from graph.load), a graph with an algebraic loop, one with a block the station doesn't have,
and a cancelled run. Every message either way is checked against the protocol's JSON
Schema (schema/paperboat-0.schema.json). Knows no domain, so every station (simulation or
not, any language, the C++ engine) must pass it. Exits non-zero on failure.

    python3 protocol/smoke_test.py --port <port>
    python3 protocol/smoke_test.py --self-test   # its own test, on stations made up here
"""

from __future__ import annotations  # macOS's own python3 is 3.9: `X | None` in a hint stays a string

import argparse
import asyncio
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # beside us, even under -I or PYTHONSAFEPATH
from conformance import Validator, WebSocket as ClientConnection, connect

SCHEMA = json.loads((Path(__file__).parent / "schema" / "paperboat-0.schema.json").read_text())
TO_UI = Validator({**SCHEMA, "$ref": "#/$defs/toUI"})
TO_BACKEND = Validator({**SCHEMA, "$ref": "#/$defs/toStation"})

def check(cond: bool, what: str) -> None:
    if not cond:
        print(f"FAIL: {what}")
        sys.exit(1)


def conforms(validator: Validator, msg: dict, way: str) -> None:
    errors = list(validator.iter_errors(msg))
    check(not errors, f"{way} {msg.get('type')} breaks the schema: " + "; ".join(
        f"{'/'.join(map(str, e.path)) or '(message)'}: {e.message[:120]}" for e in errors[:3]))


async def recv(ws: ClientConnection) -> dict:
    msg = json.loads(await asyncio.wait_for(ws.recv(), timeout=20))
    conforms(TO_UI, msg, "station sent")
    return msg


async def send(ws: ClientConnection, msg: dict, check_schema: bool = True) -> None:
    if check_schema:  # off only to send a deliberately bad message
        conforms(TO_BACKEND, msg, "test would send")
    await ws.send(json.dumps(msg))


def cycle_graph(blocks: list[dict]) -> dict:
    """Two copies of any block with a signal input and output, wired into a loop.

    Step ports are skipped: a loop of steps is a Repeat; a loop of signals is an algebraic loop.
    """
    def signal_ports(ports: list[dict]) -> list[str]:
        return [p["id"] for p in ports if p.get("type", "signal") != "step"]

    # Linked blocks belong to station objects, so they can't be copied freely, and whether one
    # has feedthrough is its object's to say (a Model's feedthrough()), not the catalog's: skip
    # them. Step blocks (even with signal ports) read their inputs after the pass, so they never
    # loop: skip them too. A block without feedthrough (an integrator, a delay) may close a loop
    # without being algebraic: skip it as well.
    def plain(b: dict) -> bool:
        return (not b.get("linked") and b.get("feedthrough", True)
                and all(p.get("type", "signal") != "step" for p in b["inputs"] + b["outputs"]))
    b = next((b for b in blocks if plain(b) and signal_ports(b["inputs"]) and signal_ports(b["outputs"])), None)
    if b is None:
        print("FAIL: catalog has no block with both a signal input and output")
        sys.exit(1)
    i, o = signal_ports(b["inputs"])[0], signal_ports(b["outputs"])[0]
    return {
        "nodes": [{"id": "c1", "type": b["type"], "params": {}}, {"id": "c2", "type": b["type"], "params": {}}],
        "edges": [{"from": ["c1", o], "to": ["c2", i]}, {"from": ["c2", o], "to": ["c1", i]}],
    }


async def run_until_finished(ws: ClientConnection, graph: dict, cancel_after: float | None = None,
                             settings: dict | None = None, check_schema: bool = True) -> list[dict]:
    await send(ws, {"type": "graph.run", "graph": graph, **({"settings": settings} if settings else {})}, check_schema)
    cancelling = None
    if cancel_after is not None:
        async def cancel() -> None:
            await asyncio.sleep(cancel_after)
            await send(ws, {"type": "run.cancel"})
        cancelling = asyncio.create_task(cancel())
    msgs = []
    while True:
        msg = await recv(ws)
        msgs.append(msg)
        if msg["type"] == "run.finished":
            break
    if cancelling:  # a run over before its cancel: the cancel isn't sent, or it would end the next run (#598)
        cancelling.cancel()
        await asyncio.gather(cancelling, return_exceptions=True)
    return msgs


async def main() -> None:
    parser = argparse.ArgumentParser(description="Paperboat protocol smoke test")
    parser.add_argument("--port", type=int, default=51301)
    parser.add_argument("--self-test", action="store_true", help="test the smoke test itself")
    args = parser.parse_args()
    if args.self_test:
        return await self_test()

    async with connect("localhost", args.port) as ws:
        # The handshake, up to graph.load: hello and catalog first, then the scene; a station
        # with variables also sends variables.load and variables.values, in among them, and one with
        # a starter station its station.load: graph.load comes last.
        first = {}
        while "graph.load" not in first:
            msg = await recv(ws)
            check(msg["type"] not in first or msg["type"] == "variables.values", f"{msg['type']} twice in the handshake")
            first[msg["type"]] = msg
        check(list(first)[:2] == ["hello", "catalog"], "hello, then catalog, come first")
        check(set(first) <= {"hello", "catalog", "scene", "variables.load", "variables.values", "station.load", "graph.load"},
              f"unexpected handshake messages: {sorted(set(first))}")
        hello, catalog, loaded = first["hello"], first["catalog"], first["graph.load"]
        scene = first.get("scene", {"type": "missing", "entities": []})
        check(hello["protocol"] == "paperboat/0", "hello")
        check(catalog["type"] == "catalog" and len(catalog["blocks"]) > 0, "catalog")
        # A built-in scene must show something; a graph or web station may have no entities.
        view = hello.get("station", {}).get("view", "scene")
        check(scene["type"] == "scene" and (len(scene["entities"]) > 0 or view != "scene"), "scene")
        check(loaded["type"] == "graph.load" and "nodes" in loaded["graph"], "graph.load")
        blocks = {b["type"]: b for b in catalog["blocks"]}
        starter = loaded["graph"]
        for n in starter["nodes"]:
            check(n["type"] in blocks, f"starter graph uses unknown block {n['type']}")
        monitors = {n["id"] for n in starter["nodes"] if blocks[n["type"]]["kind"] == "monitor"}
        # A descriptor may have no starter graph: then only the handshake and cycle checks run.
        empty = not starter["nodes"]
        if not empty:
            check(len(monitors) > 0, "starter graph has no monitor node")
        print(f"ok  handshake: {hello['engine']}, {len(blocks)} blocks, {len(scene['entities'])} entities, "
              f"starter graph of {len(starter['nodes'])} nodes")

        if catalog.get("objects"):
            station = first.get("station.load", {"type": "missing"})
            check(station["type"] == "station.load", "station.load before graph.load (catalog has objects)")
            ids = {o["id"] for o in station["station"]["objects"]}
            linked = [n["id"] for n in starter["nodes"] if blocks[n["type"]].get("linked")]
            check(all(i in ids for i in linked), "a linked block in the starter graph has no station object")
            print(f"ok  station: {len(ids)} objects, {len(linked)} linked blocks")

        if empty:
            print("--  starter graph is empty: starter run and cancel skipped")
        else:
            await starter_and_cancel(ws, starter, monitors, hello["run"].get("duration", 10.0))

        # An algebraic loop is solved, or (a block with state in it, no single solution)
        # fails naming one of its blocks; either way the run ends.
        msgs = await run_until_finished(ws, cycle_graph(catalog["blocks"]))
        status = msgs[-1]["status"]
        check(status in ("done", "failed"), f"cycle run status {status}")
        if status == "failed":
            check(any(m["type"] == "node.state" and m["node"] in ("c1", "c2") and m["state"] == "failed" for m in msgs),
                  "failed algebraic loop names none of its blocks")
        print(f"ok  algebraic loop {'solved' if status == 'done' else 'rejected, block named'}")

        # A block the station doesn't have (an old graph, another station's): the run fails
        # and names it, so the UI can mark it.
        lost = {"nodes": [{"id": "lost-1", "type": "no-such-block-type", "params": {"k": 2}}], "edges": []}
        msgs = await run_until_finished(ws, lost)
        check(msgs[-1]["status"] == "failed", f"unknown block run status {msgs[-1]['status']}")
        check(any(m["type"] == "node.state" and m["node"] == "lost-1" and m["state"] == "failed" for m in msgs),
              "unknown block not reported as node.state failed")
        print("ok  unknown block named")

    print("PASS")


async def starter_and_cancel(ws: ClientConnection, starter: dict, monitors: set[str], duration: float = 10.0) -> None:
    """Run the starter graph to the end, then again with a cancel."""
    infinite = duration <= 0
    run_settings = {"duration": 0.5, "speed": 0} if infinite else None
    msgs = await run_until_finished(ws, starter, settings=run_settings)
    # Samples come one per message, or several in one `signals` batch when they come faster than every 30 ms.
    samples = [s for m in msgs for s in (m["list"] if m["type"] == "signals" else [m] if m["type"] == "signal" else [])]
    signals = [s for s in samples if s["node"] in monitors]
    scene_updates = [m for m in msgs if m["type"] in ("scene", "scene.patch")]
    progress = max((m["fraction"] for m in msgs if m["type"] == "run.progress"), default=0)
    errors = [m for m in msgs if "error" in m["type"] or m.get("level") == "error" or m.get("error")]
    check(msgs[-1]["status"] == "done",
          f"starter run status {msgs[-1]['status']}: " + "; ".join(json.dumps(m)[:300] for m in (errors or msgs[-1:])))
    check({m["node"] for m in signals} == monitors, "not every monitor node got signals")
    check(len(scene_updates) >= 1, "run never updated the scene")
    if not infinite:
        check(progress >= 0.99, f"progress only reached {progress}")
    print(f"ok  starter run: {len(signals)} signals, {len(scene_updates)} scene updates, progress {progress:.2f}")

    msgs = await run_until_finished(ws, starter, cancel_after=0.5)
    # A one-shot station may finish before the cancel arrives; that is fine.
    status = msgs[-1]["status"]
    check(status in ("cancelled", "done"), f"cancel run status {status}")
    print("ok  cancel" if status == "cancelled" else "ok  cancel (run finished first)")

    # The UI may change a run's length and speed; a bad value fails the run, not the station.
    msgs = await run_until_finished(ws, starter, settings={"duration": 0.1, "speed": 0})
    check(msgs[-1]["status"] == "done", f"run with settings: status {msgs[-1]['status']}")
    msgs = await run_until_finished(ws, starter, settings={"dt": 0}, check_schema=False)
    check(msgs[-1]["status"] == "failed", "a run with dt = 0 did not fail")
    print("ok  run settings")


class FakeStation:
    """A healthy station, as a WebSocket to it: a run whose settings ask for 0.1 s takes 0.8 s, so a cancel meant for the
    run before it would end it; the run before that one takes `cancelled_run` s; the rest end at once."""

    def __init__(self, cancelled_run: float):
        self.cancelled_run, self.runs, self.cancels = cancelled_run, 0, 0
        self.sent: asyncio.Queue[str] = asyncio.Queue()
        self.stop: asyncio.Event | None = None  # the run under way's
        self.running: asyncio.Task | None = None

    async def recv(self) -> str:
        return await self.sent.get()

    async def send(self, text: str) -> None:
        msg = json.loads(text)
        if msg["type"] == "graph.run":
            self.runs += 1
            settings = msg.get("settings", {})
            seconds = self.cancelled_run if self.runs == 2 else 0.8 if settings.get("duration") == 0.1 else 0
            self.running = asyncio.create_task(self.run(f"run-{self.runs}", seconds, "failed" if settings.get("dt") == 0 else "done"))
        elif msg["type"] == "run.cancel":
            self.cancels += 1
            if self.stop:
                self.stop.set()

    async def run(self, run: str, seconds: float, status: str) -> None:
        self.stop = asyncio.Event()
        for msg in ({"type": "run.started", "run": run}, {"type": "signal", "node": "scope", "t": 0, "v": 1},
                    {"type": "scene.patch", "entities": []}, {"type": "run.progress", "run": run, "fraction": 1}):
            self.sent.put_nowait(json.dumps(msg))
        if seconds:
            try:
                await asyncio.wait_for(self.stop.wait(), seconds)
                status = "cancelled"
            except asyncio.TimeoutError:
                pass
        self.stop = None
        self.sent.put_nowait(json.dumps({"type": "run.finished", "run": run, "status": status}))


async def self_test() -> None:
    starter = {"nodes": [{"id": "scope", "type": "scope", "params": {}}], "edges": []}
    # a run over before its cancel: none is sent, so the next run ends on its own (#598)
    at_once = FakeStation(0)
    await starter_and_cancel(at_once, starter, {"scope"})
    check(at_once.cancels == 0, f"a run that had ended was cancelled {at_once.cancels} times")
    # one that is still going: cancelled, once
    going = FakeStation(5)
    await starter_and_cancel(going, starter, {"scope"})
    check(going.cancels == 1, f"a run under way was cancelled {going.cancels} times")
    print("self-test: ok")


if __name__ == "__main__":
    asyncio.run(main())
