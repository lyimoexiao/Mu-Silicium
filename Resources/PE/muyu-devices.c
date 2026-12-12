#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#ifndef _countof
#define _countof(array) (sizeof(array) / sizeof((array)[0]))
#endif

typedef struct {
    const wchar_t *label;
    const wchar_t *prefix;
    const wchar_t *service;
    unsigned present;
    unsigned started;
    wchar_t driver[64];
    ULONG problem;
    ULONG status;
} DeviceGroup;

static DeviceGroup groups[] = {
    {L"UFS",    L"ACPI\\QCOM24A5\\", NULL},
    {L"Disk",   L"SCSI\\DISK",       L"disk"},
    {L"USB-C",  L"ACPI\\QCOM0497\\", NULL},
    {L"Role",   L"URS\\",            NULL},
    {L"xHCI",   L"ACPI\\PNP0D1",     L"USBXHCI"},
    {L"Root",   L"USB\\ROOT_HUB",    NULL},
    {L"Hub",    NULL,                L"USBHUB3"},
    {L"USB",    L"USB\\VID_",        NULL},
    {L"GPIO",   L"ACPI\\QCOM050D\\", NULL},
    {L"SPI4",   L"ACPI\\QCOM060E\\", NULL},
    {L"Touch",  L"ACPI\\NTTS3653\\", NULL},
    {L"HID",    L"HID\\",            NULL}
};

static wchar_t report[2048];
static HFONT font;
static RECT work_area;
static int band_height;

static BOOL save_snapshot(void)
{
    wchar_t volume[MAX_PATH], path[MAX_PATH], filesystem[32];
    HANDLE search = FindFirstVolumeW(volume, _countof(volume));
    if (search == INVALID_HANDLE_VALUE)
        return FALSE;
    BOOL saved = FALSE;
    do {
        if (!GetVolumeInformationW(volume, NULL, 0, NULL, NULL, NULL, filesystem, _countof(filesystem)) ||
            _wcsicmp(filesystem, L"FAT32"))
            continue;
        swprintf(path, _countof(path), L"%lsmuyu-boot.log", volume);
        if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
            continue;
        swprintf(path, _countof(path), L"%lssources\\boot.wim", volume);
        if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
            continue;
        swprintf(path, _countof(path), L"%lsmuyu-pe.log", volume);
        HANDLE log = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (log == INVALID_HANDLE_VALUE)
            continue;
        char text[8192];
        int bytes = WideCharToMultiByte(CP_UTF8, 0, report, -1, text, sizeof(text), NULL, NULL);
        DWORD written;
        saved = bytes > 1 && WriteFile(log, text, bytes - 1, &written, NULL) && written == (DWORD)bytes - 1;
        CloseHandle(log);
        break;
    } while (FindNextVolumeW(search, volume, _countof(volume)));
    FindVolumeClose(search);
    return saved;
}

typedef struct {
    const wchar_t *console;
    DWORD pid;
    HWND frame;
    ULONGLONG settle_until;
} Manager;

static Manager managers[] = {{L"devmgmt.msc"}, {L"diskmgmt.msc"}};
static ULONGLONG deadline;

static RECT manager_area(size_t index)
{
    RECT area = work_area;
    int middle = area.left + (area.right - area.left) / 2;
    if (index)
        area.left = middle;
    else
        area.right = middle;
    area.bottom -= band_height;
    return area;
}

static void launch_managers(void)
{
    wchar_t system[MAX_PATH];
    UINT length = GetSystemDirectoryW(system, _countof(system));
    if (!length || length >= _countof(system))
        return;
    for (size_t index = 0; index < _countof(managers); ++index) {
        Manager *manager = &managers[index];
        wchar_t command[2 * MAX_PATH + 64];
        swprintf(command, _countof(command), L"\"%ls\\mmc.exe\" \"%ls\\%ls\"", system, system, manager->console);
        STARTUPINFOW startup = {0};
        startup.cb = sizeof(startup);
        RECT area = manager_area(index);
        startup.dwFlags = STARTF_USESHOWWINDOW | STARTF_USEPOSITION | STARTF_USESIZE;
        startup.dwX = area.left;
        startup.dwY = area.top;
        startup.dwXSize = area.right - area.left;
        startup.dwYSize = area.bottom - area.top;
        startup.wShowWindow = SW_SHOWNORMAL;
        PROCESS_INFORMATION process;
        if (CreateProcessW(NULL, command, NULL, NULL, FALSE, 0, NULL, system, &startup, &process)) {
            manager->pid = process.dwProcessId;
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
        }
    }
    deadline = GetTickCount64() + 60000;
}

