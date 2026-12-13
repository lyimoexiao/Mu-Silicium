#define WIN32_LEAN_AND_MEAN
#include "discovery.h"
#include "bridge.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile LONG cancelled;

static BOOL WINAPI Stop(DWORD signal)
{
    if (signal != CTRL_C_EVENT && signal != CTRL_BREAK_EVENT) return FALSE;
    InterlockedExchange(&cancelled, 1);
    return TRUE;
}

static int Observe(void)
{
    HANDLE device = CreateFileW(MUYU_ADSP_LINK, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (device == INVALID_HANDLE_VALUE) {
        printf("observer open failed win32=%lu\n", GetLastError());
        return SSC_OPEN;
    }
    AdspReport report = {0};
    DWORD bytes = 0;
    BOOL ok = ReadFile(device, &report, sizeof(report), &bytes, NULL);
    DWORD error = GetLastError();
    CloseHandle(device);
    if (!ok) {
        printf("observer read failed win32=%lu\n", error);
        return SSC_IO;
    }
    return PrintObservation(&report, bytes);
}

static int Usage(void)
{
    puts("muyu-ssc --check [--data DIR]\n"
         "muyu-ssc --observe\n"
         "muyu-ssc --status [--device \\\\.\\UkeAdsp]\n"
         "muyu-ssc --discover|--sample [--type accel|gyro|ambient_light|ambient_light_back|mag]\n"
         "         [--seconds 1..120] [--device \\\\.\\UkeAdsp] [--bridge [--data DIR]]\n"
         "Active modes require the f995398 ADSP IOCTL interface. MuyuAdsp is observer-only.\n"
         "Bridge runs TFTP and FastRPC with writes confined to the private data tree.");
    return SSC_USAGE;
}

int wmain(int argc, wchar_t **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2) return Usage();
    if (!wcscmp(argv[1], L"--observe")) return argc == 2 ? Observe() : Usage();
    BOOL check = !wcscmp(argv[1], L"--check");
    int mode = SSC_STATUS;
    if (!wcscmp(argv[1], L"--discover")) mode = SSC_DISCOVER;
    else if (!wcscmp(argv[1], L"--sample")) mode = SSC_SAMPLE;
    else if (!check && wcscmp(argv[1], L"--status")) return Usage();
    BOOL bridge = FALSE;
    PCWSTR device = UKE_ADSP_USER_PATH_W;
    PCWSTR data = NULL;
    WCHAR path[MAX_PATH];
    char type[32] = {0};
    DWORD seconds = 15;
    for (int index = 2; index < argc; ++index) {
        PCWSTR option = argv[index];
        if (!wcscmp(option, L"--bridge") && mode != SSC_STATUS) {
            bridge = TRUE;
            continue;
        }
        if (++index >= argc) return Usage();
        PCWSTR value = argv[index];
        if (!wcscmp(option, L"--data")) data = value;
        else if (!wcscmp(option, L"--device") && !check) {
            if (!ValidActivePath(value)) return Usage();
            device = value;
        } else if (!wcscmp(option, L"--type") && mode != SSC_STATUS) {
            if (!WideCharToMultiByte(CP_UTF8, 0, value, -1, type, sizeof(type), NULL, NULL) ||
                !KnownType(type)) return Usage();
        } else if (!wcscmp(option, L"--seconds") && mode != SSC_STATUS) {
            WCHAR *end;
            seconds = wcstoul(value, &end, 10);
            if (*end || !seconds || seconds > 120) return Usage();
        } else return Usage();
    }
    if (check || bridge) {
        if (!data) {
            DWORD length = GetModuleFileNameW(NULL, path, MAX_PATH);
            if (!length || length >= MAX_PATH) return SSC_DATA;
            WCHAR *last = wcsrchr(path, L'\\');
            if (!last || last - path > MAX_PATH - 6) return SSC_DATA;
            wcscpy_s(last + 1, MAX_PATH - (last + 1 - path), L"data");
            data = path;
        }
        if (!CheckRegistry(data)) {
            puts("Registry check failed. Verify data directory, files and directory access.");
            return SSC_DATA;
        }
        if (check) return SSC_OK;
    } else if (data) return Usage();
    DWORD access = GENERIC_READ | (mode == SSC_STATUS ? 0 : GENERIC_WRITE);
    HANDLE handle = CreateFileW(device, access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (handle == INVALID_HANDLE_VALUE) {
        printf("active transport open failed win32=%lu\n", GetLastError());
        return SSC_OPEN;
    }
    Transport transport = {handle, DeviceIoControl, GetTickCount64, Sleep, &cancelled};
    int result = ReadTransportStatus(&transport);
    if (!result && !SetConsoleCtrlHandler(Stop, TRUE)) result = SSC_IO;
    if (!result && bridge && !StartBridge(device)) result = SSC_DATA;
    if (!result) result = Discover(&transport, mode, type[0] ? type : NULL, seconds);
    StopBridge();
    CloseHandle(handle);
    printf("exit=%d\n", result);
    return result;
}
