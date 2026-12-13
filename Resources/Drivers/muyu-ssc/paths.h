#pragma once

#include <windows.h>
#include <wchar.h>

static struct {
    WCHAR root[MAX_PATH];
    WCHAR readonly[MAX_PATH];
    WCHAR sensors[MAX_PATH];
    WCHAR config[MAX_PATH];
    WCHAR firmware[MAX_PATH];
    WCHAR scratch[MAX_PATH];
    WCHAR tftpLog[MAX_PATH];
    WCHAR rpcLog[MAX_PATH];
    WCHAR status[MAX_PATH];
} paths;

static BOOL MuyuSafePath(PCWSTR path)
{
    WCHAR prefix[MAX_PATH];
    size_t length = wcslen(path);
    if (length < 3 || length >= MAX_PATH || path[1] != L':' || path[2] != L'\\') return FALSE;
    memcpy(prefix, path, (length + 1) * sizeof(WCHAR));
    for (size_t offset = 3; offset <= length; ++offset) {
        if (prefix[offset] && prefix[offset] != L'\\') continue;
        prefix[offset] = 0;
        DWORD attrs = GetFileAttributesW(prefix);
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            DWORD error = GetLastError();
            return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
        }
        if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) return FALSE;
        prefix[offset] = L'\\';
    }
    return TRUE;
}

static BOOL MuyuInitPaths(PCWSTR base)
{
    if (base) {
        DWORD size = GetFullPathNameW(base, MAX_PATH, paths.root, NULL);
        if (!size || size >= MAX_PATH) return FALSE;
    } else {
        DWORD size = GetEnvironmentVariableW(L"ProgramData", paths.root, MAX_PATH);
        if (!size || size >= MAX_PATH - 12) return FALSE;
        if (wcscat_s(paths.root, MAX_PATH, L"\\muyu-ssc")) return FALSE;
    }
    if (!MuyuSafePath(paths.root) || wcslen(paths.root) > MAX_PATH - 64) return FALSE;
    struct { PWSTR dest; PCWSTR suffix; } entries[] = {
        {paths.readonly, L"\\readonly"},
        {paths.sensors, L"\\readonly\\etc\\sensors"},
        {paths.config, L"\\readonly\\etc\\sensors\\config"},
        {paths.firmware, L"\\readonly\\firmware"},
        {paths.scratch, L"\\readwrite"},
        {paths.tftpLog, L"\\readwrite\\tftp.log"},
        {paths.rpcLog, L"\\readwrite\\fastrpc.log"},
        {paths.status, L"\\readwrite\\status.txt"}
    };
    for (size_t index = 0; index < ARRAYSIZE(entries); ++index) {
        if (wcscpy_s(entries[index].dest, MAX_PATH, paths.root) ||
            wcscat_s(entries[index].dest, MAX_PATH, entries[index].suffix) ||
            !MuyuSafePath(entries[index].dest)) return FALSE;
    }
    return TRUE;
}

static BOOL MuyuPrepareRegistry(void)
{
    WCHAR path[MAX_PATH];
    if (wcscpy_s(path, MAX_PATH, paths.scratch)) return FALSE;
    for (int depth = 0; depth < 3; ++depth) {
        if (depth && wcscat_s(path, MAX_PATH, L"\\registry")) return FALSE;
        if (!MuyuSafePath(path) || (!CreateDirectoryW(path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS))
            return FALSE;
        DWORD attrs = GetFileAttributesW(path);
        if (attrs == INVALID_FILE_ATTRIBUTES ||
            (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != FILE_ATTRIBUTE_DIRECTORY)
            return FALSE;
    }
    return TRUE;
}
