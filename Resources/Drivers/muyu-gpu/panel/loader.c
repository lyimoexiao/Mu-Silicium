#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cfgmgr32.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#ifndef _countof
#define _countof(array) (sizeof(array) / sizeof((array)[0]))
#endif
#include "handoff.h"

#define NODE L"ACPI\\MYUD0001\\0"
#define GPU L"ACPI\\MYUG0735\\0"
#define BASIC L"ROOT\\BasicDisplay\\0000"
#define INF L"X:\\Muyu\\Panel\\Driver\\MuyuPanel.inf"
#define DRVLOAD L"X:\\Windows\\System32\\drvload.exe"
#define PNP L"X:\\Windows\\System32\\pnputil.exe"
#define PATTERN_CLASS L"MuyuPanelProbe"

typedef struct {
    BOOL valid;
    DWORD flags;
    DWORD problem;
    WCHAR service[64];
} Device;

static FILE *logfile;

static void Log(const WCHAR *format, ...)
{
    va_list args;
    WCHAR message[768];
    va_start(args, format);
    int length = vswprintf(message, _countof(message), format, args);
    va_end(args);
    if (length < 0) return;
    wprintf(L"%ls\n", message);
    fflush(stdout);
    if (logfile) {
        fwprintf(logfile, L"[%llu] %ls\n", GetTickCount64(), message);
        fflush(logfile);
    }
}

static void LogState(const WCHAR *state, const WCHAR *detail)
{
    Log(L"State=%ls %ls", state, detail);
}

static void DisplayMetrics(void)
{
    HDC dc = GetDC(NULL);
    int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 0;
    if (dc) ReleaseDC(NULL, dc);
    Log(L"SystemDPI=%d Scale=%u%% (EDID remains the only DPI source)", dpi,
        dpi > 0 ? (unsigned)(dpi * 100 / 96) : 0);
}

static Device ReadDevice(const WCHAR *id, BOOL report)
{
    Device result = {0};
    DEVINST node;
    WCHAR instance[MAX_DEVICE_ID_LEN];
    wcscpy(instance, id);
    CONFIGRET status = CM_Locate_DevNodeW(&node, instance, CM_LOCATE_DEVNODE_NORMAL);
    if (!status) status = CM_Get_DevNode_Status(&result.flags, &result.problem, node, 0);
    if (!status) {
        ULONG length = sizeof(result.service), type = 0;
        status = CM_Get_DevNode_Registry_PropertyW(node, CM_DRP_SERVICE, &type, result.service, &length, 0);
        result.valid = (status == CR_NO_SUCH_VALUE) ||
            (status == CR_SUCCESS && type == REG_SZ && length <= sizeof(result.service));
        if (status != CR_SUCCESS) result.service[0] = 0;
        result.service[_countof(result.service) - 1] = 0;
    }
    if (report) Log(L"%ls valid=%d cr=%lu service=%ls flags=%08lx problem=%lu",
                    id, result.valid, status, result.service, result.flags, result.problem);
    return result;
}

static BOOL Started(Device device, const WCHAR *service)
{
    return device.valid && !device.problem && !_wcsicmp(device.service, service) &&
        (device.flags & (DN_STARTED | DN_HAS_PROBLEM)) == DN_STARTED;
}

static BOOL Unbound(Device device)
{
    return device.valid && !device.service[0] && device.problem == CM_PROB_FAILED_INSTALL &&
        !(device.flags & DN_STARTED);
}

static BOOL IdMatches(const WCHAR *actual, const WCHAR *prefix)
{
    size_t length = wcslen(prefix);
    return !_wcsnicmp(actual, prefix, length) && (!actual[length] || actual[length] == L'\\');
}

