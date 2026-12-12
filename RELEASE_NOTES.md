A kill switch for the 12V power cable of GeForce RTX 50 cards, with a hotspot temperature overlay. Open source under the MIT License.

## Install

1. Download **HotspotSetup-1.2.exe** below and run it.
2. Windows shows a blue "Windows protected your PC" box, because the file is not code-signed. Choose **More info**, then **Run anyway**.
3. Setup installs Hotspot, adds the PawnIO sensor driver if your PC does not have it, and offers Start with Windows.

To check your download, run `Get-FileHash HotspotSetup-1.2.exe` in PowerShell and compare the result with `SHA256SUMS.txt`:

    a05c1b43cef0231975cb1b1b19f2ea54824e852fc50cef29cfda0dc2f8e248c1  HotspotSetup-1.2.exe

You need a GeForce RTX 50 series card, Windows 10 (1809 or newer) or Windows 11, 64-bit, and an administrator account.

## New in 1.2

- **FPS counter rebuilt.** Intel's PresentMon now does the measuring and comes with Hotspot; a built-in counter takes over if PresentMon is blocked. This fixes FPS reading wrong or not at all when another monitoring tool had left a stuck tracing session behind, double counting in some games, and OpenGL and Vulkan games not being counted. Standard mode now shows FPS.
- **Plain mode.** A fifth layout: every reading as a row of text, no gauge and no graphs.
- **Ghost theme.** Fixed the gap where the strokes of a digit cross, most visible in the 4.
- **Cable guard.** The path-resistance check now acts where stated on low-resistance cables, no longer drifts with load and ignores short voltage dips. The healthy baseline is relearned by itself after the update.
- **Open source.** Hotspot is now under the MIT License.

## Known limits

- Tested on one PC so far: an RTX 5090 Founders Edition on Windows 11, with Bitdefender. Other RTX 50 cards, other antivirus products and Windows 10 are untested.
- The 16-pin readings and the resistance check have been verified up to 305 W, not at full load.
- FPS has not been checked in exclusive fullscreen, in games with anti-cheat, or above 300 fps.
- Installing the sensor driver on a PC that does not already have PawnIO, and the sleep / shut-down step after a trip, have not been run for real yet.
- One overloaded pin with a normal total is invisible to software unless the card measures each pin itself.
- The overlay shows over borderless and windowed games, not exclusive fullscreen. The protection works either way.
