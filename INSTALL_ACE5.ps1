$ErrorActionPreference = 'Continue'
$LogFile = 'C:\ace5_install.log'
Start-Transcript -Path $LogFile -Force | Out-Null

$Base = 'C:\ace5_bundle'
$DrvDir = "$env:SystemRoot\System32\drivers"
Write-Host "=== OnePlus Ace 5 (SM8650) Xigua-Fixed Wi-Fi + Keys + PEP Installer ===" -ForegroundColor Cyan

# 1. Test-signing cert
$CertSubj = 'CN=TB710FU WoA Test Signing'
$cert = Get-ChildItem Cert:\LocalMachine\My | Where-Object { $_.Subject -eq $CertSubj -and $_.HasPrivateKey } | Select-Object -First 1
if (-not $cert) {
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $CertSubj -CertStoreLocation Cert:\LocalMachine\My -KeyUsage DigitalSignature -KeyExportPolicy Exportable -NotAfter (Get-Date).AddYears(10)
}
$cerPath = Join-Path $Base 'ace5_test.cer'
Export-Certificate -Cert $cert -FilePath $cerPath -Force | Out-Null
Import-Certificate -FilePath $cerPath -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
try { Import-Certificate -FilePath $cerPath -CertStoreLocation Cert:\LocalMachine\TrustedPublisher -ErrorAction Stop | Out-Null } catch {}

# 2. Apply Xigua FixWcn7850PciePm stability settings (ASPM/D3Cold/SecondarySTA/TxRxDpc/RecoveryPolicy/DmaWidth)
Write-Host "[1/4] Applying FixWcn7850PciePm settings..."
if (Test-Path "$Base\FixWcn7850PciePm.ps1") {
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$Base\FixWcn7850PciePm.ps1" -NoReboot
}

# 3. Fix CPU Code 32 (enable fxppm + install tb710pep)
Write-Host "[2/4] Enabling fxppm (fixes CPU Code 32) and installing tb710pep..."
cmd /c "sc.exe config fxppm start= demand"
$pepSrc = Join-Path $Base 'tb710pep\tb710pep.sys'
$pepDst = Join-Path $DrvDir 'tb710pep.sys'
Copy-Item $pepSrc $pepDst -Force
Set-AuthenticodeSignature -FilePath $pepDst -Certificate $cert -HashAlgorithm SHA256 | Out-Null
cmd /c "sc.exe create tb710pep binPath= System32\drivers\tb710pep.sys type= kernel start= system >nul 2>&1 || sc.exe config tb710pep binPath= System32\drivers\tb710pep.sys start= system"

# 4. Install tb710wcn (ACPI\TBI0001) + tb710keys (ACPI\TB710001) — NO tb710batt!
function Install-InfPkg($folder, $infFile) {
    $dir = Join-Path $Base $folder
    $inf = Join-Path $dir $infFile
    $catName = [IO.Path]::ChangeExtension($infFile, '.cat')
    $cat = Join-Path $dir $catName
    Remove-Item $cat -Force -ErrorAction SilentlyContinue
    Get-ChildItem $dir -Filter '*.sys' | ForEach-Object {
        $s = Set-AuthenticodeSignature -FilePath $_.FullName -Certificate $cert -HashAlgorithm SHA256
        Write-Host "Sign $($_.Name): $($s.Status)"
    }
    New-FileCatalog -Path $dir -CatalogFilePath $cat -CatalogVersion 2 | Out-Null
    $sc = Set-AuthenticodeSignature -FilePath $cat -Certificate $cert -HashAlgorithm SHA256
    Write-Host "Sign ${catName}: $($sc.Status)"
    Write-Host "Installing $infFile..."
    pnputil /add-driver $inf /install | Out-Host
}

Write-Host "[3/4] Installing tb710wcn and tb710keys..."
Install-InfPkg 'tb710wcn'  'tb710wcn.inf'
Install-InfPkg 'tb710keys' 'tb710keys.inf'

# 5. Re-assert MSISupported=0 and MessageNumberLimit=0 on WCN7850 1107 for tb710wcn GICv3-MBI bridge
$wcnKey = 'HKLM:\SYSTEM\CurrentControlSet\Enum\PCI\VEN_17CB&DEV_1107&SUBSYS_110717CB&REV_01\4&37df7ad1&0&0000'
if (Test-Path $wcnKey) {
    Remove-ItemProperty -Path $wcnKey -Name 'UpperFilters' -ErrorAction SilentlyContinue
    Remove-ItemProperty -Path $wcnKey -Name 'LowerFilters' -ErrorAction SilentlyContinue
}
$msiKey = "$wcnKey\Device Parameters\Interrupt Management\MessageSignaledInterruptProperties"
New-Item -Path $msiKey -Force | Out-Null
Set-ItemProperty -Path $msiKey -Name 'MSISupported' -Type DWord -Value 0
Set-ItemProperty -Path $msiKey -Name 'MessageNumberLimit' -Type DWord -Value 0
Write-Host "[4/4] Done! MSISupported=0, MessageNumberLimit=0 set." -ForegroundColor Green

Get-PnpDevice | Where-Object { $_.InstanceId -match 'TBI0001|TB710001|1107' } | Select-Object Status, Class, FriendlyName, InstanceId | Format-Table -AutoSize | Out-Host
Stop-Transcript | Out-Null
pause
