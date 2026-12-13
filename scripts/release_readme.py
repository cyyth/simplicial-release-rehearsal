#!/usr/bin/env python3
"""The release tarball's README (scripts/pack.sh): the checkout's, for where it is unpacked.

It says which Simplicial this is and the oldest Paperboat it needs (the engine's version, engine/CMakeLists.txt, and
MIN_PAPERBOAT in scripts/package_station.py: the README of a checkout names neither, so there is nothing to keep in
step), and a link to a file or folder the tarball does not carry (docs/, ARCHITECTURE.md) goes to the repository's
`main` on GitHub, not nowhere.

usage: scripts/release_readme.py <checkout> <folder>   (writes <folder>/README.md)
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True  # no __pycache__ in the scripts/ that pack.sh copies
sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_version import engine_version  # noqa: E402

REPO = "https://github.com/paperboatlab/simplicial"
MIN_PAPERBOAT = re.compile(r'^MIN_PAPERBOAT\s*=\s*"([^"]+)"', re.M)
# a Markdown link to a path of the checkout: not a URL, not an anchor
LINK = re.compile(r"\]\((?!https?:|#|mailto:)([^)\s#]+)(#[^)\s]*)?\)")
DOCS_LINE = "**Docs:**"


def readme(checkout: Path, folder: Path) -> str:
    text = (checkout / "README.md").read_text(encoding="utf-8")
    version = engine_version((checkout / "engine" / "CMakeLists.txt").read_text(encoding="utf-8"))
    minimum = MIN_PAPERBOAT.search((checkout / "scripts" / "package_station.py").read_text(encoding="utf-8"))
    if version is None or minimum is None:
        raise SystemExit("release_readme: no engine version or MIN_PAPERBOAT to name")
    if DOCS_LINE not in text:
        raise SystemExit(f"release_readme: README.md has no {DOCS_LINE} line to put the version before")
    text = text.replace(
        DOCS_LINE, f"**This is Simplicial {version}.** It needs Paperboat {minimum.group(1)} or newer.\n\n{DOCS_LINE}", 1
    )

    def link(m: re.Match[str]) -> str:
        path = m.group(1)
        if (folder / path).exists() or not (checkout / path).exists():
            return m.group(0)
        kind = "tree" if (checkout / path).is_dir() else "blob"
        return f"]({REPO}/{kind}/main/{path.rstrip('/')}{m.group(2) or ''})"

    return LINK.sub(link, text)


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    checkout, folder = Path(sys.argv[1]), Path(sys.argv[2])
    (folder / "README.md").write_text(readme(checkout, folder), encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
