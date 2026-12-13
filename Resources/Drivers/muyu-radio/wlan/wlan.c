#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <mscat.h>
#include <bcrypt.h>
#include <cfgmgr32.h>
#include <wlanapi.h>

#define COUNT(items) (sizeof(items) / sizeof((items)[0]))
#define SYSTEM L"X:\\Windows\\System32\\"
#define CACHE L"X:\\THP18WLAN"
#define CURRENT L"SYSTEM\\CurrentControlSet\\"
#define CONTROL CURRENT L"Control\\"
#define VERSIONS CONTROL L"Wdf\\Kmdf\\"
#define WIFICX VERSIONS L"WifiCx\\Versions\\1\\1"
#define NTVER L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion"
#define HOST NTVER L"\\Svchost"
#define NETSH L"SOFTWARE\\Microsoft\\NetSh"
#define GROUP L"WlansvcGroup"
#define FILTER L"{E475CF9A-60CD-4439-A75F-0079CE0E18A1}"
#define NETWORK CONTROL L"Network\\{4D36E974-E325-11CE-BFC1-08002BE10318}\\" FILTER
#define FILTERKEY CONTROL L"NetworkSetup2\\Filters\\" FILTER
#define PARAMS CURRENT L"Services\\WlanSvc\\Parameters"
#define DRIVER L"qcwlan"
#define RADIO CACHE L"\\radio"
#define LIMIT 520

typedef struct {
    LPCWSTR path;
    const char *digest;
} Record;

#include "pins.h"

static SC_HANDLE manager;
static WCHAR package[LIMIT], source[LIMIT], target[LIMIT], scratch[LIMIT];
static BYTE buffer[65536];
static BOOL changed;

static void print(const char *text) {
    DWORD count;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, lstrlenA(text), &count, NULL);
}

static void number(const char *label, DWORD value) {
    char output[16];
    char *cursor = output + sizeof(output);
    *--cursor = 0;
    *--cursor = '\n';
    *--cursor = '\r';
    do {
        *--cursor = '0' + value % 10;
        value /= 10;
    } while (value);
    print(label);
    print(cursor);
}

__declspec(noreturn) static void stop(const char *label, DWORD error) {
    print("STOP ");
    print(label);
    number(" code=", error);
    if (changed) print("Reboot RAM PE before retry. No automatic removal or reboot.\r\n");
    ExitProcess(1);
}

static void require(BOOL passed, const char *label) {
    if (!passed) stop(label, ERROR_INVALID_DATA);
}

static BOOL equal(LPCWSTR left, LPCWSTR right) {
    return CompareStringOrdinal(left, -1, right, -1, TRUE) == CSTR_EQUAL;
}

static LPCWSTR argument(void) {
    LPCWSTR command = GetCommandLineW();
    BOOL quoted = FALSE;
    while (*command) {
        if (*command == L'"') quoted = !quoted;
        if (!quoted && (*command == ' ' || *command == '\t')) break;
        ++command;
    }
    while (*command == ' ' || *command == '\t') ++command;
    return command;
}

static WCHAR *join(WCHAR *path, LPCWSTR prefix, LPCWSTR suffix) {
    require(lstrlenW(prefix) + lstrlenW(suffix) < LIMIT, "path length");
    lstrcpyW(path, prefix);
    return lstrcatW(path, suffix);
}

static LPCWSTR leaf(LPCWSTR path) {
    LPCWSTR name = path;
    while (*path) {
        if (*path == '\\') name = path + 1;
        ++path;
    }
    return name;
}

static BOOL key_exists(LPCWSTR path) {
    HKEY key;
    LONG result = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_QUERY_VALUE, &key);
    if (result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND) return FALSE;
    if (result) stop("registry open", result);
    RegCloseKey(key);
    return TRUE;
}

static BOOL matches(LPCWSTR path, LPCWSTR name, LPCWSTR expected) {
    DWORD bytes = sizeof(scratch);
    LONG result = RegGetValueW(HKEY_LOCAL_MACHINE, path, name, RRF_RT_REG_SZ, NULL, scratch, &bytes);
    return !result && equal(scratch, expected);
}

