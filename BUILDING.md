# Building Hotspot, and how it works

Plain C for Windows x64, compiled with Zig's bundled clang. No runtime, no dependencies beyond Windows
itself, GDI+ for drawing.

## What you need

Four things are not in this repository. Put them where the build script looks:

| What | Where it goes | Where to get it |
|------|---------------|-----------------|
| Zig 0.17.1, x86_64-windows zip | extract into `tools\zig\` (so that `tools\zig\zig-x86_64-windows-0.17.1\zig.exe` exists) | https://ziglang.org/download/ |
| PawnIO 2.2.0 installer, `PawnIO_setup.exe` | `third_party\PawnIO_setup.exe` | https://github.com/namazso/PawnIO.Setup/releases/tag/2.2.0 |
| Intel PresentMon 2.6.1 console program (`PresentMon-2.6.1-x64.exe`), saved as `PresentMon.exe` | `third_party\PresentMon.exe` | https://github.com/GameTechDev/PresentMon/releases/tag/v2.6.1 |
| Inno Setup 7.1.1 (only for `-Release`) | `tools\innosetup\` (run its installer with `/PORTABLE=1 /CURRENTUSER /DIR=<repo>\tools\innosetup`) | https://jrsoftware.org/isdl.php |

The build refuses any `PawnIO_setup.exe` that is not validly signed and does not match the pinned
SHA-256 of the official 2.2.0 release (`1F519A22E47187F70A1379A48CA604981C4FCF694F4E65B734AAA74A9FBA3032`).

The same goes for `PresentMon.exe`: it must be validly signed by Intel Corporation and match the pinned
SHA-256 of the 2.6.1 console program (`809C339627136CB618B1C702A330045614D90BED42A9A4C74F0D817D8142845A`,
980,320 bytes). The build writes that pin into `build\gen\presentmon_pin.h`, and `hotspot.exe` refuses to
run any `PresentMon.exe` next to it that does not match.

`modules\Nvidia.bin` is in the repository: see [modules/README.md](modules/README.md).

## Build commands

    .\build.ps1 -Release  # build\release\HotspotSetup-<version>.exe and SHA256SUMS.txt: the files to ship
    .\build.ps1           # build\hotspot.exe: standalone, everything inside (3.7 MB)
    .\build.ps1 -Test     # standalone, plus the guard self-test and a sensor dump
    .\build.ps1 -Lean     # build\lean\: 330 KB exe with icon and version details, PawnIO_setup.exe beside it
    .\build.ps1 -Dev      # build\dev\ plus the two test programs, without touching a running build\hotspot.exe

Every build gets `PresentMon.exe` copied beside it. It is never put inside the exe.

Hotspot runs elevated and the exe is locked while it runs: stop it with `hotspot.exe --exit` before
rebuilding.

`test\gpuload.c` is a self-closing GPU load used to prove the kill switch on real hardware.

`test\fpstest.c` presents frames at known rates and writes down the true numbers, so the FPS counter can
be checked against something that is not another counter:

    fpstest.exe --api d3d11|blt|d3d9|gl --plan 60:8,144:8,0:8 --log truth.csv
                [--hitch N,MS] [--jitter PCT] [--test-presents] [--second FPS] [--load N] [--draws D]

`--plan` is `fps:seconds` steps, 0 meaning uncapped. `hotspot.exe --fps-log` (below) records what Hotspot
measured during the same seconds.

## What the release is

`build\release\app\` holds exactly what Setup installs: the lean `hotspot.exe`, the official
`PawnIO_setup.exe` and Intel's `PresentMon.exe` beside it, and `licenses\`. Setup (`installer\hotspot.iss`) then:

- stops a running copy, installs to `Program Files\Hotspot`, adds a Start menu entry and an uninstaller;
- runs the PawnIO installer only if the driver is missing (asks for a restart if PawnIO wants one);
- offers "Start with Windows", ticked by default, and an optional desktop icon;
- on uninstall stops Hotspot, removes the sign-in task, the settings folder and everything it installed.
  PawnIO stays, because other hardware tools share it.

An installed copy keeps `hotspot.ini`, `hotspot.log` and snapshots in `%LOCALAPPDATA%\Hotspot`. A copy
that was just unzipped or built keeps them next to the exe.

### Why the driver installer is beside the exe and not inside it

An unsigned exe that carries another program and runs it looks like malware to antivirus heuristics.
With the installer inside **and** icon/version resources, Bitdefender deleted the exe
("Gen:Variant.Lazy"). The lean exe has neither problem, and it only ever runs a `PawnIO_setup.exe` that
is byte for byte the pinned official file (size and SHA-256 are compiled in). The standalone build stays
for quick tests; it carries no resources and draws its icon at run time.

### Signing

Releases are **unsigned**. The price of that is the SmartScreen box on first run ("More info", then
"Run anyway"), so every release publishes `SHA256SUMS.txt` for people to check their download against.

The build can sign. `.\build.ps1 -Release` signs `hotspot.exe`, Setup and its uninstaller when
`signing.json` exists in the project folder, and refuses to finish unless each signature is valid and
timestamped. Copy `signing.example.json` to `signing.json` and fill it in. No password, PIN or key
ever goes in that file.

| `"mode"` | Needs | Other keys |
|----------|-------|------------|
| `azure` | An Azure Artifact Signing account, its client tools and a sign-in with the "Artifact Signing Certificate Profile Signer" role | `signtool`, `dlib` (paths to the x64 `signtool.exe` and `Azure.CodeSigning.Dlib.dll`), `endpoint`, `account`, `profile` |
| `certificate` | A code-signing certificate in the Windows certificate store | `thumbprint`, optional `timestamp` (default `http://timestamp.digicert.com`) |
| `command` | Any other signing tool | `command`, with `{file}` where the file path goes |

