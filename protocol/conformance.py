"""What smoke_test.py and golden.py need beyond the standard library, written with it (#57):
a JSON Schema validator for the keywords paperboat-0.schema.json uses, and a WebSocket client.
So `paperboat check` runs on any host with a python3, no packages installed.

    python3 protocol/conformance.py   # self-check
"""

import asyncio
import base64
import hashlib
import json
import os
import re
import struct
from typing import Any, Iterator

_TYPES = {
    "object": lambda v: isinstance(v, dict),
    "array": lambda v: isinstance(v, list),
    "string": lambda v: isinstance(v, str),
    "boolean": lambda v: isinstance(v, bool),
    "null": lambda v: v is None,
    "number": lambda v: isinstance(v, (int, float)) and not isinstance(v, bool),
    "integer": lambda v: (isinstance(v, int) and not isinstance(v, bool)) or (isinstance(v, float) and v.is_integer()),
}
_NOTES = {"description", "title", "$schema", "$id", "$defs", "$comment", "default", "examples", "else"}


def _same(a: Any, b: Any) -> bool:
    """JSON equality: 1 == 1.0, but true is not 1."""
    if isinstance(a, bool) or isinstance(b, bool):
        return type(a) is type(b) and a == b
    if isinstance(a, dict) and isinstance(b, dict):
        return a.keys() == b.keys() and all(_same(a[k], b[k]) for k in a)
    if isinstance(a, list) and isinstance(b, list):
        return len(a) == len(b) and all(map(_same, a, b))
    return a == b


class SchemaError:
    def __init__(self, path: list, message: str):
        self.path, self.message = path, message


class Validator:
    """Draft 2020-12, for the keywords this protocol's schema uses. Any other keyword raises
    here, so a schema that grows one fails loudly instead of passing everything."""

    KEYWORDS = {"type", "$ref", "properties", "additionalProperties", "required", "const", "enum", "items",
                "minItems", "maxItems", "uniqueItems", "minimum", "maximum", "exclusiveMinimum",
                "exclusiveMaximum", "minLength", "pattern", "if", "then", "oneOf", "anyOf", "allOf"}

    def __init__(self, schema: dict):
        self.schema = schema
        self._check(schema)

    def _check(self, s: Any, where: str = "#") -> None:
        if isinstance(s, bool):
            return
        unknown = set(s) - self.KEYWORDS - _NOTES
        if unknown:
            raise ValueError(f"schema keyword(s) {sorted(unknown)} at {where} not supported by conformance.py")
        for k in ("additionalProperties", "items", "if", "then", "else"):
            if k in s:
                self._check(s[k], f"{where}/{k}")
        for k in ("properties", "$defs"):
            for name, sub in s.get(k, {}).items():
                self._check(sub, f"{where}/{k}/{name}")
        for k in ("oneOf", "anyOf", "allOf"):
            for i, sub in enumerate(s.get(k, [])):
                self._check(sub, f"{where}/{k}/{i}")

    def _resolve(self, ref: str) -> Any:
        if not ref.startswith("#"):
            raise ValueError(f"only local $refs are supported: {ref}")
        node = self.schema
        for part in filter(None, ref[1:].split("/")):
            node = node[part.replace("~1", "/").replace("~0", "~")]
        return node

    def is_valid(self, v: Any, s: Any = None) -> bool:
        return next(self._errors(v, self.schema if s is None else s, []), None) is None

    def iter_errors(self, v: Any) -> Iterator[SchemaError]:
        return self._errors(v, self.schema, [])

    def _errors(self, v: Any, s: Any, path: list) -> Iterator[SchemaError]:
        if s is True:
            return
        if s is False:
            yield SchemaError(path, f"{json.dumps(v)[:60]} is not allowed")
            return
        if "$ref" in s:
            yield from self._errors(v, self._resolve(s["$ref"]), path)
        if "type" in s:
            types = s["type"] if isinstance(s["type"], list) else [s["type"]]
            if not any(_TYPES[t](v) for t in types):
                yield SchemaError(path, f"{json.dumps(v)[:60]} is not of type {', '.join(map(repr, types))}")
                return
        if "const" in s and not _same(v, s["const"]):
            yield SchemaError(path, f"{s['const']!r} was expected")
        if "enum" in s and not any(_same(v, e) for e in s["enum"]):
            yield SchemaError(path, f"{json.dumps(v)[:60]} is not one of {s['enum']!r}")
        if _TYPES["number"](v):
            for k, bad in (("minimum", lambda b: v < b), ("maximum", lambda b: v > b),
                           ("exclusiveMinimum", lambda b: v <= b), ("exclusiveMaximum", lambda b: v >= b)):
                if k in s and bad(s[k]):
                    yield SchemaError(path, f"{v} breaks {k} {s[k]}")
        if isinstance(v, str):
            if "minLength" in s and len(v) < s["minLength"]:
                yield SchemaError(path, f"{v!r} is shorter than {s['minLength']}")
            if "pattern" in s and not re.search(s["pattern"], v):
                yield SchemaError(path, f"{v!r} does not match {s['pattern']!r}")
        if isinstance(v, list):
            if "minItems" in s and len(v) < s["minItems"]:
                yield SchemaError(path, f"{json.dumps(v)[:60]} has fewer than {s['minItems']} items")
            if "maxItems" in s and len(v) > s["maxItems"]:
                yield SchemaError(path, f"{json.dumps(v)[:60]} has more than {s['maxItems']} items")
            if s.get("uniqueItems") and any(_same(a, b) for i, a in enumerate(v) for b in v[i + 1:]):
                yield SchemaError(path, f"{json.dumps(v)[:60]} has non-unique elements")
            if "items" in s:
                for i, item in enumerate(v):
                    yield from self._errors(item, s["items"], path + [i])
        if isinstance(v, dict):
            for k in s.get("required", []):
                if k not in v:
                    yield SchemaError(path, f"{k!r} is a required property")
            props = s.get("properties", {})
            for k, item in v.items():
                if k in props:
                    yield from self._errors(item, props[k], path + [k])
                elif "additionalProperties" in s:
                    if s["additionalProperties"] is False:
                        yield SchemaError(path, f"additional property {k!r} is not allowed")
                    else:
                        yield from self._errors(item, s["additionalProperties"], path + [k])
        if "if" in s:
            branch = "then" if self.is_valid(v, s["if"]) else "else"
            if branch in s:
                yield from self._errors(v, s[branch], path)
        for sub in s.get("allOf", []):
            yield from self._errors(v, sub, path)
        if "anyOf" in s and not any(self.is_valid(v, sub) for sub in s["anyOf"]):
            yield SchemaError(path, f"{json.dumps(v)[:60]} is not valid under any of the given schemas")
        if "oneOf" in s:
            n = sum(self.is_valid(v, sub) for sub in s["oneOf"])
            if n != 1:
                yield SchemaError(path, f"{json.dumps(v)[:60]} is valid under {n} of the oneOf schemas, not exactly one")