static BOOL Native(BOOL panel, BOOL report)
{
    const DWORD primary = DISPLAY_DEVICE_PRIMARY_DEVICE | DISPLAY_DEVICE_ATTACHED_TO_DESKTOP;
    const DWORD dimensions = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
    DISPLAY_DEVICEW display = {0};
    display.cb = sizeof(display);
    for (DWORD index = 0; EnumDisplayDevicesW(NULL, index, &display, 0); ++index) {
        if ((display.StateFlags & primary) != primary) continue;
        DEVMODEW mode = {0};
        mode.dmSize = sizeof(mode);
        if (display.StateFlags & (DISPLAY_DEVICE_REMOTE | DISPLAY_DEVICE_MIRRORING_DRIVER) ||
            !EnumDisplaySettingsW(display.DeviceName, ENUM_CURRENT_SETTINGS, &mode)) return FALSE;
        if (report) Log(L"Primary %ls id=%ls adapter=%ls %lux%lu bpp=%lu rot=%lu hz=%lu",
                        display.DeviceName, display.DeviceID, display.DeviceString,
                        mode.dmPelsWidth, mode.dmPelsHeight, mode.dmBitsPerPel,
                        mode.dmDisplayOrientation, mode.dmDisplayFrequency);
        return IdMatches(display.DeviceID, panel ? L"ACPI\\MYUD0001" : L"ROOT\\BasicDisplay") &&
            (mode.dmFields & dimensions) == dimensions && mode.dmPelsWidth == 3200 &&
            mode.dmPelsHeight == 2136 && mode.dmBitsPerPel == 32 && mode.dmDisplayOrientation == DMDO_DEFAULT;
    }
    if (report) Log(L"No local primary");
    return FALSE;
}

static ULONGLONG ReadEvidence(void)
{
    DWORD tables[1024];
    DWORD bytes = EnumSystemFirmwareTables(ACPI_PROVIDER, tables, sizeof(tables));
    DWORD matches = 0;
    if (bytes && bytes <= sizeof(tables) && !(bytes % 4)) {
        for (DWORD index = 0; index < bytes / 4; ++index)
            if (tables[index] == MYDP_TABLE) ++matches;
    }
    UCHAR data[MYDP_LIMIT] = {0};
    DWORD length = GetSystemFirmwareTable(ACPI_PROVIDER, MYDP_TABLE, data, sizeof(data));
    ULONGLONG ticks = VerifiedTicks(data, length);
    Log(L"MYDP count=%lu length=%lu verified=%lu %lux%lu pitch=%lu format=%lu bytes=%lu base=%llx ticks=%llu valid=%d",
        matches, length, WordAt(data + 36), WordAt(data + 40), WordAt(data + 44), WordAt(data + 48),
        WordAt(data + 52), WordAt(data + 56), QuadAt(data + 60), QuadAt(data + 68), ticks != 0);
    return matches == 1 ? ticks : 0;
}

static DWORD Tool(const WCHAR *path, const WCHAR *args, DWORD timeout)
{
    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION process = {0};
    WCHAR command[384];
    startup.cb = sizeof(startup);
    swprintf(command, _countof(command), L"\"%ls\" %ls", path, args);
    Log(L"Starting %ls", command);
    if (!CreateProcessW(path, command, NULL, NULL, TRUE, 0, NULL, L"X:\\Windows\\System32", &startup, &process))
        return GetLastError();
    CloseHandle(process.hThread);
    DWORD code = ERROR_TIMEOUT;
    if (WaitForSingleObject(process.hProcess, timeout) == WAIT_OBJECT_0 &&
        !GetExitCodeProcess(process.hProcess, &code)) code = ERROR_PROCESS_ABORTED;
    CloseHandle(process.hProcess);
    Log(L"%ls returned %lu", path, code);
    return code;
}

static DWORD Field(HKEY key, const WCHAR *name)
{
    DWORD value = MAXDWORD, size = sizeof(value);
    if (RegGetValueW(key, NULL, name, RRF_RT_REG_DWORD, NULL, &value, &size)) return MAXDWORD;
    return value;
}