`.\build.ps1 -Release -TestSign` runs the same steps with a throwaway certificate that exists only for
that run and that nobody trusts. That is the only signing path that has been exercised; the `azure` and
`certificate` modes have not been run with a real account or certificate.

## The two halves

**Cable protection** runs whenever Hotspot is running, whether or not the overlay is on screen. The
"PROTECTION ENABLED" module is only shown while the app can prove it right now: protection is switched
on, it is set to act (not just beep), its guard thread has ticked within the last 2.6 s and that tick
had a live power reading. Otherwise it says ALARM ONLY, PROTECTION NOT VERIFIED or PROTECTION OFF.

**The overlay** is the picture. Closing it stops all drawing and frame counting and hands its memory
back; opening it again takes about 3 to 6 ms.

## Where the readings come from

- **16-pin rail voltage, current and power, slot rail**: the NVIDIA driver's own power monitor,
  refreshed about every 100 ms. No admin rights needed. NVIDIA does not document these two calls
  (`PowerMonitorGetInfo` / `GetStatus`); the layouts are the ones RTSS, CapFrameX and GPU-Z use.
  Checked on an RTX 5090 FE against HWiNFO: 12.16 V / 93.7 W here, 12.15 V / 93.3 W there.
- **Hotspot**: RTX 50 cards hide it from the driver, so it is read from the GPU's thermal registers
  through the PawnIO driver and its signed sensor module (`Nvidia.bin`). Needs administrator rights.
  Without them the gauge says "GPU CORE".
- **Limits, clocks, fan, memory**: NVML and NVAPI.
- **FPS**: Windows present events. Needs administrator rights. Nothing is injected into games. See
  "The FPS counter" below.
- HWiNFO or GPU-Z are never required. If one is running, it only fills in what the driver could not
  (per-pin currents on cards that have per-pin sensors, for example).

## The guard (`src\guard.c`, `src\guard_act.c`)

Up to four checks a second on its own thread: four when the cable carries 120 W or more, one a second
below that, because every check needs real current to judge.

| Check | Warning | Trip |
|-------|---------|------|
| Connector power (2 s average) | 615 W | 660 W for 2 s |
| 16-pin rail under load | 11.60 V for 1 s | 11.20 V for 2 s |
| Rail drop against the slot rail | 0.45 V for 1 s | 0.70 V for 2 s |
| Connector path resistance against its learned healthy value | x1.4 for 1.5 s, with 0.12 V lost | x1.6 for 2.5 s, with 0.20 V lost |
| Per-pin current (cards that report it) | 9.2 A | 10.5 A |

