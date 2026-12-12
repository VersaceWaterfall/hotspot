# Hotspot - build script
#   .\build.ps1            build build\hotspot.exe (standalone: sensor module and driver installer inside)
#   .\build.ps1 -Test      build, then run the guard self-test and sensor dump
#   .\build.ps1 -Lean      build build\lean\hotspot.exe: icon and version details in the exe, the driver
#                          installer shipped beside it (PawnIO_setup.exe) instead of inside it
#   .\build.ps1 -Release   the shipping build: lean exe -> build\release\app\ -> build\release\HotspotSetup-<version>.exe
#                          plus SHA256SUMS.txt to publish next to it. Ships unsigned (signing costs money);
#                          it is signed only if a signing.json is ever added (see sign.ps1 and BUILDING.md, "Signing").
#   .\build.ps1 -Dev       a scratch build in build\dev\ plus the test helpers (build\fpstest.exe, build\gpuload.exe).
#                          It never touches build\hotspot.exe, so a running overlay does not have to be stopped.
#   .\build.ps1 -Release -TestSign
#                          the same into build\release-testsign\, signed with a throwaway certificate that
#                          exists only for that run and that nobody trusts. It proves the signing steps. Never ship it.
# Why not everything in one exe: with the installer inside AND icon/version resources, Bitdefender's heuristics
# delete the exe ("Gen:Variant.Lazy"), so the standalone build draws its icon at run time and carries no resources.
param([switch]$Test, [switch]$Lean, [switch]$Release, [switch]$TestSign, [switch]$Dev)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
if ($TestSign -and -not $Release) { throw "-TestSign only goes with -Release" }
if ($Release) { $Lean = $true }
if ($Dev -and ($Lean -or $Release)) { throw "-Dev is its own build; do not combine it with -Lean or -Release" }
$zig  = Get-ChildItem "$root\tools\zig" -Directory -Filter 'zig-*' | Sort-Object Name -Descending | Select-Object -First 1
if (-not $zig) { throw "Zig compiler not found under tools\zig (download the x86_64-windows zip from https://ziglang.org/download/ and extract it there)" }
$zigExe = Join-Path $zig.FullName 'zig.exe'
New-Item -ItemType Directory -Force "$root\build" | Out-Null

# RTX 50-series hotspot needs the signed PawnIO module "Nvidia.bin" (PawnIO.Modules, LGPL-2.1-or-later).
# LibreHardwareMonitor ships it as an embedded resource; FanControl installs that library.
$module = "$root\modules\Nvidia.bin"
if (-not (Test-Path $module)) {
    $lhm = @("${env:ProgramFiles(x86)}\FanControl\LibreHardwareMonitorLib.dll", "$env:ProgramFiles\FanControl\LibreHardwareMonitorLib.dll",
             "$env:ProgramFiles\LibreHardwareMonitor\LibreHardwareMonitorLib.dll") | Where-Object { Test-Path $_ } | Select-Object -First 1
    if ($lhm) {
        $fs = [IO.File]::OpenRead($lhm)
        try {
            $pe = [System.Reflection.PortableExecutable.PEReader]::new($fs)
            $md = [System.Reflection.Metadata.PEReaderExtensions]::GetMetadataReader($pe)
            $all = $pe.GetSectionData($pe.PEHeaders.CorHeader.ResourcesDirectory.RelativeVirtualAddress).GetContent()
            foreach ($h in $md.ManifestResources) {
                $r = $md.GetManifestResource($h)
                if ($md.GetString($r.Name) -eq 'LibreHardwareMonitor.Resources.PawnIo.Nvidia.bin') {
                    $off = [int]$r.Offset
                    $len = [BitConverter]::ToInt32([byte[]]($all[$off..($off + 3)]), 0)
                    $bytes = New-Object byte[] $len
                    $all.CopyTo($off + 4, $bytes, 0, $len)
                    New-Item -ItemType Directory -Force "$root\modules" | Out-Null
                    [IO.File]::WriteAllBytes($module, $bytes)
                    Write-Host "extracted Nvidia.bin ($len bytes) from $lhm"
                }
            }
        } finally { $fs.Dispose() }
    }
    if (-not (Test-Path $module)) { Write-Warning "modules\Nvidia.bin missing: RTX 50-series hotspot will be unavailable. Get it from the PawnIO.Modules releases." }
}

