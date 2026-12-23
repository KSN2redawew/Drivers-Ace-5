# install_bt.ps1 - TB710FU WoA Bluetooth install (tb710bt.sys + WCN7850 firmware)
#
# Run from an elevated PowerShell on the tablet. Idempotent:
# re-running reuses the existing test certificate, replaces the catalog, and
# re-uses an existing ROOT\TB710BT devnode.
#
#   C:\w\tb710bt\tb710bt.sys
#   C:\w\tb710bt\tb710bt.inf
#   C:\w\tb710bt\install_bt.ps1
#   C:\w\tb710bt\fw\hmtbtfw20.tlv
#   C:\w\tb710bt\fw\hmtnv20.bin
#
# Requires: test-signing certificate CN=TB710FU WoA Test Signing already in
# LocalMachine\My + LocalMachine\Root (verified present on this device), and
# Secure Boot off (confirmed: Confirm-SecureBootUEFI -> 0xC0000100).

$ErrorActionPreference = 'Continue'
$Src      = 'C:\w\tb710bt'
$DrvDir   = "$env:SystemRoot\System32\drivers"
$CertDn   = 'CN=TB710FU WoA Test Signing'
$SysPath  = Join-Path $Src 'tb710bt.sys'
$InfPath  = Join-Path $Src 'tb710bt.inf'
$CatPath  = Join-Path $Src 'tb710bt.cat'
$LogPath  = Join-Path $env:SystemRoot 'tb710bt.log'

function Step($msg) { Write-Host "`n==== $msg ====" -ForegroundColor Cyan }

# ---------------------------------------------------------------- 0. preflight
Step 'Preflight'
if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Error 'Run this from an ELEVATED PowerShell.'
    exit 1
}
foreach ($f in @($SysPath, $InfPath)) {
    if (-not (Test-Path $f)) { Write-Error "missing $f"; exit 1 }
}
$cert = Get-ChildItem Cert:\LocalMachine\My | Where-Object { $_.Subject -eq $CertDn } | Select-Object -First 1
if (-not $cert) { Write-Error "signing certificate '$CertDn' not found in LocalMachine\My"; exit 1 }
Write-Host "cert: $($cert.Thumbprint)  not-after: $($cert.NotAfter)"
$rootCert = Get-ChildItem Cert:\LocalMachine\Root | Where-Object { $_.Subject -eq $CertDn } | Select-Object -First 1
if (-not $rootCert) { Write-Host 'WARNING: cert is not in LocalMachine\Root' -ForegroundColor Yellow }

# ------------------------------------------------- 1. firmware -> System32
Step 'Firmware'
# The driver looks for hmtbtfw20.tlv, then hmtnv20.b<boardid> / hmtnv20.b<boardid>.bin
# (Linux naming from qca_get_nvm_name_by_board) and finally hmtnv20.bin.
# Copy every WCN7850 blob we have so the board-id path works whichever id the
# controller reports (b10f / b112 / b201 / b202).
$fwWant = @('hmtbtfw20.tlv', 'hmtnv20.bin', 'bd_addr.bin')
$fwAll = @()
foreach ($n in $fwWant) {
    $p = Join-Path $Src "fw\$n"
    if (Test-Path $p) { $fwAll += Get-Item $p } else { Write-Host "missing $p" -ForegroundColor Yellow }
}
$fwAll += Get-ChildItem (Join-Path $Src 'fw') -Filter 'hmtnv20.b*' -ErrorAction SilentlyContinue |
          Where-Object { $_.Name -notlike '*.bak*' }
if (-not $fwAll) { Write-Error 'no firmware blobs found under C:\w\tb710bt\fw'; exit 1 }
foreach ($it in $fwAll) {
    $dst = Join-Path $DrvDir $it.Name
    if (Test-Path $dst) {
        $bak = "$dst.bak-tb710bt"
        if (-not (Test-Path $bak)) { Copy-Item $dst $bak -Force; Write-Host "backed up $dst -> $bak" }
    }
    Copy-Item $it.FullName $dst -Force
    $h = (Get-FileHash $dst -Algorithm SHA256).Hash
    Write-Host ("{0,-18} {1,8}  sha256={2}" -f $it.Name, $it.Length, $h)
}
# Reference hashes from the report (hmtbtfw20.tlv f1c00f46..ba981, hmtnv20.bin c26b340b..efdb9)
Write-Host 'expected: hmtbtfw20.tlv 270120 f1c00f46...  hmtnv20.bin 9508 c26b340b...'

