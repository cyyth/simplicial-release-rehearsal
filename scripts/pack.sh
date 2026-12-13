#!/bin/sh
# The release tarball's folder (release.yml), from a built engine: `scripts/pack.sh <folder> [<engine build>]`.
# bin/ (the app's CLI, the engine, the scratchpad), the engine's shared libraries, the SDK, and the files that mark
# the folder as the engine's root (commands.toml, engine/toolkit/), and addons.toml (the kinds it installs, paperboat#254). The page (web/dist) and the icon are the release's.
set -e
top=$1 build=${2:-engine/build}
[ -n "$top" ] || { echo "usage: scripts/pack.sh <folder> [<engine build>]" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$top/bin" "$top/web" "$top/engine/toolkit"
top=$(cd "$top" && pwd)
cp "$root/bin/simplicial" "$top/bin/"
# the engine and the scratchpad as installed, with the engine's shared libraries beside them: their rpath is
# $ORIGIN/../<libdir>, so the folder runs where it is unpacked, and a toolkit installed later is a plugin they load (#124)
stage="$build/pack-runtime"
rm -rf "$stage"
cmake --install "$build" --prefix "$stage" --component runtime > /dev/null
cp "$stage/bin/simplicial-engine" "$stage/bin/paperboat-scratchpad" "$top/bin/"
for lib in "$stage"/lib*; do
  ls "$lib"/libpaperboat_* > /dev/null 2>&1 || continue  # a static engine has none
  mkdir -p "$top/${lib##*/}" && cp -a "$lib"/libpaperboat_* "$top/${lib##*/}/"
done
# the notices that travel with the runtime: the engine's licence and its bundled libraries' (SUNDIALS, Boost.Math, pocketfft)
mkdir -p "$top/share/doc" && cp -r "$stage/share/doc/." "$top/share/doc/"
rm -rf "$stage"
# the SDK (lib/cmake/Paperboat, headers, static libraries): C++ stations build against it, as
# Articula's exported ones do; the engine finds it beside its own bin/ (installer sdk_dir)
cmake --install "$build" --prefix "$top" --component dev > /dev/null
cd "$root" && cp -r protocol scripts commands.toml addons.toml LICENSE "$top/"
# its README: the checkout's, naming the version and the Paperboat it needs, with no link to a folder the tarball lacks
python3 "$root/scripts/release_readme.py" "$root" "$top"
# the README's banners (its two images, light and dark), so the README shows them where it is unpacked
mkdir -p "$top/.github" && cp -r .github/readme "$top/.github/"
