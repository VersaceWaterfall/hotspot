# modules

`Nvidia.bin` is the signed PawnIO sensor module from PawnIO.Modules 0.2.12, unmodified.
Copyright (c) CapFrameX, Blacktempel and the PawnIO.Modules contributors.
Licence: GNU Lesser General Public License, version 2.1 or later
(text in [../installer/licenses/LGPL-2.1.txt](../installer/licenses/LGPL-2.1.txt)).
Source code: https://github.com/namazso/PawnIO.Modules (tag 0.2.12)

Hotspot loads it through the PawnIO driver to read the GPU hotspot temperature, which RTX 50 cards no
longer report through the NVIDIA driver. A file named `Nvidia.bin` next to `hotspot.exe` is loaded in
place of the built-in one.
