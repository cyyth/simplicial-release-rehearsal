#!/usr/bin/env python3
"""Packaging tool for Paperboat station packages (.pst).

Packs a verified station directory into a reproducible zip archive with PACKAGE.json
and file integrity hashes, excluding build artifacts and ignore patterns.
Unpacks and verifies file hashes.
"""

from __future__ import annotations

import argparse
import contextlib
import fnmatch
import hashlib
import json
import os
import shutil
import subprocess
import sys
import filecmp
import tempfile
import uuid
import zipfile
from pathlib import Path


def toml_loads(text: str) -> dict:
    """A TOML document as a dict: Python 3.11's tomllib, else tomli. macOS's own python3 is 3.9 with neither installed,
    but its pip carries tomli, so a station.toml is read there too (else a hub found no .pst and pack refused)."""
    try:
        import tomllib
    except ImportError:
        try:
            import tomli as tomllib
        except ImportError:
            from pip._vendor import tomli as tomllib
    return tomllib.loads(text)

DEFAULT_IGNORES = [
    "build",
    "build/*",
    "build/**",
    "build-wasm",
    "build-wasm/**",
    "station.wasm.json",
    "cmake-build-*",
    "cmake-build-*/**",
    ".paperboat-build.stamp",
    ".pst-stamp.json",
    "__pycache__",
    "__pycache__/*",
    "__pycache__/**",
    "*.pyc",
    "*.pyo",
    ".venv",
    ".venv/**",
    ".julia",
    ".julia/**",
    "venv",
    "venv/**",
    ".git",
    ".git/**",
    ".DS_Store",
    "Thumbs.db",
    "*.o",
    "*.a",
    "*.so",
    "*.dylib",
    "*.dll",
    "*.pst",
    "*.paperboat-pkg",
    "*.insyncdl",
    ".~*",
]


def load_ignore_patterns(station_dir: Path) -> list[str]:
    patterns = list(DEFAULT_IGNORES)
    ignore_file = station_dir / ".paperboatignore"
    if ignore_file.is_file():
        for line in ignore_file.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if line and not line.startswith("#"):
                patterns.append(line)
    return patterns


def is_ignored(rel_path: str, patterns: list[str]) -> bool:
    norm = rel_path.replace("\\", "/")
    parts = norm.split("/")
    for pat in patterns:
        pat_norm = pat.replace("\\", "/")
        if pat_norm.endswith("/"):
            dir_pat = pat_norm.rstrip("/")
            if any(fnmatch.fnmatch(p, dir_pat) for p in parts[:-1]):
                return True
        if fnmatch.fnmatch(norm, pat_norm) or any(fnmatch.fnmatch(p, pat_norm) for p in parts):
            return True
        if fnmatch.fnmatch(norm, pat_norm + "/*") or fnmatch.fnmatch(norm, pat_norm + "/**"):
            return True
    return False


# In an unpacked station: the .pst it came from (sha256, name, version), so the same .pst isn't unpacked again.
STAMP = ".pst-stamp.json"

# The most a .pst may unpack to (its entries' file_size summed): a zip bomb stops before a byte is written.
MAX_UNPACK_BYTES = 8 << 30


def progress(done: int, total: int, nbytes: int) -> None:
    """One NDJSON progress line on stderr; `paperboat pack|unpack --json-stream` forwards it."""
    print(json.dumps({"files": done, "total": total, "bytes": nbytes}), file=sys.stderr, flush=True)


def read_only(path: Path) -> bool:
    """A file that may not be written over: no write bit at all (to the administrator too), or not this user's."""
    return path.is_file() and (not path.stat().st_mode & 0o222 or not os.access(path, os.W_OK))


def refused_read_only(path: str) -> dict:
    # simplicial.msg.file-read-only's words (web/src/messages.ts)
    return {"ok": False, "error": f"{path} is read-only: pick another name, or make it writable first"}


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while chunk := f.read(65536):
            h.update(chunk)
    return h.hexdigest()


def walk_files(top: Path, base: Path, patterns: list[str]) -> dict[str, Path]:
    """Every file under `top` not ignored, keyed by its archive path (relative to `base`)."""
    found = {}
    for root, dirs, files in os.walk(top):
        rel_root = os.path.relpath(root, base)
        if rel_root != "." and is_ignored(rel_root, patterns):
            dirs[:] = []
            continue
        dirs[:] = [d for d in dirs if not is_ignored(os.path.join(rel_root, d) if rel_root != "." else d, patterns)]
        for file in files:
            rel_norm = (os.path.join(rel_root, file) if rel_root != "." else file).replace("\\", "/")
            full_path = Path(root) / file
            if not is_ignored(rel_norm, patterns) and full_path.is_file():
                found[rel_norm] = full_path
    return found


