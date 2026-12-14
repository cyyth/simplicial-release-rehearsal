---
help: ["simplicial.dialog.mask#subsystem-files", "simplicial.dialog.open-subsystem#subsystem-files", "simplicial.panel.needs#subsystem-files"]
---

# Flow files

A flow file (`name.psf`) is JSON, small enough to read and to diff: a child of one station (`.pst`), holding only what differs from it. Simplicial writes format 1; it still opens format 0 (full copies of the station's objects and variables) and writes it as format 1 on the next Save.

```json
{
  "paperboat": 1,
  "station": { "name": "cart-pole", "version": "0.2.0", "sha256": "…", "path": "../cart-pole.pst" },
  "overrides": {
    "variables": { "pole_length": 1.2, "cylinders": 6, "kd": { "expr": "kp / 3" } },
    "objects": { "cart-1": { "props": { "mass": 2.5 }, "links": { "b": null }, "pos": [40, 0] } },
    "added": [{ "id": "probe-1", "type": "probe", "props": { "at": "cyl-6" } }],
    "removed": ["cart-2"]
  },
  "variables": [{ "name": "gain", "type": "number", "value": 40 }],
  "flow": { "nodes": [], "edges": [] },
  "board": { "instruments": [] },
  "run": { "duration": 5 }
}
```

- **`paperboat`**: The format: `1`. A newer one is refused, and says so.
- **`station`**: The station it is a child of: its `station.toml` `name` and `version`, the `.pst`'s `sha256` (a station folder, a station under development, has none), and `path`, relative to the flow file with `/`, inside the same hub or folder (absent for an installed station, or one in another hub).
- **`overrides`**: What the flow changed of the station's starter (what it sends first: its variables, its objects), keyed by name and id. A value equal to the station's is left out, and so is an empty part.

  - `variables`: a station variable's new value, or, when more than the value changed, the fields that did (`null`: removed, as a formula's `expr` when it became a value). This is also how a flow picks the make-up a station offers: `cylinders = 6` builds six, as variables are resolved before the station's objects are made.
  - `objects`: the station's objects the flow changed, by id: `props`, `links` (`null`: emptied) and `pos` (its place on the Station's Graph view).
  - `added`: whole objects the user added; `removed`: the ids of the station's objects the user deleted.
- **`variables`**: The flow's own variables (the station's are in `overrides`).
- **`flow`, `board`, `run`**: The Flow canvas (groups included), the user's Board layout, and the run settings changed from the station's defaults.

## Opening one

The station is found at `path` first (when its `station.toml` says `name`), then by `name` in the hub, among the installed stations, and the running ones, the exact `version` first, then the newest. The overrides are applied to the station's starter: the variables, then the objects, removed, changed and added, sent to the station as one `variables.set` and one `station.set`. One that no longer fits (a variable or object the station hasn't, a property its type hasn't, an added object of a type it hasn't) is left out and kept in the file, until it is removed in the warning's **Review** or a version has it again.

A station started on a flow file (`paperboat open name.psf`, which gives it `--psf`) sends its own starter and then the whole file (`psf.load`), and the page opens it on the starter the same way, once: the station sends it again after every reconnect or restart, and the page doesn't put it back over what was done since (a reload of the page neither). When the same station comes back (a restart), the page keeps its flow, as it is, and its own Station and variables, the file's overrides and any edit, and sends them back to it, saying so in the Console; another station on the same address takes its own starter. Another file asks first when there are changes, as **Open** does. The page doesn't know where the file is, so Save asks where to write it.

## Running one headless

