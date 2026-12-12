<p align="center">
  <img src="docs/img/standard.png" width="238" alt="The Hotspot overlay: a ring gauge reading 78 degrees hotspot, with a green Protection Enabled bar.">
</p>

<h1 align="center">Hotspot</h1>

<p align="center">
  <b>A kill switch for the 12V power cable of GeForce RTX 50 cards, with a hotspot overlay.</b><br>
  BY VERSACE WATERFALL
</p>

<p align="center">
  <a href="https://github.com/VersaceWaterfall/hotspot/releases/latest"><b>Download for Windows</b></a>
  &nbsp;·&nbsp;
  <a href="https://versacewaterfall.github.io/hotspot/">Web page</a>
</p>

Hotspot watches the 16-pin power connector (12V-2x6 / 12VHPWR) on your RTX 50 card up to four times a
second. When the readings turn unsafe, it closes whatever is loading the GPU, so the cable stops
carrying that power. It also shows the card's true **hotspot** temperature in a tiny overlay.

- One 7 MB setup file. No HWiNFO, no GPU-Z, no runtime.
- Nothing is injected into games.
- The protection runs whenever Hotspot is running, even while the overlay is closed.

## What it watches

| Check | Warns at | Acts at |
|---|---|---|
| Power through the connector, 2-second average | 615 W | 660 W for 2 s |
| 16-pin rail voltage under load | 11.60 V | 11.20 V for 2 s |
| Voltage drop compared with the slot's 12V rail | 0.45 V | 0.70 V for 2 s |
| Connector path resistance compared with its learned healthy value | 1.4 times | 1.6 times for 2.5 s |
| Current on a single pin, on cards that report it | 9.2 A | 10.5 A |

## What happens when it trips

| 1. Warning | 2. Close the load | 3. Stay tripped |
|---|---|---|
| <img src="docs/img/state_warning.png" width="200" alt="Overlay with an amber 12V Warning banner."> | <img src="docs/img/state_closing.png" width="250" alt="Overlay with a red banner: 12V Unsafe, closing GPU apps."> | <img src="docs/img/state_tripped.png" width="320" alt="Overlay strip with a red 12V Tripped banner."> |
| The overlay turns amber and says what it sees. Nothing is closed yet. | After two seconds of unsafe readings an alarm sounds and every program loading the GPU is closed. If power has not dropped, the PC sleeps. You choose: alarm only, close apps, sleep, or shut down. | The guard stays latched and tells you why. Check the cable, then reset with Ctrl+Alt+Shift+R. |

The green **Protection Enabled** shield is shown only while the guard is switched on, is set to act, has
checked the connector within the last 2.6 seconds, and that check had a live power reading.

## The overlay

The big number is always the hotspot. The gauge runs from 30 to 85 °C and everything from 80 °C up is red.

| Basic | Compact |
|---|---|
| <img src="docs/img/basic.png" width="174" alt="Basic mode: a small pill."> | <img src="docs/img/compact.png" width="420" alt="Compact mode: one strip."> |

| Standard | Detailed | Plain |
|---|---|---|
| <img src="docs/img/standard.png" width="238" alt="Standard mode."> | <img src="docs/img/detailed.png" width="324" alt="Detailed mode with history graphs and the 12V connector panel."> | <img src="docs/img/plain.png" width="200" alt="Plain mode: every reading as a row of text."> |

Plain shows every reading as text in one flat box: no gauge, no graphs.

**Make Plain your own.** The small cog in its corner opens a panel where you tick the readings it
shows and set its size. The hotspot always stays. Hide the FPS rows and the frame counter stops running.

| Plain, trimmed | Its options |
|---|---|
| <img src="docs/img/plain_custom.png" width="200" alt="Plain mode with nine readings switched off."> | <img src="docs/img/plain_options.png" width="372" alt="The Plain options panel: a tick box for each reading and a size slider."> |

**Put it anywhere.** Press *Move the overlay* in Settings (or Position in the tray menu), drag the
overlay to any spot on any screen and let go. It clings to screen edges, keeps that spot in every
mode, and goes straight back to letting clicks through to your game.

