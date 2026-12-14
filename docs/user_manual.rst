User Manual
===========

.. help-id:: simplicial.panel.pages

Simplicial has one shape, on three pages.

Setup
-----

.. help-id:: simplicial.panel.station

A 2D/3D scene of things, their settings and how they connect.

.. note:: Not written yet: the Station page, picking and editing a station object, properties.

Flow
----

.. help-id:: simplicial.panel.flow

A node graph that turns the setup into results.

Wires run square round the blocks. Wires that leave one output run as one line and branch off it,
with a dot at each branch point. To take a signal to another input, drag from its output again,
or pull a branch out of any of its wires: Ctrl-drag (or right-drag) the wire onto the input.
**Arrange** lays the blocks out left to right along their wires; a feedback wire runs back below them,
branching off its output's line like any other.

**Selecting** (from 0.5.0). Ctrl-drag (:kbd:`Cmd` on a Mac) on the canvas draws a selection rectangle, a thin line in the accent colour that
is there only while you drag. Once you let go, no box is drawn round the selection: each selected block has a thin accent
outline, and the wires selected with them are drawn in the accent colour, a little thicker, with their arrows, handles
and remove keys. A bar above the selection names it (*2 blocks · 4 wires*) and offers Comment, Group and Delete. A
click on one block selects it and draws its wires darker than the rest.

Variables
~~~~~~~~~

.. help-id:: simplicial.panel.variables

A number setting takes a number, a variable's name or a formula of them (``kp / 5``), as you type it.
Typing a name lists the variables it may mean, each with its type and value, and ↓ with no name typed
lists them all (the one taken replaces the value): ↑ ↓ to pick one, Tab, Enter or a click to take it,
Esc to hide the list (twice: to undo the edit). Leaving the setting, by Enter or a click elsewhere,
sets it. A setting bound to a variable shows its name in an outline. A number setting lists the number
and boolean variables; a matrix setting (a Matrix block's rows) takes its rows or a matrix variable's
name, and lists the matrix variables; a Variable block chooses its variable from a list of them all. Point at a variable in the **Variables** card to see the blocks that use it
(a subsystem is marked when a block inside it does); click anywhere outside an open variable to fold it.

**Julix's variables.** While Julix runs on this computer, its session's variables show in the
**Variables** card under **From Julix**, read-only, as they were when its last run ended: numbers,
booleans, text, and arrays as a ``matrix`` by its rows (a vector is a column), up to 4096 values (a
larger one says so, and has no value to use). They show with no station running too, and a station
started later has them at once. A setting binds to one like to any variable, and a run
takes the value Julix has then. A name the flow has itself is the flow's (its Julix row is greyed):
Julix fills in only what the flow doesn't define, as MATLAB's workspace does under a Simulink model's.
They are never saved in the flow file, and they go when Julix closes. With more than one Julix window open, the
card has the variables of each, a name in the latest run's over the same name in another's.

Block library
~~~~~~~~~~~~~

.. help-id:: simplicial.dialog.block-library

**Add block**, in the Flow's head, opens the block library: every block the station offers, as a card
with its name, its kind, what it does and its ports (inputs → outputs), under its toolkit, as the
Launcher's Packages page lists them. The toolkits are down the left: **Built in** (base, signal, math, …), the
station's own blocks, then the installed ones, each with how many blocks it has; pick one to see only its
blocks. Type to search names, descriptions, ports and params.
Arrows choose a card, Enter or a click adds it in the middle of the Flow, or drag it onto the canvas:
dropped on a wire it fits, it goes into the wire; near a free port, it is wired to it. Esc closes. Optional
toolkits that aren't installed are listed under **Not installed**, with their blocks and how to install
them. To add a block where you are, press ``/`` or double-click the canvas: quick add, a search at the
cursor.

**Subsystems** lists the packages that hold subsystem files, a card for each file under the package's name
(``mytools/tank``), so one never takes a block's place; a search finds them too. Enter or a click places a copy
of it on the Flow, as a ``.pss`` from outside the hub is placed: it stays as it is when the package changes.

.. note:: Not written yet: the Graph view.

Run
---

.. help-id:: simplicial.panel.board
   simplicial.panel.run-controls
   simplicial.dialog.console

Live monitoring: progress, plots and logs.

**Run and replay.** A run goes **as fast as it can** by default: it computes the whole run, and the
Scope, the Graph and the Station show where it ended. Then the **replay** row at the top of the run
dock plays it back on a timeline: play and pause, drag the line (or ← and →, a sample at a time; Home
and End) to scrub, the replay's speed (0.1× to 10×, or **Custom…**: any from 0.1× to 100×) and loop. **Esc**, or a new run, goes back to where
the run ended; the speed and loop you picked stay for the next replay.
The Board's instruments, the Station page and the 3D view follow the playhead. A flow needs no Scope
to be replayed: when the Station moved, its moves are the timeline, so ▶ replays the Station alone
(← and → then step a frame of the Station at a time). A run that failed says why in the run controls:
a station that ran out of memory, the block that failed it, or the run's own error when no block did
(a run setting the station refused). A run that failed or was stopped replays up to
where it stopped; a run that neither plotted nor moved the Station has nothing to replay. A long run
keeps the Station's moves within a budget (20 000 frames or about 64 MB): past it, every other frame
goes, evenly over the whole run, and the first and last stay; **⋯** then says how much the replay keeps. To watch a run as it
goes instead, pace it: the dock's speed (**at**) is **max** (as fast as it can), or times real time:
0.1×, 0.5×, **1× (real time)**, 2×, 10×. At max, a run is paced in real time anyway, and the
Console says why, when it is meant to be worked or heard as it goes: a flow with a Key, a Key Hold,
a Switch, a Choice or a Speaker, a flow with a tunable variable, or a run until cancelled (∞).

Run settings
~~~~~~~~~~~~

.. help-id:: simplicial.dialog.run-settings

**Run settings.** Run › Run settings… says how the next run goes: its **length** (0 runs until
cancelled), its **speed** (as fast as it can, or times real time; during a run, a new speed changes
the run at once) and its **clock step** (how often blocks run and monitors sample; the run notch rounds it like
its other numbers, dt 0.01667 s), then the
**solver** every block and station object whose own solver is auto integrates with, and that
solver's options (the tolerances and steps of RK45, CVODE and IDA; the sub-steps of RK4, RK2 and
Euler). A fixed-step solver steps by the clock step. An adaptive one (RK45, CVODE, IDA) picks its
own steps to meet its tolerances. As in Simulink, every block has a **sample time**:

