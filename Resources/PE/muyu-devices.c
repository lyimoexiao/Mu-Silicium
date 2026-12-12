#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#include <winioctl.h>
#include <usbioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "muyu-calibration.h"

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

static wchar_t report[3072];
static wchar_t diagnostics[224];
static wchar_t ports[40];
static HFONT font;
static RECT work_area;
static int band_height;
static const wchar_t touch_key[] = L"SYSTEM\\CurrentControlSet\\Services\\nt36xxx\\Parameters";

static BOOL fifo_test(void)
{
    return GetFileAttributesW(L"X:\\Windows\\System32\\muyu-spi-fifo") != INVALID_FILE_ATTRIBUTES;
}

static DWORD driver_value(const wchar_t *path, const wchar_t *name)
{
    DWORD value = 0, length = sizeof(value);
    RegGetValueW(HKEY_LOCAL_MACHINE, path, name, RRF_RT_REG_DWORD | RRF_ZEROONFAILURE, NULL, &value, &length);
    return value;
}

static DWORD spi_value(const wchar_t *name)
{
    return driver_value(L"SYSTEM\\CurrentControlSet\\Services\\muyuspi\\Parameters", name);
}

static DWORD touch_value(const wchar_t *name)
{
    return driver_value(touch_key, name);
}

static DWORD save_iort(const wchar_t *volume)
{
    const DWORD provider = 0x41435049, table = 0x54524F49;
    UINT length = GetSystemFirmwareTable(provider, table, NULL, 0);
    if (!length)
        return GetLastError();
    if (length < 48 || length > 1024 * 1024)
        return ERROR_INVALID_DATA;
    BYTE *data = malloc(length);
    if (!data)
        return ERROR_OUTOFMEMORY;
    DWORD status = ERROR_INVALID_DATA, declared;
    if (GetSystemFirmwareTable(provider, table, data, length) == length) {
        BYTE checksum = 0;
        for (UINT index = 0; index < length; ++index)
            checksum += data[index];
        memcpy(&declared, data + 4, sizeof(declared));
        if (!checksum && declared == length && !memcmp(data, "IORT", 4)) {
            wchar_t path[MAX_PATH];
            swprintf(path, _countof(path), L"%lsmuyu-iort.bin", volume);
            HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
            if (file == INVALID_HANDLE_VALUE) {
                status = GetLastError();
            } else {
                DWORD written;
                status = WriteFile(file, data, length, &written, NULL) && written == length
                    ? ERROR_SUCCESS : ERROR_WRITE_FAULT;
                CloseHandle(file);
            }
        }
    }
    free(data);
    return status;
}