static void Diagnostics(HKEY key)
{
    const WCHAR *names[] = {L"Handoff", L"Resources", L"AcquirePost", L"Width", L"Height", L"Pitch",
        L"Format", L"BaseHigh", L"BaseLow", L"Start", L"Enumerate", L"Commit", L"Active", L"Visible",
        L"FirmwarePost", L"PostSource", L"PostOwned", L"Presented", L"PresentCount", L"PresentError",
        L"ReleasePost", L"Stopped"};
    for (unsigned index = 0; index < _countof(names); ++index) {
        DWORD value = Field(key, names[index]);
        if (value != MAXDWORD) Log(L"DDI %ls=%08lx", names[index], value);
    }
    ReadDevice(NODE, TRUE);
    ReadDevice(GPU, TRUE);
    ReadDevice(BASIC, TRUE);
    Native(TRUE, TRUE);
}

static BOOL Ready(HKEY key, BOOL render)
{
    Device gpu = ReadDevice(GPU, FALSE);
    return Field(key, L"Start") == 0 && Field(key, L"Commit") == 0 &&
        Field(key, L"Active") == 1 && Field(key, L"Presented") == 1 &&
        Field(key, L"PresentError") == MAXDWORD && Field(key, L"Stopped") == MAXDWORD &&
        Started(ReadDevice(NODE, FALSE), L"MuyuPanel") &&
        (render ? Started(gpu, L"Adreno735") : Unbound(gpu)) && Native(TRUE, FALSE);
}

static BOOL PaintTest(HDC dc)
{
    const RECT boxes[] = {{0,0,1600,2136}, {1600,0,3200,2136}, {1592,0,1600,2136}, {1600,0,1608,2136},
        {0,0,112,112}, {3088,0,3200,112}, {0,2024,112,2136}, {3088,2024,3200,2136}};
    const COLORREF colors[] = {RGB(17,75,172), RGB(0,119,76), RGB(255,255,255), RGB(0,0,0),
        RGB(255,255,255), RGB(255,255,255), RGB(255,255,255), RGB(255,255,255)};
    HBRUSH brush = GetStockObject(DC_BRUSH);
    for (unsigned index = 0; index < _countof(boxes); ++index)
        if (SetDCBrushColor(dc, colors[index]) == CLR_INVALID || !FillRect(dc, &boxes[index], brush))
            return FALSE;
    return GdiFlush();
}

static LRESULT CALLBACK PatternProc(HWND window, UINT message, WPARAM word, LPARAM data)
{
    if (message == WM_PAINT) {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(window, &paint);
        BOOL drawn = dc && PaintTest(dc);
        EndPaint(window, &paint);
        SetWindowLongPtrW(window, GWLP_USERDATA, drawn ? 1 : -1);
        return 0;
    }
    return DefWindowProcW(window, message, word, data);
}

static ATOM EnsurePatternClass(void)
{
    static ATOM atom;
    if (atom) return atom;
    WNDCLASSW cls = {0};
    cls.hInstance = GetModuleHandleW(NULL);
    cls.lpszClassName = PATTERN_CLASS;
    cls.lpfnWndProc = PatternProc;
    cls.hCursor = LoadCursorW(NULL, IDC_ARROW);
    atom = RegisterClassW(&cls);
    if (!atom && GetLastError() == ERROR_CLASS_ALREADY_EXISTS) atom = 1;
    return atom;
}

static DWORD WINAPI Confirm(void *unused)
{
    if (!EnsurePatternClass() || GetSystemMetrics(SM_CXSCREEN) != 3200 ||
        GetSystemMetrics(SM_CYSCREEN) != 2136) return IDNO;
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, PATTERN_CLASS, L"",
        WS_POPUP | WS_VISIBLE, 0, 0, 3200, 2136, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!window) return IDNO;
    UpdateWindow(window);
    int answer = IDNO;
    if (GetWindowLongPtrW(window, GWLP_USERDATA) == 1) {
        answer = MessageBoxW(window, L"Blue left, green right, black/white center seam and four white corners?\n"
            L"Keep this panel for this RAM PE session?\nNo or timeout (25 s) requests BasicDisplay recovery.",
            L"muyu dual DSI test", MB_TOPMOST | MB_SETFOREGROUND | MB_YESNO | MB_DEFBUTTON2);
        if (GetWindowLongPtrW(window, GWLP_USERDATA) != 1) answer = IDNO;
    }
    DestroyWindow(window);
    return answer;
}

