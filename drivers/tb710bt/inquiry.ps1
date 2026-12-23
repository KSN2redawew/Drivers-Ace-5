# inquiry.ps1 - active Bluetooth inquiry through bthprops (bthport -> BthMini -> tb710bt).
# Proves the radio can discover devices, i.e. the HCI path works end to end.
# Usage: powershell -ExecutionPolicy Bypass -File C:\w\tb710bt\inquiry.ps1

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class BtInquiry
{
    [StructLayout(LayoutKind.Sequential)]
    public struct BLUETOOTH_ADDRESS { public ulong ullLong; }

    [StructLayout(LayoutKind.Sequential)]
    public struct SYSTEMTIME { public ushort wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds; }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct BLUETOOTH_DEVICE_INFO
    {
        public int dwSize;
        public BLUETOOTH_ADDRESS Address;
        public uint ulClassofDevice;
        public int fConnected, fRemembered, fAuthenticated;
        public SYSTEMTIME stLastSeen, stLastUsed;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 248)] public string szName;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct BLUETOOTH_DEVICE_SEARCH_PARAMS
    {
        public int dwSize;
        public int fReturnAuthenticated, fReturnRemembered, fReturnUnknown, fReturnConnected, fIssueInquiry;
        public byte cTimeoutMultiplier;
        public IntPtr hRadio;
    }

    [DllImport("bthprops.cpl", SetLastError = true)]
    static extern IntPtr BluetoothFindFirstDevice(ref BLUETOOTH_DEVICE_SEARCH_PARAMS p, ref BLUETOOTH_DEVICE_INFO d);
    [DllImport("bthprops.cpl", SetLastError = true)]
    static extern bool BluetoothFindNextDevice(IntPtr h, ref BLUETOOTH_DEVICE_INFO d);
    [DllImport("bthprops.cpl", SetLastError = true)]
    static extern bool BluetoothFindDeviceClose(IntPtr h);

    public static string[] Inquiry(int seconds)
    {
        var p = new BLUETOOTH_DEVICE_SEARCH_PARAMS();
        p.dwSize = Marshal.SizeOf(typeof(BLUETOOTH_DEVICE_SEARCH_PARAMS));
        p.fReturnAuthenticated = 1; p.fReturnRemembered = 1; p.fReturnConnected = 1;
        p.fReturnUnknown = 1; p.fIssueInquiry = 1; p.cTimeoutMultiplier = (byte)seconds;
        p.hRadio = IntPtr.Zero;

        var d = new BLUETOOTH_DEVICE_INFO();
        d.dwSize = Marshal.SizeOf(typeof(BLUETOOTH_DEVICE_INFO));

        var h = BluetoothFindFirstDevice(ref p, ref d);
        if (h == IntPtr.Zero) return new string[] { "none (err=" + Marshal.GetLastWin32Error() + ")" };
        var list = new System.Collections.Generic.List<string>();
        do
        {
            list.Add(string.Format("{0:X12} {1}", d.Address.ullLong, d.szName));
            d.dwSize = Marshal.SizeOf(typeof(BLUETOOTH_DEVICE_INFO));
        } while (BluetoothFindNextDevice(h, ref d));
        BluetoothFindDeviceClose(h);
        return list.ToArray();
    }
}
'@

$r = [BtInquiry]::Inquiry(6)
"found=" + $r.Count
$r | ForEach-Object { "  $_" }
