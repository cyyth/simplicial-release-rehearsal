#!/bin/sh
# `paperboat open <flow>.psf` on the scratchpad, in the release tarball's folder (scripts/pack.sh), while a scratchpad
# started in another folder runs, as the page's own one does (#92): the flow opens on the built-in station.
# `release_test.sh <engine build>`; ctest runs it (release_opens_on_scratchpad).
set -e
build=$(cd "$1" && pwd)
here=$build/release-test
rm -rf "$here" && mkdir -p "$here/lab" "$here/elsewhere" "$here/rt"
"$(dirname "$0")/../../scripts/pack.sh" "$here/simplicial" "$build"
# the release declares the kinds it installs, as paperboat reads them (paperboat#254)
grep -q '^kind *= *"toolkit"' "$here/simplicial/addons.toml" || { echo "the release has no addons.toml declaring toolkits"; exit 1; }
# the README's images are in the folder, as it refers to them
for image in $(grep -o '\(src\|srcset\)="[^"]*"' "$here/simplicial/README.md" | sed 's/^[a-z]*="//; s/"$//'); do
  case $image in http*) continue ;; esac
  [ -f "$here/simplicial/$image" ] || { echo "the README refers to $image, which the release doesn't have"; exit 1; }
done
export PAPERBOAT_RUNTIME_DIR="$here/rt" PAPERBOAT_HOME="$here/home"  # this test's stations only
port=$((20000 + $$ % 10000))  # below the ephemeral range (32768+), clear of Paperboat's own (30471, 513xx, 592xx)
(cd "$here/elsewhere" && exec "$here/simplicial/bin/paperboat-scratchpad" --port $port) > "$here/running.log" 2>&1 &
running=$!
trap 'kill $running 2>/dev/null' EXIT
for i in $(seq 200); do [ -f "$here/rt/station-$port.json" ] && break; sleep 0.1; done
[ -f "$here/rt/station-$port.json" ] || { echo "the running scratchpad didn't start"; cat "$here/running.log"; exit 1; }
echo '{"paperboat":1,"station":{"name":"scratchpad"},"flow":{"nodes":[],"edges":[]}}' > "$here/lab/live.psf"
cd "$here/lab"
"$here/simplicial/bin/simplicial" open live.psf --run --port $((port + 1))  # not 51301: a running Simplicial's own