`<station> --run --psf name.psf` (and `paperboat open name.psf --run`) runs a flow file without the page, reading it as the page does: its `flow` and `run`, and, in format 1, the station's starter with the `overrides` applied (the variables, then the objects removed, changed and added) and the flow's own `variables` after the station's. A format 0 file's `station_objects` are taken whole, and its `variables` replace the station's of the same name (the others are kept); in a file that says format 1 they are not read, and a `warn` line says so. An override that no longer fits is left out of the run, said as a `warn` log line and listed in the record's `left_out`; the file is not changed. `--var name=value` is set over the flow's variables. A file whose parts don't have their shape (`overrides` not an object, an added object without an `id`, a node whose `id` isn't text…) or of a newer format is refused: the station says why on stderr and exits with 2. A run's record (`--record`) keeps the objects and variables the run had, overrides applied, and the Station's motion on the run clock (even with no Scope), within the replay's memory budget.

## Subsystem files

A subsystem file (`name.pss`) is one subsystem or story on its own, JSON as a flow file is: its inside, the parameters it shows (its mask) and the optional toolkits its blocks come from. It is not a child of a station.

```json
{
  "paperboat": 1,
  "kind": "subsystem",
  "name": "level-controller",
  "version": "0.1.0",
  "toolkits": [{ "name": "control", "version": "^0.3.1" }],
  "params": [{ "name": "kp", "label": "Proportional gain", "type": "number", "value": 2.4, "min": 0, "max": 50, "group": "Controller" }],
  "flow": { "nodes": [{ "id": "pid", "type": "pid", "params": { "kp": { "var": "kp" }, "ki": 0.8 } }], "edges": [] }
}
```

- **`kind`**: `subsystem`, or `story`: one step of a Step flow, with `seconds` and `reset`.
- **`params`**: Variables (`value` is the default) with an optional `label`; `unit`, `min`, `max`, `options` and `group` shape the field in an instance's inspector.
- **`toolkits`**: The optional toolkits its blocks come from, each a `name` and a `version` range, which Save writes as `^x.y.z`. A range is Paperboat's (`paperboat package check` reads it; the grammar is `src/lib/version.cpp` in paperboat): `^1.2.3` (that version or newer with the same major; a 0.x is not locked to its minor), `>=`, `<=` or `<` a version, `1.2.3` or `=1.2.3` exactly, `*` or none for any; parts separated by spaces or commas must all fit (`>=1.0.0 <2.0.0`). Every version has its three numbers (a `v` before them and a `-` or `+` suffix after are read): `^0.1`, `0.1`, `>=0.1`, `~0.1.0`, `>1.0.0` and `1.x` aren't ranges, and one of them makes the check refuse the file's whole list.
- **`flow`**: The inside, with its In and Out blocks as its ports, and `ports`, `expose` and `release` as a group has them.

It is self-contained: a param inside is a value or refers to the file's own `params`; so does a parameter's formula default (`expr`) and a nested `.pss`'s `values`, and a default is never a reference (`{"var"}`: opening refuses it). Save refuses one that uses a flow's, a station's or Julix's variable, or a block linked to a station object, and lists them: each can be exposed as a parameter or take its value.

Placing one ({menu}`Edit > Place a subsystem file…`) links a group to it: the `.psf` keeps the group with its `source` (the `.pss`'s path relative to the flow file, with `/`, inside the same hub or folder; its `name`, `version` and `sha256`), its `values` and the wires that reach it, whose block ids are under the group's (`ctl/in1`). Its inside is read from the file when the flow opens, read-only (**unlink** keeps it as a copy). Saving a group as `.pss` links it the same way. A `.pss` holds others by link too, their paths relative to it.

On opening, a file found at its path whose `sha256` differs has changed: its instances take the new inside, and a value for a parameter it no longer has is kept and said. One not at its path is looked for by its `sha256` among the hub's or folder's `.pss` files (never by its name alone: another file may have it); found once, the reference follows it (written on the next Save). Otherwise the group keeps its ports and wires, Run says why, and its card offers **locate**. A path never leaves the hub or folder: one that does goes missing, and a `.pss` from elsewhere is placed as a copy. Its `toolkits` are asked of `paperboat package check` (paperboat#259), which holds the one version rule every app uses, and what isn't met shows in a line at the top of the bay, one row per toolkit: what it is and the file's blocks it brings that this station hasn't, its state in words, and the one install known to fit (**Install control 0.3.1**, **Update control to 0.4.0**; with several, **Install all (2)**). A toolkit no index has offers **Find in Packages…** (the Launcher's Packages page); a newer major version than the file was made with is said and nothing is offered. Installing runs `paperboat package install` in the background (a build can take minutes), the row showing its latest line meanwhile (*installing control 0.3.1: building control 0.3.1*), and restarts the station to load the blocks; a refusal says the resolver's words, with **Details** in the Console. Its blocks stay lost blocks until then. The line stays until every need is met or you hide it (×), which lasts until the file opens again. When the check itself is refused (a range it can't read refuses the whole list), the line still shows, each row saying it couldn't be checked in the CLI's words, with nothing offered and **Details** in the Console.

## The page's server

The page asks the server it was loaded from, for this computer only (a write needs the page's own `X-Paperboat-Page` header). A route that reads or writes files takes the workspace as `hub=<id>` (a Malachite hub) or `folder=<absolute path>` (a folder on this computer), with the same checks: a path stays inside it, never through a dot entry, and only a `.psf` or `.pss` is written.

- **`GET /__paperboat/workspace`, `POST` `{"folder"}` \| `{"hub"}` \| `{"file"}` \| `{}`**: What the page works in, switched without a restart: `{"workspace": {"kind": "folder" | "hub", "root", "name", "hub"?} | null, "home"}`. A folder inside a hub's is that hub; a file's is its folder's (or hub's), and the answer has its `path` in it; `{}` closes it.
- **`GET /__paperboat/recent`, `/__paperboat/settings`; `POST` `{"clear": true}`, `{"theme"?, "scale"?}`**: The store every Paperboat app shares in `$PAPERBOAT_HOME` (else `$XDG_DATA_HOME/paperboat`, else `~/.local/share/paperboat`): `recent.json` (`{"version": 1, "recent": [{"kind", "path", "hub"?, "app", "at"}]}`, newest first, one per kind and path, 40 at most; a workspace and every flow read or written are added) and `settings.json` (`{"version": 1, "theme", "scale"}`: `scale` is 0.75, 1 or 1.25), each written whole to a temporary file, then renamed.
- **`GET /__paperboat/hub/files?hub=` (or `?folder=`)**: A hub's (or folder's) tree. A `.pst` (and a station folder's `station.toml`) carries `station` `{name, version}`; a `.psf` its `station` header, its `parent` (the hub path of the station it resolves to; `null` when it is found nowhere, with `warn`) for the pickers to nest it under.
- **`GET` and `POST /__paperboat/hub/file?hub=&path=` (or `?folder=`)**: A `.psf` or `.pss` read, or written (to a temporary file, then renamed). A write goes only into the folder or hub this window has open: `folder=` or `hub=` must name that place (a link to it counts as it), never another one, one inside it or one around it, and the path must stay in it (no `..`, no link that leads out); anything else is refused with `simplicial.msg.not-this-folder`. Screenshot and annotate's Save writes `screenshots/<name>.webp`, `.png` or `.scene.toml` the same way.
- **`GET /__paperboat/hub/apps`, `/__paperboat/hub/sessions`**: The installed apps and the types each opens (`paperboat app list --json`), and what runs now (`paperboat session list --json`), as the CLI lists them; `[]` without it. The hub tree and **Switch app…** read them (paperboat-ui#129).
- **`POST /__paperboat/hub/open?hub=&path=&app=` (or `?folder=`)**: Another app's page on this hub or folder at that file (`paperboat app open <app> <root> --no-open`): `{"url": "<its page>?open=<path>"}`; a file the hub tree picks that another app opens. From the page only; an app's name and a file in the hub or folder, else `400`.
- **`POST /__paperboat/package/check`, `POST /__paperboat/package/install?package=&version=`**: What a `.pss` needs (paperboat#259): the body, `[{"kind", "name", "range"}]`, is asked of `paperboat package check --needs <json> --json`, a row per need. The install is `paperboat package install <package>@<version>`, run in the background: `202` with `{"id"}` at once (the same id while that version of that package installs already), then `GET /__paperboat/package/install?id=` says `{"package", "version", "state": "working" | "done" | "failed", "line", "error"}`: `line` the CLI's latest line, `error` its words when it fails (or after 30 minutes, when it is stopped). An unknown id is `404`. From the page only.
- **`POST /__paperboat/package/make`, `POST /__paperboat/package/install?from=`, `POST /__paperboat/package/pack`**: Make a package from these… (paperboat#259): the body `{"name", "files", "dry"?, "to"?, "license"?}` names files of the workspace (paths in it, each a file there, else `400`) for `paperboat package make <name> <files> --json`: `dry` adds `--dry-run` (each file and what takes it, the add-ons) and the answer's `installed`: the `paperboat package list --json` row of the package so named you have already, else `null` (the CLI's own since paperboat#375; asked of `package list` only for an older CLI); otherwise it goes `--to` the folder given, else into the hub's `packages/` (`--hub`) when the workspace is a hub, with `--license`. The answer is the CLI's JSON; a refusal is `502` with its words. `install?from=<folder>` installs a made package (`package install --from … --json`, `--hub` when it is in the hub's `packages/`) in the background, as above; its state, once done, has `installed`: how many add-ons the answer says went in, which the made toast says. `pack` takes `{"folder", "to"}` (`package pack <folder> --to <to>`). A package name is a-z, 0-9 and `-`; folders are full paths; from the page only. `install?from=` and `pack` take only a folder this server's `make` wrote (by its real path, so a symlink to it counts), else `400`: the page installs or packs nothing but what it made.
- **`GET /__paperboat/subsystems`**: The block library's Subsystems shelf: `[{"package", "file", "pss"}]`, every `.pss` the packages installed (`$PAPERBOAT_HOME/subsystems/<package>/`), with what it holds.
- **`GET /__paperboat/station/find?hub=&path=` (`?folder=&path=`, or `?name=&version=`)**: `{"found": {"where": "path" | "workspace" | "installed" | "running", "path", "name", "version", "sha256"?, "port"?}}`, or `{"missing": {"name", "version"?}, "looked": [{"where", "at"?}]}`.
- **`POST /__paperboat/station/start?hub=&path=` (`?folder=&path=`, or `?name=&version=`, an installed one)**: Starts the `.pst` or station folder (`paperboat start`) on a free port from `51301` and answers `{"port", "url"}`; the page waits on `/__paperboat/status` and reads what the start wrote from `GET /__paperboat/station/log?port=`.
- **`GET /__paperboat/variables.remote`**: Julix's variables as this server has them: `{"source", "variables"}`, as a station's `/variables.remote`. Julix finds the server by its record in paperboat's runtime dir (`$PAPERBOAT_RUNTIME_DIR`, else `$XDG_RUNTIME_DIR/paperboat`) (`station-<port>.json` with `"page": true`, which no station list shows) and sends it `variables.set` with its `source` on a WebSocket at the record's `ws_url` (`/__paperboat/share`), as it does a station. The server closes a WebSocket at any other path, so a page that takes it for its station (Simplicial started with no file) sees nothing answers and asks for one (#88). The page shows them with no station, and hands them to the station it connects to.