static BOOL CALLBACK find_frame(HWND window, LPARAM data)
{
    Manager *manager = (Manager *)data;
    DWORD pid;
    wchar_t name[64];
    GetWindowThreadProcessId(window, &pid);
    if (pid != manager->pid || !IsWindowVisible(window) || GetWindow(window, GW_OWNER))
        return TRUE;
    if (!GetClassNameW(window, name, _countof(name)) || _wcsicmp(name, L"MMCMainFrame"))
        return TRUE;
    manager->frame = window;
    return FALSE;
}

static void layout(HWND window)
{
    RECT area;
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0))
        SetRect(&area, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    BOOL changed = !EqualRect(&area, &work_area);
    int width = area.right - area.left;
    int height = area.bottom - area.top;
    if (changed) {
        work_area = area;
        int size = max(10, min(width / 85, height / 38));
        if (font)
            DeleteObject(font);
        font = CreateFontW(-size, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
        band_height = size * 6 + GetSystemMetrics(SM_CYCAPTION) + 12;
        SetWindowPos(window, NULL, area.left, area.bottom - band_height, width, band_height,
            SWP_NOACTIVATE | SWP_NOZORDER);
        InvalidateRect(window, NULL, FALSE);
    }
    ULONGLONG now = GetTickCount64();
    BOOL pending = FALSE;
    for (size_t index = 0; index < _countof(managers); ++index) {
        Manager *manager = &managers[index];
        if (!manager->pid)
            continue;
        if (!manager->frame) {
            EnumWindows(find_frame, (LPARAM)manager);
            if (!manager->frame) {
                pending = TRUE;
                continue;
            }
            manager->settle_until = now + 1500;
        }
        if (now <= manager->settle_until)
            pending = TRUE;
        else if (!changed)
            continue;
        HWND frame = manager->frame;
        DWORD pid;
        if (!GetWindowThreadProcessId(frame, &pid) || pid != manager->pid || IsIconic(frame))
            continue;
        if (IsZoomed(frame))
            ShowWindowAsync(frame, SW_RESTORE);
        RECT target = manager_area(index);
        SetWindowPos(frame, NULL, target.left, target.top, target.right - target.left,
            target.bottom - target.top, SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE | SWP_NOZORDER);
    }
    if (!pending || now >= deadline)
        KillTimer(window, 1);
}

static void collect(void)
{
    ULONG length;
    CONFIGRET result = CM_Get_Device_ID_List_SizeW(&length, NULL, CM_GETIDLIST_FILTER_PRESENT);
    wchar_t *ids = result == CR_SUCCESS ? calloc(length, sizeof(wchar_t)) : NULL;
    if (ids == NULL) {
        swprintf(report, _countof(report), L"PnP list unavailable (%lu)", result);
        return;
    }
    result = CM_Get_Device_ID_ListW(NULL, ids, length, CM_GETIDLIST_FILTER_PRESENT);
    if (result != CR_SUCCESS) {
        free(ids);
        swprintf(report, _countof(report), L"PnP scan failed (%lu)", result);
        return;
    }
    for (size_t index = 0; index < _countof(groups); ++index) {
        DeviceGroup *group = &groups[index];
        group->present = group->started = group->problem = group->status = 0;
        group->driver[0] = 0;
    }
    for (wchar_t *id = ids; *id; id += wcslen(id) + 1) {
        DEVINST node;
        ULONG flags, problem;
        if (CM_Locate_DevNodeW(&node, id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS ||
            CM_Get_DevNode_Status(&flags, &problem, node, 0) != CR_SUCCESS)
            continue;
        wchar_t service[128] = {0};
        ULONG bytes = sizeof(service);
        if (CM_Get_DevNode_Registry_PropertyW(node, CM_DRP_SERVICE, NULL, service, &bytes, 0) != CR_SUCCESS)
            service[0] = 0;
        for (size_t index = 0; index < _countof(groups); ++index) {
            DeviceGroup *group = &groups[index];
            if ((!group->prefix || _wcsnicmp(id, group->prefix, wcslen(group->prefix))) &&
                (!group->service || _wcsicmp(service, group->service)))
                continue;
            if (!group->prefix && !_wcsnicmp(id, L"USB\\ROOT_HUB", 12))
                continue;
            ++group->present;
            if (flags & DN_STARTED)
                ++group->started;
            if (group->present == 1 || problem) {
                lstrcpynW(group->driver, *service ? service : L"(none)", _countof(group->driver));
                group->problem = problem;
                DEVPROPTYPE type;
                bytes = sizeof(group->status);
                if (CM_Get_DevNode_PropertyW(node, &DEVPKEY_Device_ProblemStatus, &type,
                        (PBYTE)&group->status, &bytes, 0) != CR_SUCCESS)
                    group->status = 0;
            }
        }
    }
    free(ids);
    size_t used = swprintf(report, _countof(report), L"Device Up/Seen Service         Code NTSTATUS\r\n");
    for (size_t index = 0; index < _countof(groups); ++index) {
        DeviceGroup *group = &groups[index];
        int count = swprintf(report + used, _countof(report) - used,
            L"%-6ls %2u/%-4u %-15.15ls %3lu  %08lX\r\n", group->label, group->started,
            group->present, group->present ? group->driver : L"-", group->problem, group->status);
        if (count < 0)
            break;
        used += count;
    }
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM param, LPARAM data)
{
    if ((message == WM_TIMER && param == 1) || message == WM_DISPLAYCHANGE ||
        (message == WM_SETTINGCHANGE && param == SPI_SETWORKAREA)) {
        layout(window);
        return 0;
    }
    if (message == WM_TIMER && param == 2) {
        collect();
        InvalidateRect(window, NULL, FALSE);
        return 0;
    }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint;
        HDC context = BeginPaint(window, &paint);
        RECT bounds;
        GetClientRect(window, &bounds);
        FillRect(context, &bounds, GetStockObject(BLACK_BRUSH));
        SetBkMode(context, TRANSPARENT);
        HGDIOBJ previous = SelectObject(context, font);
        for (int index = 0; index < (int)_countof(groups); ++index) {
            DeviceGroup *group = &groups[index];
            int column = index / 4;
            int row = index % 4;
            RECT cell = {column * bounds.right / 3 + 8, row * bounds.bottom / 4,
                (column + 1) * bounds.right / 3 - 4, (row + 1) * bounds.bottom / 4};
            wchar_t line[128];
            swprintf(line, _countof(line), L"%-5ls %u/%u %-14.14ls", group->label,
                group->started, group->present, group->present ? group->driver : L"-");
            if (group->problem)
                swprintf(line, _countof(line), L"%-5ls %u/%u C%lu %08lX", group->label,
                    group->started, group->present, group->problem, group->status);
            SetTextColor(context, group->problem ? RGB(255, 187, 111) :
                group->present ? RGB(174, 236, 213) : RGB(168, 182, 200));
            DrawTextW(context, line, -1, &cell, DT_NOPREFIX | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        }
        if (!wcsncmp(report, L"PnP ", 4)) {
            FillRect(context, &bounds, GetStockObject(BLACK_BRUSH));
            DrawTextW(context, report, -1, &bounds, DT_NOPREFIX);
        }
        SelectObject(context, previous);
        EndPaint(window, &paint);
        return 0;
    }
    if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, param, data);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR args, int show)
{
    (void)previous;
    (void)show;
    if (!wcscmp(args, L"--report") || !wcscmp(args, L"--save-report")) {
        collect();
        fputws(report, stdout);
        return !wcscmp(args, L"--save-report") && !save_snapshot();
    }
    SetProcessDPIAware();
    WNDCLASSW type = {0};
    type.hInstance = instance;
    type.lpfnWndProc = window_proc;
    type.lpszClassName = L"MuyuDevices";
    type.hCursor = LoadCursorW(NULL, IDC_ARROW);
    if (!RegisterClassW(&type))
        return 1;
    HWND window = CreateWindowExW(0, type.lpszClassName, L"muyu  |  Running / Present    C = Device Manager code",
        WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        0, 0, 0, 0,
        NULL, NULL, instance, NULL);
    if (!window)
        return 2;
    layout(window);
    if (!wcscmp(args, L"--launch")) {
        launch_managers();
        SetTimer(window, 1, 100, NULL);
    }
    ShowWindow(window, SW_SHOWNOACTIVATE);
    SetTimer(window, 2, 3000, NULL);
    MSG message;
    while (GetMessageW(&message, NULL, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    DeleteObject(font);
    return 0;
}