static void missing_value(LPCWSTR path, LPCWSTR name) {
    DWORD bytes = 0;
    LONG result = RegGetValueW(HKEY_LOCAL_MACHINE, path, name, RRF_RT_ANY, NULL, NULL, &bytes);
    require(result == ERROR_FILE_NOT_FOUND, "existing or unreadable registry value");
}

static void put(LPCWSTR path, LPCWSTR name, DWORD type, const void *data, DWORD bytes) {
    LONG result = RegSetKeyValueW(HKEY_LOCAL_MACHINE, path, name, type, data, bytes);
    if (result) stop("registry write", result);
}

#define SET(path, name, type, data) put(path, name, type, data, sizeof(data))

static DWORD state(LPCWSTR name) {
    SERVICE_STATUS status;
    SC_HANDLE service = OpenServiceW(manager, name, SERVICE_QUERY_STATUS);
    if (!service) {
        DWORD error = GetLastError();
        if (error == ERROR_SERVICE_DOES_NOT_EXIST) return 0;
        stop("service open", error);
    }
    if (!QueryServiceStatus(service, &status)) stop("service query", GetLastError());
    CloseServiceHandle(service);
    if (status.dwCurrentState == SERVICE_STOPPED && status.dwWin32ExitCode) {
        number("Stopped service Win32ExitCode=", status.dwWin32ExitCode);
        number("ServiceSpecificExitCode=", status.dwServiceSpecificExitCode);
    }
    return status.dwCurrentState;
}

static void services(void) {
    number("NetAdapterCx=", state(L"NetAdapterCx"));
    number("WifiCx=", state(L"WifiCx"));
    number("NativeWifiP=", state(L"NativeWifiP"));
    number("Ndisuio=", state(L"Ndisuio"));
    number("WlanSvc=", state(L"WlanSvc"));
    number("qcwlan=", state(DRIVER));
}

static void verify(LPCWSTR path, const Record *file, DWORD index) {
    static const char digits[] = "0123456789abcdef";
    BYTE hash[32];
    DWORD bytes;
    BCRYPT_ALG_HANDLE algorithm;
    BCRYPT_HASH_HANDLE context;
    HANDLE input = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                               FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (input == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        number("file index=", index);
        stop("open pinned file", error);
    }
    require(!BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, NULL, 0) &&
            !BCryptCreateHash(algorithm, &context, NULL, 0, NULL, 0, 0), "SHA256 setup");
    for (;;) {
        if (!ReadFile(input, buffer, sizeof(buffer), &bytes, NULL)) stop("read", GetLastError());
        if (!bytes) break;
        require(!BCryptHashData(context, buffer, bytes, 0), "SHA256 update");
    }
    require(!BCryptFinishHash(context, hash, sizeof(hash), 0), "SHA256 finish");
    BCryptDestroyHash(context);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    CloseHandle(input);
    for (DWORD pos = 0; pos < sizeof(hash); ++pos) {
        if (digits[hash[pos] >> 4] != file->digest[2 * pos] ||
            digits[hash[pos] & 15] != file->digest[2 * pos + 1]) {
            number("file index=", index);
            stop("SHA256 mismatch", ERROR_CRC);
        }
    }
}

