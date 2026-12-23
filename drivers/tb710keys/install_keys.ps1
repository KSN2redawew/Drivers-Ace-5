#Requires -RunAsAdministrator
param(
    [string]$Src = $PSScriptRoot,
    [switch]$Uninstall
)

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class TbRootDev {
    [StructLayout(LayoutKind.Sequential)]
    public struct SP_DEVINFO_DATA {
        public uint cbSize;
        public Guid ClassGuid;
        public uint DevInst;
        public IntPtr Reserved;
    }

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid ClassGuid, IntPtr hwndParent);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern bool SetupDiCreateDeviceInfoW(
        IntPtr DeviceInfoSet, string DeviceName, ref Guid ClassGuid,
        string DeviceDescription, IntPtr hwndParent, uint CreationFlags,
        ref SP_DEVINFO_DATA DeviceInfoData);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern bool SetupDiSetDeviceRegistryPropertyW(
        IntPtr DeviceInfoSet, ref SP_DEVINFO_DATA DeviceInfoData,
        uint Property, byte[] PropertyBuffer, uint PropertyBufferSize);

    [DllImport("setupapi.dll", SetLastError = true)]
    public static extern bool SetupDiCallClassInstaller(
        uint InstallFunction, IntPtr DeviceInfoSet, ref SP_DEVINFO_DATA DeviceInfoData);

    [DllImport("setupapi.dll", SetLastError = true)]
    public static extern bool SetupDiDestroyDeviceInfoList(IntPtr DeviceInfoSet);

    [DllImport("newdev.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern bool UpdateDriverForPlugAndPlayDevicesW(
        IntPtr hwndParent, string HardwareId, string FullInfPath,
        uint InstallFlags, out bool bRebootRequired);
}
'@

$HwId = 'ROOT\TB710KEYS'
$HidClassGuid = [Guid]'745a17a0-74d3-11d0-b6fe-00a0c90f57da'

if ($Uninstall) {
    Write-Host "Uninstalling tb710keys..."
    Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'ROOT\TB710KEYS\*' } | ForEach-Object {
        pnputil /remove-device $_.InstanceId | Out-Host
    }
    foreach ($blk in ((pnputil /enum-drivers | Out-String) -split "(?:\r?\n){2,}")) {
        if ($blk -match 'tb710keys\.inf' -and $blk -match '(oem\d+\.inf)') {
            pnputil /delete-driver $Matches[1] /uninstall /force | Out-Host
        }
    }
    return
}

$SysPath = Join-Path $Src 'tb710keys.sys'
$InfPath = Join-Path $Src 'tb710keys.inf'
if (-not (Test-Path $SysPath) -or -not (Test-Path $InfPath)) {
    throw "Missing tb710keys.sys or tb710keys.inf in $Src"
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

$PkgDir = Join-Path $env:TEMP 'tb710keys_pkg'
if (Test-Path $PkgDir) { Remove-Item -Recurse -Force $PkgDir }
New-Item -ItemType Directory -Force -Path $PkgDir | Out-Null
Copy-Item -LiteralPath $SysPath -Destination (Join-Path $PkgDir 'tb710keys.sys') -Force
Copy-Item -LiteralPath $InfPath -Destination (Join-Path $PkgDir 'tb710keys.inf') -Force
$PkgSys = Join-Path $PkgDir 'tb710keys.sys'
$PkgInf = Join-Path $PkgDir 'tb710keys.inf'
$PkgCat = Join-Path $PkgDir 'tb710keys.cat'

$sig = Set-AuthenticodeSignature -FilePath $PkgSys -Certificate $cert -HashAlgorithm SHA256
Write-Host "Signed tb710keys.sys: $($sig.Status)"
New-FileCatalog -Path $PkgDir -CatalogFilePath $PkgCat -CatalogVersion 2 | Out-Null
$sigCat = Set-AuthenticodeSignature -FilePath $PkgCat -Certificate $cert -HashAlgorithm SHA256
Write-Host "Signed tb710keys.cat: $($sigCat.Status)"

# Prefer the ACPI TB710001 device (firmware with _LPI/PON node). Fall back to a
# root-enumerated device so volume/power reports can be tested on older firmware.
$acpiDev = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'ACPI\TB710001\*' } | Select-Object -First 1
$existing = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object {
    ($_.HardwareID -contains $HwId) -or ($_.InstanceId -like 'ROOT\TB710KEYS\*')
} | Select-Object -First 1