class WebSocket:
    """A client for text frames (RFC 6455), enough to talk to a station: no extensions, no TLS."""

    def __init__(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter):
        self._r, self._w = reader, writer

    async def send(self, text: str) -> None:
        await self._frame(0x1, text.encode())

    async def _frame(self, op: int, data: bytes) -> None:
        n = len(data)
        head = bytes([0x80 | op]) + (bytes([0x80 | n]) if n < 126 else
                                     struct.pack("!BH", 0x80 | 126, n) if n < 65536 else struct.pack("!BQ", 0x80 | 127, n))
        mask = os.urandom(4)
        self._w.write(head + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))
        await self._w.drain()

    async def recv(self) -> str:
        parts: list[bytes] = []
        while True:
            b0, b1 = await self._r.readexactly(2)
            n = b1 & 0x7F
            if n == 126:
                (n,) = struct.unpack("!H", await self._r.readexactly(2))
            elif n == 127:
                (n,) = struct.unpack("!Q", await self._r.readexactly(8))
            data = await self._r.readexactly(n)  # a server never masks
            op = b0 & 0x0F
            if b0 & 0x70:
                raise ConnectionError(f"station sent a frame with RSV bits set (0x{b0:02x}): no extension was agreed")
            if op == 0x8:
                code = struct.unpack("!H", data[:2])[0] if len(data) >= 2 else "none"
                raise ConnectionError(f"station closed the connection (code {code}): {data[2:].decode(errors='replace')}")
            if op == 0x9:
                await self._frame(0xA, data)
            elif op in (0x0, 0x1, 0x2):
                if (op == 0x0) != bool(parts):  # a continuation needs a message to continue; a new one must not interrupt
                    raise ConnectionError("station sent a continuation frame with no message before it" if op == 0x0
                                          else "station started a new message inside a fragmented one")
                parts.append(data)
                if b0 & 0x80:
                    return b"".join(parts).decode()

    async def close(self) -> None:
        try:
            await self._frame(0x8, struct.pack("!H", 1000))
        except (ConnectionError, OSError):
            pass
        self._w.close()