- **Continuous**: the station's Models (on the run's solver, ``auto``), blocks with continuous
  states (an integrator, a continuous PID), sources of time (a Sine, a Step, a Ramp, a Clock) and
  pure blocks fed by any of them (a Gain, a Sum, a Saturation). The run integrates their states with
  one solver and evaluates these blocks at the solver's own steps, minor ones too, so a loop through
  them is as accurate as the tolerances, and a Sine is drawn at the solver's steps.
- **Discrete**: blocks with a state, a clock, keys or randomness of their own (a PD on Δe/dt, an
  Interval, a Delay, a timer), objects that step themselves, and Models on a solver of their own.
  They run only at their sample hits, every clock step, and the solver's steps stop at each.
- **Discrete at a rate of its own**: a block with a **sample time** param (``sample_time`` > 0, s, and
  ``sample_offset``) runs at offset + k·sample time only, as Simulink's Ts with an offset: its
  outputs hold between its hits, its dt is the time since its last one, and every hit is a step of
  the run. What it feeds inherits its rate. A flow with only such rates (nothing continuous, nothing
  on the clock) steps from hit to hit. The overlay colours each rate, fastest first: red, green,
  blue…
- **Constant**: a Number or a Matrix, and pure blocks fed only by constants: they never change
  during the run.
- **Inherited**: a pure block (a Gain, a Sum) takes its inputs' sample time: continuous if any is,
  else discrete if any is, else constant.