if ($acpiDev) {
    Write-Host "ACPI device found: $($acpiDev.InstanceId) Status=$($acpiDev.Status)"
}
if (-not $existing) {
    Write-Host "Creating root-enumerated device node $HwId..."
    $hSet = [TbRootDev]::SetupDiCreateDeviceInfoList([ref]$HidClassGuid, [IntPtr]::Zero)
    if ($hSet -eq [IntPtr](-1)) { throw "SetupDiCreateDeviceInfoList failed: $([Runtime.InteropServices.Marshal]::GetLastWin32Error())" }
    try {
        $devData = New-Object TbRootDev+SP_DEVINFO_DATA
        $devData.cbSize = [uint32][Runtime.InteropServices.Marshal]::SizeOf($devData)
        $ok = [TbRootDev]::SetupDiCreateDeviceInfoW($hSet, 'TB710KEYS', [ref]$HidClassGuid, 'Lenovo TB710FU Buttons', [IntPtr]::Zero, 1, [ref]$devData)
        if (-not $ok) { throw "SetupDiCreateDeviceInfoW failed: $([Runtime.InteropServices.Marshal]::GetLastWin32Error())" }
        $hwBytes = [Text.Encoding]::Unicode.GetBytes($HwId + "`0`0")
        $ok = [TbRootDev]::SetupDiSetDeviceRegistryPropertyW($hSet, [ref]$devData, 1, $hwBytes, [uint32]$hwBytes.Length)
        if (-not $ok) { throw "SetupDiSetDeviceRegistryPropertyW failed: $([Runtime.InteropServices.Marshal]::GetLastWin32Error())" }
        $ok = [TbRootDev]::SetupDiCallClassInstaller(0x19, $hSet, [ref]$devData) # DIF_REGISTERDEVICE
        if (-not $ok) { throw "SetupDiCallClassInstaller failed: $([Runtime.InteropServices.Marshal]::GetLastWin32Error())" }
        Write-Host "Created ROOT\TB710KEYS devnode."
    } finally {
        [void][TbRootDev]::SetupDiDestroyDeviceInfoList($hSet)
    }
} else {
    Write-Host "Existing device found: $($existing.InstanceId) Status=$($existing.Status)"
}

pnputil /add-driver $PkgInf /install | Out-Host
foreach ($id in @('ACPI\TB710001', 'ROOT\TB710KEYS')) {
    $reboot = $false
    $ok = [TbRootDev]::UpdateDriverForPlugAndPlayDevicesW([IntPtr]::Zero, $id, $PkgInf, 1, [ref]$reboot)
    Write-Host "UpdateDriverForPlugAndPlayDevicesW($id): ok=$ok reboot=$reboot err=$([Runtime.InteropServices.Marshal]::GetLastWin32Error())"
}

Start-Sleep -Seconds 3
Write-Host "=== PnP HID Devices (TB710) ==="
Get-PnpDevice -Class HIDClass -ErrorAction SilentlyContinue | Where-Object {
    ($_.InstanceId -like 'ROOT\TB710KEYS\*') -or ($_.InstanceId -like 'ACPI\TB710001\*')
} | Format-Table -AutoSize Status,FriendlyName,InstanceId
Write-Host "=== HID Consumer Control children ==="
Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'HID\*' } | Format-Table -AutoSize Status,Class,FriendlyName,InstanceId
Write-Host "=== C:\Users\Public\tb710keys.log ==="
if (Test-Path 'C:\Users\Public\tb710keys.log') {
    Get-Content 'C:\Users\Public\tb710keys.log'
} else {
    Write-Host "(log file not created yet)"
}
