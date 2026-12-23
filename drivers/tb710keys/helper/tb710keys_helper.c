/*
 * tb710keys_helper.exe - power-key gesture front-end for tb710keys.sys
 *
 * Reads the System Control HID collection exposed by the ACPI\TB710001
 * instance of tb710keys (VID_17AA / PID_7101, Report ID 1, bit0 = power):
 *   - short press (< 650 ms) : toggle display off / on
 *   - long press  (>= 650 ms): popup Shutdown / Restart / Cancel menu
 *
 * The kernel driver already filters/debounces and reports both key edges,
 * so this helper performs no SPMI access and needs no kernel change.
 *
 * Built with clang-cl + Windows SDK 26100, ARM64.
 */
#include <Windows.h>
#include <setupapi.h>
#include <hidsdi.h>

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "advapi32.lib")

#define TB_VID        0x17AAu
#define TB_PID_POWER  0x7101u
#define LONG_MS       650
#define POLL_MS       20

static const GUID GUID_HID_IFACE = {
    0x4d1e55b2, 0xf16f, 0x11cf, {0x88,0x11,0x00,0x11,0x11,0x00,0x00,0x30}
};

#define ID_SHUTDOWN  40001
#define ID_RESTART   40002
#define ID_CANCEL    40003

typedef struct {
    volatile LONG power;       /* last reported power level (0/1) */
    volatile LONG downTick;    /* GetTickCount64 low bits at press, 0 = none */
    volatile LONG firedLong;   /* long action already fired for this press */
    volatile LONG run;
    HWND          hwnd;
} CTX;

static void logf(const char *fmt, ...) {
    static const WCHAR path[] = L"\\??\\C:\\Users\\Public\\tb710keys_helper.log";
    /* Use OutputDebugString + a file via CreateFileW for a persistent trace. */
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;

    UNICODE_STRING us;
    /* ANSI path -> use CreateFileA directly (wide-char file name not needed). */
    HANDLE h = CreateFileA("C:\\Users\\Public\\tb710keys_helper.log",
                           FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD wr = 0;
        WriteFile(h, buf, (DWORD)n, &wr, NULL);
        CloseHandle(h);
    }
    (void)us; (void)path;
}

static HANDLE open_power_hid(void) {
    HDEVINFO set = SetupDiGetClassDevs(&GUID_HID_IFACE, NULL, NULL,
                                       DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;

    for (DWORD i = 0; ; i++) {
        SP_DEVICE_INTERFACE_DATA ifd;
        ifd.cbSize = sizeof(ifd);
        if (!SetupDiEnumDeviceInterfaces(set, NULL, &GUID_HID_IFACE, i, &ifd)) break;

        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetail(set, &ifd, NULL, 0, &need, NULL);
        if (!need || need > 4096) continue;
        SP_DEVICE_INTERFACE_DETAIL_DATA *det =
            (SP_DEVICE_INTERFACE_DETAIL_DATA *)malloc(need);
        if (!det) continue;
        det->cbSize = sizeof(*det);
        if (!SetupDiGetDeviceInterfaceDetail(set, &ifd, det, need, NULL, NULL)) {
            free(det); continue;
        }

        HANDLE h = CreateFile(det->DevicePath, GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                              OPEN_EXISTING, 0, NULL);
        free(det);
        if (h == INVALID_HANDLE_VALUE) continue;

        HIDD_ATTRIBUTES attr;
        attr.Size = sizeof(attr);
        if (HidD_GetAttributes(h, &attr) &&
            attr.VendorID == TB_VID && attr.ProductID == TB_PID_POWER) {
            SetupDiDestroyDeviceInfoList(set);
            logf("opened power HID VID=%04X PID=%04X\n", attr.VendorID, attr.ProductID);
            return h;
        }
        CloseHandle(h);
    }
    SetupDiDestroyDeviceInfoList(set);
    return INVALID_HANDLE_VALUE;
}

static void set_display(BOOL off) {
    /* SC_MONITORPOWER: 2 = off, -1 = on. Broadcast reaches the desktop shell. */
    PostMessage(HWND_BROADCAST, WM_SYSCOMMAND, SC_MONITORPOWER,
                (LPARAM)(off ? 2 : -1));
    if (!off) {
        /* Inject a harmless key so the display actually wakes on Modern Standby. */
        keybd_event(VK_SHIFT, 0, 0, 0);
        keybd_event(VK_SHIFT, 0, KEYEVENTF_KEYUP, 0);
    }
    logf("display %s\n", off ? "OFF" : "ON");
}

static void enable_shutdown_priv(void) {
    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok))
        return;
    TOKEN_PRIVILEGES tp;
    LUID luid;
    if (LookupPrivilegeValue(NULL, SE_SHUTDOWN_NAME, &luid)) {
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), NULL, NULL);
    }
    CloseHandle(tok);
}

