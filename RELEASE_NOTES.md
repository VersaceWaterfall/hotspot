A kill switch for the 12V power cable of GeForce RTX 50 cards, with a hotspot temperature overlay.

## Install

1. Download **HotspotSetup-1.1.exe** below and run it.
2. Windows shows a blue "Windows protected your PC" box, because the file is not code-signed. Choose **More info**, then **Run anyway**.
3. Setup installs Hotspot, adds the PawnIO sensor driver if your PC does not have it, and offers Start with Windows.

To check your download, run `Get-FileHash HotspotSetup-1.1.exe` in PowerShell and compare the result with `SHA256SUMS.txt`:

    f43a132c5d6ceaed5f34f6ff2e0510e913fc45c73bf3d4b3506140d5ea2ea47d  HotspotSetup-1.1.exe

You need a GeForce RTX 50 series card, Windows 10 (1809 or newer) or Windows 11, 64-bit, and an administrator account.

## In this version

- Cable protection: five checks on the 16-pin connector up to four times a second; on a trip it closes the GPU load, then sleeps the PC if power has not dropped.
- "Protection Enabled" is shown only while the guard is proven to be running and able to act.
- Overlay in four sizes and eight themes; the big number is always the GPU hotspot.
- Start with Windows switch, your own open/close shortcut, optional desktop icon.
- No HWiNFO or other tools needed: 16-pin voltage, current and power come from the NVIDIA driver.

## Known limits

- Tested on one PC so far: an RTX 5090 Founders Edition on Windows 11, with Bitdefender. Other RTX 50 cards, other antivirus products and Windows 10 are untested.
- Installing the sensor driver on a PC that does not already have PawnIO, and the sleep / shut-down step after a trip, have not been run for real yet.
- One overloaded pin with a normal total is invisible to software unless the card measures each pin itself.
- The overlay shows over borderless and windowed games, not exclusive fullscreen. The protection works either way.
