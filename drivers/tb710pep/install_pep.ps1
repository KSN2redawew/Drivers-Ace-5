#Requires -RunAsAdministrator
param(
    [string]$Src = $PSScriptRoot,
    [ValidateSet(0, 1, 3)]
    [int]$StartType = 1,
    [switch]$StartNow,
    [switch]$DisableOldCpuGov,
    [switch]$Uninstall
)

$ErrorActionPreference = 'Stop'
$SvcName   = 'tb710pep'
$DriverDst = 'C:\Windows\System32\drivers\tb710pep.sys'

if ($Uninstall) {
    Write-Host "Disabling/removing $SvcName (reboot required if PEP was active)..."
    $svcReg = "HKLM:\SYSTEM\CurrentControlSet\Services\$SvcName"
    if (Test-Path $svcReg) {
        Set-ItemProperty -Path $svcReg -Name 'Start' -Type DWord -Value 4
    }
    cmd /c "sc.exe delete $SvcName >nul 2>&1"
    Remove-Item $DriverDst -Force -ErrorAction SilentlyContinue
    Write-Host "Removed $SvcName service."
    return
}

$SysSrc = Join-Path $Src 'tb710pep.sys'
if (-not (Test-Path $SysSrc)) { throw "Missing $SysSrc" }

$CertName = 'CN=TB710FU-WOA-TestSign'
$cert = Get-ChildItem Cert:\LocalMachine\My | Where-Object { $_.Subject -eq $CertName -and $_.HasPrivateKey } | Select-Object -First 1
if (-not $cert) {
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $CertName `
        -CertStoreLocation Cert:\LocalMachine\My -KeyUsage DigitalSignature -KeyExportPolicy Exportable `
        -NotAfter (Get-Date).AddYears(10)
}
$cerPath = Join-Path $env:TEMP 'tb710fu_testsign.cer'
Export-Certificate -Cert $cert -FilePath $cerPath -Force | Out-Null
if (-not (Get-ChildItem Cert:\LocalMachine\Root | Where-Object { $_.Thumbprint -eq $cert.Thumbprint })) {
    Import-Certificate -FilePath $cerPath -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
}
if (-not (Get-ChildItem Cert:\LocalMachine\TrustedPublisher | Where-Object { $_.Thumbprint -eq $cert.Thumbprint })) {
    Import-Certificate -FilePath $cerPath -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null
}

$WorkSys = Join-Path $env:TEMP 'tb710pep_signed.sys'
Copy-Item -LiteralPath $SysSrc -Destination $WorkSys -Force
$sig = Set-AuthenticodeSignature -FilePath $WorkSys -Certificate $cert -HashAlgorithm SHA256
Write-Host "Signed tb710pep.sys: $($sig.Status)"
if ($sig.Status -ne 'Valid') { throw "Authenticode signing failed: $($sig.Status)" }

if (Test-Path $DriverDst) {
    Get-ChildItem 'C:\Windows\System32\drivers\tb710pep.sys.old*' -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
    try {
        Copy-Item -LiteralPath $WorkSys -Destination $DriverDst -Force
    } catch {
        Move-Item -LiteralPath $DriverDst -Destination ("$DriverDst.old" + [DateTime]::Now.Ticks) -Force
        Copy-Item -LiteralPath $WorkSys -Destination $DriverDst -Force
    }
} else {
    Copy-Item -LiteralPath $WorkSys -Destination $DriverDst -Force
}

$startMap = @{ 0 = 'boot'; 1 = 'system'; 3 = 'demand' }
$scStart  = $startMap[$StartType]
cmd /c "sc.exe query $SvcName >nul 2>&1"
if ($LASTEXITCODE -ne 0) {
    sc.exe create $SvcName type= kernel start= $scStart error= ignore group= Base binPath= "System32\drivers\tb710pep.sys" DisplayName= "Lenovo TB710FU Native PPM PEP (SM8650)" | Out-Host
} else {
    sc.exe config $SvcName type= kernel start= $scStart error= ignore group= Base binPath= "System32\drivers\tb710pep.sys" DisplayName= "Lenovo TB710FU Native PPM PEP (SM8650)" | Out-Host
}
$svcReg = "HKLM:\SYSTEM\CurrentControlSet\Services\$SvcName"

$paramReg = "$svcReg\Parameters"
if (-not (Test-Path $paramReg)) { New-Item -Path $paramReg -Force | Out-Null }
Set-ItemProperty -Path $paramReg -Name 'Disable'     -Type DWord -Value 0
Set-ItemProperty -Path $paramReg -Name 'ScaleL3'     -Type DWord -Value 1
Set-ItemProperty -Path $paramReg -Name 'ScaleDdr'    -Type DWord -Value 0
Set-ItemProperty -Path $paramReg -Name 'ThermalCap'  -Type DWord -Value 1
Set-ItemProperty -Path $paramReg -Name 'MaxTempC'    -Type DWord -Value 80
Set-ItemProperty -Path $paramReg -Name 'TouchBoost'  -Type DWord -Value 1
Set-ItemProperty -Path $paramReg -Name 'LaunchBoost' -Type DWord -Value 1
Set-ItemProperty -Path $paramReg -Name 'HeteroScale' -Type DWord -Value 1

if ($DisableOldCpuGov) {
    Write-Host "Stopping and disabling legacy tb710cpu..."
    cmd /c "sc.exe stop tb710cpu >nul 2>&1"
    $oldReg = 'HKLM:\SYSTEM\CurrentControlSet\Services\tb710cpu'
    if (Test-Path $oldReg) {
        Set-ItemProperty -Path $oldReg -Name 'Start' -Type DWord -Value 4
    }
}

if ($StartNow) {
    sc.exe start $SvcName | Out-Host
    Start-Sleep -Seconds 4
    sc.exe query $SvcName | Out-Host
    if (Test-Path 'C:\Windows\tb710pep.log') {
        Write-Host "=== C:\Windows\tb710pep.log ==="
        Get-Content 'C:\Windows\tb710pep.log'
    }
}
