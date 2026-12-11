# third_party

Put the official PawnIO 2.2.0 installer here as `PawnIO_setup.exe`:

https://github.com/namazso/PawnIO.Setup/releases/tag/2.2.0

    size     3,410,960 bytes
    SHA-256  1F519A22E47187F70A1379A48CA604981C4FCF694F4E65B734AAA74A9FBA3032

`build.ps1` checks the file's signature and this SHA-256 and refuses anything else. The installer is
shipped unmodified; Hotspot runs it only when the PawnIO driver is not already installed.
