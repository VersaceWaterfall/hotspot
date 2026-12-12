# third_party

Put the official PawnIO 2.2.0 installer here as `PawnIO_setup.exe`:

https://github.com/namazso/PawnIO.Setup/releases/tag/2.2.0

    size     3,410,960 bytes
    SHA-256  1F519A22E47187F70A1379A48CA604981C4FCF694F4E65B734AAA74A9FBA3032

`build.ps1` checks the file's signature and this SHA-256 and refuses anything else. The installer is
shipped unmodified; Hotspot runs it only when the PawnIO driver is not already installed.

Put the Intel PresentMon 2.6.1 console program here as `PresentMon.exe` (the release file is named
`PresentMon-2.6.1-x64.exe`):

https://github.com/GameTechDev/PresentMon/releases/tag/v2.6.1

    size     980,320 bytes
    SHA-256  809C339627136CB618B1C702A330045614D90BED42A9A4C74F0D817D8142845A

`build.ps1` checks that it is signed by Intel Corporation and matches this SHA-256. It is shipped
unmodified beside `hotspot.exe`, which runs it for the FPS counter while the overlay is open.
