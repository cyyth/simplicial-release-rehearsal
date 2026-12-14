---
help: ["simplicial.panel.example-banner#examples", "simplicial.dialog.copy-example#examples", "simplicial.dialog.example-offer#examples", "simplicial.page.start#files", "simplicial.dialog.open#files", "simplicial.dialog.open-file#files", "simplicial.dialog.open-folder#files", "simplicial.dialog.choose-folder#files", "simplicial.dialog.connect-hub#files", "simplicial.dialog.open-from-hub#files", "simplicial.dialog.save-to-hub#files", "simplicial.dialog.unsaved#files", "simplicial.dialog.flow-station#a-flow-and-its-station", "simplicial.dialog.find-station#a-flow-and-its-station", "simplicial.dialog.review#a-flow-and-its-station", "simplicial.dialog.server-gone#when-simplicial-stops"]
---

# Getting started

## Install

```sh
paperboat app install simplicial
paperboat app open simplicial ~/flows
```

`app open` opens Simplicial in that folder (the current one when none is given).

Simplicial runs on Linux x86\_64: Ubuntu 24.04, Fedora 40 or newer (glibc 2.39 and the system's libstdc++, GLIBCXX 3.4.33). There is no macOS or Windows release yet.

Optional toolkits add blocks (`simplicial toolkit install control`). They install per user, in `$PAPERBOAT_HOME/toolkits`, and a station loads them when it restarts. Building one needs CMake and a C++ compiler; the install says which is missing, and the command that installs it, before it changes anything ([User Manual](user_manual.md)). A toolkit that ships a WebAssembly plugin needs neither: from Paperboat 0.6.0, `paperboat package install optimization` installs optimization 0.2.3 with its plugin and builds nothing ([User Manual](user_manual.md)). Packing a C++ station (`paperboat pack`) builds its module in Paperboat's build image, which needs podman or docker but no CMake or compiler ([Writing a station](stations.md)).

> [!note]
> Not written yet: opening a station and a first run.

## Examples

Press {kbd}`Ctrl K` and type `example`: **Open example: \<name\>** lists Paperboat's examples for Simplicial (`paperboat example list --app simplicial`). Picking one opens it where it is, in a new window, on the example's own station, with a line at the top: run it as it is, or **copy it to \<folder\>** to change it. The folder is the one this window works in (with none, Simplicial asks for one); the copy opens in a new window of its own. Without Paperboat installed the list is empty.

An example that came with a package shows the package's name beside it, in the search and on that line. The examples of packages you don't have yet are listed after the rest, under **Examples in packages to install** (`paperboat example list --app simplicial --index`, which [paperboat#427](https://github.com/paperboatlab/paperboat/pull/427) adds). Opening one says what its package adds and offers **Install and open**: the package installs as any install does, then the example opens.

An example is read-only: its Flow, Station page and Variables don't change, Save and Save as are off, and nothing is written into its folder. A run works as usual; a C++ example builds in `$PAPERBOAT_HOME/cache/simplicial/examples`, not in its own `build/`. A Julia or Python example's code can't write into the example either (Paperboat 0.2.0-beta.9 or later): a file it writes by a relative path lands in the runtime's own working folder, and a write into the example fails with "… is read-only: it is an example; copy it to change it". The line at the top is there however the window was opened. An example isn't added to Recent, and an example's hub isn't listed among the hubs. The copy is yours to change.

## Ports

The page is served on `http://127.0.0.1:30471`. Each station runs on its own port, from `51301` up: the examples take `51301` to `51310`, and further stations the next free ones.

## Files

Simplicial works file by file:

- `.pst`: a Paperboat Simplicial Station, the definitive station: its code and blocks, the scene (the objects, their properties and links), its variables, its starter flow and Board. Simplicial never writes one; a new version is packed (`paperboat pack`).
- `.psf`: a Paperboat Simplicial Flow, a child of one station: only what differs from it (the station variables and object properties it changed, objects added or removed, the flow's own variables, the flow, the Board, the run settings). It points to its station by name, version and a path relative to itself; [Flow files](flow_files.md) has the format.

Simplicial works in a **workspace**: a folder on this computer, or a Malachite hub. With none, the **Start** page fills the window: Open folder…, Open file…, New flow, Connect to a hub… and Recent (the folders, hubs and flows you opened last, in every Paperboat app). The workspace is named after the menu bar; its menu opens another folder, switches the hub, or closes it (back to Start). The File menu is the same in every app: New flow, Open file… (Ctrl O), Open folder… (Ctrl Shift O), Open recent, Connect to a hub…, Save (Ctrl S), Save as… (Ctrl Shift S), Close file, Close folder (or Close hub) and Settings… (Ctrl ,).

- **In a hub**, Open file… and Save as… are Simplicial's own picker over the hub: **By station** shows each `.pst` with its flows under it wherever they sit, and the flows whose station isn't found under **No station**; **Folders** shows the hub's tree.
- **Outside a hub**, Open file… asks: a local file, or Connect to a hub… (without Malachite there are no hubs, and it goes straight to the local file). In a Paperboat window the local file, a folder and Save as… are your system's dialogs; in a browser you type the path, and Save as… downloads.
- A file opened from **outside the workspace** switches to its folder, or to the hub that holds it.
- **Closing** a flow with changes not saved asks first: Save, Don't save, or Cancel. From 0.4.1 an empty untitled flow asks nothing ({kbd}`Ctrl W`, then Open folder…), and a flow another app opened here (from Malachite or Julix) isn't marked changed.
- **Saving** writes only into the folder or hub this window has open; a save anywhere else is refused, and says to open that folder or hub first (from 0.4.1; Screenshot and annotate's **Save…** too).

The theme (Light, Dark or System, in {menu}`Settings > General` or {menu}`View > Theme`), the interface scale (Compact, Default or Large, in {menu}`Settings > General`) and Recent are kept in `$PAPERBOAT_HOME` (`recent.json`, `settings.json`) for every Paperboat app: a theme or scale picked here is the one every app starts in.

### A flow and its station

A window works on one station. Opening a flow finds its station: at the flow's path first, then by name in the hub, among the installed stations (yours), and the running ones (the exact version first, then the newest). On this window's station the flow opens at once; on another, Simplicial asks first: **Switch** starts that station if it isn't running and reopens the window on it with the flow, **New window** does the same in a new one. Picking a `.pst` opens its station on its starter, a new flow.

What Simplicial says when a flow and its station don't meet:

- **Can't find** the station anywhere it looked: **Find the station…** (a `.pst` in the hub; one with another name asks before it is used), **Open without a station** (the flow read only, its blocks unknown, nothing runs), or Cancel.
- The station Simplicial **started** for the flow calls itself another name than the flow's (a station whose engine name isn't its `station.toml` name): it is started once, never again. Simplicial says which names differ and offers **Open on this station** (the flow on the station it started) or Cancel; the station keeps running in the window.
- Found **elsewhere** than the flow's path: it opens there, and the flow is marked changed; the notification's **Save** keeps the new place.
- Another **version** of the station, or the same one changed since the flow was saved: a warning. A change that no longer fits (a variable gone, an object or property renamed, an object of a type the station hasn't) is kept in the file, unused, like a lost block; the warning's **Review** keeps or removes each. The bell keeps both notifications, their keys too.
- The station **doesn't start** (its build fails, say): the wait screen says why, with **Show log**, **Retry** and **Open without a station**. From 0.4.1 a start Simplicial refuses (a `.pst` that runs an FMU: [Writing a station](stations.md)) says why there too, instead of *Waiting for the station · retrying*.
- Saved in **another hub or folder** than its station's: the flow finds it by name next time.

A value the flow changed of its station's has a dot after its name, in the **Variables** card and in an object's properties on the Station page; point at it to see the station's value. **Reset to the station's** (in an open variable; the dot itself on the Station page) puts it back. The Flow's head names the file; a dot after it means there are changes not saved. {menu}`File > New flow` starts again from what the station started with. The browser also keeps unsaved work as you go: after a reload Simplicial offers it back (**Restore your last session?**).

### When Simplicial stops

When the window's server or its station's is gone, or another session has taken its place, the window says *Simplicial stopped*, with **Reload** and **Close window** (from 0.4.1; before, it went on reconnecting). It never carries on with another session's station: [Technical Manual](technical_manual.md), Which server a window is on.
