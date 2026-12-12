A kill switch for the 12V power cable of GeForce RTX 50 cards, with a hotspot temperature overlay. Open source under the MIT License.

## Install

1. Download **HotspotSetup-1.3.exe** below and run it.
2. Windows shows a blue "Windows protected your PC" box, because the file is not code-signed. Choose **More info**, then **Run anyway**.
3. Setup installs Hotspot, adds the PawnIO sensor driver if your PC does not have it, and offers Start with Windows.

Updating from an older version: run the new Setup over it. Your settings are kept.

To check your download, run `Get-FileHash HotspotSetup-1.3.exe` in PowerShell and compare the result with `SHA256SUMS.txt`:

    47e5cfe59cde83e15ad64876f0bdec9947e6b3cdd4355014910f012f8b6e5a27  HotspotSetup-1.3.exe

You need a GeForce RTX 50 series card, Windows 10 (1809 or newer) or Windows 11, 64-bit, and an administrator account.

## New in 1.3

- **Tighter cable cut-off.** The path-resistance check now acts at 1.6 times the connector's healthy value, down from 2 times (held for 2.5 s, with 0.20 V really being lost in the cable). Settings saved by an older version move over by themselves; a value you changed yourself is kept.
- **Put the overlay anywhere.** Press **Move the overlay** in Settings, or Position in the tray menu, then drag the overlay to any spot on any screen and let go. It clings to screen edges, keeps its spot in every layout, and goes straight back to letting clicks through to your game.
- **Plain options.** A small cog in the corner of the Plain overlay opens a panel where you tick the readings it shows and set its size from 50 to 250 %. The hotspot always stays. With the FPS rows hidden, the frame counter is not started. Plain is the only layout with these options.
- **Fix.** The check that decides whether the overlay needs redrawing wrote slightly past its buffer in three layouts.

## Known limits

- Tested on one PC so far: an RTX 5090 Founders Edition on Windows 11, with Bitdefender. Other RTX 50 cards, other antivirus products and Windows 10 are untested.
- The 16-pin readings and the resistance check, including the new 1.6 cut-off, have been verified up to 305 W, not at full load. On a short, low-resistance cable the 1.6 cut-off acts from about 550 W up; below that it warns.
- Drag-to-place and the Plain options were checked with scripted clicks on a two-screen PC at 125 % scaling. Other scaling settings are untested.
- FPS has not been checked in exclusive fullscreen, in games with anti-cheat, or above 300 fps.
- Installing the sensor driver on a PC that does not already have PawnIO, and the sleep / shut-down step after a trip, have not been run for real yet.
- One overloaded pin with a normal total is invisible to software unless the card measures each pin itself.
- The overlay shows over borderless and windowed games, not exclusive fullscreen. The protection works either way.