On a trip: alarm, then every program loading the GPU is closed. If power has not come down, a second
pass, then the PC sleeps (or shuts down, or nothing: the user's choice). The guard then stays latched
until it is reset. If the driver's rail reading stops or freezes, the guard keeps going on connector
power alone and the chip says "PWR OK" instead of "12V OK".

Thresholds live in `hotspot.ini` under `[Guard]`. `NeverClose=a.exe;b.exe` protects programs from the
kill switch.

Where the limits come from (Intel ATX 3.0 / 3.1 design guide, PCI-SIG CEM 5.x):

- **Power.** The connector is rated 600 W sustained and 55 A; 55 A x 12 V is 660 W.
- **Voltage.** The power supply must hold +12 V between 11.20 V and 12.60 V at the connector, and the
  card must tolerate down to 11.04 V. A healthy RTX 5090 sits near 11.8 to 11.9 V at full load.
- **Drop.** Volts lost between the slot's 12 V and the 16-pin's 12 V. A short healthy cable loses about
  0.1 V at 50 A, a long thin one still within specification about 0.3 V.
- **Path resistance.** Milliohms, as the slope between the idle point and now:
  (drop now - drop at idle) / (current now - current at idle). An idle card still draws 6 to 10 A, so
  dividing by the whole current would read low at light load and climb with load. It is judged only
  above 20 A, and the baseline is learned over 30 s above 25 A. Six pins share the current: four doing
  the work reads about x1.5, three about x2.0. Both the smoothed value and the latest reading must be
  over, and the volts in the table must really be lost, so light loads and short dips stay quiet.
  The cut-off was x2.0 until 1.3. At 600 W four pins already carry 12.5 A each against a 9.2 A rating,
  so it now sits at x1.6. Because 0.20 V must also be lost, on a short low-resistance cable (about
  2.7 milliohm) x1.6 acts from roughly 46 A (550 W) up, which is where four pins sharing the load go
  past their rating; at lighter loads the same ratio leaves every pin inside it and only warns.
  A settings file from an older version holds that version's default (`ResistanceTripRatio=2.000`); it
  is moved to 1.600 once, marked by `LimitsVersion=2`. Any other saved value is kept.
- **Pins.** Each pin is rated 9.2 A (9.5 A is the contact maker's figure).

The learned baseline is saved as `PathSlotMilliohm` / `PathIdleMilliohm`. Builds before 1.2 used
`Baseline...Milliohm` with a different estimate; those values are ignored and relearned.

Measured on an RTX 5090 FE with its stock cable, test load stepped from 80 to 305 W: the driver's
16-pin voltage is within 5 mV of HWiNFO's at every step (median difference under 1 mV), volts x amps
matches watts within 0.7 %, 16-pin plus slot power matches NVML's board power within 1 %, the rail went
from 12.18 V idle to 12.04 V at 25 A, and the path reads 2.6 to 2.8 milliohm. Full load (48 A) has not
been measured.

`hotspot.exe --guard-selftest <file>` runs 17 scripted fault scenarios through the guard logic.
`hotspot.exe --rail-log <file> [--seconds N]` writes four readings a second as CSV: the driver's rail
readings, HWiNFO's if it is running with Shared Memory Support, and what the guard concluded from them
(it closes nothing).

## The FPS counter (`src\fps.c`)

Runs only while the overlay is open in a mode that shows FPS (every mode but Basic) and Hotspot has
administrator rights.

- **Engines.** `FpsEngine=0` (automatic: PresentMon, falling back to built-in), `1` PresentMon only,
  `2` built-in only; also in the tray menu under FPS.
  - *Intel PresentMon*: `PresentMon.exe` runs as a child process and its CSV is read from a pipe
    (`--output_stdout --no_console_stats --stop_existing_session --session_name HotspotPresentMon
    --no_track_gpu --no_track_input`). It is tied to Hotspot by a job object, so it cannot outlive it.
  - *Built-in*: a real-time ETW session (`HotspotOverlayFps`) on DXGI Present (id 42), D3D9 Present
    (id 1) and, for processes with no runtime presents (Vulkan, OpenGL), DxgKrnl Present (id 184).
- **What the number is.** Frames in the newest second on the chosen swap chain. 1 % low is the
  99th-percentile frame time over the last 10 seconds, as a rate. Counting is per swap chain, and
  presents flagged `DXGI_PRESENT_TEST` are not frames.
- **Which program.** Each process's busiest swap chain is a candidate. Launchers, browsers and the like
  are ignored (`NOT_GAMES` in `fps.c`, plus `FpsIgnore=a.exe;b.exe`). The foreground program wins, then a
  window that covers a monitor, then the one already being counted. `FpsApp=game.exe` pins one program.
- **Stuck tracing sessions.** Windows drops an event for every ordinary session when one session on the
  same provider cannot take it. A tool that leaves a real-time session behind with nobody reading it
  (seen here: HWiNFO after being closed) therefore blinds PresentMon and everything built on it, on that
  PC, until that session is stopped (`logman stop <name> -ets`). The built-in session is opened with
  `EVENT_TRACE_INDEPENDENT_SESSION_MODE` and is not affected. Hotspot watches PresentMon's session: no
  rows while its lost-event count keeps climbing means it is being starved, and Hotspot switches to the
  built-in counter and says so in the log and the tray menu.
- **Not leaving a stuck session behind ourselves.** While a session is open, a second copy
  (`hotspot.exe --fps-watch <pid> <session> <session>`) sleeps on the main process and stops exactly
  those two sessions if it dies without doing so. It uses about 0.4 MB while it waits.

Checked with `test\fpstest.exe` against its own frame log and against PresentMon run separately:
D3D11 flip and blit, D3D9 and OpenGL at 30 to 300 fps read within 0.5 % (within about 2 % while frames
hitch); test presents and a second swap chain do not change the number; 1 % low matches within 1 fps.

`hotspot.exe --fps-log <file> [--fps-engine auto|presentmon|builtin] [--seconds N] [--verbose]
[--fps-app name]` writes what the counter measured once a second (it uses its own session names, so it
can run beside the overlay).

## Placing the overlay

Five preset spots (tray menu, Position; Ctrl+Alt+Shift+P cycles them), or any spot at all: *Move the
overlay* in Settings, *Drag it to any spot* in the tray menu, or `hotspot.exe --move`.

- **Move mode.** The overlay is normally click-through (`WS_EX_TRANSPARENT`), so a game gets every
  click. Move mode drops that style and the overlay follows the mouse while a button is held. It ends
  when the overlay is dropped, on a right-click, when the button that started it is pressed again, or
  by itself after a minute, so it cannot be left swallowing clicks.
- **Edges.** Within 10 px (at 100 % scaling) of a screen edge or the taskbar's edge it clings to it.
- **What is saved.** `Position=5` with `X` / `Y`, plus `AnchorRight` / `AnchorBottom`: the edges
  nearest the screen's own edges are the ones kept, so a bigger mode or size grows towards the middle
  of the screen. Whatever its size, it is pulled back onto the screen it is on.

## Plain options (Plain mode only)

The cog at the top right of the Plain overlay opens a small panel (also: tray menu, *Plain overlay
options*, or `hotspot.exe --plain-options`).

- **Readings.** A tick box per row, saved by name: `[Plain] Hide=clock,vcore,limit`. The words are
  `core memory peak power rail slot drop current resistance load vram fan clock vcore limit fps low
  guard protection action`. The hotspot row cannot be switched off. *Cable guard* and *Protection*
  come back by themselves while there is a warning or a trip, or while protection is not fully on.
  With both FPS rows off, the frame counter is not started.
- **Size.** `[Plain] ScalePercent`, 50 to 250 in steps of 5 from the slider (mouse wheel works too).
  It applies to Plain only; the other modes keep the tray menu's Size.
- **The button.** The overlay never takes the mouse, so the cog's click target is a second window of
  its own: 20 x 20 design pixels at alpha 1 of 255, invisible, and present only while the Plain
  overlay is on screen. Everything else in the overlay still passes clicks through.

## Cost (measured on an RTX 5090 / 16-thread CPU, exact CPU cycles)

| State | CPU | Memory |
|-------|-----|--------|
| Overlay closed, desktop | 0.12 % of one core | 6 MB working set, 2.1 MB private |
| Overlay closed, 4 checks a second | 0.32 % of one core | same |
| Overlay open, Standard | 0.43 to 0.56 % of one core | 6 to 16 MB working set |
| + FPS through PresentMon, game at 240 fps | + 1.1 % of one core | + 8.5 MB private (PresentMon) + 0.4 MB (watcher) |
| + FPS through the built-in counter, game at 240 fps | + 0.4 % of one core | none to speak of |

It is not zero while closed, because the cable is still being checked.

## Hotkeys

| Keys | Action |
|------|--------|
| Ctrl+Alt+Shift+H (change it in Settings) | Open / close the overlay |
| Ctrl+Alt+Shift+M | Next mode |
| Ctrl+Alt+Shift+T | Next theme |
| Ctrl+Alt+Shift+P | Next position |
| Ctrl+Alt+Shift+K | Panic: close GPU load now |
| Ctrl+Alt+Shift+R | Reset the guard after a trip |

## Command line

Sent to the running copy (about 40 to 60 ms for the whole command; `--toggle`, `--open` and
`--settings` start Hotspot if it is not running):

    hotspot.exe --toggle | --open | --close
    hotspot.exe --settings
    hotspot.exe --mode basic|compact|standard|detailed|plain|next
    hotspot.exe --theme <name>|next
    hotspot.exe --next-position
    hotspot.exe --move              move mode on / off: drag the overlay to any spot
    hotspot.exe --plain-options     switches to Plain and opens its options panel
    hotspot.exe --test-alarm        dry run of the alarm, closes nothing
    hotspot.exe --reset-guard
    hotspot.exe --snapshot          saves hotspot_overlay.png / hotspot_settings.png / hotspot_plain_options.png
                                    in the settings folder, and logs where each window is
    hotspot.exe --exit              also turns the protection off

Tools:

    hotspot.exe --dump <file>                  sensor readout
    hotspot.exe --kill-targets <file>          what the kill switch would close right now
    hotspot.exe --guard-selftest <file>        17 scripted fault scenarios through the guard
    hotspot.exe --rail-log <file>              rail readings and the guard's conclusions, four a second
    hotspot.exe --fps-log <file>               what the FPS counter measured, once a second
    hotspot.exe --render-test <folder>         theme and settings preview sheets
    hotspot.exe --render-shots <folder>        single pictures on a transparent background
    hotspot.exe --extract-driver-setup <file>  writes out the bundled PawnIO installer, unchanged
    hotspot.exe --verify-driver-setup          exit 0 when the driver installer this copy would run is the official one
    hotspot.exe --test-stall                   freezes the guard thread 6 s to show the watchdog
    hotspot.exe --no-elevate                   run without administrator rights

## The web page

`docs\` is served by GitHub Pages: `index.html` and `img\`. The pictures there and in the README come
from `hotspot.exe --render-shots docs\img --scale 3`: the app's own drawing code with example readings.

## Publishing a release

The setup file is not kept in the source branch. The `dist` branch holds the setup file,
`SHA256SUMS.txt`, `VERSION` and the release notes; pushing to it runs a small workflow that checks the
checksum and publishes them as a GitHub Release tagged on `main`.

## Not yet proven on real hardware

- Installing the driver on a PC that does not have PawnIO (from Setup or from the button in Settings).
- The sleep / shut-down step after a trip.
- Any card other than an RTX 5090 Founders Edition, and any antivirus other than Bitdefender.
- The rail readings and the path-resistance check above 305 W (25 A): the test load cannot go higher.
  That includes the x1.6 cut-off: at 25 A the estimate wandered about 15 % either side of its median.
- FPS in exclusive fullscreen, in games with anti-cheat, and above 300 fps (the driver caps this PC).

## Limits

- Software cannot see individual pin currents unless the card has per-pin sensors. One overloaded pin
  with a normal total is invisible to every software monitor, this one included.
- The rail reading uses undocumented driver calls. A driver update can change them; the guard then
  falls back to connector power by itself. A frozen reading is detected and dropped.
- Cards with two 16-pin connectors: only the first is watched by voltage.
- The overlay draws as a desktop window: it shows over borderless and windowed games, not over
  true exclusive fullscreen.

## Third-party components

Hotspot's own code is under the MIT License ([LICENSE](LICENSE)); Setup installs a copy as
`licenses\LICENSE.txt`. The parts below keep their own licences.

See [installer/licenses/THIRD-PARTY-NOTICES.txt](installer/licenses/THIRD-PARTY-NOTICES.txt). In short:
`Nvidia.bin` is from PawnIO.Modules (LGPL-2.1-or-later), the PawnIO driver and its installer are by
namazso and are included unmodified in the setup file, Intel's PresentMon console program (MIT) is
included unmodified beside the exe, and the setup file is built with Inno Setup.