static void do_shutdown_or_restart(BOOL reboot) {
    enable_shutdown_priv();
    ExitWindowsEx(reboot ? (EWX_REBOOT | EWX_FORCEIFHUNG)
                         : (EWX_SHUTDOWN | EWX_FORCEIFHUNG), 0);
}

static void show_power_menu(void) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuA(menu, MF_STRING, ID_SHUTDOWN,   "关机 (Shutdown)");
    AppendMenuA(menu, MF_STRING, ID_RESTART,    "重启 (Restart)");
    AppendMenuA(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(menu, MF_STRING, ID_CANCEL,     "取消 (Cancel)");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(GetDesktopWindow());
    UINT sel = TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN |
                                    TPM_RETURNCMD | TPM_RIGHTBUTTON,
                              pt.x, pt.y, 0, GetDesktopWindow(), NULL);
    DestroyMenu(menu);
    logf("power menu sel=%u\n", sel);
    if (sel == ID_SHUTDOWN)   do_shutdown_or_restart(FALSE);
    else if (sel == ID_RESTART) do_shutdown_or_restart(TRUE);
}

static DWORD WINAPI reader_thread(LPVOID param) {
    CTX *ctx = (CTX *)param;
    HANDLE h = open_power_hid();
    if (h == INVALID_HANDLE_VALUE) {
        logf("power HID not found\n");
        ctx->run = 0;
        return 1;
    }
    BYTE report[64];
    while (ctx->run) {
        DWORD got = 0;
        BOOL ok = ReadFile(h, report, sizeof(report), &got, NULL);
        if (!ok || got < 2) {
            Sleep(50);
            continue;
        }
        if (report[0] != 1) continue;
        LONG lvl = (report[1] & 0x01) ? 1 : 0;
        LONG prev = InterlockedExchange(&ctx->power, lvl);
        if (lvl && !prev) {
            InterlockedExchange(&ctx->downTick, (LONG)GetTickCount64());
            InterlockedExchange(&ctx->firedLong, 0);
            logf("power DOWN\n");
        } else if (!lvl && prev) {
            LONG down = InterlockedExchange(&ctx->downTick, 0);
            LONG fired = InterlockedExchange(&ctx->firedLong, 1);
            if (!fired && down) {
                set_display(FALSE); /* short press: turn screen off */
            }
            logf("power UP dur=%lu fired=%ld\n",
                 down ? (DWORD)(GetTickCount64() - (DWORD64)down) : 0, fired);
        }
    }
    CloseHandle(h);
    return 0;
}

int WINAPI wmain(void) {
    logf("=== tb710keys_helper start ===\n");
    CTX ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.run = 1;

    HANDLE th = CreateThread(NULL, 0, reader_thread, &ctx, 0, NULL);

    /* Main loop: detect long press and dispatch screen-on / popup. */
    BOOL screenOff = FALSE;
    while (ctx.run) {
        LONG down = InterlockedCompareExchange(&ctx.downTick, 0, 0);
        if (down && !InterlockedCompareExchange(&ctx.firedLong, 0, 0)) {
            DWORD64 now = GetTickCount64();
            if (now - (DWORD64)down >= LONG_MS) {
                InterlockedExchange(&ctx.firedLong, 1);
                logf("LONG press -> menu\n");
                show_power_menu();
            }
        }
        /* If display is off and a new press starts, wake it on the down edge. */
        LONG lvl = InterlockedCompareExchange(&ctx.power, 0, 0);
        if (screenOff && lvl) {
            set_display(FALSE + TRUE); /* wake */
            screenOff = FALSE;
            logf("display wake on press\n");
        }
        if (!lvl && !screenOff) {
            /* short press just turned it off; remember that from reader log via state */
        }
        Sleep(POLL_MS);
    }
    if (th) {
        WaitForSingleObject(th, 1000);
        CloseHandle(th);
    }
    return 0;
}
