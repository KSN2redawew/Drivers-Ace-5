/*
 * tb710boost.exe — Zero-polling ARM64 foreground-switch LaunchBoost helper for TB710FU.
 * Hooks Win32 EVENT_SYSTEM_FOREGROUND / EVENT_SYSTEM_MINIMIZEEND (0% idle CPU)
 * and signals \\.\Tb710Pep (IOCTL_TB710PEP_BOOST) to boost X4/A720/L3 for 500 ms.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include "pep_logic.h"

static HANDLE    g_Dev = INVALID_HANDLE_VALUE;
static DWORD     g_LastPid = 0u;
static ULONGLONG g_LastTick = 0ULL;

static BOOL SendPepBoost(uint32_t kind, uint32_t durMs) {
    if (g_Dev == INVALID_HANDLE_VALUE) {
        g_Dev = CreateFileW(L"\\\\.\\Tb710Pep", GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                            OPEN_EXISTING, 0u, NULL);
        if (g_Dev == INVALID_HANDLE_VALUE) return FALSE;
    }
    TB710_BOOST_REQ req;
    req.Kind  = kind;
    req.DurMs = durMs;
    DWORD br = 0u;
    if (!DeviceIoControl(g_Dev, IOCTL_TB710PEP_BOOST, &req, sizeof(req), NULL, 0u, &br, NULL)) {
        CloseHandle(g_Dev);
        g_Dev = INVALID_HANDLE_VALUE;
        return FALSE;
    }
    return TRUE;
}

static void CALLBACK OnWinEvent(HWINEVENTHOOK hook, DWORD evt, HWND hwnd,
                                LONG idObj, LONG idChild, DWORD thr, DWORD ms) {
    (void)hook; (void)idObj; (void)idChild; (void)thr; (void)ms;
    if (!hwnd) return;
    DWORD pid = 0u;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0u) return;
    if (evt == EVENT_SYSTEM_FOREGROUND && pid == g_LastPid) return;
    g_LastPid = pid;

    ULONGLONG now = GetTickCount64();
    if (now - g_LastTick < 250ULL) return;
    g_LastTick = now;

    (void)SendPepBoost(TB710_BOOST_LAUNCH, 500u);
}

static uint32_t ParseU32(const wchar_t *s, uint32_t defVal) {
    if (!s || !*s) return defVal;
    uint32_t v = 0u;
    while (*s >= L'0' && *s <= L'9') {
        v = v * 10u + (uint32_t)(*s - L'0');
        s++;
    }
    return (v > 0u) ? v : defVal;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmdLine, int showCmd) {
    (void)hInst; (void)hPrev; (void)showCmd;

    /* One-shot self-test CLI: tb710boost.exe --once [durMs] */
    if (cmdLine && cmdLine[0] == L'-' && cmdLine[1] == L'-' && cmdLine[2] == L'o') {
        const wchar_t *p = cmdLine;
        while (*p && *p != L' ') p++;
        while (*p == L' ') p++;
        uint32_t dur = ParseU32(p, 500u);
        BOOL ok = SendPepBoost(TB710_BOOST_LAUNCH, dur);
        DWORD err = ok ? 0u : GetLastError();
        if (g_Dev != INVALID_HANDLE_VALUE) CloseHandle(g_Dev);
        return (int)err;
    }

    HANDLE mtx = CreateMutexW(NULL, TRUE, L"Local\\TB710BoostDaemon");
    if (!mtx || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mtx) CloseHandle(mtx);
        return 0;
    }

    /* Keep helper low-impact; it only wakes briefly on foreground window switch */
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);

    HWINEVENTHOOK hFg = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
        NULL, OnWinEvent, 0u, 0u, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    HWINEVENTHOOK hUnmin = SetWinEventHook(
        EVENT_SYSTEM_MINIMIZEEND, EVENT_SYSTEM_MINIMIZEEND,
        NULL, OnWinEvent, 0u, 0u, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    if (hFg || hUnmin) {
        MSG msg;
        while (GetMessageW(&msg, NULL, 0u, 0u) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (hFg) UnhookWinEvent(hFg);
    if (hUnmin) UnhookWinEvent(hUnmin);
    if (g_Dev != INVALID_HANDLE_VALUE) CloseHandle(g_Dev);
    CloseHandle(mtx);
    return 0;
}
