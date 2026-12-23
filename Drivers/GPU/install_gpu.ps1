#Requires -RunAsAdministrator
param([string]$Src = $PSScriptRoot)
$ErrorActionPreference = 'Stop'

$FwDst = 'C:\Windows\System32\drivers\adreno750'
$FwSrc = Join-Path (Split-Path $Src -Parent) 'fw\gpu'
New-Item -ItemType Directory -Force -Path $FwDst | Out-Null
if (Test-Path $FwSrc) {
    Copy-Item -LiteralPath (Join-Path $FwSrc '*') -Destination $FwDst -Force
    Write-Host "Copied GPU firmware to $FwDst"
}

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

$PkgDir = Join-Path $env:TEMP 'adreno750_pkg'
if (Test-Path $PkgDir) { Remove-Item -Recurse -Force $PkgDir }
New-Item -ItemType Directory -Force -Path $PkgDir | Out-Null
Copy-Item -LiteralPath (Join-Path $Src 'Adreno750.sys') -Destination (Join-Path $PkgDir 'Adreno750.sys') -Force
Copy-Item -LiteralPath (Join-Path $Src 'Adreno750.inf') -Destination (Join-Path $PkgDir 'Adreno750.inf') -Force
$PkgSys = Join-Path $PkgDir 'Adreno750.sys'
$PkgInf = Join-Path $PkgDir 'Adreno750.inf'
$PkgCat = Join-Path $PkgDir 'Adreno750.cat'

$sig = Set-AuthenticodeSignature -FilePath $PkgSys -Certificate $cert -HashAlgorithm SHA256
Write-Host "Signed Adreno750.sys: $($sig.Status)"
New-FileCatalog -Path $PkgDir -CatalogFilePath $PkgCat -CatalogVersion 2 | Out-Null
$sigCat = Set-AuthenticodeSignature -FilePath $PkgCat -Certificate $cert -HashAlgorithm SHA256
Write-Host "Signed Adreno750.cat: $($sigCat.Status)"

pnputil /add-driver $PkgInf /install | Out-Host
Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'ACPI\QCOM0750*' -or $_.InstanceId -like 'ACPI\TB710GPU*' } | Format-Table -AutoSize Status,FriendlyName,InstanceId