static void ready(BOOL write) {
    SYSTEM_INFO system;
    DWORD revision = 0, bytes = sizeof(revision);
    GetNativeSystemInfo(&system);
    require(system.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64 &&
            GetSystemWindowsDirectoryW(scratch, LIMIT) == 10 && equal(scratch, L"X:\\Windows") &&
            GetSystemDirectoryW(scratch, LIMIT) == 19 && equal(scratch, L"X:\\Windows\\System32"), "ARM64 X: only");
    require(QueryDosDeviceW(L"X:", scratch, LIMIT) &&
            CompareStringOrdinal(scratch, 15, L"\\Device\\Ramdisk", 15, TRUE) == CSTR_EQUAL, "X: RAM disk");
    require(key_exists(CONTROL L"MiniNT") && matches(NTVER, L"InstallationType", L"WindowsPE") &&
            matches(NTVER, L"CurrentBuild", L"26100") &&
            !RegGetValueW(HKEY_LOCAL_MACHINE, NTVER, L"UBR", RRF_RT_REG_DWORD, NULL, &revision, &bytes) &&
            revision == 1, "WindowsPE 26100.1");
    require(matches(VERSIONS L"KmdfLibrary\\Versions\\1", L"Service", L"Wdf01000") &&
            matches(VERSIONS L"NetAdapterCx\\Versions\\2\\1", L"Service", L"NetAdapterCx"), "base WDF registrations");
    manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT | (write ? SC_MANAGER_CREATE_SERVICE : 0));
    if (!manager) stop("SCM", GetLastError());
    require(state(L"NetAdapterCx") && state(L"Wdf01000") && state(L"Ndis") && state(L"Ndisuio") &&
            state(L"RpcSs") == SERVICE_RUNNING && state(L"CryptSvc"), "base services");
    print("Checking PE baseline hashes\r\n");
    for (DWORD index = 0; index < COUNT(base_files); ++index)
        verify(join(target, SYSTEM, base_files[index].path), &base_files[index], index);
    print("SCM 0=absent 1=stopped 2=starting 4=running\r\n");
    services();
}

static void absent(LPCWSTR path) {
    DWORD attributes = GetFileAttributesW(path);
    DWORD error = GetLastError();
    require(attributes == INVALID_FILE_ATTRIBUTES && error == ERROR_FILE_NOT_FOUND, "destination exists or inaccessible");
}

static void preflight(void) {
    require(!state(L"WifiCx") && !state(L"NativeWifiP") && !state(L"WlanSvc") && !state(DRIVER) &&
            !key_exists(CURRENT L"Services\\WifiCx") && !key_exists(CURRENT L"Services\\NativeWifiP") &&
            !key_exists(CURRENT L"Services\\WlanSvc") && !key_exists(CURRENT L"Services\\qcwlan") &&
            !key_exists(VERSIONS L"WifiCx") && !key_exists(NETWORK) && !key_exists(FILTERKEY) &&
            !key_exists(HOST L"\\" GROUP), "partial or existing stack");
    missing_value(HOST, GROUP);
    missing_value(NETSH, L"wlancfg");
    absent(CACHE);
    absent(L"X:\\Windows\\INF\\netnwifi.inf");
    print("Checking stack hashes\r\n");
    join(scratch, package, L"ms\\");
    for (DWORD index = 0; index < COUNT(stack_files); ++index) {
        const Record *file = &stack_files[index];
        absent(join(target, SYSTEM, file->path));
        verify(join(source, scratch, leaf(file->path)), file, index);
    }
    print("Checking Microsoft catalogs and INF\r\n");
    for (DWORD index = 0; index < COUNT(metadata_files); ++index) {
        const Record *file = &metadata_files[index];
        verify(join(source, scratch, file->path), file, index);
    }
    print("Preflight passed. No vendor driver selected.\r\n");
}

static void copy_pinned(LPCWSTR from, LPCWSTR to, const Record *file, DWORD index) {
    if (!CopyFileW(from, to, TRUE)) stop("copy new file", GetLastError());
    verify(to, file, index);
}

static void stage(void) {
    if (!CreateDirectoryW(CACHE, NULL)) stop("create RAM staging area", GetLastError());
    changed = TRUE;
    HCATADMIN admin;
    if (!CryptCATAdminAcquireContext2(&admin, NULL, BCRYPT_SHA256_ALGORITHM, NULL, 0))
        stop("catalog provider", GetLastError());
    join(scratch, package, L"ms\\");
    for (DWORD index = 0; index < COUNT(metadata_files); ++index) {
        const Record *file = &metadata_files[index];
        join(source, scratch, file->path);
        join(target, CACHE L"\\", file->path);
        copy_pinned(source, target, file, index);
        if (equal(file->path, L"netnwifi.inf")) continue;
        HCATINFO catalog = CryptCATAdminAddCatalog(admin, target, NULL, 0);
        if (!catalog) stop("register signed catalog in RAM", GetLastError());
        CryptCATAdminReleaseCatalogContext(admin, catalog, 0);
    }
    CryptCATAdminReleaseContext(admin, 0);
    for (DWORD index = 0; index < COUNT(stack_files); ++index) {
        const Record *file = &stack_files[index];
        join(source, scratch, leaf(file->path));
        join(target, SYSTEM, file->path);
        copy_pinned(source, target, file, index);
    }
}

