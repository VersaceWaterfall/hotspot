# Hotspot - signs one file for release.
# Called by build.ps1 -Release for hotspot.exe, and by the setup compiler for Setup and its uninstaller.
# What to sign with comes from signing.json next to this script (copy signing.example.json; BUILDING.md, "Signing").
#   mode "azure"        Azure Artifact Signing through SignTool and its dlib (you sign in with `az login` first)
#   mode "certificate"  a code-signing certificate in the Windows certificate store, found by thumbprint
#                       (USB token or cloud key: its own software asks for the PIN)
#   mode "command"      any other signing tool: "command" is run with {file} replaced by the quoted path
# No password, PIN or key is ever read from signing.json.
param([Parameter(Mandatory)][string]$Path)
$ErrorActionPreference = 'Stop'
$Path = (Resolve-Path -LiteralPath $Path).Path
$name = Split-Path $Path -Leaf

# build.ps1 -TestSign: a throwaway certificate that exists only for that run. Proves the steps, trusted by nobody.
if ($env:HOTSPOT_TESTSIGN_PFX) {
    $loader = 'System.Security.Cryptography.X509Certificates.X509CertificateLoader' -as [type]
    $cert = if ($loader) { $loader::LoadPkcs12FromFile($env:HOTSPOT_TESTSIGN_PFX, $env:HOTSPOT_TESTSIGN_PW) }
            else { [System.Security.Cryptography.X509Certificates.X509Certificate2]::new($env:HOTSPOT_TESTSIGN_PFX, $env:HOTSPOT_TESTSIGN_PW) }
    $null = Set-AuthenticodeSignature -LiteralPath $Path -Certificate $cert -HashAlgorithm SHA256
    $sig = Get-AuthenticodeSignature -LiteralPath $Path
    if (-not $sig.SignerCertificate -or $sig.SignerCertificate.Thumbprint -ne $cert.Thumbprint) { throw "test signing failed for $name ($($sig.Status): $($sig.StatusMessage))" }
    Write-Host "TEST-signed $name ($($cert.Subject)) - not for release"
    return
}

$cfgPath = Join-Path $PSScriptRoot 'signing.json'
if (-not (Test-Path $cfgPath)) { throw "signing.json not found next to sign.ps1 (copy signing.example.json and fill it in)" }
$cfg = Get-Content $cfgPath -Raw | ConvertFrom-Json

switch ("$($cfg.mode)") {
    'azure' {
        foreach ($k in 'signtool', 'dlib', 'endpoint', 'account', 'profile') { if (-not $cfg.$k) { throw "signing.json: `"$k`" is missing (mode azure)" } }
        foreach ($k in 'signtool', 'dlib') { if (-not (Test-Path -LiteralPath $cfg.$k)) { throw "signing.json: $k not found at $($cfg.$k)" } }
        $meta = Join-Path ([IO.Path]::GetTempPath()) "hotspot-signing-$PID.json"
        [ordered]@{ Endpoint = $cfg.endpoint; CodeSigningAccountName = $cfg.account; CertificateProfileName = $cfg.profile } |
            ConvertTo-Json | Set-Content -LiteralPath $meta -Encoding ascii
        try {
            # Certificates from this service live three days, so the timestamp is what keeps the signature valid.
            & $cfg.signtool sign /v /fd SHA256 /tr 'http://timestamp.acs.microsoft.com' /td SHA256 /dlib $cfg.dlib /dmdf $meta $Path | Out-Host
            if ($LASTEXITCODE -ne 0) { throw "SignTool failed for $name (exit $LASTEXITCODE). Common causes: not signed in (az login), the endpoint is not the account's region, or the identity lacks the 'Artifact Signing Certificate Profile Signer' role." }
        } finally { Remove-Item -LiteralPath $meta -ErrorAction SilentlyContinue }
    }
    'certificate' {
        $thumb = ("$($cfg.thumbprint)" -replace '[^0-9A-Fa-f]', '').ToUpperInvariant()
        if ($thumb.Length -ne 40) { throw 'signing.json: "thumbprint" must be the 40-character thumbprint of the code-signing certificate (mode certificate)' }
        $cert = Get-ChildItem Cert:\CurrentUser\My, Cert:\LocalMachine\My -CodeSigningCert -ErrorAction SilentlyContinue | Where-Object Thumbprint -eq $thumb | Select-Object -First 1
        if (-not $cert) { throw "no code-signing certificate with thumbprint $thumb in the certificate store (is the token plugged in?)" }
        $ts = if ($cfg.timestamp) { "$($cfg.timestamp)" } else { 'http://timestamp.digicert.com' }
        $null = Set-AuthenticodeSignature -LiteralPath $Path -Certificate $cert -HashAlgorithm SHA256 -TimestampServer $ts -IncludeChain NotRoot
    }
    'command' {
        if ("$($cfg.command)" -notmatch '\{file\}') { throw 'signing.json: "command" must contain {file} (mode command)' }
        & $env:ComSpec /d /s /c ("$($cfg.command)".Replace('{file}', '"' + $Path + '"')) | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "the signing command failed for $name (exit $LASTEXITCODE)" }
    }
    default { throw 'signing.json: "mode" must be azure, certificate or command' }
}

# Whatever signed it, the result has to be a signature Windows accepts, with a timestamp so it outlives the certificate.
$sig = Get-AuthenticodeSignature -LiteralPath $Path
if ($sig.Status -ne 'Valid') { throw "$name is not validly signed after signing ($($sig.Status): $($sig.StatusMessage))" }
if (-not $sig.TimeStamperCertificate) { throw "$name was signed without a timestamp; it would stop being valid when the certificate expires" }
Write-Host "signed $name ($($sig.SignerCertificate.Subject))"