static BOOL Keep(HKEY key, BOOL render)
{
    HANDLE dialog = CreateThread(NULL, 0, Confirm, NULL, 0, NULL);
    if (!dialog) return FALSE;
    DWORD answer = 0;
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        DWORD wait = WaitForSingleObject(dialog, 250);
        if (wait == WAIT_OBJECT_0) {
            GetExitCodeThread(dialog, &answer);
            break;
        }
        if (wait != WAIT_TIMEOUT) break;
    }
    CloseHandle(dialog);
    if (answer != IDYES) {
        LogState(L"Accepted", L"0 user-or-timeout");
        return FALSE;
    }
    if (!Ready(key, render)) {
        LogState(L"Accepted", L"0 not-ready");
        return FALSE;
    }
    LogState(L"Accepted", L"1 native-panel");
    return TRUE;
}

static BOOL Restore(HKEY key)
{
    Device panel = ReadDevice(NODE, TRUE);
    BOOL bound = panel.valid && (!_wcsicmp(panel.service, L"MuyuPanel") ||
        (panel.flags & DN_DRIVER_LOADED));
    if (bound && panel.problem != CM_PROB_DISABLED) {
        LogState(L"Restore", L"disable=MuyuPanel");
        Tool(PNP, L"/disable-device " NODE, 12000);
    }
    unsigned stable = 0;
    for (unsigned attempt = 0; attempt < 40; ++attempt) {
        panel = ReadDevice(NODE, FALSE);
        BOOL stopped = panel.valid && !(panel.flags & DN_STARTED) &&
            (Unbound(panel) || !_wcsicmp(panel.service, L"MuyuPanel"));
        stable = stopped && Started(ReadDevice(BASIC, FALSE), L"BasicDisplay") &&
            Native(FALSE, FALSE) ? stable + 1 : 0;
        if (stable == 3) break;
        Sleep(250);
    }
    Diagnostics(key);
    LogState(L"Restore", stable == 3 ? L"1 BasicDisplay-native" : L"0 unconfirmed");
    Log(stable == 3 ? L"BasicDisplay native mode detected" : L"Recovery unconfirmed. Restart RAM PE.");
    return stable == 3;
}

