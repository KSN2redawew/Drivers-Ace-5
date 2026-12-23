#Requires -RunAsAdministrator
param([string]$Src = $PSScriptRoot)
$ErrorActionPreference = 'Continue'
$HwId = 'ROOT\ACE5ADSP'
$SysClassGuid = [Guid]'4d36e97d-e325-11ce-bfc1-08002be10318'

$SysSrc = Join-Path $Src 'ace5adsp.sys'
$InfSrc = Join-Path $Src 'ace5adsp.inf'
if (-not (Test-Path -LiteralPath $SysSrc) -or -not (Test-Path -LiteralPath $InfSrc)) {
    throw "Missing ace5adsp.sys or ace5adsp.inf in $Src"
}

$CertDn = 'CN=TB710FU-WOA-TestSign'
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

$PkgDir = Join-Path $env:TEMP 'ace5adsp_pkg'
if (Test-Path $PkgDir) { Remove-Item -Recurse -Force $PkgDir }
New-Item -ItemType Directory -Force -Path $PkgDir | Out-Null
$PkgSys = Join-Path $PkgDir 'ace5adsp.sys'
$PkgInf = Join-Path $PkgDir 'ace5adsp.inf'
$PkgCat = Join-Path $PkgDir 'ace5adsp.cat'
Copy-Item -LiteralPath $SysSrc -Destination $PkgSys -Force
Copy-Item -LiteralPath $InfSrc -Destination $PkgInf -Force
$s1 = Set-AuthenticodeSignature -FilePath $PkgSys -Certificate $cert -HashAlgorithm SHA256
New-FileCatalog -Path $PkgDir -CatalogFilePath $PkgCat -CatalogVersion 2 | Out-Null
$s2 = Set-AuthenticodeSignature -FilePath $PkgCat -Certificate $cert -HashAlgorithm SHA256
Write-Host "Signed sys=$($s1.Status) cat=$($s2.Status)"

if (-not ('Ace5AdspSetup' -as [type])) {
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class Ace5AdspSetup {
    [StructLayout(LayoutKind.Sequential)]
    public struct SP_DEVINFO_DATA { public uint cbSize; public Guid ClassGuid; public uint DevInst; public IntPtr Reserved; }
    [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid g, IntPtr h);
    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool SetupDiCreateDeviceInfoW(IntPtr set, string name, ref Guid g, string desc, IntPtr h, uint flags, ref SP_DEVINFO_DATA d);
    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool SetupDiSetDeviceRegistryPropertyW(IntPtr set, ref SP_DEVINFO_DATA d, uint prop, byte[] buf, uint len);
    [DllImport("setupapi.dll", SetLastError = true)]
    static extern bool SetupDiCallClassInstaller(uint fn, IntPtr set, ref SP_DEVINFO_DATA d);
    [DllImport("setupapi.dll", SetLastError = true)]
    static extern bool SetupDiDestroyDeviceInfoList(IntPtr set);
    [DllImport("newdev.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr hwnd, string hwid, string inf, uint flags, out bool reboot);
    public static int CreateRoot(string name, string hwid, string desc, Guid g) {
        IntPtr set = SetupDiCreateDeviceInfoList(ref g, IntPtr.Zero);
        if (set == new IntPtr(-1)) return -1;
        var d = new SP_DEVINFO_DATA { cbSize = (uint)Marshal.SizeOf(typeof(SP_DEVINFO_DATA)) };
        try {
            if (!SetupDiCreateDeviceInfoW(set, name, ref g, desc, IntPtr.Zero, 1, ref d)) return -2;
            byte[] hw = Encoding.Unicode.GetBytes(hwid + "\0\0");
            if (!SetupDiSetDeviceRegistryPropertyW(set, ref d, 1, hw, (uint)hw.Length)) return -3;
            if (!SetupDiCallClassInstaller(0x19, set, ref d)) return -4;
            return 0;
        } finally { SetupDiDestroyDeviceInfoList(set); }
    }
}
'@
}

$existing = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'ROOT\ACE5ADSP*' }
if (-not $existing) {
    $rc = [Ace5AdspSetup]::CreateRoot('ACE5ADSP', $HwId, 'OnePlus Ace 5 ADSP PAS/PIL Loader', $SysClassGuid)
    Write-Host "CreateRoot -> $rc"
}
pnputil /add-driver $PkgInf | Out-Host
$reboot = $false
$ok = [Ace5AdspSetup]::UpdateDriverForPlugAndPlayDevicesW([IntPtr]::Zero, $HwId, $PkgInf, 1, [ref]$reboot)
Write-Host "UpdateDriver ok=$ok reboot=$reboot err=$([Runtime.InteropServices.Marshal]::GetLastWin32Error())"
Start-Sleep -Seconds 3
Write-Host '=== C:\Windows\ace5adsp.log ==='
if (Test-Path 'C:\Windows\ace5adsp.log') { Get-Content 'C:\Windows\ace5adsp.log' } else { Write-Host '(no log yet)' }
