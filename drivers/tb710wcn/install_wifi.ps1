# TB710FU WCN7850 Wi-Fi Installer (tb710wcn MBI Bridge + Patched qcwlanhmt8380)
# Run as Administrator on Windows 11 ARM64 (testsigning on, nointegritychecks on)
$ErrorActionPreference = "Stop"

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$WorkRoot  = "C:\w"
$WcnDst    = Join-Path $WorkRoot "tb710wcn"
$QclDst    = Join-Path $WorkRoot "qcwlan"

function Log($msg) {
    $ts = Get-Date -Format "HH:mm:ss"
    Write-Host "$ts $msg"
}

Log "=== TB710FU WCN7850 Wi-Fi Driver Install ==="
Log "Source = $ScriptDir"

# 1. Stage writable copies to C:\w
New-Item -ItemType Directory -Force -Path $WcnDst | Out-Null
New-Item -ItemType Directory -Force -Path $QclDst | Out-Null
Copy-Item -Force -Path (Join-Path $ScriptDir "tb710wcn\*") -Destination $WcnDst
Copy-Item -Force -Path (Join-Path $ScriptDir "qcwlan\*")  -Destination $QclDst
Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $WcnDst "tb710wcn.cat")
Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $QclDst "qcwlanhmt8380.cat")

# 2. Reuse or create TB710FU test code-signing cert in LocalMachine\My + Root
$certSubject = "CN=TB710FU WoA Test Signing"
$cert = Get-ChildItem Cert:\LocalMachine\My | Where-Object { $_.Subject -eq $certSubject -and $_.HasPrivateKey } | Select-Object -First 1
if (-not $cert) {
    Log "Creating self-signed code signing certificate..."
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $certSubject -CertStoreLocation Cert:\LocalMachine\My -NotAfter (Get-Date).AddYears(10)
}
$cerPath = Join-Path $WorkRoot "tb710_test.cer"
Export-Certificate -Cert $cert -FilePath $cerPath -Force | Out-Null
Import-Certificate -FilePath $cerPath -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
try {
    Import-Certificate -FilePath $cerPath -CertStoreLocation Cert:\LocalMachine\TrustedPublisher -ErrorAction Stop | Out-Null
} catch {
    Log "Note: TrustedPublisher import skipped (OK with testsigning/Root)."
}

# 3. Sign + Catalog + Install tb710wcn (ACPI\TBI0001 GICv3-MBI SPI 800..815 bridge) FIRST
Log "--- [1/2] Installing tb710wcn (ACPI\TBI0001) ---"
$wcnSys = Join-Path $WcnDst "tb710wcn.sys"
$wcnCat = Join-Path $WcnDst "tb710wcn.cat"
$wcnInf = Join-Path $WcnDst "tb710wcn.inf"

$s1 = Set-AuthenticodeSignature -FilePath $wcnSys -Certificate $cert -HashAlgorithm SHA256
Log "Sign tb710wcn.sys: $($s1.Status)"
New-FileCatalog -Path $WcnDst -CatalogFilePath $wcnCat -CatalogVersion 2 | Out-Null
$s2 = Set-AuthenticodeSignature -FilePath $wcnCat -Certificate $cert -HashAlgorithm SHA256
Log "Sign tb710wcn.cat: $($s2.Status)"

pnputil /add-driver $wcnInf /install
Start-Sleep -Seconds 2

# 4. Sign + Catalog + Install patched qcwlanhmt8380 (PCI\VEN_17CB&DEV_1107)
Log "--- [2/2] Installing qcwlanhmt8380 (PCI\VEN_17CB&DEV_1107) ---"
$qclSys = Join-Path $QclDst "qcwlanhmt8380.sys"
$qclCat = Join-Path $QclDst "qcwlanhmt8380.cat"
$qclInf = Join-Path $QclDst "qcwlanhmt8380.inf"

$s3 = Set-AuthenticodeSignature -FilePath $qclSys -Certificate $cert -HashAlgorithm SHA256
Log "Sign qcwlanhmt8380.sys: $($s3.Status)"
New-FileCatalog -Path $QclDst -CatalogFilePath $qclCat -CatalogVersion 2 | Out-Null
$s4 = Set-AuthenticodeSignature -FilePath $qclCat -Certificate $cert -HashAlgorithm SHA256
Log "Sign qcwlanhmt8380.cat: $($s4.Status)"

pnputil /add-driver $qclInf /install
$pnpExit = $LASTEXITCODE
Log "pnputil qcwlan exit=$pnpExit"
if ($pnpExit -eq 3010) {
    Write-Host ""
    Write-Host ">>> 驱动包已更新，请重启一次 Windows 11 使 MessageNumberLimit=0 与新驱动生效！ <<<" -ForegroundColor Yellow
    Write-Host ""
}
Start-Sleep -Seconds 4

# 5. Report status
Log "=== PnP Devices ==="
Get-PnpDevice | Where-Object { $_.InstanceId -match "TBI0001|VEN_17CB&DEV_1107|VEN_17CB&DEV_0113" } | Format-Table Status, Problem, FriendlyName, InstanceId -AutoSize

Log "=== Net Adapters ==="
Get-NetAdapter -ErrorAction SilentlyContinue | Format-Table Name, InterfaceDescription, Status, MacAddress -AutoSize

$wcnLog = "C:\Windows\tb710wcn.log"
if (Test-Path $wcnLog) {
    Log "=== $wcnLog ==="
    Get-Content $wcnLog
} else {
    Log "Note: $wcnLog not created yet."
}

Log "=== WLAN Interfaces ==="
netsh wlan show interfaces