With nothing discrete, the run's steps are the solver's (up to **Max step**; 0 is a fiftieth of the
run), and the Scope and Graph sample at them: a tighter tolerance draws a finer, more accurate
trace. With no continuous state, there is nothing for the tolerances to control, so an adaptive
solver takes its max step, as Simulink's does: a Sine into a Scope on RK45 is drawn every max step.
**Output** says how Scopes and Graphs log a run, as Simulink's output options: **Refine** draws
that many points per solver step, the continuous signals evaluated inside the step (a Sine at
RK45's max step comes out smooth with Refine 4, Simulink's default for ode45), and **Output step**
draws at its multiples only (0: at the solver's steps). Neither changes what the run computes.
The Console lists what runs at which, and **View › Sample times** outlines each block on the Flow
in its sample time's colour, as Simulink does (continuous black, discrete red, constant magenta).
A Step flow's blocks get theirs too: its steps tick at the clock, and the run's solver integrates
its continuous blocks, a story's only while a path is at it (they hold while none is). A story runs
for exactly its **seconds** (a step of the run ends there), and its **until** is an event: the run
ends a step where until turns positive, and the story leaves right there. The Continuous blocks come with every station, as Simulink's
Continuous library: Integrator (with limits and a reset), Derivative, Transfer function,
Zero-pole-gain, State space, PID and Transport delay. So do the Discrete ones (Unit delay, Zero-order
hold, Discrete integrator, Relay, Rate transition), and the signal package has a **Pulse** generator
and math a **Signal switch** (Simulink's Switch: u1 when u2 meets its criterion, else u3);
a Relay's and a Signal switch's switching points are zero crossings, where a step of the run ends, and a
Pulse's edges, a Step's jump, a Ramp's corner and a Square's edges are breakpoints, known ahead, where one
ends too (however narrow the pulse). A loop through continuous blocks with
no state in it fails the run, naming it. Objects that step themselves follow only the clock step, and the
Console says so when a solver setting can't reach anything. Each row says what the station's default is; a change applies as made, and the flow keeps
only what differs from its station in its file. **Reset to the station's** drops them all. The run
dock's length and speed are the same settings.

Run results
~~~~~~~~~~~

**Every run keeps its results** (from 0.5.0). As a run goes, the engine writes its results file (``.pbr``, Paperboat's results
format) into its cache, ``<PAPERBOAT_HOME>/cache/simplicial/runs/``, and keeps the last three runs there; a new run
takes the place of the oldest. The file is the folder form while it is written and after (unzipped: each part a
plain-text file you can open), so a run that stops on a crash leaves a file that reads up to where it stopped.

What it holds is every sample the Scopes, Graphs and instruments took, nothing thinned (the Board draws fewer
points than it is given; the file keeps them all), one table a time base: the inputs sampled together share a
table, ``t`` first, then a column each (a vector a column per component, ``pos[1]``, ``pos[2]``…). Beside the
tables, what made the run, as much as there is:

- ``parameters.csv``: the flow's variables, every block's params, the station's props and the run's settings, each
  with the value the run had (from 0.5.1: a param bound to a variable or a formula has the value it got, not the
  reference);
- ``events.csv``: the stop, a Lamp's changes, a Step flow's steps;
- ``log.csv``: what the run said in the Console;
- the seed each **Random Number** and **Random Boolean** drew from, the one it was given or, with seed 0, the one
  it drew: give that seed to the block and the run draws the same numbers again;
- the toolkits and the station's module, with their versions and hashes; Simplicial's version; the OS and the CPU;
- copies of the flow file and of the station's text files (``station.toml``, ``descriptor.toml``, its code), 8 MiB
  in all; the station's module by its hash only.

**From the command line** (from 0.5.0), a saved flow runs once, headless, and writes its results file where you say:

.. code-block:: console

   $ paperboat run flows/motor-step.psf --results runs/motor-step.pbr
   $ paperboat open flows/motor-step.psf --run --results runs/motor-step.pbr

The file is the zip form, made when the run ends; a run that can't write it exits with 1. The samples are in the file, not on the screen: the command prints how the run ended, a warning or an error of the run, and the file's path. From 0.5.1 the path is printed when the run failed as well (its file holds the log and what made it), an error of the run goes to the error output, and a file that can't be written is reported once; ``--verbose`` prints every message of the station too. In Julia,
``load_results("runs/motor-step.pbr")`` (JulixBase) reads it; unzipped, a spreadsheet opens each table.

Runtimes and toolkits
~~~~~~~~~~~~~~~~~~~~~

.. help-id:: simplicial.dialog.toolkits

**Runtimes.** Run › Manage runtimes… opens the Paperboat Launcher on its Runtimes page, where the
Julia and Python stations run (``paperboat launcher --page runtimes``).

**Toolkits.** Run › Toolkits… (or **Toolkits…** in Settings › Simplicial, and on a toolkit the
block library lists as not installed) opens the package manager: **toolkits**, the optional
toolkits installed into the engine that serves the station, each with its version, Update when a
newer release is out, and × to remove it (not one the station needs); **registry**, every toolkit
paperboat lists, to search, read and add at a pinned release (or ``dev``). The registry is
``paperboat toolkit list --json``: the toolkit packages of paperboat's indexes, with their pinned
releases (`paperboat#256 <https://github.com/paperboatlab/paperboat/issues/256>`_). Simplicial never reads an index itself. A command (``simplicial toolkit list``,
``toolkit install``) waits for paperboat's answer, 10 s at most, then stops it. The station and page
servers ask in the background, so a slow paperboat never holds the Toolkits window or a start: they use
the last answer or ``toolkits.toml`` meanwhile. A reply over 8 MB, or a toolkit name that isn't a
package name, isn't used. With ``$PAPERBOAT_DATA_DIR`` set, or a
``paperboat`` older than that, it reads paperboat's ``toolkits.toml`` (beside the ``paperboat``
command, or in ``$PAPERBOAT_DATA_DIR``), which ships for one more release. Without either, the
registry says so and lists none. Installing builds the
toolkit against the engine; the Console shows what it prints. **Restart station** brings its blocks
in.

Unless the toolkit comes with a WebAssembly plugin (below), an installed Simplicial builds it as a native plugin, with the computer's CMake and a C++ compiler:
the scratchpad and Python and Julia stations load it, and so does a C++ station that runs natively (an FMU, or a
toolkit Paperboat's build image doesn't carry). A C++ station that runs from its module gets the toolkit from
Paperboat's build image and needs neither the plugin nor the tools. When CMake or a compiler is missing, the install
says which before it changes anything, with the command that installs it on this computer, then install the toolkit
again:

.. list-table::
   :header-rows: 1

   * - System
     - Command
   * - Fedora, RHEL
     - ``sudo dnf install cmake gcc-c++``
   * - Debian, Ubuntu
     - ``sudo apt install cmake g++``
   * - openSUSE
     - ``sudo zypper install cmake gcc-c++``
   * - Arch
     - ``sudo pacman -S cmake gcc``
   * - macOS
     - ``xcode-select --install``, then ``brew install cmake``
   * - Windows
     - ``winget install Kitware.CMake``, then Visual Studio Build Tools with *Desktop development with C++*

Installed through a Paperboat package, a toolkit that failed this way waits: ``paperboat package doctor`` says so and
``paperboat package doctor --fix`` installs it once the tools are there.

A toolkit that ships a WebAssembly plugin (``<name>.plugin.wasm``, `simplicial#412
<https://github.com/paperboatlab/simplicial/issues/412>`_) needs neither tool: installing it builds nothing. The
optimization toolkit does, from 0.2.3. Its package's index entry pins the plugin by sha256, and from Paperboat 0.6.0
``paperboat package install optimization`` (or **Install** on the Launcher's Packages page) fetches it, checks it and
passes it on. A ``paperboat`` older than 0.6.0 skips that entry with a warning and installs optimization 0.2.0, which
is built as a native plugin as above. The Toolkits window and ``simplicial toolkit install <name>`` fetch no plugin and
build the native one. You can also give a plugin yourself: ``toolkit install <name> --path <dir> --plugin <file>``.
The install checks that it loads and that its blocks are that toolkit's, keeps it as ``lib/<name>.plugin.wasm`` and
builds nothing. ``toolkit list --json`` says which plugin each installed toolkit has: ``"plugin": "wasm"`` or
``"native"``. How the index entry gives the plugin is in Paperboat's technical manual, :pb:`The package manifest <paperboat/technical/packages#the-package-manifest>`.

The scratchpad and Python and Julia stations run such a toolkit's blocks in WebAssembly, on Wasmtime, with the numbers
a C++ station's module gives. A C++ station gets the toolkit from its module, as before. optimization's ``nlp`` says
there that it needs Ipopt, as it does in a module: Ipopt doesn't build for WebAssembly. ``qp`` and ``lp`` run.

From 0.5.0, a WebAssembly toolkit's blocks in the scratchpad read only the folder you have
open, read-only, and nothing else. A file param is relative to that folder, and a file outside it is refused, with a
message that names the folder; it never falls back to the native plugin. Open the folder that holds the file first.
With no folder open (the Start page), every file param is refused. Simplicial 0.4.1 opened no file for such a block in the
scratchpad. A Python or Julia station gives the blocks its own folder read-only and ``output/`` read-write.

Toolkits are also add-ons of Paperboat packages. Simplicial's ``addons.toml`` tells Paperboat that
add-ons of kind ``toolkit`` are Simplicial's, so ``paperboat addon add toolkit <folder or git URL>``
and a package that holds a toolkit install it through ``toolkit install <name> --path <dir>``
(Paperboat's technical manual, Packages). A toolkit from a package is kept at the version it has there
(Paperboat says it in ``PAPERBOAT_ADDON_VERSION``), so **Toolkits** shows *control 0.3.0*, not *local*; one
added from a folder of your own is *local*. ``simplicial update`` leaves a toolkit from a folder as it is: its package updates it.

A package's subsystems are add-ons of kind ``subsystem-library``: a folder of ``.pss`` files, which
``library install <package> --path <dir>`` keeps in ``$PAPERBOAT_HOME/subsystems/<package>/`` (``library list``,
``library uninstall <package>``), for the block library's **Subsystems** shelf. ``paperboat package make`` puts
``.pss`` files in one (``make = [".pss"]`` in ``addons.toml``).

Make a package
~~~~~~~~~~~~~~

.. help-id:: simplicial.dialog.make-package

**Make a package from these…** makes one from your own subsystems:

1. In **Show files** (the Files key in the bar's well, Ctrl Shift E), choose the ``.pss`` files: Ctrl or Cmd
   click adds or takes away one, Shift click takes the run from the last one pressed, and Shift ↑ ↓, Ctrl Space,
   Ctrl A and Escape do the same from the keys. A plain click still opens a file.
2. Open the menu on one of them (a right click) and choose **Make a package from these…**; it says how many files.
   On a file you haven't chosen, the menu is that file's alone. The command search (Ctrl K) has it too, greyed
   while no file is chosen, with why: *choose files in Show files first: Shift or Ctrl click*.
3. The dialog shows each file and what takes it (a file nothing takes is greyed), what it becomes
   (``mytools/tank`` on the Subsystems shelf) and what it needs (the toolkits the files were saved with, each with
   the files that use it). **Add files…** lists the folder's other files something takes (a ``.jl`` for Julia, say),
   unticked: tick those to put in too. Name it: a-z, 0-9 and ``-``, and **Make package** stays off until the name is
   one. It starts at 0.1.0. The licence starts at CC-BY-4.0 for subsystems alone (*subsystems: CC-BY-4.0; free,
   always*), and at CC-BY-4.0 AND MIT when code goes in too (a Julia package, say); you can change it. What it
   becomes is asked of ``paperboat package make --dry-run`` again as the name and the files change, and only the
   latest answer counts. A name you have a package of already is warned of, with where yours came from (*A package
   named control is installed · from paperboat-index*), for the name you typed last only: pick another, or make it
   anyway and choose which to keep when it installs.
4. **Where:** in a hub, its ``packages/<name>/`` (added to the hub's ``hub.toml``, so it travels with the hub);
   otherwise a folder you choose (the window's folder dialog, or a path you type in a browser), the last one
   remembered. **Install it for me now** is on unless you turn it off.

**Make package** runs ``paperboat package make``, which copies the files and never moves them, then
``paperboat package install --from`` the folder it made when **Install it for me now** is on. One notification says
how it went, with the install's latest line while it runs, and **Show in Packages** and **Save as .pbpkg…**
(``paperboat package pack``, one file to share). An install that fails leaves the package made: the notification
says *not installed*, with the install's words. A refusal of the make is ``make``'s own words, and nothing is
written.

A toolkit installed, updated or removed anywhere while a station runs (Paperboat Launcher › **Packages**,
``paperboat package install`` in a terminal, another app) is announced in the window: *Toolkit control
updated to 0.3.1 · the station "cart" runs the old blocks until it restarts*, with **Restart station** and
**Later**. A toolkit the station needs that was removed is said missing instead (*the station "cart"
needs control to start again*), with no Restart, since it couldn't start without it. A station that
doesn't use the toolkit has nothing to restart, and the note only says so. A
toolkit Simplicial installs says *from Simplicial* in the Launcher's notifications.

.. note:: Not written yet: run styles (Signal, Step, Once), the run dock, endless runs and Cancel,
   Board tiles, run records.

Settings
--------

.. help-id:: simplicial.dialog.settings
   simplicial.dialog.choose-station

File › Settings… (Ctrl ,) opens one window with its pages in a rail; a change applies at once, with
no Save.

- **General**: the theme, Light, Dark or System (it follows your computer's), and the interface scale, Compact (75 %), Default or Large (125 %), which sizes text, icons and keys alike. Both
  apply to every Paperboat app and are the ones they all start in next time. **Other apps**: **Open other apps'
  files**, Morph in this window (this window turns into the other app; the default) or New window, and **Keep the
  previous app running**, the minutes the app a window morphed away from keeps running so switching back is quick
  (10 by default; 0 stops it at once). Both apply to every Paperboat app.
- **Simplicial**: **Station**, the one this window is on, with Choose a station… (it opens by itself when Simplicial starts with no file, and its Open .pst… opens a station package) and Toolkits…; **Runs**, the
  station's run defaults, with Run settings… (what a flow changes is kept in its file); **Canvas**,
  the Flow's minimap in Navigator, on or off.
- **Hub**, while Simplicial works in a hub: its name and folder, Switch hub… and Close hub. The hub's
  own settings (its name, author and history) are set in Malachite.
- **Shortcuts**: every key, by menu, and the Flow canvas's.

Keyboard shortcuts
------------------

.. help-id:: simplicial.dialog.search
   simplicial.dialog.app-switcher

Help › Keyboard shortcuts (Ctrl /) opens Settings on Shortcuts, the full list. With something picked
on the Flow, Ctrl / comments it out instead. The ones you use most:

- Ctrl K: search the commands, blocks, variables, stations and examples (**Open example: <name>**
  opens one where it is; its banner's **copy it to <folder>** copies it to change it:
  :doc:`getting_started`); ``/`` or a double-click on the Flow: add a block there (the Flow's
  **Add block** opens the whole library).
- Ctrl N, Ctrl O, Ctrl Shift O, Ctrl S, Ctrl Shift S: new flow, open a file, open a folder, save,
  save as.
- Ctrl R: run; Esc: cancel the run.
- Ctrl Shift E (or the Files key in the bar's well): **Show files**, the hub's files, over the Flow. A flow or a
  station opens here; another app's file opens in its app (this window turns into it, or a new one opens:
  Settings › General). Esc closes it. From 0.5.2, its folders start closed but the ones holding the open flow;
  the ones you open are kept for this folder or hub on this machine, and **Collapse all** at its top closes them.
  ↑ ↓ move, Left and Backspace go up to the folder above (nothing in Show files deletes), Enter opens. Deep down,
  a band over the list names the folders above; click one to go up to it. Long names are cut in the middle,
  keeping the extension, and a row's tooltip has the whole path.
- Alt A: **Switch app…**, the apps running on this folder or hub and its recent files; Alt Left (or the
  mouse's back button): back to the app a morph came from, Simplicial included (from 0.4.1). Switch app and **Open in
  Malachite** (Settings › Hub) open one window: this one turns into the app, or a new one opens, as Settings › General
  says.
- Alt 1, Alt 2, Alt 3: the Station, Flow and Board pages; Alt M: the next view mode.
- Ctrl Alt B: the Variables card; Ctrl J: the Board drawer (Commander); Ctrl \`: the Console.
- Ctrl Shift F (Cmd Shift F on a Mac, View › Focus mode; from 0.3.0): **focus mode**, every drawer of every view mode
  collapsed (the Variables; Commander's Board drawer; Lookout's Station and Flow drawers), the page rail and the bar
  as they are; the same key opens them again as they were. It works on the canvas too; Esc doesn't leave it.
- On the Flow canvas, ``?`` lists what the pointer and the keys do there.
- :kbd:`Alt S` (:kbd:`Option S` on a Mac; from 0.4.1): **Screenshot and annotate…** (see Screenshots, below).
- F1 (from 0.4.1, Help › Docs): the docs page of the panel, page or dialog that has the focus, in the docs of the
  version running; elsewhere, Simplicial's docs. A notification with an entry in the docs has **Learn more**, which
  opens it.

In a narrow window (from 0.3.0) the pages keep at least 360 px: when the Variables card, or Lookout's Station and
Flow drawers, would squeeze them under that, they fold to their slim bars, the one you opened last kept longest. One
opened again takes its place if it fits, else it lies over the pages without squeezing them; a click in the pages or
Esc folds it again, and a wider window brings back the layout you had. Below 860 px the page rail is a tab bar at the
bottom of the window, under the pages. From 0.4.1 the bar folds too, at every interface scale: first the workspace's
name shrinks, then the view switch shows its pictures, then the menus fold into one Menu key and the keys show only
their icons; at the narrowest the wordmark goes. 560 px is the least width (a Paperboat window is never narrower than
960 px, so this matters in a browser tab).

Help
----

.. help-id:: simplicial.dialog.about

The Help menu has **Docs** (F1: from 0.4.1, the page of the panel, page or dialog that has the focus, else these
docs), **Keyboard shortcuts** (Ctrl /), **Report an issue…** and **About Simplicial**: its version and the
versions under it, **Copy version info**, **Check for updates**, its source, and every library it uses with its
licence. A notification with an entry in :doc:`messages` has **Learn more**, which opens it.

Screenshots
-----------

From 0.4.1. **View › Screenshot and annotate…** (:kbd:`Alt S`, or :kbd:`Ctrl K`) takes a
screenshot of the window, a panel or a region, light, dark or both, to mark up in the annotate window, then **Copy**
(:kbd:`Ctrl C`) or **Save…** (:kbd:`Ctrl S`). **View** also has **Screenshot the window to the clipboard** and
**Retake the last screenshot**. In a browser, it asks to share the tab at each capture; in a Paperboat window opened
from the Launcher it doesn't. In Simplicial:

- **Save…** writes into ``screenshots/`` in the open folder or hub: ``<name>-light.webp``, ``<name>-dark.webp`` (or
  ``.png``) and ``<name>.scene.toml``, the scene Shots reads (``shots run``) to take it again. A name that is there
  already is replaced.
- **Saved screenshots don't go into Recent** (Open recent and the Start page): only what you open does.
- **Save…** is greyed with no folder or hub open, and in an example, which is read-only; **Copy** still works.

The capture dialog, the tools and their keys, Retake and the scene file are the same in every Paperboat app:
:pb:`Take and annotate a screenshot <paperboat/user/screenshots>` in Paperboat's user
manual.
