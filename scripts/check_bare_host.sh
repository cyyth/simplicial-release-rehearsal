#!/usr/bin/env bash
# usage: scripts/check_bare_host.sh : `check` on a bare host (#57), for Fedora with python3 and nothing pip installs (CI's fedora:43)
# Fails when websockets or jsonschema is importable, then runs the protocol's conformance, builds the engine
# (scripts/build.sh, BUILD_DIR=engine/build) and scaffolds and checks a new C++ station.
set -euo pipefail
cd "$(dirname "$0")/.."
work=${RUNNER_TEMP:-$PWD/${BUILD_DIR:-engine/build}}/bare-host
rm -rf "$work" && mkdir -p "$work"

absent() {
  for m in websockets jsonschema; do
    if python3 -c "import $m" 2>/dev/null; then echo "$m is installed"; return 1; fi
  done
}
# the guard itself: a stand-in module for each must trip it
for m in websockets jsonschema; do
  echo "self-test, a stand-in $m installed:"
  mkdir -p "$work/fake-$m" && touch "$work/fake-$m/$m.py"
  if PYTHONPATH="$work/fake-$m" absent; then echo "the guard missed an installed $m"; exit 1; fi
done
absent || { echo "check_bare_host.sh: not a bare host (see above)" >&2; exit 1; }
echo "neither websockets nor jsonschema is installed"

python3 protocol/conformance.py
python3 protocol/smoke_test.py --self-test
TARGET=simplicial-engine scripts/build.sh
export CMAKE_BUILD_PARALLEL_LEVEL=${JOBS:-2}  # `check` builds with --parallel
if command -v ccache >/dev/null; then export CMAKE_CXX_COMPILER_LAUNCHER=ccache CMAKE_C_COMPILER_LAUNCHER=ccache; fi
engine=${BUILD_DIR:-engine/build}/tools/simplicial-engine
"$engine" new demo --dir "$work/demo"
nice -n 15 "$engine" check "$work/demo"
if command -v ccache >/dev/null; then ccache -s; fi