# Both are compiled into the exe (#embed in src\sensors.c), so the result is one standalone file.
#   modules\Nvidia.bin           signed sensor module, PawnIO.Modules (LGPL-2.1-or-later)
#   third_party\PawnIO_setup.exe official PawnIO installer, unmodified (redistribution of the unmodified installer is allowed)
foreach ($need in $module, "$root\third_party\PawnIO_setup.exe", "$root\third_party\PresentMon.exe") { if (-not (Test-Path $need)) { throw "missing $need (see BUILDING.md)" } }
$sig = Get-AuthenticodeSignature "$root\third_party\PawnIO_setup.exe"
if ($sig.Status -ne 'Valid') { throw "third_party\PawnIO_setup.exe is not validly signed ($($sig.Status)); refusing to bundle it" }
# Pinned to the official 2.2.0 release (github.com/namazso/PawnIO.Setup/releases/tag/2.2.0). Update both lines together.
$setupSha = '1F519A22E47187F70A1379A48CA604981C4FCF694F4E65B734AAA74A9FBA3032'
if ((Get-FileHash "$root\third_party\PawnIO_setup.exe" -Algorithm SHA256).Hash -ne $setupSha) { throw "third_party\PawnIO_setup.exe is not the pinned PawnIO 2.2.0 installer; refusing to bundle it" }
# The lean exe runs PawnIO_setup.exe from its own folder with administrator rights, so it gets the same pin compiled in.
$gen = "$root\build\gen"
New-Item -ItemType Directory -Force $gen | Out-Null
$pinBytes = for ($i = 0; $i -lt 64; $i += 2) { '0x' + $setupSha.Substring($i, 2) }
@('// Written by build.ps1. The official PawnIO installer the lean build expects next to the exe.',
  "#define PAWNIO_SETUP_SIZE $((Get-Item "$root\third_party\PawnIO_setup.exe").Length)ULL",
  "static const unsigned char k_pawnio_setup_sha256[32] = { $($pinBytes -join ', ') };") | Set-Content "$gen\pawnio_pin.h" -Encoding ascii

# Intel PresentMon, the FPS engine. The official console program ships beside hotspot.exe, never inside it, and
# hotspot.exe starts it with administrator rights, so it gets a pin too: only this exact file is ever run.
# Pinned to the official 2.6.1 release (github.com/GameTechDev/PresentMon/releases/tag/v2.6.1, PresentMon-2.6.1-x64.exe).
$pmExe = "$root\third_party\PresentMon.exe"
$pmSha = '809C339627136CB618B1C702A330045614D90BED42A9A4C74F0D817D8142845A'
$pmSig = Get-AuthenticodeSignature $pmExe
if ($pmSig.Status -ne 'Valid' -or $pmSig.SignerCertificate.Subject -notmatch 'CN=Intel Corporation') { throw "third_party\PresentMon.exe is not validly signed by Intel ($($pmSig.Status)); refusing to ship it" }
if ((Get-FileHash $pmExe -Algorithm SHA256).Hash -ne $pmSha) { throw "third_party\PresentMon.exe is not the pinned PresentMon 2.6.1 console program; refusing to ship it" }
$pmBytes = for ($i = 0; $i -lt 64; $i += 2) { '0x' + $pmSha.Substring($i, 2) }
@('// Written by build.ps1. The official PresentMon console program hotspot.exe expects next to itself.',
  "#define PRESENTMON_SIZE $((Get-Item $pmExe).Length)ULL",
  "static const unsigned char k_presentmon_sha256[32] = { $($pmBytes -join ', ') };") | Set-Content "$gen\presentmon_pin.h" -Encoding ascii

