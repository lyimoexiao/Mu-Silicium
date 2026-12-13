#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include "awid.h"

static void Text(const char *message)
{
    DWORD length = 0, written;
    while (message[length])
        ++length;
    if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), message, length, &written, NULL) || written != length)
        ExitProcess(2);
}

static void Value(const char *label, uint32_t value, unsigned digits)
{
    char buffer[11] = "0x00000000";
    buffer[2 + digits] = 0;
    while (digits) {
        buffer[1 + digits--] = "0123456789ABCDEF"[value & 15];
        value >>= 4;
    }
    Text(label);
    Text(buffer);
}

static int Mode(const WCHAR *line)
{
    static const WCHAR option[] = L"--probe";
    BOOL quoted = FALSE;
    while (*line && (quoted || (*line != L' ' && *line != L'\t'))) {
        if (*line == L'"')
            quoted = !quoted;
        ++line;
    }
    while (*line == L' ' || *line == L'\t')
        ++line;
    if (quoted)
        return -1;
    if (!*line)
        return 0;
    for (unsigned index = 0; option[index]; ++index)
        if (*line++ != option[index])
            return -1;
    while (*line == L' ' || *line == L'\t')
        ++line;
    return *line ? -1 : 1;
}

static __declspec(noinline) int Query(void)
{
    static const char *const labels[] = {"upper-left ", "lower-left ", "upper-right", "lower-right"};
    int probe = Mode(GetCommandLineW());
    if (probe < 0) {
        Text("Usage: aw-query.exe [--probe]\r\nDefault reads the cached report only.\r\n");
        return 2;
    }
    HANDLE device = CreateFileW(MUYU_AW_LINK, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (device == INVALID_HANDLE_VALUE) {
        Value("Open failed, Win32=", GetLastError(), 8);
        Text("\r\n");
        return 1;
    }
    DWORD bytes = 0;
    BOOL success = TRUE;
    if (probe) {
        success = DeviceIoControl(device, IOCTL_MUYU_AW_PROBE, NULL, 0, NULL, 0, &bytes, NULL);
        if (!success) {
            Value("Probe failed, Win32=", GetLastError(), 8);
            Text(". Showing the last cached report if available.\r\n");
        }
    }
    MUYU_AW_REPORT report;
    if (!DeviceIoControl(device, IOCTL_MUYU_AW_REPORT, NULL, 0, &report, sizeof(report), &bytes, NULL)) {
        Value("Report unavailable, Win32=", GetLastError(), 8);
        Text("\r\n");
        CloseHandle(device);
        return 1;
    }
    CloseHandle(device);
    if (bytes != sizeof(report) || report.version != MUYU_AW_VERSION) {
        Text("Unexpected report version or size\r\n");
        return 2;
    }
    Value("Cached NTSTATUS=", report.status, 8);
    Value(" attempted=", report.attempted, 2);
    Value(" matched=", report.matched, 2);
    Value(" open-failed=", report.openFailed, 2);
    Text("\r\n");
    for (unsigned slot = 0; slot < MUYU_AW_COUNT; ++slot) {
        const MUYU_AW_RESULT *item = &report.channel[slot];
        Text(labels[slot]);
        Value(" address=", item->address, 2);
        Value(" NTSTATUS=", item->status, 8);
        Value(" bytes=", item->bytes, 8);
        if (item->bytes == 3)
            Value(" ID=", item->observed, 4);
        else
            Text(" ID=----");
        Text("\r\n");
        if (item->address != MUYU_AW_FIRST + slot || item->status || item->bytes != 3 || item->observed != 0x2113)
            success = FALSE;
    }
    return success && !report.status && !report.openFailed &&
           report.attempted == MUYU_AW_ALL && report.matched == MUYU_AW_ALL ? 0 : 3;
}

void __cdecl __security_init_cookie(void);

void QueryAw(void)
{
    __security_init_cookie();
    ExitProcess(Query());
}