def bundle_deps(station_dir: Path, tmp: Path) -> dict[str, Path] | str:
    """The environment a station's lockfile names, for an offline install (#322): Python wheels
    built into wheels/ (what `paperboat deps install` installs from), or the Julia depot .julia/."""
    if (station_dir / "Project.toml").is_file():
        depot = station_dir / ".julia"
        if not depot.is_dir():
            return "no .julia depot to bundle: run `paperboat deps install` first"
        return walk_files(depot, station_dir, [])
    reqs = station_dir / "requirements.txt"
    if reqs.is_file() or (station_dir / "pyproject.toml").is_file():
        wheels = tmp / "wheels"
        what = ["-r", str(reqs)] if reqs.is_file() else [str(station_dir)]
        proc = subprocess.run(
            [sys.executable, "-m", "pip", "wheel", "--disable-pip-version-check", "-q", "-w", str(wheels), *what],
            capture_output=True,
            text=True,
        )
        if proc.returncode != 0:
            return f"pip wheel failed: {proc.stderr.strip() or proc.stdout.strip()}"
        return walk_files(wheels, tmp, []) if wheels.is_dir() else {}
    return "no requirements.txt, pyproject.toml or Project.toml to bundle"


# A station's module (#256): station.wasm, where scripts/build_station_module.sh puts it or at the station's top, with
# what its build wrote beside it (station.wasm.json: the ABI it exports, the toolchain and engine it was built with,
# the hash of the sources it was built from, and its own sha256).
MODULE = "station.wasm"
MODULE_PLACES = (MODULE, f"build-wasm/{MODULE}")
# The oldest station ABI pack takes (at most PB_SYSTEM_ABI, engine/core/include/paperboat/system.h): a module for an
# older ABI is built again. 2: Paperboat's station host runs a module through ABI 2's page calls (paperboat#301), and
# its pinned build image (0.4.0-dev-r1, paperboat#426) builds ABI 2, so an ABI 1 module is never packed.
SYSTEM_ABI = 2
# The ABI Paperboat's station host runs (paperboat-station, paperboat#301): what a station's start needs of its module.
HOST_ABI = 2


def module_sources(station_dir: Path, toolkits: list[dict] | tuple = ()) -> str | None:
    """The hash of what a station's module is built from: main.cpp and every file under domain/. sha256 of one line
    "<path> <sha256 of the file>\n" per file, sorted by path ('/'-separated), then one line
    "toolkit/<name> <version> <sources>\n" per toolkit it links (paperboat#392: `toolkits`, module_toolkits()), sorted by
    name. engine/cmake/station_module_about.cmake computes the same when the module is built. None without a main.cpp."""
    if not (station_dir / "main.cpp").is_file():
        return None
    files = ["main.cpp"]
    domain = station_dir / "domain"
    if domain.is_dir():
        files += [f.relative_to(station_dir).as_posix() for f in domain.rglob("*") if f.is_file()]
    lines = "".join(f"{rel} {sha256_file(station_dir / rel)}\n" for rel in sorted(files))
    lines += "".join(f"toolkit/{t['name']} {t['version']} {t['sources']}\n" for t in sorted(toolkits, key=lambda t: t["name"]))
    return hashlib.sha256(lines.encode("utf-8")).hexdigest()


def valid_toolkits(value) -> bool:
    """A list of {"name", "version", "sources"} strings, as station.wasm.json and paperboat give the toolkits."""
    return isinstance(value, list) and all(
        isinstance(t, dict) and all(isinstance(t.get(k), str) and " " not in t[k] and t[k] for k in ("name", "version", "sources"))
        for t in value)


def module_toolkits(station_dir: Path, built: dict) -> tuple[list[dict], str] | str:
    """The toolkits a module of this station links now (paperboat#392), each {"name", "version", "sources"}, and the
    digest of the build image that builds it now ("" when Paperboat doesn't say: 0.5.0): what
    `paperboat module toolkits <station> --json` says, the build image's copy of each or an installed one, so a newer
    image or installing or updating a toolkit makes the module stale. A Paperboat without that command (or none here):
    those the module says it was built with (`built`, its station.wasm.json), so only the station's own files count.
    An error (paperboat's) as text."""
    fallback = built.get("toolkits", [])
    fallback = (fallback if valid_toolkits(fallback) else [], "")
    try:
        proc = subprocess.run([paperboat_cli(), "module", "toolkits", str(station_dir), "--json"], capture_output=True,
                              text=True, errors="replace", timeout=60)
    except (OSError, subprocess.TimeoutExpired):
        return fallback
    try:
        said = json.loads(proc.stdout)
    except ValueError:
        said = None
    if isinstance(said, dict) and proc.returncode == 0 and valid_toolkits(said.get("toolkits")):
        digest = said.get("build_digest")
        return said["toolkits"], digest if isinstance(digest, str) else ""
    error = said.get("error") if isinstance(said, dict) else None
    if not isinstance(error, str) or error.startswith("no command"):
        return fallback
    return error


