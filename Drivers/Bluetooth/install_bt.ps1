#Requires -RunAsAdministrator
param([string]$Src = $PSScriptRoot)

$ErrorActionPreference = 'Continue'
$DrvDir  = "$env:SystemRoot\System32\drivers"
$CertDn  = 'CN=TB710FU-WOA-TestSign'
$SysSrc  = Join-Path $Src 'tb710bt.sys'
$InfSrc  = Join-Path $Src 'tb710bt.inf'
$LogPath = Join-Path $env:SystemRoot 'tb710bt.log'

function Step($msg) { Write-Host "`n==== $msg ====" -ForegroundColor Cyan }

Step 'Preflight'
foreach ($f in @($SysSrc, $InfSrc)) {
    if (-not (Test-Path -LiteralPath $f)) { throw "missing $f" }
}
$cert = Get-ChildItem Cert:\LocalMachine\My | Where-Object { $_.Subject -eq $CertDn -and $_.HasPrivateKey } | Select-Object -First 1
if (-not $cert) {
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $CertDn `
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
Write-Host "cert: $($cert.Thumbprint)"

Step 'Firmware'
$fwSrcCandidates = @(
    (Join-Path (Split-Path $Src -Parent) 'fw\bt'),
    (Join-Path $Src 'fw')
)
$fwDir = $fwSrcCandidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if ($fwDir) {
    $fwFiles = Get-ChildItem -LiteralPath $fwDir -File -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -like 'hmtbtfw20.*' -or $_.Name -like 'hmtnv20.*' -or $_.Name -eq 'bd_addr.bin' }
    foreach ($it in $fwFiles) {
        Copy-Item -LiteralPath $it.FullName -Destination (Join-Path $DrvDir $it.Name) -Force
    }
    Write-Host "Copied $($fwFiles.Count) BT firmware blobs from $fwDir"
} elseif (Test-Path -LiteralPath (Join-Path $DrvDir 'hmtbtfw20.tlv')) {
    Write-Host "Using existing BT firmware in $DrvDir"
} else {
    throw "No BT firmware found in $fwSrcCandidates or $DrvDir"
}

Step 'Signature + catalog'
$PkgDir = Join-Path $env:TEMP 'tb710bt_pkg'
if (Test-Path $PkgDir) { Remove-Item -Recurse -Force $PkgDir }
New-Item -ItemType Directory -Force -Path $PkgDir | Out-Null
$SysPath = Join-Path $PkgDir 'tb710bt.sys'
$InfPath = Join-Path $PkgDir 'tb710bt.inf'
$CatPath = Join-Path $PkgDir 'tb710bt.cat'
Copy-Item -LiteralPath $SysSrc -Destination $SysPath -Force
Copy-Item -LiteralPath $InfSrc -Destination $InfPath -Force
$sigSys = Set-AuthenticodeSignature -FilePath $SysPath -Certificate $cert -HashAlgorithm SHA256
New-FileCatalog -Path $PkgDir -CatalogFilePath $CatPath -CatalogVersion 2 | Out-Null
$sigCat = Set-AuthenticodeSignature -FilePath $CatPath -Certificate $cert -HashAlgorithm SHA256
Write-Host "Signed sys=$($sigSys.Status) cat=$($sigCat.Status)"

Step 'Root devnode ROOT\TB710BT'
if (-not ('TbBtSetupDi' -as [type])) {
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class TbBtSetupDi
{
    [StructLayout(LayoutKind.Sequential)]
    public struct SP_DEVINFO_DATA { public int cbSize; public Guid ClassGuid; public int DevInst; public IntPtr Reserved; }

    [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid g, IntPtr h);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool SetupDiCreateDeviceInfoW(IntPtr set, string name, ref Guid g, string desc,
        IntPtr h, uint flags, ref SP_DEVINFO_DATA d);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool SetupDiSetDeviceRegistryPropertyW(IntPtr set, ref SP_DEVINFO_DATA d,
        uint prop, byte[] buf, int len);

    [DllImport("setupapi.dll", SetLastError = true)]
    static extern bool SetupDiCallClassInstaller(uint fn, IntPtr set, ref SP_DEVINFO_DATA d);

    [DllImport("setupapi.dll", SetLastError = true)]
    static extern bool SetupDiDestroyDeviceInfoList(IntPtr set);

    [DllImport("newdev.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr hwnd, string hwid,
        string inf, uint flags, out bool reboot);

    const uint DI_DEFAULTINSTALL = 0x00000001;
    const uint DIF_REGISTERDEVICE = 0x00000019;
    const uint SPDRP_HARDWAREID = 0x00000001;

    public static int CreateRootDevice(string devName, string hwid, string description, Guid classGuid)
    {
        Guid g = classGuid;
        IntPtr set = SetupDiCreateDeviceInfoList(ref g, IntPtr.Zero);
        if (set == IntPtr.Zero) return -1000000 - Marshal.GetLastWin32Error();
        SP_DEVINFO_DATA d = new SP_DEVINFO_DATA();
        d.cbSize = Marshal.SizeOf(typeof(SP_DEVINFO_DATA));
        try
        {
            if (!SetupDiCreateDeviceInfoW(set, devName, ref g, description, IntPtr.Zero,
                    DI_DEFAULTINSTALL, ref d))
                return -1000001 - Marshal.GetLastWin32Error();
            byte[] hw = Encoding.Unicode.GetBytes(hwid + "\0\0");
            if (!SetupDiSetDeviceRegistryPropertyW(set, ref d, SPDRP_HARDWAREID, hw, hw.Length))
                return -1000002 - Marshal.GetLastWin32Error();
            if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, ref d))
                return -1000003 - Marshal.GetLastWin32Error();
            return 0;
        }
        finally
        {
            SetupDiDestroyDeviceInfoList(set);
        }
    }
}
'@
}

$btClassGuid = [Guid]'e0cbf06c-cd8b-4647-bb8a-263b43f0f974'
$existing = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
    Where-Object { $_.InstanceId -like 'ROOT\TB710BT*' -or $_.InstanceId -like 'ROOT\BLUETOOTH\*' }
if ($existing) {
    Write-Host "devnode already present: $($existing.InstanceId) ($($existing.Status))"
} else {
    $rc = [TbBtSetupDi]::CreateRootDevice('TB710BT', 'ROOT\TB710BT',
        'Ace 5 WCN7850 Bluetooth (GENI UART)', $btClassGuid)
    Write-Host "CreateRootDevice -> $rc"
}

Step 'pnputil add-driver + force bind'
pnputil /add-driver $InfPath | Out-Host
$reboot = $false
$ok = [TbBtSetupDi]::UpdateDriverForPlugAndPlayDevicesW([IntPtr]::Zero, 'ROOT\TB710BT', $InfPath, 5, [ref]$reboot)
Write-Host "force bind ok=$ok err=$([Runtime.InteropServices.Marshal]::GetLastWin32Error()) reboot=$reboot"
Start-Sleep -Seconds 3

Step 'Bluetooth service + diagnostics'
Start-Service bthserv -ErrorAction Continue
sc.exe query tb710bt | Out-Host
sc.exe query BthMini | Out-Host
Get-PnpDevice -Class Bluetooth -ErrorAction Continue |
    Format-Table Status, Class, FriendlyName, InstanceId -AutoSize
if (Test-Path $LogPath) {
    Write-Host '--- tail C:\Windows\tb710bt.log ---'
    Get-Content $LogPath -Tail 40
} else {
    Write-Host '(no tb710bt.log yet)' -ForegroundColor Yellow
}