FPS and 1 % lows are measured by Intel's PresentMon, which comes with Hotspot and runs only while the
overlay is open. If another program has it blocked, Hotspot switches to its own counter.

### Eight themes

| Carbon | Aurora | Ember | Arctic |
|---|---|---|---|
| <img src="docs/img/theme_Carbon.png" width="170" alt="Carbon"> | <img src="docs/img/theme_Aurora.png" width="170" alt="Aurora"> | <img src="docs/img/theme_Ember.png" width="170" alt="Ember"> | <img src="docs/img/theme_Arctic.png" width="170" alt="Arctic"> |

| Phosphor | Synthwave | Ghost | OLED |
|---|---|---|---|
| <img src="docs/img/theme_Phosphor.png" width="170" alt="Phosphor"> | <img src="docs/img/theme_Synthwave.png" width="170" alt="Synthwave"> | <img src="docs/img/theme_Ghost.png" width="170" alt="Ghost, no background"> | <img src="docs/img/theme_OLED.png" width="170" alt="OLED"> |

## Light enough to leave running

| | |
|---|---|
| CPU with the overlay closed, on the desktop | 0.12 % of one core |
| CPU with the overlay closed, checking four times a second | 0.32 % of one core |
| CPU with the overlay open, Standard | about 0.5 % of one core |
| Extra while FPS is shown (PresentMon) | about 1 % of one core, 9 MB |
| Private memory with the overlay closed | 2 MB |
| Opening the overlay from your shortcut | 3 to 6 ms |
| Launch to ready | about 40 ms |

Measured on an RTX 5090 with a 16-thread CPU.

## Install

1. Download **HotspotSetup** from the [latest release](https://github.com/VersaceWaterfall/hotspot/releases/latest).
2. Run it. Windows shows a blue "Windows protected your PC" box, because the file is not code-signed.
   Choose **More info**, then **Run anyway**.
3. Setup installs Hotspot, adds the PawnIO sensor driver if it is missing, and offers Start with Windows.

Every release comes with `SHA256SUMS.txt`. To check your download, run
`Get-FileHash HotspotSetup-1.3.exe` in PowerShell and compare the result with that file.

You need a GeForce RTX 50 series card, Windows 10 (1809 or newer) or Windows 11, 64-bit, and an
administrator account.

<p align="center">
  <img src="docs/img/settings.png" width="420" alt="The Hotspot settings window.">
</p>

## What it cannot do

Hotspot is a second line of defence. It is not a substitute for a fully seated cable, and no software
can promise a connector will never fail.

- One overloaded pin with a normal total is invisible to every software monitor, this one included,
  unless the card measures each pin itself.
- It has been tested on one PC so far: an RTX 5090 Founders Edition on Windows 11.
- The voltage reading uses driver calls NVIDIA does not document. If a driver update changes them, the
  guard falls back to watching connector power and says so.
- Cards with two 16-pin connectors: only the first is watched by voltage.
- The overlay shows over borderless and windowed games, not exclusive fullscreen. The protection works
  either way.
- When it trips, unsaved progress in the closed game is lost.

## Source

Hotspot is open source under the [MIT License](LICENSE): use it, change it, share it. All of it is here,
so you can see exactly what runs on your PC and build it yourself: plain C, about 5,700 lines. [BUILDING.md](BUILDING.md) has the build steps, the command line and how
each reading is obtained.

## Credits

Hotspot uses the [PawnIO](https://github.com/namazso/PawnIO) driver by namazso and the Nvidia module
from [PawnIO.Modules](https://github.com/namazso/PawnIO.Modules) (LGPL-2.1-or-later, by CapFrameX,
Blacktempel and contributors). FPS is measured by [PresentMon](https://github.com/GameTechDev/PresentMon)
(MIT licence, © Intel Corporation), shipped unmodified. The licence texts are installed with the app.

NVIDIA, GeForce and RTX are trademarks of NVIDIA Corporation. Hotspot is not made or endorsed by NVIDIA.
The software is provided as is, without warranty of any kind.

© 2026 Versace Waterfall. Released under the [MIT License](LICENSE). The third-party parts keep their own
licences: see [THIRD-PARTY-NOTICES](installer/licenses/THIRD-PARTY-NOTICES.txt).