def cmd_toolkits(station_dir: Path) -> dict:
    """Whether a C++ station's module can link the optional toolkits it needs (paperboat#392): {"ok": true, "missing":
    [names]}, the toolkits Paperboat's build image doesn't carry (`paperboat module toolkits <station> --json`); with
    "unknown": true when this Paperboat can't say (no such command, or it didn't answer): its image links none; and
    "absent": the paperboat it would ask when there is none to run. A station missing one starts natively, and its page
    says why (the start, StationManager)."""
    cli = paperboat_cli()
    try:
        proc = subprocess.run([cli, "module", "toolkits", str(station_dir), "--json"], capture_output=True,
                              text=True, errors="replace", timeout=60)
    except subprocess.TimeoutExpired:
        return {"ok": True, "missing": [], "unknown": True}
    except OSError:
        return {"ok": True, "missing": [], "unknown": True, "absent": cli}
    try:
        said = json.loads(proc.stdout)
    except ValueError:
        said = None
    if isinstance(said, dict) and proc.returncode == 0 and isinstance(said.get("missing", []), list):
        return {"ok": True, "missing": [m for m in said.get("missing", []) if isinstance(m, str)],
                "toolkits": [t["name"] for t in said.get("toolkits", []) if isinstance(t, dict) and isinstance(t.get("name"), str)]}
    error = said.get("error") if isinstance(said, dict) else None
    if not isinstance(error, str) or error.startswith("no command"):
        return {"ok": True, "missing": [], "unknown": True}
    return {"ok": False, "error": error}


def find_module(station_dir: Path, min_abi: int | None = None, out: Path | None = None,
                any_image: bool = False) -> tuple[Path, dict] | str | None:
    """The station's module and its PACKAGE.json entry (without sha256), an error, or None when it has none. The first
    good one of `out` (where a read-only station's module is built: its folder in the cache) and MODULE_PLACES: a stale
    one at the root (from an unpacked .pst) never hides the one a build just wrote to build-wasm/; with none good, the
    first one's error."""
    error = None
    for rel in ([out / MODULE] if out else []) + list(MODULE_PLACES):  # station_dir / an absolute path is that path
        found = check_module(station_dir, rel, min_abi, any_image)
        if isinstance(found, tuple):
            return found
        error = error or found
    return error