static BOOL append_snapshot(const wchar_t *volume, DWORD *error)
{
    wchar_t path[MAX_PATH], filesystem[32];
    swprintf(path, _countof(path), L"%lsmuyu-boot.log", volume);
    HANDLE marker = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (marker == INVALID_HANDLE_VALUE) {
        if (*error == ERROR_NOT_FOUND && GetLastError() == ERROR_ACCESS_DENIED)
            *error = ERROR_ACCESS_DENIED;
        return FALSE;
    }
    BOOL known = GetVolumeInformationByHandleW(marker, NULL, 0, NULL, NULL, NULL,
        filesystem, _countof(filesystem));
    CloseHandle(marker);
    if (!known && !GetVolumeInformationW(volume, NULL, 0, NULL, NULL, NULL, filesystem, _countof(filesystem))) {
        *error = GetLastError();
        return FALSE;
    }
    if (_wcsicmp(filesystem, L"FAT32"))
        return FALSE;
    swprintf(path, _countof(path), L"%lssources\\boot.wim", volume);
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
        return FALSE;
    swprintf(path, _countof(path), L"%lsmuyu-pe.log", volume);
    HANDLE log = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
    if (log == INVALID_HANDLE_VALUE) {
        *error = GetLastError();
        return FALSE;
    }
    char text[8192];
    int bytes = WideCharToMultiByte(CP_UTF8, 0, report, -1, text, sizeof(text), NULL, NULL);
    DWORD written;
    BOOL saved = bytes > 1 && WriteFile(log, text, bytes - 1, &written, NULL) && written == (DWORD)bytes - 1;
    if (!saved)
        *error = ERROR_WRITE_FAULT;
    if (saved && fifo_test()) {
        int count = snprintf(text, sizeof(text), "IORT save status=%lu\r\n", save_iort(volume));
        if (count <= 0 || !WriteFile(log, text, count, &written, NULL) || written != (DWORD)count) {
            *error = ERROR_WRITE_FAULT;
            saved = FALSE;
        }
    }
    HANDLE loads = CreateFileW(L"X:\\muyu-load.log", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (loads != INVALID_HANDLE_VALUE) {
        DWORD length;
        if (ReadFile(loads, text, sizeof(text), &length, NULL) && length &&
            (!WriteFile(log, text, length, &written, NULL) || written != length)) {
            *error = ERROR_WRITE_FAULT;
            saved = FALSE;
        }
        CloseHandle(loads);
    }
    CloseHandle(log);
    return saved;
}

static void log_status(DWORD error)
{
    HANDLE result = CreateFileW(L"X:\\muyu-log-status", GENERIC_WRITE, FILE_SHARE_READ,
        NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (result != INVALID_HANDLE_VALUE) {
        DWORD written;
        WriteFile(result, &error, sizeof(error), &written, NULL);
        CloseHandle(result);
    }
}

static BOOL save_snapshot(void)
{
    wchar_t volume[MAX_PATH];
    DWORD error = ERROR_NOT_FOUND;
    log_status(ERROR_IO_PENDING);
    BOOL saved = append_snapshot(L"\\\\?\\GLOBALROOT\\Device\\Harddisk0\\Partition33\\", &error);
    HANDLE search = saved ? INVALID_HANDLE_VALUE : FindFirstVolumeW(volume, _countof(volume));
    if (search != INVALID_HANDLE_VALUE) {
        do {
            saved = append_snapshot(volume, &error);
        } while (!saved && FindNextVolumeW(search, volume, _countof(volume)));
        FindVolumeClose(search);
    }
    for (unsigned number = 1; !saved && number <= 256; ++number) {
        swprintf(volume, _countof(volume), L"\\\\?\\GLOBALROOT\\Device\\HarddiskVolume%u\\", number);
        saved = append_snapshot(volume, &error);
    }
    log_status(saved ? ERROR_SUCCESS : error);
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
    RECT taskbar;
    HWND tray = FindWindowW(L"Shell_TrayWnd", NULL);
    if (tray && IsWindowVisible(tray) && GetWindowRect(tray, &taskbar) &&
        taskbar.left <= area.left && taskbar.right >= area.right &&
        taskbar.top > area.top && taskbar.bottom >= area.bottom)
        area.bottom = min(area.bottom, taskbar.top);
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
        band_height = size * 7 + GetSystemMetrics(SM_CYCAPTION) + 12;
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

static void query_ports(wchar_t *id)
{
    GUID hub_class = GUID_DEVINTERFACE_USB_HUB;
    ULONG length;
    if (CM_Get_Device_Interface_List_SizeW(&length, &hub_class, id,
            CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || length < 2)
        return;
    wchar_t *paths = calloc(length, sizeof(wchar_t));
    if (!paths)
        return;
    HANDLE hub = INVALID_HANDLE_VALUE;
    if (CM_Get_Device_Interface_ListW(&hub_class, id, paths, length,
            CM_GET_DEVICE_INTERFACE_LIST_PRESENT) == CR_SUCCESS && *paths)
        hub = CreateFileW(paths, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
            NULL, OPEN_EXISTING, 0, NULL);
    DWORD error = GetLastError();
    free(paths);
    if (hub == INVALID_HANDLE_VALUE) {
        swprintf(ports, _countof(ports), L"open-%lu", error);
        return;
    }
    USB_NODE_INFORMATION hub_info = {0};
    DWORD bytes;
    hub_info.NodeType = UsbHub;
    if (DeviceIoControl(hub, IOCTL_USB_GET_NODE_INFORMATION, &hub_info, sizeof(hub_info),
            &hub_info, sizeof(hub_info), &bytes, NULL)) {
        unsigned count = hub_info.u.HubInformation.HubDescriptor.bNumberOfPorts;
        for (unsigned index = 0; index < count && index < _countof(ports) - 1; ++index) {
            BYTE buffer[sizeof(USB_NODE_CONNECTION_INFORMATION_EX) + 32 * sizeof(USB_PIPE_INFO)] = {0};
            PUSB_NODE_CONNECTION_INFORMATION_EX info = (PUSB_NODE_CONNECTION_INFORMATION_EX)buffer;
            info->ConnectionIndex = index + 1;
            BOOL read = DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX,
                info, sizeof(buffer), info, sizeof(buffer), &bytes, NULL);
            ports[index] = read && bytes >= sizeof(*info) && (unsigned)info->ConnectionStatus <= 10
                ? L"0123456789A"[info->ConnectionStatus] : L'?';
            ports[index + 1] = 0;
        }
    } else {
        swprintf(ports, _countof(ports), L"hub-%lu", GetLastError());
    }
    CloseHandle(hub);
}

static void read_step(const wchar_t *path, wchar_t *step, int size)
{
    char value[16];
    DWORD bytes;
    lstrcpynW(step, L"-", size);
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return;
    if (ReadFile(file, value, sizeof(value) - 1, &bytes, NULL) && bytes) {
        value[bytes] = 0;
        value[strcspn(value, "\r\n")] = 0;
        MultiByteToWideChar(CP_ACP, 0, value, -1, step, size);
    }
    CloseHandle(file);
}

static void collect_diagnostics(void)
{
    wchar_t spi[16], touch[16], log[24] = L"-";
    read_step(L"X:\\muyu-spi.txt", spi, _countof(spi));
    read_step(L"X:\\muyu-touch.txt", touch, _countof(touch));
    HANDLE result = CreateFileW(L"X:\\muyu-log-status", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (result != INVALID_HANDLE_VALUE) {
        DWORD error, length;
        if (ReadFile(result, &error, sizeof(error), &length, NULL) && length == sizeof(error)) {
            if (error == ERROR_IO_PENDING)
                lstrcpyW(log, L"scan");
            else if (error)
                swprintf(log, _countof(log), L"E%lu", error);
            else
                lstrcpyW(log, L"OK");
        }
        CloseHandle(result);
    }
    BOOL test = GetFileAttributesW(L"X:\\Windows\\System32\\muyu-touch-test") != INVALID_FILE_ATTRIBUTES;
    if (fifo_test()) {
        swprintf(diagnostics, _countof(diagnostics),
            L"THP10 %ls Step=%lu SPI=%08lX Touch=%ls %lu/%lu Err=%08lX Ports=%ls Cal=%lu Fast=%lu Active=%lums Bad=%lu FAT32=%ls",
            spi_value(L"GpioSpi") ? L"GPIO SPI" : spi_value(L"DmaBlocked") ? L"DMA off" :
                (spi_value(L"Mode") & 1) ? L"DMA" : spi,
            spi_value(L"Stage"), spi_value(L"Error"),
            touch, touch_value(L"Load"), touch_value(L"Stage"), touch_value(L"Error"),
            ports, touch_value(L"CalApplied"), spi_value(L"FastRead"),
            (touch_value(L"ActiveUs") + 500) / 1000, touch_value(L"BadFrames"), log);
        return;
    }
    swprintf(diagnostics, _countof(diagnostics), L"%ls   SPI=%ls   Touch=%ls   Ports=%ls   FAT32=%ls",
        test ? L"THP2" : L"Base", spi, touch, ports, log);
}

static BOOL collect(BOOL include_details)
{
    lstrcpyW(ports, L"-");
    ULONG length;
    CONFIGRET result = CM_Get_Device_ID_List_SizeW(&length, NULL, CM_GETIDLIST_FILTER_PRESENT);
    wchar_t *ids = result == CR_SUCCESS ? calloc(length, sizeof(wchar_t)) : NULL;
    if (ids == NULL) {
        swprintf(report, _countof(report), L"PnP list unavailable (%lu)", result);
        return FALSE;
    }
    result = CM_Get_Device_ID_ListW(NULL, ids, length, CM_GETIDLIST_FILTER_PRESENT);
    if (result != CR_SUCCESS) {
        free(ids);
        swprintf(report, _countof(report), L"PnP scan failed (%lu)", result);
        return FALSE;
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
        if (include_details && (flags & DN_STARTED) && !_wcsnicmp(id, L"USB\\ROOT_HUB", 12))
            query_ports(id);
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
    size_t used = swprintf(report, _countof(report), L"\r\n[%llu ms] Device Up/Seen Service Code NTSTATUS\r\n",
        (unsigned long long)GetTickCount64());
    for (size_t index = 0; index < _countof(groups); ++index) {
        DeviceGroup *group = &groups[index];
        int count = swprintf(report + used, _countof(report) - used,
            L"%-6ls %2u/%-4u %-15.15ls %3lu  %08lX\r\n", group->label, group->started,
            group->present, group->present ? group->driver : L"-", group->problem, group->status);
        if (count < 0)
            break;
        used += count;
    }
    if (include_details) {
        collect_diagnostics();
        if (fifo_test())
            swprintf(report + used, _countof(report) - used,
                L"%ls\r\nChip=%08lX Header=%08lX PollStatus=%08lX\r\n"
                L"SpiLoad=%lu Rev=%04lX SpiErr=%08lX CoreHz=%lu Depth=%08lX Interface=%08lX Irq=%08lX\r\n"
                L"DmaBlocked=%lu InitialMode=%08lX GsiEvents=%08lX\r\n"
                L"GpioSpi=%lu GpioBefore=%08lX GpioIdle=%04lX ProbeBytes=%08lX FrameUs=%lu\r\n"
                L"FastFrameUs=%lu Polls=%lu ActiveUs=%lu BadFrames=%lu WeakFrames=%lu Bridged=%lu ReportErrors=%lu\r\n"
                L"DmaIf=%08lX Mode=%08lX Loop=%08lX GeniStatus=%08lX DmaDebug=%08lX AfterReset=%08lX\r\n"
                L"TxStatus=%08lX RxStatus=%08lX TxCount=%lu RxCount=%lu Length=%lu\r\n",
                diagnostics, touch_value(L"Chip"), touch_value(L"Header"), touch_value(L"PollStatus"),
                spi_value(L"Load"), spi_value(L"Revision") & 0xffff, spi_value(L"Error"),
                spi_value(L"CoreHz"), spi_value(L"Depth"), spi_value(L"Interface"), spi_value(L"Irq"),
                spi_value(L"DmaBlocked"), spi_value(L"InitialMode"), spi_value(L"GsiEvents"),
                spi_value(L"GpioSpi"), spi_value(L"GpioBefore"), spi_value(L"GpioIdle"),
                spi_value(L"ProbeBytes"), spi_value(L"FrameUs"),
                spi_value(L"FastFrameUs"), touch_value(L"Polls"), touch_value(L"ActiveUs"),
                touch_value(L"BadFrames"), touch_value(L"WeakFrames"), touch_value(L"Bridged"),
                touch_value(L"ReportErrors"),
                spi_value(L"DmaIf"), spi_value(L"Mode"), spi_value(L"Loop"), spi_value(L"GeniStatus"),
                spi_value(L"DmaDebug"), spi_value(L"AfterReset"), spi_value(L"TxStatus"),
                spi_value(L"RxStatus"), spi_value(L"TxCount"), spi_value(L"RxCount"), spi_value(L"Length"));
        else
            swprintf(report + used, _countof(report) - used, L"%ls\r\n", diagnostics);
    }
    return TRUE;
}

static TouchSample samples[5], pointers[5];
static TouchMapping mapping;
static DWORD sample_count;
static ULONGLONG sample_deadline;
static const wchar_t *calibration_result;

static BOOL arm_target(DWORD target)
{
    return RegSetKeyValueW(HKEY_LOCAL_MACHINE, touch_key, L"CalTarget", REG_DWORD,
        &target, sizeof(target)) == ERROR_SUCCESS;
}

static void finish_calibration(HWND window)
{
    KillTimer(window, 1);
    arm_target(0);
    BOOL valid = sample_count == 5 && (fit_mapping(samples, 0, &mapping) || fit_mapping(samples, 1, &mapping));
    BOOL saved = valid && RegSetKeyValueW(HKEY_LOCAL_MACHINE, touch_key, L"CalMatrix", REG_BINARY,
        &mapping, sizeof(mapping)) == ERROR_SUCCESS;
    calibration_result = saved ? L"校准完成，下一次触摸生效" :
        sample_count == 5 ? L"校准未通过，保留原坐标" : L"校准已取消，保留原坐标";
    InvalidateRect(window, NULL, FALSE);
    UpdateWindow(window);
    collect(TRUE);
    size_t used = wcslen(report);
    for (DWORD index = 0; index < sample_count; ++index) {
        int length = swprintf(report + used, _countof(report) - used,
            L"Cal%lu target=%d,%d raw=%d,%d pointer=%d,%d\r\n", index + 1,
            targets[index].horizontal, targets[index].vertical, samples[index].horizontal,
            samples[index].vertical, pointers[index].horizontal, pointers[index].vertical);
        if (length < 0)
            break;
        used += length;
    }
    swprintf(report + used, _countof(report) - used,
        L"THP10 CalCount=%lu Fit=%d Saved=%d Half=%d Q16=%d,%d,%d,%d,%d,%d\r\n",
        sample_count, valid, saved, mapping.swap_halves, mapping.horizontal[0], mapping.horizontal[1],
        mapping.horizontal[2], mapping.vertical[0], mapping.vertical[1], mapping.vertical[2]);
    save_snapshot();
    if (!SetTimer(window, 2, 1800, NULL))
        DestroyWindow(window);
}

static LRESULT CALLBACK calibration_proc(HWND window, UINT message, WPARAM param, LPARAM data)
{
    if (message == WM_CREATE) {
        DWORD empty = 0;
        if (RegSetKeyValueW(HKEY_LOCAL_MACHINE, touch_key, L"CalSample", REG_DWORD,
                &empty, sizeof(empty)) != ERROR_SUCCESS || !SetTimer(window, 1, 75, NULL) || !arm_target(1))
            return -1;
        sample_deadline = GetTickCount64() + 75000;
        return 0;
    }
    if (message == WM_TIMER && param == 2) {
        DestroyWindow(window);
        return 0;
    }
    if (message == WM_DESTROY) {
        arm_target(0);
        return 0;
    }
    if (!calibration_result && ((message == WM_KEYDOWN && param == VK_ESCAPE) ||
        message == WM_CLOSE || message == WM_DISPLAYCHANGE)) {
        finish_calibration(window);
        return 0;
    }
    if (!calibration_result && message == WM_TIMER && param == 1) {
        DWORD packed = touch_value(L"CalSample");
        if ((packed >> 24) == sample_count + 1) {
            samples[sample_count].horizontal = packed & 4095;
            samples[sample_count].vertical = (packed >> 12) & 4095;
            ++sample_count;
            if (sample_count == 5 || !arm_target(sample_count + 1)) {
                finish_calibration(window);
                return 0;
            }
            InvalidateRect(window, NULL, FALSE);
        } else if (GetTickCount64() >= sample_deadline) {
            finish_calibration(window);
        }
        return 0;
    }
    if (!calibration_result && sample_count < 5 && (message == WM_POINTERDOWN || message == WM_LBUTTONDOWN)) {
        pointers[sample_count].horizontal = (short)LOWORD(data);
        pointers[sample_count].vertical = (short)HIWORD(data);
        return 0;
    }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint;
        HDC context = BeginPaint(window, &paint);
        RECT area;
        GetClientRect(window, &area);
        FillRect(context, &area, GetStockObject(BLACK_BRUSH));
        int size = max(16, area.bottom / 38);
        HFONT label = CreateFontW(-size, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
        HGDIOBJ previous = SelectObject(context, label);
        SetBkMode(context, TRANSPARENT);
        SetTextColor(context, RGB(230, 245, 255));
        wchar_t text[128];
        if (calibration_result) {
            lstrcpynW(text, calibration_result, _countof(text));
        } else {
            swprintf(text, _countof(text), L"触摸校准   %lu / 5     单指按住十字中心半秒，再松开", sample_count + 1);
            int left = MulDiv(targets[sample_count].horizontal, area.right, 3200);
            int top = MulDiv(targets[sample_count].vertical, area.bottom, 2136);
            int radius = size * 3 / 2;
            HPEN pen = CreatePen(PS_SOLID, max(2, size / 10), RGB(65, 226, 186));
            HGDIOBJ old_pen = SelectObject(context, pen);
            HGDIOBJ old_brush = SelectObject(context, GetStockObject(NULL_BRUSH));
            Ellipse(context, left - radius, top - radius, left + radius, top + radius);
            MoveToEx(context, left - size, top, NULL);
            LineTo(context, left + size, top);
            MoveToEx(context, left, top - size, NULL);
            LineTo(context, left, top + size);
            SelectObject(context, old_pen);
            SelectObject(context, old_brush);
            DeleteObject(pen);
        }
        DrawTextW(context, text, -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(context, previous);
        DeleteObject(label);
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, param, data);
}

static void start_calibration(HWND owner)
{
    WNDCLASSW type = {0};
    type.hInstance = GetModuleHandleW(NULL);
    type.lpfnWndProc = calibration_proc;
    type.lpszClassName = L"MuyuCalibration";
    if (!RegisterClassW(&type))
        return;
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, type.lpszClassName, L"muyu THP10",
        WS_POPUP | WS_VISIBLE, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
        owner, NULL, type.hInstance, NULL);
    if (window)
        SetForegroundWindow(window);
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM param, LPARAM data)
{
    if ((message == WM_TIMER && param == 1) || message == WM_DISPLAYCHANGE ||
        (message == WM_SETTINGCHANGE && param == SPI_SETWORKAREA)) {
        layout(window);
        return 0;
    }
    if (message == WM_TIMER && param == 2) {
        static DWORD saved_count;
        static ULONGLONG next_save;
        layout(window);
        if (collect(TRUE) && fifo_test() && saved_count < 4 && GetTickCount64() >= next_save &&
            touch_value(L"CalApplied") == 1 && (calibration_result || touch_value(L"ActiveUs"))) {
            next_save = GetTickCount64() + 15000;
            if (save_snapshot())
                ++saved_count;
        }
        InvalidateRect(window, NULL, FALSE);
        return 0;
    }
    if (message == WM_TIMER && param == 3) {
        if (GetTickCount64() >= deadline) {
            KillTimer(window, 3);
        } else if (touch_value(L"CalibrationVersion") == 1 && touch_value(L"Stage") == 13 &&
            !touch_value(L"CalApplied") && (FindWindowW(L"Shell_TrayWnd", NULL) || GetTickCount64() + 45000 >= deadline)) {
            KillTimer(window, 3);
            start_calibration(window);
        }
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
            RECT cell = {column * bounds.right / 3 + 8, row * bounds.bottom / 5,
                (column + 1) * bounds.right / 3 - 4, (row + 1) * bounds.bottom / 5};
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
        RECT line = {8, 4 * bounds.bottom / 5, bounds.right - 4, bounds.bottom};
        SetTextColor(context, RGB(128, 202, 255));
        DrawTextW(context, diagnostics, -1, &line, DT_NOPREFIX | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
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
    size_t length = wcslen(args);
    while (length && (args[length - 1] == L' ' || args[length - 1] == L'\t'))
        args[--length] = 0;
    if (!wcscmp(args, L"--wait-spi") || !wcscmp(args, L"--wait-touch")) {
        BOOL spi = !wcscmp(args, L"--wait-spi");
        const wchar_t *service = spi ? (fifo_test() ? L"muyuspi" : L"qcspi") : L"nt36xxx";
        int result = 1;
        for (unsigned attempt = 0; attempt < 20; ++attempt) {
            if (collect(FALSE)) {
                for (size_t index = 0; index < _countof(groups); ++index) {
                    DeviceGroup *group = &groups[index];
                    if (wcscmp(group->label, spi ? L"SPI4" : L"Touch"))
                        continue;
                    if (group->started && !_wcsicmp(group->driver, service))
                        return 0;
                    result = group->present && wcscmp(group->driver, L"(none)") ? 2 : 1;
                }
            }
            Sleep(500);
        }
        return result;
    }
    if (!wcscmp(args, L"--report") || !wcscmp(args, L"--save-report")) {
        if (!wcscmp(args, L"--save-report"))
            log_status(ERROR_IO_PENDING);
        collect(TRUE);
        BOOL failed = !wcscmp(args, L"--save-report") && !save_snapshot();
        fputws(report, stdout);
        return failed;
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
        if (fifo_test())
            SetTimer(window, 3, 1000, NULL);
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
