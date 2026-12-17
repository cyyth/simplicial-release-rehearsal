#!/usr/bin/env bash
# usage: scripts/test_wasm_toolkits.sh <cart-pole station folder> [<air-hockey tracker station folder>] : the optional toolkits in a station's module
# (paperboat#392), as paperboat's build image carries them. Installs the WebAssembly SDK (scripts/build_wasm_sdk.sh),
# OSQP, NLopt and OpenCV's subset (scripts/build_wasm_deps.sh) and the optimization, control and opencv toolkits at their pinned
# releases (scripts/build_wasm_toolkits.sh) into it; then builds the cart-pole example's module (control, and the
# optimization it needs), the opencv toolkit's parts-counter example's and, given, the air-hockey tracker's (example 08:
# opencv, its OpenCV path by PAPERBOAT_HAS_OPENCV, which the module defines), every build offline, and runs each one's
# starter to the end in a native host on Wasmtime's C API (engine/tests/module-host --starter): its last values are its
# expected.json's (the native run's golden ones, within their tolerances). Checks station.wasm.json
# names the toolkits, that pack's hash (package_station.py) is the build's, that no machine path is in a module, and
# that the cart-pole's is the same bytes with the SDK and the station moved. Builds under engine/build/toolkits-test.
# Downloads the toolkits from GitHub: CI runs it as a step of its own. Niced, two jobs (JOBS).
set -euo pipefail
[ $# -eq 1 ] || [ $# -eq 2 ] || { sed -n '2,12p' "$0" >&2; exit 2; }
cartpole=$(cd "$1" && pwd)
airhockey=
[ $# -lt 2 ] || airhockey=$(cd "$2" && pwd)
cd "$(dirname "$0")/.."
if [ -z "${WASI_SDK_PREFIX:-}" ] || [ -z "${WASMTIME_C_API:-}" ]; then
  eval "$(WITH_C_API=1 scripts/wasm_toolchain.sh)"
  export WASI_SDK_PREFIX WASMTIME WASMTIME_C_API
fi
top=$PWD/engine/build/toolkits-test
sdk=$top/sdk
fail() { echo "FAIL: $*" >&2; exit 1; }
# Everything after a pinned download builds with no network (unshare -rn): a dependency fetched behind the pins fails.
# CI must have it (its job allows unprivileged user namespaces); elsewhere a note, and the builds have the network.
offline=()
if unshare -rn true 2>/dev/null; then
  offline=(unshare -rn)
elif [ -n "${CI:-}" ]; then
  fail "no unshare -rn under CI: the builds can't be shown offline (sysctl kernel.apparmor_restrict_unprivileged_userns=0)"
else
  echo "note: no unshare -rn here: the builds have the network" >&2
fi
rm -rf "$top/sdk" "$top/src" "$top/stations" "$top/moved"
mkdir -p "$top/src" "$top/stations"
BUILD_DIR="$top/sdk-build" scripts/build_wasm_sdk.sh "$sdk"
[ -f "$sdk/lib/cmake/Paperboat/toolkit_module/CMakeLists.txt" ] || fail "no toolkit_module in the SDK"
OFFLINE="${offline[*]}" BUILD_DIR="$top/deps" scripts/build_wasm_deps.sh "$sdk" osqp opencv nlopt

# the toolkits at their releases' commits (the package index pins the same): engine/toolkit/<name> of each
fetch() {  # fetch <name> <commit>
  local dir=$top/src/$1
  mkdir -p "$dir"
  curl -sSfL --retry 3 "https://github.com/paperboatlab/simplicial-toolkit-$1/archive/$2.tar.gz" | tar -xz -C "$dir" --strip-components=1
  [ -f "$dir/engine/toolkit/$1/toolkit.toml" ] || fail "simplicial-toolkit-$1 at $2 has no engine/toolkit/$1"
}
fetch optimization 4fb48b07af4a0797471ce548675a433bfa3111fd
fetch control 2683bf8346f6ea38716ce2775d3378432722e779
fetch opencv 509bdabdfcbbf1dbe7736e626677b5aecbc47243
BUILD_DIR="$top/toolkits" "${offline[@]}" scripts/build_wasm_toolkits.sh "$sdk" "$top/src/optimization/engine/toolkit/optimization" \
  "$top/src/control/engine/toolkit/control" "$top/src/opencv/engine/toolkit/opencv"
for t in optimization control opencv; do
  [ -f "$sdk/toolkits/$t/lib/libpaperboat_toolkit_$t.a" ] && [ -f "$sdk/toolkits/$t/paperboat-toolkit.cmake" ] \
    || fail "the $t toolkit isn't in the SDK's toolkits/"
done

# the host that runs a module's starter
export CMAKE_GENERATOR=${CMAKE_GENERATOR:-Ninja} CMAKE_BUILD_PARALLEL_LEVEL=${JOBS:-2}
nice -n 15 cmake -S engine/tests/module-host -B "$top/module-host" -DCMAKE_BUILD_TYPE=Release -DWASMTIME_C_API="$WASMTIME_C_API" \
  -DSTATION_MODULE=none >/dev/null
nice -n 15 cmake --build "$top/module-host" >/dev/null

# station <folder> <toolkits> <expected toolkits in station.wasm.json>: its module, its starter, its hash
station() {
  local src=$1 toolkits=$2 expect=$3 name
  name=$(basename "$src")
  cp -r "$src" "$top/stations/$name"
  rm -rf "$top/stations/$name/build" "$top/stations/$name/build-wasm"
  module=$(STATION_TOOLKITS="$toolkits" PAPERBOAT_SDK="$sdk" "${offline[@]}" scripts/build_station_module.sh "$top/stations/$name") \
    || fail "$name's module didn't build"
  sha256sum "$module" | cut -d' ' -f1 > "$top/stations/$name.sha256"
  "$top/module-host/module_host" --starter "$module" "$top/stations/$name/descriptor.toml" | tee "$top/stations/$name.out" \
    || fail "$name's starter didn't run in its module"
  # the same bytes wherever it's built: no path of this machine's in it (nor of the toolkits', the SDK's or the deps')
  for path in "$PWD" "$top" "$HOME" "$WASI_SDK_PREFIX"; do
    ! grep -qaF "$path" "$module" || fail "$name's module has $path in it"
  done
  python3 -I - "$module" "$PWD/scripts" "$top/stations/$name" "$expect" "$top/stations/$name.out" <<'PY'
import json, pathlib, sys
sys.path.insert(0, sys.argv[2])
import package_station as p
# the starter's last values are its golden ones (expected.json, the native run's), within their tolerances
last = json.loads(next(l for l in open(sys.argv[5]) if l.startswith("module_host: last ")).removeprefix("module_host: last "))
expected = json.loads((pathlib.Path(sys.argv[3]) / "expected.json").read_text())
for node, (value, tolerance) in expected["signals"].items():
    assert node in last and abs(last[node] - value) <= tolerance, (node, last.get(node), value, tolerance)
print("the starter's last values are its golden ones:", last)
about = json.loads(pathlib.Path(sys.argv[1]).with_name("station.wasm.json").read_text())
names = sorted(t["name"] for t in about.get("toolkits", []))
assert names == sys.argv[4].split(), (names, "station.wasm.json doesn't name the toolkits it links")
assert about["sources"] == p.module_sources(pathlib.Path(sys.argv[3]), about["toolkits"]), (about, "pack's hash differs")
assert about["sources"] != p.module_sources(pathlib.Path(sys.argv[3])), "the toolkits aren't in the module's sources hash"
print("station.wasm.json:", json.dumps(about))
PY
}
# control names optimization, which it needs, in: both linked
station "$cartpole" "control" "control optimization"
station "$top/src/opencv/examples/ocv-01-parts-counter" "opencv" "opencv"
# its main.cpp takes the OpenCV path only with PAPERBOAT_HAS_OPENCV (else it names a descriptor the module hasn't)
[ -z "$airhockey" ] || station "$airhockey" "opencv" "opencv"
# The same bytes wherever the SDK and the station are: both moved, the cart-pole's module built again
mkdir -p "$top/moved/elsewhere"
mv "$sdk" "$top/moved/sdk"
cp -r "$cartpole" "$top/moved/elsewhere/$(basename "$cartpole")"
rm -rf "$top/moved/elsewhere/$(basename "$cartpole")/build" "$top/moved/elsewhere/$(basename "$cartpole")/build-wasm"
again=$(STATION_TOOLKITS=control PAPERBOAT_SDK="$top/moved/sdk" "${offline[@]}" scripts/build_station_module.sh \
  "$top/moved/elsewhere/$(basename "$cartpole")") || fail "the cart-pole's module didn't build with the SDK moved"
mv "$top/moved/sdk" "$sdk"
[ "$(sha256sum "$again" | cut -d' ' -f1)" = "$(cat "$top/stations/$(basename "$cartpole").sha256")" ] \
  || fail "the cart-pole's module differs with the SDK and the station moved"
echo "ok: the cart-pole (control, optimization) and the parts counter (opencv) run their starters from their modules"
