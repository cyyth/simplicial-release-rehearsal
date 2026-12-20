#!/usr/bin/env bash
# usage: scripts/test_station_module.sh : build the test station (engine/tests/module-station) as station.wasm and
# drive it through the station ABI from a native host on Wasmtime's C API (engine/tests/module-host, #256). The
# pinned toolchain and C API come from scripts/wasm_toolchain.sh. Builds in engine/build/station-module and
# engine/build/module-host. Then builds it again from a copy of the engine and the station elsewhere, and checks
# the two modules are the same bytes, with no path of this machine in them. Niced, two jobs (JOBS).
set -euo pipefail
cd "$(dirname "$0")/.."
if [ -z "${WASI_SDK_PREFIX:-}" ] || [ -z "${WASMTIME_C_API:-}" ]; then
  eval "$(WITH_C_API=1 scripts/wasm_toolchain.sh)"
  export WASI_SDK_PREFIX WASMTIME WASMTIME_C_API
fi
module=$(scripts/build_station_module.sh engine/tests/module-station "$PWD/engine/build/station-module")
export CMAKE_GENERATOR=${CMAKE_GENERATOR:-Ninja} CMAKE_BUILD_PARALLEL_LEVEL=${JOBS:-2}
nice -n 15 cmake -S engine/tests/module-host -B engine/build/module-host -DCMAKE_BUILD_TYPE=Release \
  -DWASMTIME_C_API="$WASMTIME_C_API" -DSTATION_MODULE="$module" >/dev/null
nice -n 15 cmake --build engine/build/module-host
nice -n 15 ctest --test-dir engine/build/module-host --output-on-failure
# The same module wherever it is built: from a copy of the engine and the station in another folder, with
# another build tree, the bytes are the same (a .pst's sha256 names them), and no absolute path is in them.
copy=$(mktemp -d "${TMPDIR:-/tmp}/pb-module-copy.XXXXXX")
trap 'rm -rf "$copy"' EXIT
mkdir -p "$copy/src/scripts"
cp scripts/build_station_module.sh "$copy/src/scripts/"
tar -C . --exclude='engine/build' --exclude='engine/build-*' --exclude='__pycache__' -cf - engine | tar -C "$copy/src" -xf -
again=$("$copy/src/scripts/build_station_module.sh" "$copy/src/engine/tests/module-station" "$copy/build")
one=$(sha256sum "$module" | cut -d' ' -f1) two=$(sha256sum "$again" | cut -d' ' -f1)
echo "station.wasm: $one here, $two from $copy"
[ "$one" = "$two" ] || { echo "FAIL: station.wasm differs when built elsewhere" >&2; exit 1; }
for path in "$PWD" "$copy" "$WASI_SDK_PREFIX"; do
  if grep -qaF "$path" "$module" "$again"; then echo "FAIL: station.wasm holds the path $path" >&2; exit 1; fi
done
# What the build wrote beside the module, as package_station.py reads it: the ABI, the build, and the sources'
# hash, which must be the one pack computes from the station's folder
python3 -I - "$module" "$PWD/scripts" "$PWD/engine/tests/module-station" <<'PY'
import json, pathlib, sys
sys.path.insert(0, sys.argv[2])
import package_station as p
about = json.loads(pathlib.Path(sys.argv[1]).with_name("station.wasm.json").read_text())
assert about["abi"] == 3 and about["build_image"].startswith("wasi-sdk-34.0 + paperboat "), about
assert about["sources"] == p.module_sources(pathlib.Path(sys.argv[3])), (about, "pack's hash differs")
assert about["sha256"] == p.sha256_file(pathlib.Path(sys.argv[1])), (about, "the module's own sha256 differs (#303)")
print("station.wasm.json:", json.dumps(about))
PY