static void execute(LPCWSTR program, LPCWSTR args, const char *label) {
    STARTUPINFOW startup = {sizeof(startup)};
    PROCESS_INFORMATION process;
    DWORD result;
    join(scratch, program, args);
    if (!CreateProcessW(program, scratch, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, SYSTEM, &startup, &process))
        stop(label, GetLastError());
    CloseHandle(process.hThread);
    DWORD waited = WaitForSingleObject(process.hProcess, 90000);
    if (waited != WAIT_OBJECT_0) stop("child still pending or wait failed", waited);
    if (!GetExitCodeProcess(process.hProcess, &result)) stop(label, GetLastError());
    CloseHandle(process.hProcess);
    number(label, result);
    if (result) stop(label, result);
}

static BOOL filter(void) {
    return matches(NETWORK, L"ComponentId", L"ms_nativewifip") &&
           matches(NETWORK L"\\Ndi", L"Service", L"NativeWifiP") &&
           matches(NETWORK L"\\Ndi\\Interfaces", L"FilterMediaTypes", L"wlan") &&
           matches(FILTERKEY L"\\Kernel", L"FilterClass", L"ms_medium_converter_top");
}

static SC_HANDLE create(LPCWSTR name, DWORD type, LPCWSTR path, LPCWSTR group, LPCWSTR dependencies) {
    SC_HANDLE service = CreateServiceW(manager, name, name, SERVICE_CHANGE_CONFIG | SERVICE_START | SERVICE_QUERY_STATUS,
                                     type, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL, path, group, NULL,
                                     dependencies, NULL, NULL);
    if (!service) stop("CreateService", GetLastError());
    return service;
}

static void configure(void) {
    DWORD one = 1;
    CloseServiceHandle(create(L"WifiCx", SERVICE_KERNEL_DRIVER, L"\\SystemRoot\\System32\\drivers\\WifiCx.sys",
                              NULL, L"NetAdapterCx\0"));
    SET(WIFICX, L"Service", REG_SZ, L"WifiCx");
    CloseServiceHandle(create(L"NativeWifiP", SERVICE_KERNEL_DRIVER, L"\\SystemRoot\\System32\\drivers\\nwifi.sys",
                              L"NDIS", NULL));
    execute(SYSTEM L"netcfg.exe", L" -l " CACHE L"\\netnwifi.inf -c s -i ms_nativewifip", "NetCfg install=");
    execute(SYSTEM L"netcfg.exe", L" -q ms_nativewifip", "NetCfg query=");
    require(filter(), "NativeWifiP NetCfg and NDIS registrations");
    SET(HOST, GROUP, REG_MULTI_SZ, L"wlansvc\0");
    put(HOST L"\\" GROUP, L"CoInitializeSecurityParam", REG_DWORD, &one, sizeof(one));
    SC_HANDLE service = create(L"WlanSvc", SERVICE_WIN32_SHARE_PROCESS,
                               L"X:\\Windows\\System32\\svchost.exe -k " GROUP, L"TDI", L"NativeWifiP\0RpcSs\0Ndisuio\0");
    SET(PARAMS, L"ServiceDll", REG_EXPAND_SZ, L"%SystemRoot%\\System32\\wlansvc.dll");
    SET(PARAMS, L"ServiceMain", REG_SZ, L"WlanSvcMain");
    put(PARAMS, L"ServiceDllUnloadOnStop", REG_DWORD, &one, sizeof(one));
    SET(NETSH, L"wlancfg", REG_SZ, L"wlancfg.dll");
    SERVICE_SID_INFO sid = {SERVICE_SID_TYPE_UNRESTRICTED};
    static WCHAR privileges[] = L"SeChangeNotifyPrivilege\0SeImpersonatePrivilege\0SeAuditPrivilege\0SeTcbPrivilege\0"
                                L"SeDebugPrivilege\0SeLoadDriverPrivilege\0";
    SERVICE_REQUIRED_PRIVILEGES_INFOW required = {privileges};
    if (!ChangeServiceConfig2W(service, SERVICE_CONFIG_SERVICE_SID_INFO, &sid) ||
        !ChangeServiceConfig2W(service, SERVICE_CONFIG_REQUIRED_PRIVILEGES_INFO, &required))
        stop("WlanSvc token", GetLastError());
    if (!StartServiceW(service, 0, NULL)) {
        DWORD error = GetLastError();
        services();
        stop("WlanSvc start", error);
    }
    SERVICE_STATUS status;
    for (DWORD attempt = 0; attempt < 100; ++attempt) {
        if (!QueryServiceStatus(service, &status)) stop("WlanSvc status", GetLastError());
        if (status.dwCurrentState == SERVICE_RUNNING) break;
        if (status.dwCurrentState == SERVICE_STOPPED) {
            number("ServiceSpecificExitCode=", status.dwServiceSpecificExitCode);
            stop("WlanSvc stopped", status.dwWin32ExitCode);
        }
        Sleep(200);
    }
    CloseServiceHandle(service);
    services();
}