$src = Get-ChildItem "$root\src\*.c" | ForEach-Object { $_.FullName }
$flags = @('-target', 'x86_64-windows-gnu', '-O2', '-municode', '-Wl,--subsystem,windows', '-Wall', '-Wextra', '-Wno-unused-parameter', '-std=gnu23', "-I$gen")
$libs  = @('-lgdiplus', '-lgdi32', '-luser32', '-lshell32', '-ladvapi32', '-lole32', '-luuid', '-lbcrypt', '-s')
if ($Dev) {
    New-Item -ItemType Directory -Force "$root\build\dev" | Out-Null
    $out = "$root\build\dev\hotspot.exe"
    & $zigExe cc @flags -DHOTSPOT_NO_BUNDLED_SETUP -o $out @src @libs
    if ($LASTEXITCODE -ne 0) { throw "compile failed" }
    Copy-Item "$root\third_party\PawnIO_setup.exe" "$root\build\dev\PawnIO_setup.exe" -Force
    $tflags = @('-target', 'x86_64-windows-gnu', '-O2', '-Wl,--subsystem,windows', '-Wall', '-Wextra', '-Wno-unused-parameter', '-std=gnu23')
    & $zigExe cc @tflags -o "$root\build\fpstest.exe" "$root\test\fpstest.c" -ld3d11 -ldxgi -ld3d9 -lopengl32 -lgdi32 -luser32 -ldxguid -luuid -s
    if ($LASTEXITCODE -ne 0) { throw "fpstest compile failed" }
    & $zigExe cc @tflags -o "$root\build\gpuload.exe" "$root\test\gpuload.c" -ld3d11 -ldxgi -lgdi32 -luser32 -ldxguid -luuid -s
    if ($LASTEXITCODE -ne 0) { throw "gpuload compile failed" }
    Remove-Item "$root\build\fpstest.pdb", "$root\build\gpuload.pdb" -ErrorAction SilentlyContinue
} elseif ($Lean) {
    New-Item -ItemType Directory -Force "$root\build\lean" | Out-Null
    $out = "$root\build\lean\hotspot.exe"
    & $zigExe cc @flags -DHOTSPOT_NO_BUNDLED_SETUP -o $out @src "$root\res\hotspot.rc" @libs
    if ($LASTEXITCODE -ne 0) { throw "compile failed" }
    Copy-Item "$root\third_party\PawnIO_setup.exe" "$root\build\lean\PawnIO_setup.exe" -Force
} else {
    $out = "$root\build\hotspot.exe"
    & $zigExe cc @flags -o $out @src @libs
    if ($LASTEXITCODE -ne 0) { throw "compile failed" }
}
Copy-Item $pmExe (Join-Path (Split-Path $out) 'PresentMon.exe') -Force      # the FPS engine sits beside every build
Remove-Item ($out -replace '\.exe$', '.pdb') -ErrorAction SilentlyContinue
Write-Host ("built {0} ({1:N0} bytes)" -f $out, (Get-Item $out).Length)

if ($Test) {
    $p = Start-Process $out -ArgumentList '--guard-selftest', "`"$root\build\selftest.txt`"" -Wait -PassThru
    Write-Host "guard self-test: $($p.ExitCode) failure(s)"
    Get-Content "$root\build\selftest.txt"
    Start-Process $out -ArgumentList '--dump', "`"$root\build\dump.txt`"" -Wait
    Get-Content "$root\build\dump.txt"
}

