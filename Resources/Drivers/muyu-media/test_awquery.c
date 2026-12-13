#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include "awid.h"

static const WCHAR *line;
static MUYU_AW_REPORT cached;
static unsigned calls;
static BOOL accept;

static HANDLE OpenMock(const WCHAR *path, DWORD access, DWORD share, DWORD creation)
{
    if (access != GENERIC_READ || share || creation != OPEN_EXISTING || calls || wcscmp(path, MUYU_AW_LINK))
        return INVALID_HANDLE_VALUE;
    calls = 1;
    return &cached;
}

static BOOL RequestMock(HANDLE handle, DWORD code, PVOID input, DWORD length, PVOID output, DWORD size, DWORD *bytes)
{
    if (handle != &cached || input || length || !calls)
        return FALSE;
    if (code == IOCTL_MUYU_AW_PROBE && !output && !size) {
        calls = calls * 10 + 2;
        *bytes = 0;
        return accept;
    }
    if (code == IOCTL_MUYU_AW_REPORT && output && size == sizeof(cached)) {
        calls = calls * 10 + 3;
        *(MUYU_AW_REPORT *)output = cached;
        *bytes = size;
        return TRUE;
    }
    calls = 0;
    return FALSE;
}

#define GetCommandLineW() line
#define CreateFileW(path, access, share, security, creation, flags, template) OpenMock(path, access, share, creation)
#define DeviceIoControl(handle, code, input, length, output, size, bytes, async) \
    RequestMock(handle, code, input, length, output, size, bytes)
#define CloseHandle(handle) ((void)(handle))
#define WriteFile(handle, text, length, written, async) (*(written) = (length), TRUE)
#include "awquery.c"

static BOOL CheckQuery(const WCHAR *command, BOOL allow, int expected, unsigned sequence)
{
    line = command;
    accept = allow;
    calls = 0;
    return Query() == expected && calls == sequence;
}

int RunQueryTests(void)
{
    static const WCHAR probe[] = L"\"X:\\diag tools\\aw-query.exe\" --probe";
    cached.version = MUYU_AW_VERSION;
    cached.attempted = cached.matched = MUYU_AW_ALL;
    for (unsigned slot = 0; slot < MUYU_AW_COUNT; ++slot) {
        cached.channel[slot].address = MUYU_AW_FIRST + slot;
        cached.channel[slot].bytes = 3;
        cached.channel[slot].observed = 0x2113;
    }
    if (!CheckQuery(L"aw-query.exe", FALSE, 0, 13) || !CheckQuery(probe, TRUE, 0, 123) ||
        !CheckQuery(probe, FALSE, 3, 123) || !CheckQuery(L"aw-query.exe --probe 0x34", TRUE, 2, 0) ||
        !CheckQuery(L"aw-query.exe --probe-more", TRUE, 2, 0) || !CheckQuery(L"aw-query.exe /?", TRUE, 2, 0))
        return __LINE__;
    cached.channel[2].observed = 0x1321;
    if (!CheckQuery(probe, TRUE, 3, 123))
        return __LINE__;
    cached.channel[2].observed = 0x2113;
    cached.matched = 7;
    if (!CheckQuery(L"aw-query.exe", FALSE, 3, 13))
        return __LINE__;
    cached.version = 0;
    return CheckQuery(L"aw-query.exe", FALSE, 2, 13) ? 0 : __LINE__;
}