# ----------------------------------------------------- 2. sign .sys + catalog
# Order matters: sign the .sys FIRST, then build the catalog so it hashes the
# signed binary, then sign the catalog. Reversing it leaves the catalog hashing
# an unsigned .sys and Windows rejects the package.
Step 'Signature + catalog'
$PkgDir = Join-Path $env:TEMP 'tb710bt_pkg'
if (Test-Path $PkgDir) { Remove-Item -Recurse -Force $PkgDir }
New-Item -ItemType Directory -Force -Path $PkgDir | Out-Null
Copy-Item -LiteralPath $SysPath -Destination (Join-Path $PkgDir 'tb710bt.sys') -Force
Copy-Item -LiteralPath $InfPath -Destination (Join-Path $PkgDir 'tb710bt.inf') -Force
$SysPath = Join-Path $PkgDir 'tb710bt.sys'
$InfPath = Join-Path $PkgDir 'tb710bt.inf'
$CatPath = Join-Path $PkgDir 'tb710bt.cat'
Set-AuthenticodeSignature -FilePath $SysPath -Certificate $cert -HashAlgorithm SHA256 | Format-List Status, SignatureType
New-FileCatalog -Path $PkgDir -CatalogFilePath $CatPath -CatalogVersion 2 | Out-Null
Write-Host "catalog: $CatPath ($((Get-Item $CatPath).Length) bytes)"
Set-AuthenticodeSignature -FilePath $CatPath -Certificate $cert -HashAlgorithm SHA256 | Format-List Status, SignatureType
Get-AuthenticodeSignature $SysPath, $CatPath | Format-Table Path, Status, SignerCertificate -AutoSize

# --------------------------------------- 3. create ROOT\TB710BT devnode (SetupDi)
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

    /* A devnode with no hardware ID matches no INF, so the class installer alone
     * leaves it driverless. The double-null-terminated list is what binds it. */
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
            Where-Object { $_.InstanceId -like 'ROOT\TB710BT*' }
if ($existing) {
    Write-Host "devnode already present: $($existing.InstanceId) ($($existing.Status)) - skipping create"
} else {
    $rc = [TbBtSetupDi]::CreateRootDevice('TB710BT', 'ROOT\TB710BT',
        'TB710FU WCN7850 Bluetooth (GENI UART)', $btClassGuid)
    Write-Host "CreateRootDevice -> $rc (0 = OK; negative = step-tagged Win32 error)"
}

# -------------------------------------------------------- 4. driver install
# Stage the package in the DriverStore, then force-bind it to the devnode by
# hardware ID. /install alone relies on class-driver rank matching and does not
# reliably win against the inbox Bluetooth class drivers.
Step 'pnputil add-driver'
pnputil /add-driver $InfPath
pnputil /enum-drivers | Select-String -Pattern 'tb710bt' -Context 2,4

Step 'UpdateDriverForPlugAndPlayDevices (force bind)'
$reboot = $false
$ok = [TbBtSetupDi]::UpdateDriverForPlugAndPlayDevicesW([IntPtr]::Zero, 'ROOT\TB710BT', $InfPath, 5, [ref]$reboot)
Write-Host "force bind ok=$ok err=$([Runtime.InteropServices.Marshal]::GetLastWin32Error()) reboot=$reboot"
Start-Sleep -Seconds 4

# ---------------------------------------------- 5. bthserv + status dump
Step 'Bluetooth support service'
Start-Service bthserv -ErrorAction Continue
Get-Service bthserv | Format-List Name, Status, StartType

Step 'Diagnostics'
Write-Host '--- sc query tb710bt ---'
sc.exe query tb710bt
Write-Host '--- sc query BthMini ---'
sc.exe query BthMini
Write-Host '--- Get-PnpDevice -Class Bluetooth ---'
Get-PnpDevice -Class Bluetooth -ErrorAction Continue |
    Format-Table Status, Class, FriendlyName, InstanceId -AutoSize
Write-Host '--- any devnode with problems ---'
Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
    Where-Object { $_.Status -ne 'OK' -and ($_.Class -eq 'Bluetooth' -or $_.InstanceId -like 'ROOT\TB710BT*') } |
    Format-List Status, Problem, FriendlyName, InstanceId
Write-Host '--- tail of C:\Windows\tb710bt.log ---'
if (Test-Path $LogPath) {
    Get-Content $LogPath -Tail 60
} else {
    Write-Host '(no log yet - driver has not started)' -ForegroundColor Yellow
}

Write-Host "`nDone. If Settings > Bluetooth is empty but the devnodes are OK, run the OOBE fix:" -ForegroundColor Magenta
Write-Host '  Set-ItemProperty HKLM:\SYSTEM\Setup -Name OOBEInProgress -Value 0 -Type DWord'
Write-Host '  Set-ItemProperty HKLM:\SYSTEM\Setup -Name OOBEInProgressDriverUpdatesPostponed -Value 0 -Type DWord'
Write-Host '  Set-ItemProperty HKLM:\SYSTEM\Setup\Status\ChildCompletion -Name "oobeldr.exe" -Value 3 -Type DWord'
Write-Host '  Stop-Service DsmSvc; Start-Service DsmSvc'
