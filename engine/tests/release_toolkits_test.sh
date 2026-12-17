#!/bin/sh
# Toolkit stations on a release install (#124, paperboat#392), in the release tarball's folder (scripts/pack.sh), with
# Paperboat 0.6.0 or newer in the host: the paperboat CLI and paperboat-station on the PATH (or PAPERBOAT_BIN).
#
# 1. In the host. The cart-pole example (it needs the control and optimization toolkits, which Paperboat's build image
#    carries) starts as an example is: its module is built in the build image, it serves from paperboat-station, its
#    starter runs to the end (protocol/smoke_test.py), and it stops. Nothing is compiled on the host.
# 2. Natively, when the build image lacks a toolkit: a stand-in paperboat whose `module toolkits` says the image
#    carries neither. The start fails at once, naming both, with no build. The wait screen's Install (the page server's
#    POST /__paperboat/station/install) builds them as plugins in $PAPERBOAT_HOME/toolkits and starts the station again,
#    built against the release's SDK. The scratchpad then has the control blocks: a PID around an Integrator runs on
#    the run's solver, and its tolerance changes the trace.
#
# Every wait has a limit, and every process the test starts is stopped by its PID when it ends, failed or not.
# `release_toolkits_test.sh <engine build> <cart-pole station folder>`. It pulls the build image and clones the
# toolkits and OSQP from GitHub: CI runs it as a step of its own, not in ctest. HOST_LIMIT: the seconds the host start
# may take (default 900: the first one pulls the build image).
set -e
build=$(cd "$1" && pwd)
cartpole=$(cd "$2" && pwd)
src=$(cd "$(dirname "$0")/../.." && pwd)
here=$build/release-toolkits-test
rm -rf "$here" && mkdir -p "$here"
"$src/scripts/pack.sh" "$here/simplicial" "$build" 2> /dev/null
# the release's root, as bin/simplicial sets it: never a checkout this test's folder happens to be in
export PAPERBOAT_HOME="$here/home" PAPERBOAT_RUNTIME_DIR="$here/rt" PAPERBOAT_ROOT="$here/simplicial"
cd "$here"
export CMAKE_BUILD_PARALLEL_LEVEL="${CMAKE_BUILD_PARALLEL_LEVEL:-2}"
app=$here/simplicial/bin
fail() { echo "FAIL: $*"; exit 1; }
[ -f "$here/simplicial/share/doc/paperboat/LICENSE" ] && [ -d "$here/simplicial/share/doc/paperboat/sundials" ] || fail "the licences aren't in the release"

# Paperboat in the host: 0.6.0 or newer, with its station host
paperboat=${PAPERBOAT_BIN:-$(command -v paperboat || true)}
[ -n "$paperboat" ] && [ -x "$paperboat" ] || fail "no paperboat on the PATH: this test needs Paperboat 0.6.0 or newer in the host"
version=$("$paperboat" --version | sed -n '1s/.* //p')
case $version in 0.[0-5].*) fail "Paperboat $version is older than 0.6.0" ;; esac
command -v paperboat-station > /dev/null || [ -x "$(dirname "$paperboat")/paperboat-station" ] || fail "no paperboat-station beside $paperboat"
echo "Paperboat $version: $paperboat"