if ($Release) {
    $iscc = "$root\tools\innosetup\ISCC.exe"
    if (-not (Test-Path $iscc)) { throw "Inno Setup compiler not found at tools\innosetup\ISCC.exe (see BUILDING.md)" }
    $ver = [regex]::Match((Get-Content "$root\src\app.h" -Raw), 'APP_VERSION\s+L"([^"]+)"').Groups[1].Value
    if (-not $ver) { throw "could not read APP_VERSION from src\app.h" }
    $signing = $TestSign -or (Test-Path "$root\signing.json")
    $rel = if ($TestSign) { "$root\build\release-testsign" } else { "$root\build\release" }
    $app = "$rel\app"                      # exactly the files Setup installs
    if (Test-Path -LiteralPath $rel) { Remove-Item -LiteralPath $rel -Recurse -Force }
    New-Item -ItemType Directory -Force "$app\licenses" | Out-Null
    Copy-Item $out "$app\hotspot.exe"
    Copy-Item "$root\third_party\PawnIO_setup.exe" "$app\PawnIO_setup.exe"
    Copy-Item $pmExe "$app\PresentMon.exe"
    Copy-Item "$root\installer\licenses\*" "$app\licenses\"
    Copy-Item "$root\LICENSE" "$app\licenses\LICENSE.txt"          # Hotspot's own licence (MIT)
    $isccArgs = @('--quiet', "--output-dir=$rel", "--define=AppVersion=$ver", "--define=Stage=$app")
    $pfx = $null
    try {
        if ($TestSign) {
            # A self-signed code-signing certificate made in memory and written to a temp file for this run only.
            # It is never put in a certificate store.
            $rsa = [System.Security.Cryptography.RSA]::Create(3072)
            $req = [System.Security.Cryptography.X509Certificates.CertificateRequest]::new('CN=Hotspot TEST SIGNING (not trusted)', $rsa,
                       [System.Security.Cryptography.HashAlgorithmName]::SHA256, [System.Security.Cryptography.RSASignaturePadding]::Pkcs1)
            $eku = [System.Security.Cryptography.OidCollection]::new()
            $null = $eku.Add([System.Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3'))
            $req.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new($eku, $true))
            $req.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new('DigitalSignature', $true))
            $testCert = $req.CreateSelfSigned([DateTimeOffset]::Now.AddMinutes(-10), [DateTimeOffset]::Now.AddDays(1))
            $pfx = Join-Path ([IO.Path]::GetTempPath()) "hotspot-testsign-$PID.pfx"
            $env:HOTSPOT_TESTSIGN_PW = [guid]::NewGuid().ToString('N')
            [IO.File]::WriteAllBytes($pfx, $testCert.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Pfx, $env:HOTSPOT_TESTSIGN_PW))
            $env:HOTSPOT_TESTSIGN_PFX = $pfx
        }
        if ($signing) {
            & "$root\sign.ps1" -Path "$app\hotspot.exe"
            $shell = (Get-Process -Id $PID).Path
            $isccArgs += '--define=Sign'
            $isccArgs += ('--signtool=hotspot=$q' + $shell + '$q -NoProfile -File $q' + "$root\sign.ps1" + '$q -Path $f')
        }
        & $iscc @isccArgs "$root\installer\hotspot.iss"
        if ($LASTEXITCODE -ne 0) { throw "setup compile failed (ISCC exit $LASTEXITCODE)" }
    } finally {
        if ($pfx) { Remove-Item -LiteralPath $pfx -ErrorAction SilentlyContinue }
        Remove-Item Env:HOTSPOT_TESTSIGN_PFX, Env:HOTSPOT_TESTSIGN_PW -ErrorAction SilentlyContinue
    }
    $setup = "$rel\HotspotSetup-$ver.exe"
    foreach ($f in "$app\hotspot.exe", $setup) {
        $sig = Get-AuthenticodeSignature -LiteralPath $f
        $who = if ($sig.SignerCertificate) { "$($sig.Status), $($sig.SignerCertificate.Subject)" } else { 'NOT SIGNED' }
        Write-Host ("{0}`n    {1:N0} bytes   SHA-256 {2}`n    signature: {3}" -f $f, (Get-Item $f).Length, (Get-FileHash $f -Algorithm SHA256).Hash, $who)
    }
    # A checksum to publish beside the download, so anyone can check the file they got is the one that was built.
    $sum = (Get-FileHash $setup -Algorithm SHA256).Hash.ToLowerInvariant()
    Set-Content -LiteralPath "$rel\SHA256SUMS.txt" -Value "$sum  $(Split-Path $setup -Leaf)" -Encoding ascii
    if ($TestSign)          { Write-Warning "TEST-signed build in build\release-testsign. It is for checking the signing steps only. Do not ship it." }
    elseif (-not $signing)  { Write-Host "Unsigned release (no signing.json). Windows SmartScreen shows 'More info > Run anyway' on first run; publish SHA256SUMS.txt with it." }
}