static BOOL IsPE(void)
{
    WCHAR windows[MAX_PATH];
    HKEY mini;
    UINT length = GetWindowsDirectoryW(windows, _countof(windows));
    if (!length || length >= _countof(windows) || _wcsicmp(windows, L"X:\\Windows") ||
        RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\MiniNT", 0, KEY_READ, &mini))
        return FALSE;
    RegCloseKey(mini);
    return TRUE;
}

static int Session(BOOL load, BOOL restore)
{
    HKEY key;
    if (restore) {
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, PANEL_PATH, 0, KEY_READ, &key)) return 2;
        BOOL recovered = Restore(key);
        RegCloseKey(key);
        return recovered ? 0 : 7;
    }
    ULONGLONG ticks = ReadEvidence();
    DisplayMetrics();
    Device gpu = ReadDevice(GPU, TRUE);
    Device panel = ReadDevice(NODE, TRUE);
    Device basic = ReadDevice(BASIC, TRUE);
    BOOL render = Started(gpu, L"Adreno735");
    DWORD post = 0, size = sizeof(post);
    LSTATUS policy = RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers",
        L"DisableAutoAcpiPostDeivce", RRF_RT_REG_DWORD, NULL, &post, &size);
    Log(L"POST policy status=%ld value=%lu", policy, post);
    BOOL native = Native(FALSE, TRUE);
    if (!ticks || !Unbound(panel) || !Started(basic, L"BasicDisplay") || !native ||
        (!render && !Unbound(gpu)) || (policy != ERROR_FILE_NOT_FOUND && (policy || post)) ||
        GetFileAttributesW(INF) == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(DRVLOAD) == INVALID_FILE_ATTRIBUTES || GetFileAttributesW(PNP) == INVALID_FILE_ATTRIBUTES) {
        LogState(L"Preflight", L"0 rejected");
        Log(L"Preflight rejected. No driver loaded.");
        return 3;
    }
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        Sleep(250);
        if (!Native(FALSE, TRUE)) return 3;
    }
    if (!load) {
        LogState(L"Preflight", L"1 ready-for-run");
        Log(L"Preflight passed. POST ownership and scanout have not been tested.");
        return 0;
    }
    DWORD disposition;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, PANEL_PATH, 0, NULL, REG_OPTION_VOLATILE,
                        KEY_READ | KEY_SET_VALUE, NULL, &key, &disposition)) return 4;
    if (disposition != REG_CREATED_NEW_KEY || RegSetValueExW(key, L"Arm", 0, REG_QWORD,
        (const BYTE *)&ticks, sizeof(ticks))) {
        RegCloseKey(key);
        Log(L"Cannot arm a fresh session. Restart RAM PE.");
        return 4;
    }
    DWORD code = Tool(DRVLOAD, INF, 60000);
    if (code) LogState(L"Installed", L"0 drvload-failed");
    else LogState(L"Installed", L"1 package-bound drvload=0");
    unsigned stable = 0;
    if (!code) {
        for (unsigned attempt = 0; attempt < 240; ++attempt) {
            stable = Ready(key, render) ? stable + 1 : 0;
            if (stable == 3) break;
            Sleep(250);
        }
    }
    Log(L"One-shot arm retained through the PnP start window");
    RegDeleteValueW(key, L"Arm");
    int result = 0;
    if (code == ERROR_TIMEOUT) {
        Log(L"Installation still pending. Avoid concurrent PnP operations. Restart RAM PE.");
        result = 8;
    } else {
        if (code) Log(L"drvload failed %lu", code);
        panel = ReadDevice(NODE, TRUE);
        if (Started(panel, L"MuyuPanel"))
            LogState(L"Started", L"1 service=MuyuPanel");
        else
            LogState(L"Started", L"0 service-not-started");
        if (Field(key, L"Start") == 0) {
            WCHAR detail[96];
            swprintf(detail, _countof(detail), L"source=%ls commit=%lu presents=%lu",
                     Field(key, L"PostSource") == 1 ? L"firmware" : L"os",
                     Field(key, L"Commit"), Field(key, L"PresentCount"));
            LogState(L"POST", detail);
        } else {
            LogState(L"POST", L"0 start-not-owned");
        }
        Diagnostics(key);
        if (code || stable != 3 || !Keep(key, render)) {
            LogState(L"Rejected", L"0 restore-requested");
            Log(L"Test failed or visibility not confirmed. Releasing only MuyuPanel.");
            result = Restore(key) ? 5 : 7;
        } else {
            LogState(L"Accepted", L"1 retained-for-session");
            Log(L"Native panel confirmed. Run panel-test.exe restore to release.");
        }
    }
    RegCloseKey(key);
    return result;
}

int wmain(int argc, WCHAR **argv)
{
    if (argc != 2 || (wcscmp(argv[1], L"check") && wcscmp(argv[1], L"run") && wcscmp(argv[1], L"restore"))) {
        Log(L"Usage: panel-test.exe check | run | restore");
        return 1;
    }
    if (!IsPE()) return 2;
    SetProcessDPIAware();
    BOOL load = !wcscmp(argv[1], L"run"), restore = !wcscmp(argv[1], L"restore");
    if (load || restore) {
        logfile = _wfopen(L"X:\\Windows\\Temp\\muyu-panel.log", L"a");
        if (!logfile && load) return 4;
    }
    Log(L"THP19 panel %ls", argv[1]);
    int result = Session(load, restore);
    Log(L"Result=%d", result);
    if (logfile) fclose(logfile);
    return result;
}