# what the test starts, it stops: the PIDs it started, the stations on its ports (each by the PID listening there, as
# the engine's own stop does from its record), and the paperboatd its module build started (this test's runtime dir)
started=
ports=
listener() { ss -ltnpH "sport = :$1" 2> /dev/null | grep -o 'pid=[0-9]*' | cut -d= -f2 | sort -u; }
gone() {  # gone <pid>...: within 20 s, else killed
  for i in $(seq 40); do alive=; for p in "$@"; do kill -0 "$p" 2> /dev/null && alive="$alive $p"; done; [ -z "$alive" ] && return 0; sleep 0.5; done
  kill -9 $alive 2> /dev/null; echo "killed$alive, still running 20 s after a stop" >&2
}
cleanup() {
  for p in $started; do kill "$p" 2> /dev/null || true; done
  [ -z "$started" ] || gone $started
  for port in $ports; do
    timeout 30 "$app/simplicial-engine" stop "$port" > /dev/null 2>&1 || true
    held=$(listener "$port")
    [ -z "$held" ] || { kill $held 2> /dev/null; gone $held; }
  done
  # the stations the engine recorded in this test's runtime dir (the page server's scratchpad among them), by their PIDs
  for f in "$PAPERBOAT_RUNTIME_DIR"/station-*.json; do
    [ -f "$f" ] || continue
    p=$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1])).get("pid") or "")' "$f" 2> /dev/null || true)
    case $(readlink "/proc/$p/exe" 2> /dev/null) in "$here"/*) kill "$p" 2> /dev/null && gone "$p" ;; esac  # still ours
  done
  timeout 30 "$paperboat" daemon stop > /dev/null 2>&1 || true
}
trap cleanup EXIT
free() {  # free <port>: nothing listens there within 20 s
  for i in $(seq 40); do [ -z "$(listener "$1")" ] && return 0; sleep 0.5; done
  return 1
}
base=$((20000 + $$ % 4000))  # below the ephemeral range (32768+), clear of 30471, 513xx, 592xx
port=$base web=$((base + 4000)) native=$((base + 8000))
ports="$port $web $native"

# 1. In the host: the cart-pole's module is built in the build image, and it runs from it
cp -r "$cartpole" "$here/cart-pole"
rm -rf "$here/cart-pole/build" "$here/cart-pole/build-wasm"
"$app/simplicial-engine" start "$here/cart-pole" --port $port > "$here/host.log" 2>&1 &
pid=$! started="$pid"
limit=$(($(date +%s) + ${HOST_LIMIT:-900}))
until grep -q "on ws://localhost:$port" "$here/host.log"; do
  kill -0 $pid 2> /dev/null || { cat "$here/host.log"; fail "the cart-pole's start ended without serving"; }
  [ "$(date +%s)" -lt $limit ] || { cat "$here/host.log"; fail "the cart-pole didn't serve within ${HOST_LIMIT:-900} s"; }
  sleep 1
done
grep -q "running paperboat-station on ws://localhost:$port" "$here/host.log" || { cat "$here/host.log"; fail "the cart-pole serves, but not from paperboat-station"; }
# the start says where it will serve as it launches the host: the host listens a moment later
for i in $(seq 120); do [ -n "$(listener $port)" ] && break; kill -0 $pid 2> /dev/null || break; sleep 0.5; done
[ -n "$(listener $port)" ] || { cat "$here/host.log"; fail "nothing listens on $port within 60 s of the start saying it serves there"; }
case " $(listener $port) " in *" $pid "*) fail "the engine itself listens on $port, not a station host" ;; esac
[ ! -d "$here/cart-pole/build" ] || fail "the host start compiled the station natively (build/)"
python3 -I - "$here/cart-pole/build-wasm/station.wasm.json" << 'PY' || fail "the cart-pole's module isn't the build image's, with its toolkits"
import json, sys
m = json.load(open(sys.argv[1]))
linked = {t["name"] for t in m.get("toolkits", [])}
assert m["abi"] >= 2 and "wasm-build" in m["build_image"] and {"control", "optimization"} <= linked, m
print(f"ok: the cart-pole's module: ABI {m['abi']}, {m['build_image']}, linking {', '.join(sorted(linked))}")
PY
timeout 300 python3 -I "$src/protocol/smoke_test.py" --port $port > "$here/host-smoke.log" 2>&1 || { cat "$here/host-smoke.log"; fail "the cart-pole in the host didn't run its starter (smoke_test.py, 300 s)"; }
echo "ok: the cart-pole serves from paperboat-station and runs its starter"
kill $pid
gone $pid
free $port || fail "something still listens on $port after the cart-pole's start stopped: $(listener $port)"
started=
echo "ok: it stops, and its station host with it"

# 2. Natively, when the build image lacks the toolkits: a stand-in paperboat whose `module toolkits` says so
mkdir -p "$here/standin"
cat > "$here/standin/paperboat" << SH
#!/bin/sh
# Paperboat with a build image that carries no optional toolkit: everything else is $paperboat's
[ "\$1 \$2" = "module toolkits" ] && { echo '{"missing": ["control", "optimization"], "toolkits": []}'; exit 0; }
exec "$paperboat" "\$@"
SH
chmod +x "$here/standin/paperboat"
export PAPERBOAT_BIN="$here/standin/paperboat"
cp -r "$cartpole" "$here/cart-pole-native"
rm -rf "$here/cart-pole-native/build" "$here/cart-pole-native/build-wasm"
status=0
timeout 300 "$app/simplicial-engine" start "$here/cart-pole-native" --port $native > "$here/start.log" 2>&1 || status=$?
[ $status -ne 124 ] || fail "the native start didn't end within 300 s"
[ $status -ne 0 ] || fail "the cart-pole started natively without its toolkits"
# both named
grep "toolkits, not installed" "$here/start.log" | grep "optimization" | grep -q "control" || { cat "$here/start.log"; fail "the start didn't name the toolkits"; }
[ ! -d "$here/cart-pole-native/build" ] || fail "the start ran CMake"
[ ! -d "$here/cart-pole-native/build-wasm" ] || fail "the start built a module the image can't link"
echo "ok: without the toolkits in the image, the start is native and names them"

# the wait screen's Install: the page server installs what that start recorded, then starts it again on its port
# (a stand-in page: the release's web/dist is release.yml's to add, and only the server's routes are used here)
mkdir -p "$here/simplicial/web/dist" && echo '<!doctype html><title>Simplicial</title>' > "$here/simplicial/web/dist/index.html"
"$app/simplicial-engine" web start --port $web --host 127.0.0.1 --folder "$here" > "$here/web.log" 2>&1 &
started="$!"
for i in $(seq 100); do curl -sf --max-time 5 "http://127.0.0.1:$web/" > /dev/null && break; sleep 0.2; done
curl -sf --max-time 1800 -X POST -H "X-Paperboat-Page: 1" "http://127.0.0.1:$web/__paperboat/station/install?port=$native" > /dev/null \
  || fail "the install failed: $(tail -5 "$here/web.log"; tail -15 "$PAPERBOAT_RUNTIME_DIR/simplicial-station-$native.log" 2>/dev/null)"
state() { curl -sf --max-time 5 "http://127.0.0.1:$web/__paperboat/status" | python3 -c "import json,sys; print(next((s['state'] for s in json.load(sys.stdin)['stations'] if s['port'] == $native), ''))"; }
for i in $(seq 600); do s=$(state); [ "$s" = running ] && break; [ "$s" = failed ] && break; sleep 1; done
[ "$(state)" = running ] || fail "the cart-pole didn't come up after the install ($(state)): $(curl -sf --max-time 5 "http://127.0.0.1:$web/__paperboat/status")"
echo "ok: Install built the toolkits, and the cart-pole built against the release and serves"
for t in optimization control; do
  ls "$PAPERBOAT_HOME/toolkits/$t/lib/"libpaperboat_plugin_$t.* > /dev/null 2>&1 || fail "no $t plugin in $PAPERBOAT_HOME/toolkits"
done
[ -z "$(ls "$here/simplicial/engine/toolkit")" ] || fail "sources cloned into the release folder: $(ls "$here/simplicial/engine/toolkit")"

# the scratchpad loads them: a PID (control) around an Integrator (control), r = 1, on RK45
timeout 60 "$app/paperboat-scratchpad" --catalog | grep -q '"pid"' || fail "the scratchpad has no pid block"
# flow <name> <run settings>: the PID flow run headless on the scratchpad, and its Scope's trace in <name>.trace
flow() {
  cat > "$here/pid-$1.psf" <<PSF
{"paperboat": 1, "station": {"name": "scratchpad"}, "run": $2,
 "flow": {"nodes": [{"id": "r", "type": "constant", "params": {"value": 1}}, {"id": "e", "type": "sum", "params": {"signs": "+-"}},
   {"id": "pid", "type": "pid", "params": {"kp": 2, "ki": 1}}, {"id": "plant", "type": "integrator"}, {"id": "scope", "type": "scope"}],
  "edges": [{"from": ["r", "y"], "to": ["e", "a"]}, {"from": ["plant", "y"], "to": ["e", "b"]}, {"from": ["e", "y"], "to": ["pid", "e"]},
   {"from": ["pid", "u"], "to": ["plant", "u"]}, {"from": ["plant", "y"], "to": ["scope", "a"]}]}}
PSF
  (timeout 120 "$app/paperboat-scratchpad" --psf "pid-$1.psf" --run) > "$here/pid-$1.out" || { tail -5 "$here/pid-$1.out"; fail "the PID flow didn't run ($1)"; }
  grep '"type":"signal"' "$here/pid-$1.out" | grep '"node":"scope"' > "$here/pid-$1.trace"
}
flow 1e-2 '{"duration": 5, "solver": "rk45", "solver_options": {"rtol": 1e-2, "atol": 1e-9, "max_step": 10}}'
flow 1e-9 '{"duration": 5, "solver": "rk45", "solver_options": {"rtol": 1e-9, "atol": 1e-9, "max_step": 10}}'
grep -q '"integrated":"solver"' "$here/pid-1e-2.out" || fail "the PID flow didn't run on the solver: $(grep run.finished "$here/pid-1e-2.out")"
[ -s "$here/pid-1e-2.trace" ] || fail "no Scope trace"
cmp -s "$here/pid-1e-2.trace" "$here/pid-1e-9.trace" && fail "rtol 1e-2 and 1e-9 drew the same trace"
echo "ok: the scratchpad's PID follows the solver ($(wc -l < "$here/pid-1e-2.trace") and $(wc -l < "$here/pid-1e-9.trace") samples)"
# a fixed-step solver's sub-steps reach it too: Euler at a 0.2 s clock step, 1 and 20 sub-steps
flow euler-1 '{"duration": 5, "dt": 0.2, "solver": "euler", "solver_options": {"sub_steps": 1}}'
flow euler-20 '{"duration": 5, "dt": 0.2, "solver": "euler", "solver_options": {"sub_steps": 20}}'
[ -s "$here/pid-euler-1.trace" ] || fail "no Scope trace on Euler"
cmp -s "$here/pid-euler-1.trace" "$here/pid-euler-20.trace" && fail "1 and 20 sub-steps drew the same trace"
echo "ok: its sub-steps change the trace on Euler"

# and the cart-pole the restart built natively runs its starter
bin=$(find "$here/cart-pole-native" "$PAPERBOAT_HOME" -name paperboat-cart-pole -type f 2> /dev/null | head -1)
[ -n "$bin" ] || fail "no paperboat-cart-pole binary"
(cd "$here/cart-pole-native" && timeout 120 "$bin" --run) > "$here/cart-pole.out" || { tail -5 "$here/cart-pole.out"; fail "the cart-pole's starter didn't run"; }
grep -q '"status":"done"' "$here/cart-pole.out" || fail "the cart-pole's starter didn't finish"
echo "ok: the cart-pole built natively runs its starter"
