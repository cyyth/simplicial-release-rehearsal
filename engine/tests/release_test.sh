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
# and it says which Simplicial this is and the Paperboat it needs, and links no folder the release doesn't carry
version=$(sed -n 's/^project(paperboat VERSION \([0-9.]*\).*/\1/p' "$(dirname "$0")/../CMakeLists.txt")
grep -q "This is Simplicial $version\.\*\* It needs Paperboat [0-9.]* or newer" "$here/simplicial/README.md" ||
  { echo "the release's README doesn't name Simplicial $version and the Paperboat it needs"; exit 1; }
for link in $(grep -o ']([^)#]*)' "$here/simplicial/README.md" | sed 's/^](//; s/)$//'); do
  case $link in http*) continue ;; esac
  [ -e "$here/simplicial/$link" ] || { echo "the README links $link, which the release doesn't have"; exit 1; }
done
export PAPERBOAT_RUNTIME_DIR="$here/rt" PAPERBOAT_HOME="$here/home"  # this test's stations only
# --help and --version answer and end, they don't start the app server. One still running after 30 s is killed, which
# fails the wait (a Mac has no `timeout`)
for flag in --help --version; do
  "$here/simplicial/bin/simplicial" $flag > "$here/flag.log" 2>&1 &
  answering=$!
  (for i in $(seq 300); do sleep 0.1; kill -0 $answering || exit 0; done; kill -9 $answering) > /dev/null 2>&1 &
  wait $answering || { echo "simplicial $flag didn't answer and end"; cat "$here/flag.log"; exit 1; }
done
grep -q "^simplicial $version" "$here/flag.log" || { echo "simplicial --version says: $(cat "$here/flag.log")"; exit 1; }
port=$((20000 + $$ % 10000))  # below the ephemeral range (32768+), clear of Paperboat's own (30471, 513xx, 592xx)
(cd "$here/elsewhere" && exec "$here/simplicial/bin/paperboat-scratchpad" --port $port) > "$here/running.log" 2>&1 &
running=$!
trap 'kill $running 2>/dev/null' EXIT
for i in $(seq 200); do [ -f "$here/rt/station-$port.json" ] && break; sleep 0.1; done
[ -f "$here/rt/station-$port.json" ] || { echo "the running scratchpad didn't start"; cat "$here/running.log"; exit 1; }
echo '{"paperboat":1,"station":{"name":"scratchpad"},"flow":{"nodes":[],"edges":[]}}' > "$here/lab/live.psf"
cd "$here/lab"
"$here/simplicial/bin/simplicial" open live.psf --run --port $((port + 1))  # not 51301: a running Simplicial's own
