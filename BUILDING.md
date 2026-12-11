# Building Hotspot, and how it works

Plain C for Windows x64, compiled with Zig's bundled clang. No runtime, no dependencies beyond Windows
itself, GDI+ for drawing.

## What you need

Three things are not in this repository. Put them where the build script looks:

| What | Where it goes | Where to get it |
|------|---------------|-----------------|
| Zig 0.17.1, x86_64-windows zip | extract into `tools\zig\` (so that `tools\zig\zig-x86_64-windows-0.17.1\zig.exe` exists) | https://ziglang.org/download/ |
| PawnIO 2.2.0 installer, `PawnIO_setup.exe` | `third_party\PawnIO_setup.exe` | https://github.com/namazso/PawnIO.Setup/releases/tag/2.2.0 |
| Inno Setup 7.1.1 (only for `-Release`) | `tools\innosetup\` (run its installer with `/PORTABLE=1 /CURRENTUSER /DIR=<repo>\tools\innosetup`) | https://jrsoftware.org/isdl.php |

The build refuses any `PawnIO_setup.exe` that is not validly signed and does not match the pinned
SHA-256 of the official 2.2.0 release (`1F519A22E47187F70A1379A48CA604981C4FCF694F4E65B734AAA74A9FBA3032`).

`modules\Nvidia.bin` is in the repository: see [modules/README.md](modules/README.md).

## Build commands

    .\build.ps1 -Release  # build\release\HotspotSetup-<version>.exe and SHA256SUMS.txt: the files to ship
    .\build.ps1           # build\hotspot.exe: standalone, everything inside (3.7 MB)
    .\build.ps1 -Test     # standalone, plus the guard self-test and a sensor dump
    .\build.ps1 -Lean     # build\lean\: 290 KB exe with icon and version details, PawnIO_setup.exe beside it

Hotspot runs elevated and the exe is locked while it runs: stop it with `hotspot.exe --exit` before
rebuilding.

`test\gpuload.c` is a self-closing GPU load used to prove the kill switch on real hardware.

## What the release is

`build\release\app\` holds exactly what Setup installs: the lean `hotspot.exe`, the official
`PawnIO_setup.exe` beside it, and `licenses\`. Setup (`installer\hotspot.iss`) then:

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
- **FPS**: Windows present events (the PresentMon method). Needs administrator rights. Nothing is
  injected into games.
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
| Connector path resistance against its learned healthy value | x1.4 | x2.0 |
| Per-pin current (cards that report it) | 9.2 A | 10.5 A |

On a trip: alarm, then every program loading the GPU is closed. If power has not come down, a second
pass, then the PC sleeps (or shuts down, or nothing: the user's choice). The guard then stays latched
until it is reset. If the driver's rail reading stops or freezes, the guard keeps going on connector
power alone and the chip says "PWR OK" instead of "12V OK".

Thresholds live in `hotspot.ini` under `[Guard]`. `NeverClose=a.exe;b.exe` protects programs from the
kill switch.

`hotspot.exe --guard-selftest <file>` runs 12 scripted fault scenarios through the guard logic.

## Cost (measured on an RTX 5090 / 16-thread CPU, exact CPU cycles)

| State | CPU | Memory |
|-------|-----|--------|
| Overlay closed, desktop | 0.12 % of one core | 6 MB working set, 2.1 MB private |
| Overlay closed, 4 checks a second | 0.32 % of one core | same |
| Overlay open, Standard | 0.43 to 0.56 % of one core | 6 to 16 MB working set |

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
    hotspot.exe --mode basic|compact|standard|detailed|next
    hotspot.exe --theme <name>|next
    hotspot.exe --next-position
    hotspot.exe --test-alarm        dry run of the alarm, closes nothing
    hotspot.exe --reset-guard
    hotspot.exe --snapshot          saves hotspot_overlay.png / hotspot_settings.png in the settings folder
    hotspot.exe --exit              also turns the protection off

Tools:

    hotspot.exe --dump <file>                  sensor readout
    hotspot.exe --kill-targets <file>          what the kill switch would close right now
    hotspot.exe --guard-selftest <file>        12 scripted fault scenarios through the guard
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

## Limits

- Software cannot see individual pin currents unless the card has per-pin sensors. One overloaded pin
  with a normal total is invisible to every software monitor, this one included.
- The rail reading uses undocumented driver calls. A driver update can change them; the guard then
  falls back to connector power by itself. A frozen reading is detected and dropped.
- Cards with two 16-pin connectors: only the first is watched by voltage.
- The overlay draws as a desktop window: it shows over borderless and windowed games, not over
  true exclusive fullscreen.

## Third-party components

See [installer/licenses/THIRD-PARTY-NOTICES.txt](installer/licenses/THIRD-PARTY-NOTICES.txt). In short:
`Nvidia.bin` is from PawnIO.Modules (LGPL-2.1-or-later), the PawnIO driver and its installer are by
namazso and are included unmodified in the setup file, and the setup file is built with Inno Setup.