def check_module(station_dir: Path, rel: str, min_abi: int | None = None,
                 any_image: bool = False) -> tuple[Path, dict] | str | None:
    """The module at `rel` and its PACKAGE.json entry, why it isn't packed as it is, or None when there is none. `min_abi`:
    the oldest ABI taken, SYSTEM_ABI (pack's) unless given. A module built in another build image than the one Paperboat
    builds with now (its digest), or in one that didn't say, is stale too: built before an upgrade, it misses what the
    new image brings, such as its toolkits' web parts (QA B2). `any_image`: whatever image built it."""
    if min_abi is None:
        min_abi = SYSTEM_ABI  # read now, not when this was defined: a test may set it
    wasm = station_dir / rel
    if not wasm.is_file():
        return None
    about = wasm.with_name(MODULE + ".json")
    try:
        built = json.loads(about.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        return f"{rel} has no readable {about.name} beside it (build it with: paperboat module build {station_dir}): {e}"
    abi, image, sources = built.get("abi"), built.get("build_image"), built.get("sources")
    if not isinstance(abi, int) or isinstance(abi, bool) or abi < 1 or not isinstance(image, str) or not image:
        return f"{about.name} must give the module's abi (an integer ≥ 1) and build_image"
    rebuild = f"rebuild it with: paperboat module build {station_dir}"
    if not isinstance(sources, str):
        return f"{about.name} doesn't say which sources {rel} was built from: {rebuild}"
    plan = module_toolkits(station_dir, built)
    if isinstance(plan, str):
        return f"can't tell which toolkits {rel} should link: {plan}"
    toolkits, digest = plan
    if sources != module_sources(station_dir, toolkits):
        was = built.get("toolkits", [])
        if valid_toolkits(was) and sources == module_sources(station_dir, was):
            linked = sorted(f"{t['name']} {t['version']}" for t in was)
            now = sorted(f"{t['name']} {t['version']}" for t in toolkits)
            return (f"{rel} was built with other toolkits ({', '.join(linked) or 'none'}) than the station links now "
                    f"({', '.join(now) or 'none'}): {rebuild}")
        return f"{rel} was built from other sources than the station's main.cpp and domain/ now: {rebuild}"
    # the module's own bytes, as its build wrote them (#303): one patched or swapped since isn't the one built
    built_sha = built.get("sha256")
    if not isinstance(built_sha, str):
        return f"{about.name} doesn't give {rel}'s sha256: {rebuild}"
    if sha256_file(wasm) != built_sha:
        return f"{rel} has changed since it was built (its sha256 isn't the one {about.name} gives): {rebuild}"
    if abi < min_abi:
        return f"{rel} was built for ABI {abi}, older than this engine's {min_abi}: {rebuild}"
    built_digest = built.get("build_digest")
    if digest and built_digest != digest and not any_image:
        return (f"{rel} was built in another build image ({image}) than this Paperboat's ({digest}): {rebuild}")
    return wasm, {"path": MODULE, "abi": abi, "build_image": image, "sources": sources,
                  **({"build_digest": built_digest} if isinstance(built_digest, str) and built_digest else {})}


def paperboat_cli() -> str:
    """The paperboat CLI: $PAPERBOAT_BIN (the platform's name for it), else paperboat on the PATH."""
    return os.environ.get("PAPERBOAT_BIN") or "paperboat"


def build_module(station_dir: Path, who: str = "pack", out: Path | None = None) -> str | None:
    """Build a C++ station's module in Paperboat's build image (paperboat#300): `paperboat module build`, which puts
    station.wasm and station.wasm.json in build-wasm/, or in `out` (--to: a read-only station's, in the cache). What it says as it goes (pulling the image the first time, then
    building) goes to stderr as it comes, so pack's own stdout stays its JSON. None when it built; else why not, with the
    fix: what paperboat said after "paperboat: ". The host needs no compiler or CMake, only podman or docker: without
    either it refuses, and so does pack."""
    cli = paperboat_cli()
    try:
        proc = subprocess.Popen([cli, "module", "build", str(station_dir), *(["--to", str(out)] if out else [])], stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, errors="replace")
    except OSError as e:
        return (f"a C++ station's module is built by Paperboat (paperboat module build), and {cli} can't be run ({e}): "
                f"install Paperboat, then {who} again")
    said: list[str] = []  # its failure: the last "paperboat: …" line and the lines after it
    tail: list[str] = []
    assert proc.stdout is not None
    for line in proc.stdout:
        sys.stderr.write(line)
        sys.stderr.flush()
        line = line.rstrip("\n")
        if line.startswith("paperboat: "):
            said = [line.removeprefix("paperboat: ")]
        elif said:
            said.append(line)
        tail = (tail + [line])[-5:]
    if proc.wait() != 0:
        why = "\n".join(said or tail).strip() or f"{cli} module build exited {proc.returncode}"
        return f"{who} builds a C++ station's module first, and it didn't build: {why}"
    return None


def built_too_old(station_dir: Path, found: tuple[Path, dict] | str | None, min_abi: int,
                  out: Path | None = None) -> tuple[Path, dict] | str | None:
    """`found` (find_module's, after `paperboat module build` just ran), unless the module it built is for an ABI older
    than `min_abi`: building again can't help, as this Paperboat's build image builds that ABI (Paperboat 0.4.0's
    image builds ABI 1). Then why, with the fix: a newer Paperboat."""
    if isinstance(found, tuple):
        return found
    try:
        built = json.loads(((out or station_dir / "build-wasm") / (MODULE + ".json")).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return found
    abi, image = built.get("abi"), built.get("build_image")
    if isinstance(abi, int) and not isinstance(abi, bool) and 1 <= abi < min_abi:  # 0: not a module, as check_module says
        said = (f"Paperboat's build image ({image or 'unnamed'}) built {station_dir.name}'s module for ABI {abi}, older "
                f"than this engine's {min_abi}")
        cli, daemon = paperboat_versions()
        if cli and daemon and daemon != cli:
            # the daemon builds it, with its own image: one left running by an upgrade (paperboat's QA 0.5.0, B1) is old
            return (f"{said}: paperboatd {daemon} still runs, not the Paperboat {cli} installed, and builds with its own "
                    f"image. Stop it with: paperboat daemon stop (the new one starts when needed), then try again")
        return (f"{said}, and builds it so each time: this Paperboat is too old for this "
                f"Simplicial. Install a newer Paperboat ({MIN_PAPERBOAT} or newer, whose build image builds ABI {min_abi}), "
                f"then try again")
    return found


# The oldest Paperboat this Simplicial runs C++ stations with (StationManager::kMinPaperboat)
MIN_PAPERBOAT = "0.6.0"


def paperboat_versions() -> tuple[str, str]:
    """The paperboat CLI's version and its running daemon's (`paperboat about --json`, which starts no daemon), each
    empty when unknown: no CLI, or no daemon running. The daemon builds a station's module, with its build image."""
    try:
        proc = subprocess.run([paperboat_cli(), "about", "--json"], capture_output=True, text=True, timeout=30)
        about = json.loads(proc.stdout) if proc.returncode == 0 else {}
    except (OSError, ValueError, subprocess.SubprocessError):
        return "", ""
    if not isinstance(about, dict):
        return "", ""
    daemon = about.get("daemon") if isinstance(about.get("daemon"), dict) else {}
    cli, version = about.get("paperboat"), daemon.get("version")
    return (cli if isinstance(cli, str) else ""), (version if isinstance(version, str) else "")


def cmd_module(station_dir: Path, build: bool, out: Path | None = None) -> dict:
    """The module a C++ station starts from in Paperboat's station host (paperboat#301): {"ok", "module" (its path),
    "built" (built now)}, or {"ok": false, "error"}. A current one (its sources, its bytes, ABI 2 or later, its build image) is taken as
    it is, so a station whose module is current starts with no podman or docker. A missing or stale one is built once
    with `paperboat module build` when `build`, which needs podman or docker and says so without them; one stale only
    by the image that built it (an upgrade's, QA B2) still runs, as it did, when it can't be built. `out`: where it
    is built and kept instead of build-wasm/, for a station whose folder is read-only (an example a package installed,
    paperboat's QA of P8, B2); the start gives its folder in the cache."""
    if module_sources(station_dir) is None:
        return {"ok": False, "error": f"{station_dir} has no main.cpp: not a C++ station"}
    module = find_module(station_dir, HOST_ABI, out)
    if isinstance(module, tuple):
        return {"ok": True, "module": str(module[0]), "abi": module[1]["abi"], "built": False}
    if not build:
        return {"ok": False, "error": module or f"{station_dir} has no module (build it with: paperboat module build {station_dir})"}
    error = build_module(station_dir, "start", out)
    if error:
        # one stale only by the image that built it (an upgrade's) still runs as before, with nothing to build it with
        kept = find_module(station_dir, HOST_ABI, out, any_image=True)
        if isinstance(kept, tuple):
            sys.stderr.write(f"runs the module it has, built in an older build image: {error}\n")
            return {"ok": True, "module": str(kept[0]), "abi": kept[1]["abi"], "built": False}
        return {"ok": False, "error": error}
    module = built_too_old(station_dir, find_module(station_dir, HOST_ABI, out), HOST_ABI, out)
    if not isinstance(module, tuple):
        return {"ok": False, "error": module or "paperboat module build wrote no build-wasm/station.wasm"}
    return {"ok": True, "module": str(module[0]), "abi": module[1]["abi"], "built": True}


def deps_kind(station_dir: Path) -> str:
    for lock in ("requirements.txt", "pyproject.toml", "Project.toml"):
        if (station_dir / lock).is_file():
            return "lockfile"
    return ""


def cmd_pack(station_dir: Path, out_path: Path, bundle: bool = False, native: str | None = None) -> dict:
    """Pack a station into a .pst. A C++ station carries its module, built now if it is missing or stale; with `native`
    (why it runs natively: StationManager::native_reason, a toolkit the build image lacks) it carries none,
    and PACKAGE.json says why."""
    if not station_dir.is_dir():
        return {"ok": False, "error": f"directory not found: {station_dir}"}

    manifest_file = station_dir / "station.toml"
    if not manifest_file.is_file():
        return {"ok": False, "error": f"station.toml missing in {station_dir}"}

    try:
        manifest = toml_loads(manifest_file.read_text(encoding="utf-8"))
    except Exception as e:
        return {"ok": False, "error": f"failed to parse station.toml: {e}"}

    station_info = manifest.get("station", {})
    name = station_info.get("name")
    if not name:
        return {"ok": False, "error": "station.toml missing 'name'"}

    version = station_info.get("version", "0.1.0")
    language = station_info.get("language", "unknown")
    engine = station_info.get("engine", ">=0.1")

    patterns = load_ignore_patterns(station_dir)

    sources = walk_files(station_dir, station_dir, patterns)
    module = None if native else find_module(station_dir)
    # A C++ station carries its module, unless it runs natively (paperboat#300): a missing or stale one (other sources, changed bytes,
    # an older ABI) is built now, in the build image; one that still isn't right is never packed
    if not native and language == "cpp" and module_sources(station_dir) is not None and not isinstance(module, tuple):
        error = build_module(station_dir)
        kept = find_module(station_dir, any_image=True) if error else None
        if error and not isinstance(kept, tuple):
            return {"ok": False, "error": error}
        # one stale only by the image that built it is packed as it is when it can't be built (QA B2)
        module = kept if isinstance(kept, tuple) else built_too_old(station_dir, find_module(station_dir), SYSTEM_ABI)
        if module is None:
            module = "paperboat module build wrote no build-wasm/station.wasm"
    if isinstance(module, str):
        return {"ok": False, "error": module}
    if module:
        sources[MODULE] = module[0]
    deps = deps_kind(station_dir)
    with tempfile.TemporaryDirectory() as tmp:
        if bundle:
            extra = bundle_deps(station_dir, Path(tmp))
            if isinstance(extra, str):
                return {"ok": False, "error": extra}
            sources.update(extra)
            deps = "bundled"
        return write_package(sources, out_path, name, version, language, engine, deps, module[1] if module else None, native)


def write_package(sources: dict[str, Path], out_path: Path, name, version, language, engine, deps, module=None,
                  native: str | None = None) -> dict:
    files_to_pack = sorted(sources)

    manifest_files = []
    total_bytes = 0
    for rel in files_to_pack:
        p = sources[rel]
        size = p.stat().st_size
        total_bytes += size
        digest = sha256_file(p)
        manifest_files.append({"path": rel, "size": size, "sha256": digest})

    pkg_meta = {
        "format": 0,
        "name": name,
        "version": version,
        "language": language,
        "engine": engine,
        "manifest": "station.toml",
        "files": manifest_files,
    }
    if module:  # format stays 0: older readers ignore the key
        module = {**module, "sha256": next(f["sha256"] for f in manifest_files if f["path"] == module["path"])}
        pkg_meta["module"] = module
    if native:  # no module: why it runs natively
        pkg_meta["native"] = native

    try:
        if read_only(out_path):
            return refused_read_only(out_path.name)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        staged = out_path.parent / f".pack-{uuid.uuid4().hex}.pst"
        archive = staged.open("xb")  # a new package gets the usual file mode from the umask
        try:
            with archive, zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as zf:
                zf.writestr("PACKAGE.json", json.dumps(pkg_meta, indent=2))
                written = 0
                for i, rel in enumerate(files_to_pack, 1):
                    zf.write(sources[rel], arcname=rel)
                    written += sources[rel].stat().st_size
                    progress(i, len(files_to_pack), written)

            archive_digest = sha256_file(staged)
            if out_path.is_file():
                if read_only(out_path):
                    return refused_read_only(out_path.name)
                shutil.copymode(out_path, staged)
            os.replace(staged, out_path)
        finally:
            staged.unlink(missing_ok=True)
    except OSError as e:
        return {"ok": False, "error": f"failed to write package {out_path}: {e}"}

    return {
        "ok": True,
        "package": str(out_path),
        "name": name,
        "version": version,
        "file_count": len(files_to_pack),
        "total_bytes": total_bytes,
        "sha256": archive_digest,
        "deps": deps,
        **({"module": module} if module else {}),
        **({"native": native} if native else {}),
    }


def prepare_unpack_replacement(dest_dir: Path, stage: Path, keep_build: bool) -> dict | None:
    # Check the old tree because replacement also deletes files omitted from the new package.
    folders = [dest_dir]
    while folders:
        with os.scandir(folders.pop()) as entries:
            for entry in entries:
                was = Path(entry.path)
                if entry.is_dir(follow_symlinks=False):
                    if not keep_build or was != dest_dir / "build":
                        folders.append(was)
                    continue
                if not entry.is_file(follow_symlinks=False):
                    continue

                rel = was.relative_to(dest_dir)
                incoming = stage / rel
                incoming_file = incoming.is_file()
                protected = read_only(was)
                same_bytes = incoming_file and (protected or keep_build) and filecmp.cmp(incoming, was, shallow=False)
                if protected and not same_bytes:
                    return refused_read_only(rel.as_posix())
                if incoming_file:
                    with contextlib.suppress(OSError):  # a disk without modes
                        shutil.copymode(was, incoming)
                    if keep_build and same_bytes:  # an unchanged source stays older than its cached object
                        st = was.stat()
                        os.utime(incoming, ns=(st.st_atime_ns, st.st_mtime_ns))
    return None


def cmd_unpack(pkg_path: Path, dest_dir: Path, verify: bool) -> dict:
    if not pkg_path.is_file():
        return {"ok": False, "error": f"package file not found: {pkg_path}"}
    if dest_dir.is_symlink():
        return {"ok": False, "error": f"unpack destination is a symbolic link: {dest_dir}"}

    try:
        zf = zipfile.ZipFile(pkg_path, "r")
    except Exception as e:
        return {"ok": False, "error": f"corrupted zip archive: {e}"}

    with zf:
        namelist = zf.namelist()
        if "PACKAGE.json" not in namelist:
            return {"ok": False, "error": "invalid package: PACKAGE.json missing in archive"}

        try:
            pkg_meta = json.loads(zf.read("PACKAGE.json").decode("utf-8"))
        except Exception as e:
            return {"ok": False, "error": f"invalid PACKAGE.json: {e}"}

        name = pkg_meta.get("name", "unknown")
        version = pkg_meta.get("version", "0.1.0")

        # Security check: disallow path traversal
        for member in namelist:
            if member.startswith("/") or member.startswith("\\") or ".." in member.split("/"):
                return {"ok": False, "error": f"malicious entry in package: {member}"}

        digest = sha256_file(pkg_path)
        stamp = dest_dir / STAMP
        try:
            before = json.loads(stamp.read_text()) if not stamp.is_symlink() and stamp.is_file() else {}
        except (OSError, ValueError):
            before = {}
        if before.get("sha256") == digest:  # unpacked already: its build/ and the rest stay as they are
            about = dest_dir / (MODULE + ".json")
            if not about.is_symlink() and not about.is_file():  # unpacked before the module's facts were written back
                write_module_about(dest_dir, pkg_meta.get("module"))
            return {"ok": True, "dir": str(dest_dir), "name": name, "version": version,
                    "file_count": len(pkg_meta.get("files", [])), "unchanged": True}

        members = [m for m in zf.infolist() if m.filename != "PACKAGE.json"]
        total = sum(m.file_size for m in members)
        if total > MAX_UNPACK_BYTES:
            return {"ok": False, "error": f"package unpacks to {total} bytes, over the {MAX_UNPACK_BYTES} limit"}

        # Into a fresh folder beside the destination, then renamed over it: an older version's files never stay, and a
        # failed unpack leaves the destination as it was.
        dest_dir.parent.mkdir(parents=True, exist_ok=True)
        for left in [*dest_dir.parent.glob(f".{dest_dir.name}.unpack-*"), *dest_dir.parent.glob(f".{dest_dir.name}.old-*")]:
            shutil.rmtree(left, ignore_errors=True)  # an unpack killed before it finished
        stage = Path(tempfile.mkdtemp(prefix=f".{dest_dir.name}.unpack-", dir=dest_dir.parent))
        try:
            extracted = 0
            for i, member in enumerate(members, 1):
                zf.extract(member, path=stage)
                extracted += member.file_size
                progress(i, len(members), extracted)

            module = pkg_meta.get("module")
            if verify and module is not None:
                error = module_error(module, stage)
                if error:
                    return {"ok": False, "error": error}

            if verify and "files" in pkg_meta:
                for item in pkg_meta["files"]:
                    target = stage / item["path"]
                    if not target.is_file():
                        return {"ok": False, "error": f"missing extracted file: {item['path']}"}
                    actual_hash = sha256_file(target)
                    if actual_hash != item["sha256"]:
                        return {
                            "ok": False,
                            "error": f"checksum mismatch for {item['path']}: expected {item['sha256']}, got {actual_hash}",
                        }

            write_module_about(stage, module)
            (stage / STAMP).write_text(json.dumps({"sha256": digest, "name": name, "version": version}))
            # A rebuild of the same version keeps its build cache if the package has no build tree of its own.
            build = dest_dir / "build"
            keep_build = ((before.get("name"), before.get("version")) == (name, version)
                          and not build.is_symlink() and build.is_dir() and not (stage / "build").exists())
            if dest_dir.is_dir():
                try:
                    refusal = prepare_unpack_replacement(dest_dir, stage, keep_build)
                except OSError as e:
                    return {"ok": False, "error": f"failed to prepare unpack over {dest_dir}: {e}"}
                if refusal:
                    return refusal
            old = None
            kept = False
            if dest_dir.exists():  # a folder can't be renamed over another (Windows, or not empty): move it aside first
                old = Path(tempfile.mkdtemp(prefix=f".{dest_dir.name}.old-", dir=dest_dir.parent))
                os.replace(dest_dir, old / "d")
            try:
                if keep_build:
                    os.replace(old / "d" / "build", stage / "build")
                    kept = True
                os.replace(stage, dest_dir)
            except OSError:
                if kept:
                    os.replace(stage / "build", old / "d" / "build")
                if old:
                    os.replace(old / "d", dest_dir)
                raise
            if old:
                shutil.rmtree(old, ignore_errors=True)
        finally:
            shutil.rmtree(stage, ignore_errors=True)

    return {
        "ok": True,
        "dir": str(dest_dir),
        "name": name,
        "version": version,
        "file_count": len(pkg_meta.get("files", [])),
    }


def write_module_about(station_dir: Path, module) -> None:
    """PACKAGE.json's module entry written back beside the module as station.wasm.json (pack leaves that file out and
    keeps its facts in PACKAGE.json), so an unpacked .pst's module is checked as its build left it: a current one starts
    in Paperboat's station host as it is, with no podman or docker (paperboat#301). check_module still compares the
    module's bytes with the sha256 written here."""
    if not isinstance(module, dict) or module.get("path") != MODULE:
        return
    about = {k: module[k] for k in ("abi", "build_image", "build_digest", "sources", "sha256") if k in module}
    (station_dir / (MODULE + ".json")).write_text(json.dumps(about), encoding="utf-8")


def module_error(module, stage: Path) -> str | None:
    """Why PACKAGE.json's module isn't the one unpacked in `stage`, or None."""
    if not isinstance(module, dict) or not isinstance(module.get("path"), str) or not isinstance(module.get("sha256"), str):
        return "PACKAGE.json's module needs a path and a sha256"
    rel = module["path"]
    if rel.startswith(("/", "\\")) or ".." in rel.replace("\\", "/").split("/"):
        return f"PACKAGE.json's module has a bad path: {rel}"
    target = stage / rel
    if not target.is_file():
        return f"the module {rel} is missing from the package"
    actual = sha256_file(target)
    if actual != module["sha256"]:
        return f"the module {rel}: checksum mismatch, expected {module['sha256']}, got {actual}"
    return None


def cmd_info(paths: list[Path]) -> dict:
    """Each .pst's station: its name and version (station.toml read in the zip, else PACKAGE.json) and its sha256."""
    out = []
    for p in paths:
        try:
            with zipfile.ZipFile(p) as zf:
                names = zf.namelist()
                info = {}
                try:
                    pkg_meta = json.loads(zf.read("PACKAGE.json").decode("utf-8")) if "PACKAGE.json" in names else {}
                except ValueError:
                    pkg_meta = {}
                if "station.toml" in names:
                    info = toml_loads(zf.read("station.toml").decode("utf-8")).get("station", {})
                else:
                    info = pkg_meta
            if not isinstance(info.get("name"), str):
                raise ValueError("no station.toml with a name")
            entry = {"path": str(p), "name": info["name"], "version": str(info.get("version", "0.1.0")), "sha256": sha256_file(p)}
            if isinstance(pkg_meta, dict) and isinstance(pkg_meta.get("module"), dict):
                entry["module"] = pkg_meta["module"]
            out.append(entry)
        except Exception as e:
            out.append({"path": str(p), "error": str(e)})
    return {"ok": True, "stations": out}


def read_manifest_info(station_dir: Path) -> tuple[str, str]:
    manifest_file = station_dir / "station.toml"
    name = station_dir.name
    version = "0.1.0"
    if manifest_file.is_file():
        try:
            manifest = toml_loads(manifest_file.read_text(encoding="utf-8"))
            station_info = manifest.get("station", {})
            name = station_info.get("name", name)
            version = station_info.get("version", version)
        except Exception:
            pass
    return name, version


def main():
    parser = argparse.ArgumentParser(description="Paperboat station packager")
    subparsers = parser.add_subparsers(dest="subcommand", required=True)

    pack_p = subparsers.add_parser("pack")
    pack_p.add_argument("pos_dir", nargs="?", type=Path, default=None, help="Station directory")
    pack_p.add_argument("--dir", type=Path, default=None, help="Station directory to pack")
    pack_p.add_argument("--out", type=Path, default=None, help="Output package path (.pst)")
    pack_p.add_argument("--bundle-deps", action="store_true", help="Add wheels/ (Python) or .julia/ (Julia)")
    pack_p.add_argument("--native", default=None, help="Why a C++ station runs natively: packed with no module")

    unpack_p = subparsers.add_parser("unpack")
    unpack_p.add_argument("pos_pkg", nargs="?", type=Path, default=None, help="Input package path (.pst)")
    unpack_p.add_argument("--pkg", type=Path, default=None, help="Input package path (.pst)")
    unpack_p.add_argument("--dir", type=Path, required=True, help="Target extraction directory")
    unpack_p.add_argument("--verify", action=argparse.BooleanOptionalAction, default=True,
                          help="Verify file and module checksums (default; --no-verify skips it)")

    module_p = subparsers.add_parser("module")
    module_p.add_argument("--dir", type=Path, required=True, help="Station directory")
    module_p.add_argument("--build", action="store_true", help="Build a missing or stale module (paperboat module build)")
    module_p.add_argument("--out", type=Path, default=None,
                          help="Where its module is built and kept instead of build-wasm/ (a read-only station's)")

    toolkits_p = subparsers.add_parser("toolkits")
    toolkits_p.add_argument("--dir", type=Path, required=True, help="Station directory")

    info_p = subparsers.add_parser("info")
    info_p.add_argument("pkgs", nargs="*", type=Path, help="Package paths (.pst)")

    args = parser.parse_args()

    if args.subcommand == "pack":
        src_dir = (args.dir or args.pos_dir or Path(".")).resolve()
        out_pkg = args.out
        if out_pkg is None:
            name, version = read_manifest_info(src_dir)
            out_pkg = Path(f"{name}-{version}.pst")
        res = cmd_pack(src_dir, out_pkg.resolve(), args.bundle_deps, args.native)
    elif args.subcommand == "unpack":
        pkg_file = (args.pkg or args.pos_pkg)
        if not pkg_file:
            print(json.dumps({"ok": False, "error": "missing package file"}))
            sys.exit(1)
        dest_dir = args.dir if args.dir.is_symlink() else args.dir.resolve()
        res = cmd_unpack(pkg_file.resolve(), dest_dir, args.verify)
    elif args.subcommand == "module":
        res = cmd_module(args.dir.resolve(), args.build, args.out.resolve() if args.out else None)
    elif args.subcommand == "toolkits":
        res = cmd_toolkits(args.dir.resolve())
    elif args.subcommand == "info":
        res = cmd_info(args.pkgs)
    else:
        res = {"ok": False, "error": "unknown subcommand"}

    print(json.dumps(res))
    sys.exit(0 if res.get("ok") else 1)


if __name__ == "__main__":
    main()