static void installed(void) {
    require(state(L"WifiCx") && matches(WIFICX, L"Service", L"WifiCx") && filter() &&
            state(L"NativeWifiP") == SERVICE_RUNNING && state(L"Ndisuio") == SERVICE_RUNNING &&
            state(L"WlanSvc") == SERVICE_RUNNING && matches(PARAMS, L"ServiceMain", L"WlanSvcMain") &&
            matches(NETSH, L"wlancfg", L"wlancfg.dll"), "stack not ready");
    for (DWORD index = 0; index < COUNT(stack_files); ++index) {
        const Record *file = &stack_files[index];
        verify(join(target, SYSTEM, file->path), file, index);
    }
}

static DWORD interfaces(void) {
    HMODULE module = LoadLibraryExW(SYSTEM L"wlanapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) stop("load WLAN API", GetLastError());
    typedef DWORD (WINAPI *Open)(DWORD, PVOID, PDWORD, PHANDLE);
    typedef DWORD (WINAPI *Enum)(HANDLE, PVOID, PWLAN_INTERFACE_INFO_LIST *);
    typedef VOID (WINAPI *Release)(PVOID);
    typedef DWORD (WINAPI *Close)(HANDLE, PVOID);
    Open open = (Open)GetProcAddress(module, "WlanOpenHandle");
    Enum enumerate = (Enum)GetProcAddress(module, "WlanEnumInterfaces");
    Release release = (Release)GetProcAddress(module, "WlanFreeMemory");
    Close close = (Close)GetProcAddress(module, "WlanCloseHandle");
    require(open && enumerate && release && close, "WLAN API exports");
    HANDLE client;
    DWORD version;
    DWORD result = open(2, NULL, &version, &client);
    if (result) stop("WlanOpenHandle", result);
    PWLAN_INTERFACE_INFO_LIST list = NULL;
    result = enumerate(client, NULL, &list);
    if (result || !list) stop("WlanEnumInterfaces", result);
    DWORD count = list->dwNumberOfItems;
    release(list);
    close(client, NULL);
    FreeLibrary(module);
    return count;
}

static BOOL single_candidate(BOOL bound) {
    static WCHAR ids[131072], hardware[2048], service[256];
    DWORD count = 0;
    CONFIGRET result = CM_Get_Device_ID_ListW(NULL, ids, COUNT(ids), CM_GETIDLIST_FILTER_PRESENT);
    if (result != CR_SUCCESS) stop("driver match guard", result);
    for (WCHAR *item = ids; *item; item += lstrlenW(item) + 1) {
        if (lstrlenW(item) < 22 || CompareStringOrdinal(item, 21, L"PCI\\VEN_17CB&DEV_1107", 21, TRUE) != CSTR_EQUAL ||
            (item[21] != L'&' && item[21] != L'\\')) continue;
        DEVINST node;
        ULONG type, length = sizeof(hardware);
        result = CM_Locate_DevNodeW(&node, item, CM_LOCATE_DEVNODE_NORMAL);
        if (result != CR_SUCCESS) return FALSE;
        result = CM_Get_DevNode_Registry_PropertyW(node, CM_DRP_HARDWAREID, &type, hardware, &length, 0);
        if (result == CR_NO_SUCH_VALUE) continue;
        if (result != CR_SUCCESS || type != REG_MULTI_SZ || length < 4 ||
            hardware[length / 2 - 1] || hardware[length / 2 - 2]) return FALSE;
        for (WCHAR *name = hardware; *name; name += lstrlenW(name) + 1) {
            if (lstrlenW(name) < 21 || CompareStringOrdinal(name, 21, L"PCI\\VEN_17CB&DEV_1107", 21, TRUE) != CSTR_EQUAL ||
                (name[21] && name[21] != L'&')) continue;
            length = sizeof(service);
            result = CM_Get_DevNode_Registry_PropertyW(node, CM_DRP_SERVICE, &type, service, &length, 0);
            if (bound) {
                if (result != CR_SUCCESS || type != REG_SZ || length < 2 || service[length / 2 - 1] ||
                    !equal(service, DRIVER)) return FALSE;
            } else if (result != CR_NO_SUCH_VALUE && !(result == CR_SUCCESS && type == REG_SZ && !*service)) {
                return FALSE;
            }
            ++count;
            break;
        }
    }
    return count == 1;
}

static void radio(void) {
    require(!state(DRIVER) && !key_exists(CURRENT L"Services\\qcwlan") && single_candidate(FALSE),
            "need exactly one unbound supported target and no existing driver");
    require(!interfaces(), "another wireless interface is active");
    join(source, package, vendor_cab[0].path);
    verify(source, vendor_cab, 0);
    if (!CreateDirectoryW(RADIO, NULL)) stop("new radio stage", GetLastError());
    changed = TRUE;
    copy_pinned(source, CACHE L"\\radio.cab", vendor_cab, 0);
    execute(SYSTEM L"expand.exe", L" -F:* " CACHE L"\\radio.cab " RADIO, "expand=");
    require(single_candidate(FALSE) && !state(DRIVER), "target changed");
    execute(SYSTEM L"drvload.exe", L" " RADIO L"\\qcwlanhmt8380.inf", "DrvLoad=");
    DWORD count = 0;
    for (DWORD attempt = 0; attempt < 30; ++attempt) {
        Sleep(1000);
        count = interfaces();
        if (count && state(DRIVER) == SERVICE_RUNNING) break;
    }
    services();
    number("WLAN interfaces=", count);
    require(count == 1 && state(DRIVER) == SERVICE_RUNNING && state(L"WifiCx") == SERVICE_RUNNING &&
            single_candidate(TRUE), "driver binding or interface missing");
    print("Driver running and interface present. Connectivity untested.\r\n");
}

void entry(void) {
    LPCWSTR mode = argument();
    BOOL check = equal(mode, L"check");
    BOOL stack = equal(mode, L"stack-ram-only");
    BOOL load = equal(mode, L"radio-test-unverified-board");
    require(check || stack || load || equal(mode, L"status"), "explicit action required");
    require(SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32), "system DLL search");
    DWORD size = GetModuleFileNameW(NULL, package, LIMIT);
    require(size && size < LIMIT && package[1] == ':', "local helper path");
    package[leaf(package) - package] = 0;
    HANDLE lock = CreateMutexW(NULL, FALSE, L"Local\\MuyuTHP18Wlan");
    require(lock && GetLastError() != ERROR_ALREADY_EXISTS, "another instance is active");
    ready(stack);
    if (check || stack) preflight();
    if (stack) {
        stage();
        configure();
    }
    if (!check) {
        installed();
        if (load) radio();
        else number("WLAN API OK, interface count=", interfaces());
    }
    ExitProcess(0);
}