class connect:
    """`async with connect(host, port) as ws`: open a WebSocket to ws://host:port/."""

    def __init__(self, host: str, port: int):
        self.host, self.port = host, port

    async def __aenter__(self) -> WebSocket:
        reader, writer = await asyncio.open_connection(self.host, self.port, limit=2**26)
        key = base64.b64encode(os.urandom(16)).decode()
        writer.write((f"GET / HTTP/1.1\r\nHost: {self.host}:{self.port}\r\nUpgrade: websocket\r\n"
                      f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
        head = (await reader.readuntil(b"\r\n\r\n")).decode(errors="replace")
        if not head.startswith("HTTP/1.1 101"):
            writer.close()
            raise ConnectionError(f"no WebSocket upgrade: {head.splitlines()[0] if head else '(nothing)'}")
        accept = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        if not re.search(rf"^sec-websocket-accept:[ \t]*{re.escape(accept)}[ \t]*\r?$", head, re.I | re.M):
            writer.close()
            raise ConnectionError("bad or missing Sec-WebSocket-Accept in the upgrade")
        self.ws = WebSocket(reader, writer)
        return self.ws

    async def __aexit__(self, *exc: object) -> None:
        await self.ws.close()


def _self_check() -> None:
    from pathlib import Path
    schema = json.loads((Path(__file__).parent / "schema" / "paperboat-0.schema.json").read_text())
    to_ui = Validator({**schema, "$ref": "#/$defs/toUI"})
    to_station = Validator({**schema, "$ref": "#/$defs/toStation"})
    assert to_station.is_valid({"type": "run.cancel"})
    graph = {"nodes": [], "edges": []}
    assert to_station.is_valid({"type": "graph.run", "graph": graph, "flow_file": "/work/flow.psf"})
    assert to_station.is_valid({"type": "analysis.request", "graph": graph, "id": "a", "analysis": "linear",
                                "inputs": [], "outputs": [], "flow_file": "/work/flow.psf"})
    assert not to_station.is_valid({"type": "graph.run", "graph": graph, "flow_file": 1})
    assert not to_station.is_valid({"type": "no.such.message"})
    assert not to_ui.is_valid({"type": "run.finished"})  # no status
    assert not to_station.is_valid({"type": "graph.run", "graph": {"nodes": [], "edges": []}, "settings": {"dt": 0}})
    v = Validator({"type": "object", "properties": {"n": {"type": "integer", "minimum": 0}},
                   "required": ["n"], "additionalProperties": False})
    assert v.is_valid({"n": 1}) and v.is_valid({"n": 2.0})
    assert not v.is_valid({"n": True}) and not v.is_valid({"n": -1}) and not v.is_valid({"n": 1, "x": 0})
    assert [e.path for e in Validator({"items": {"type": "string"}}).iter_errors(["a", 1])] == [[1]]
    try:
        Validator({"format": "uri"})
        raise AssertionError("an unknown keyword passed")
    except ValueError:
        pass

    def accept_of(request: bytes) -> bytes:
        key = re.search(rb"Sec-WebSocket-Key: (\S+)", request).group(1)
        return base64.b64encode(hashlib.sha1(key + b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest())

    async def against(reply: bytes, accept: bool = True) -> str:
        """Connect to a server that answers the upgrade, then sends `reply`; what recv() gives or raises."""
        async def serve(r: asyncio.StreamReader, w: asyncio.StreamWriter) -> None:
            request = await r.readuntil(b"\r\n\r\n")
            w.write(b"HTTP/1.1 101 Switching Protocols\r\nSec-WebSocket-Accept: " +
                    (accept_of(request) if accept else b"bm90IHRoZSByaWdodCBrZXk=") + b"\r\n\r\n" + reply)
            await w.drain()
            await r.read()
        server = await asyncio.start_server(serve, "127.0.0.1", 0)
        try:
            async with connect("127.0.0.1", server.sockets[0].getsockname()[1]) as ws:
                return await ws.recv()
        except ConnectionError as e:
            return f"error: {e}"
        finally:
            server.close()

    async def echo() -> None:
        async def serve(r: asyncio.StreamReader, w: asyncio.StreamWriter) -> None:
            request = await r.readuntil(b"\r\n\r\n")
            w.write(b"HTTP/1.1 101 Switching Protocols\r\nSec-WebSocket-Accept: " + accept_of(request) + b"\r\n\r\n")
            b0, b1 = await r.readexactly(2)
            n = b1 & 0x7F
            if n == 126:
                (n,) = struct.unpack("!H", await r.readexactly(2))
            mask, data = await r.readexactly(4), await r.readexactly(n)
            text = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
            half = len(text) // 2  # back in two fragments, a ping between them
            w.write(bytes([0x01, 126]) + struct.pack("!H", half) + text[:half] + bytes([0x89, 0]) +
                    bytes([0x80, 126]) + struct.pack("!H", len(text) - half) + text[half:])
            await w.drain()
            await r.read()
        server = await asyncio.start_server(serve, "127.0.0.1", 0)
        port = server.sockets[0].getsockname()[1]
        async with connect("127.0.0.1", port) as ws:
            await ws.send("x" * 1000)
            assert await ws.recv() == "x" * 1000
        server.close()
    asyncio.run(echo())
    run = asyncio.run
    assert run(against(bytes([0x81, 2]) + b"hi")) == "hi"
    assert "Sec-WebSocket-Accept" in run(against(bytes([0x81, 2]) + b"hi", accept=False))
    assert "RSV" in run(against(bytes([0xC1, 2]) + b"hi"))  # RSV1: a compressed frame nobody agreed to
    assert "no message before it" in run(against(bytes([0x80, 2]) + b"hi"))
    assert "inside a fragmented" in run(against(bytes([0x01, 1]) + b"h" + bytes([0x81, 1]) + b"i"))
    assert "code 1011" in run(against(bytes([0x88, 6]) + struct.pack("!H", 1011) + b"oops"))
    print("ok")


if __name__ == "__main__":
    _self_check()
