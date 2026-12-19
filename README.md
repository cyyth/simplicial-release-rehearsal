> [!NOTE]
> Versions before 1.0.0 are pre-release software and may change.

<h1 align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset=".github/readme/banner-dark.webp">
    <img src=".github/readme/banner-light.webp" width="411" alt="Paperboat Simplicial">
  </picture>
</h1>

Simplicial is visual flow, station and block-diagram simulation: a C++20 engine that runs stations written in C++,
Python or Julia, and a web page that wires them, runs them and shows the results. It is an app of
[Paperboat](https://github.com/paperboatlab/paperboat), a separate platform that installs and opens it.

**Docs:** <https://paperboatlab.org/apps/simplicial/> (sources in [`docs/`](docs/), a Malachite hub read in Malachite reader).

## Install

```sh
paperboat app install simplicial
paperboat app open simplicial ~/flows
```

Supported systems and optional toolkits: [Getting started](https://paperboatlab.org/apps/simplicial/getting_started.html).

## Build

The engine needs CMake 3.25+, Ninja and a C++20 compiler; the page needs Node 22.18+.

```sh
scripts/build.sh -DPAPERBOAT_BUILD_TESTS=ON   # the engine, into engine/build
npm ci && npm run build                       # the page, into web/dist (npm run dev rebuilds on change)
```

## Run

```sh
bin/simplicial ~/flows --port 30471           # the page and engine from this checkout, at http://127.0.0.1:30471
paperboat app install simplicial --from .     # or install this checkout as the app
```

## Test

```sh
scripts/test.sh                               # the engine's tests
npm run typecheck && npm test                 # the page
npm run e2e                                   # end to end; needs engine/build and web/dist
```

[scripts/README.md](scripts/README.md) lists every script and what CI runs.

## Next

- [ARCHITECTURE.md](ARCHITECTURE.md): the map of the code, and where to make common changes.
- [Technical Manual](https://paperboatlab.org/apps/simplicial/technical_manual.html): how the engine works.
- [Writing a station](https://paperboatlab.org/apps/simplicial/stations.html).

## Licence

GNU General Public License version 3 (see [LICENSE](LICENSE)).
