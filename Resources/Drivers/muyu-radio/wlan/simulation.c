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

static LPCWSTR scenario;
static BOOL running, loaded, corrupted;
static DWORD child_result;
static void print(const char *text);
static BOOL equal(LPCWSTR left, LPCWSTR right);

static BOOL test(LPCWSTR name) {
    return equal(scenario, name);
}

static LPCWSTR command_fake(void) {
    LPCWSTR line = GetCommandLineW();
    scenario = line;
    while (*line) {
        if (*line == ' ') scenario = line + 1;
        ++line;
    }
    if (test(L"unknown")) return L"test other";
    if (test(L"check")) return L"test check";
    if (test(L"status")) return L"test status";
    running = CompareStringOrdinal(scenario, 5, L"radio", 5, FALSE) == CSTR_EQUAL;
    return running ? L"test radio-test-unverified-board" : L"test stack-ram-only";
}

static LONG reg_open(LPCWSTR path, HKEY *key) {
    *key = (HKEY)1;
    if (equal(path, L"SYSTEM\\CurrentControlSet\\Control\\MiniNT") && !test(L"desktop")) return 0;
    return ERROR_FILE_NOT_FOUND;
}

static LONG reg_value(LPCWSTR path, LPCWSTR name, void *output) {
    if (!output) return ERROR_FILE_NOT_FOUND;
    if (equal(name, L"UBR")) {
        *(DWORD *)output = test(L"revision") ? 9444 : 1;
        return 0;
    }
    LPCWSTR value = NULL;
    if (equal(name, L"InstallationType")) value = L"WindowsPE";
    if (equal(name, L"CurrentBuild")) value = L"26100";
    if (equal(name, L"Service")) {
        value = L"NativeWifiP";
        if (equal(path, L"SYSTEM\\CurrentControlSet\\Control\\Wdf\\Kmdf\\KmdfLibrary\\Versions\\1")) value = L"Wdf01000";
        if (equal(path, L"SYSTEM\\CurrentControlSet\\Control\\Wdf\\Kmdf\\NetAdapterCx\\Versions\\2\\1")) value = L"NetAdapterCx";
        if (equal(path, L"SYSTEM\\CurrentControlSet\\Control\\Wdf\\Kmdf\\WifiCx\\Versions\\1\\1")) value = L"WifiCx";
    }
    if (equal(name, L"ComponentId")) value = L"ms_nativewifip";
    if (equal(name, L"FilterMediaTypes")) value = L"wlan";
    if (equal(name, L"FilterClass") && !test(L"filter")) value = L"ms_medium_converter_top";
    if (equal(name, L"ServiceMain")) value = L"WlanSvcMain";
    if (equal(name, L"wlancfg")) value = L"wlancfg.dll";
    if (!value) return ERROR_FILE_NOT_FOUND;
    lstrcpyW(output, value);
    return 0;
}

static SC_HANDLE service_open(LPCWSTR name) {
    BOOL exists = TRUE;
    if (equal(name, L"WifiCx") || equal(name, L"NativeWifiP") || equal(name, L"WlanSvc")) exists = running;
    if (equal(name, L"qcwlan")) exists = loaded || test(L"existing");
    if (!exists) SetLastError(ERROR_SERVICE_DOES_NOT_EXIST);
    return exists ? (SC_HANDLE)1 : NULL;
}

static DWORD attributes_fake(void) {
    SetLastError(ERROR_FILE_NOT_FOUND);
    return test(L"collision") ? FILE_ATTRIBUTE_NORMAL : INVALID_FILE_ATTRIBUTES;
}

static BOOL read_data(BYTE *output, DWORD *count) {
    *count = 0;
    if (test(L"tamper") && !corrupted) {
        *count = 1;
        *output = 42;
        corrupted = TRUE;
    }
    return TRUE;
}

static BOOL mkdir_fake(void) {
    print("MOCK RAM\r\n");
    return TRUE;
}

static BOOL process_fake(LPCWSTR name, PROCESS_INFORMATION *process) {
    process->hThread = process->hProcess = (HANDLE)1;
    child_result = 0;
    if (equal(name, L"X:\\Windows\\System32\\netcfg.exe") && test(L"netcfg")) child_result = 5;
    if (equal(name, L"X:\\Windows\\System32\\drvload.exe")) {
        print("MOCK DRIVER\r\n");
        if (test(L"radio-refused")) child_result = 577;
        else loaded = TRUE;
    }
    return TRUE;
}

static DWORD WINAPI mock_open(DWORD version, PVOID reserved, PDWORD actual, PHANDLE handle) {
    *actual = version;
    *handle = (HANDLE)1;
    return test(L"rpc") ? 1722 : 0;
}

static DWORD WINAPI mock_enum(HANDLE client, PVOID reserved, PWLAN_INTERFACE_INFO_LIST *list) {
    static WLAN_INTERFACE_INFO_LIST info;
    info.dwNumberOfItems = (loaded && !test(L"radio-empty")) || test(L"radio-busy");
    *list = &info;
    return 0;
}

static void WINAPI mock_free(PVOID value) {}
static DWORD WINAPI mock_close(HANDLE client, PVOID reserved) { return 0; }

static FARPROC resolve(const char *name) {
    if (!lstrcmpA(name, "WlanOpenHandle")) return (FARPROC)mock_open;
    if (!lstrcmpA(name, "WlanEnumInterfaces")) return (FARPROC)mock_enum;
    if (!lstrcmpA(name, "WlanFreeMemory")) return (FARPROC)mock_free;
    return (FARPROC)mock_close;
}

static CONFIGRET list_fake(LPWSTR ids) {
    ids[0] = ids[1] = 0;
    if (test(L"radio-missing")) return CR_SUCCESS;
    lstrcpyW(ids, L"PCI\\VEN_17CB&DEV_1107&SUBSYS_00000000\\TEST");
    LPWSTR second = ids + lstrlenW(ids) + 1;
    if (test(L"radio-duplicate")) lstrcpyW(second, ids);
    else *second = 0;
    second[lstrlenW(second) + 1] = 0;
    return CR_SUCCESS;
}

static CONFIGRET property_fake(ULONG key, ULONG *type, LPWSTR value, ULONG *length) {
    if (key == CM_DRP_HARDWAREID) {
        *type = REG_MULTI_SZ;
        lstrcpyW(value, L"PCI\\VEN_17CB&DEV_1107");
        value[lstrlenW(value) + 1] = 0;
        *length = (lstrlenW(value) + 2) * sizeof(WCHAR);
    } else {
        *type = REG_SZ;
        if (!loaded && !test(L"radio-bound")) return CR_NO_SUCH_VALUE;
        lstrcpyW(value, loaded && !test(L"radio-wrong") ? L"qcwlan" : L"other");
        *length = (lstrlenW(value) + 1) * sizeof(WCHAR);
    }
    return CR_SUCCESS;
}

#define GetCommandLineW() command_fake()
#define SetDefaultDllDirectories(...) TRUE
#define GetModuleFileNameW(module,path,size) lstrlenW(lstrcpyW(path, L"Z:\\manual\\wlan.exe"))
#define CreateMutexW(...) ((HANDLE)1)
#define GetNativeSystemInfo(info) ((info)->wProcessorArchitecture = PROCESSOR_ARCHITECTURE_ARM64)
#define GetSystemWindowsDirectoryW(path,size) lstrlenW(lstrcpyW(path,L"X:\\Windows"))
#define GetSystemDirectoryW(path,size) lstrlenW(lstrcpyW(path,L"X:\\Windows\\System32"))
#define QueryDosDeviceW(drive,path,size) lstrlenW(lstrcpyW(path,test(L"disk") ? L"\\Device\\HarddiskVolume1" : L"\\Device\\Ramdisk1"))
#define RegOpenKeyExW(root,path,flags,access,key) reg_open(path,key)
#define RegGetValueW(root,path,name,flags,type,output,bytes) ((void)(bytes),reg_value(path,name,output))
#define RegSetKeyValueW(...) 0
#define RegCloseKey(key) ((void)0)
#define OpenSCManagerW(host,base,access) ((void)(access),(SC_HANDLE)1)
#define OpenServiceW(manager,name,access) ((void)(manager),service_open(name))
#define QueryServiceStatus(handle,status) ((status)->dwWin32ExitCode=0,(status)->dwServiceSpecificExitCode=0,(status)->dwCurrentState=SERVICE_RUNNING,TRUE)
#define CloseServiceHandle(handle) ((void)(handle))
#define CreateServiceW(...) ((SC_HANDLE)1)
#define ChangeServiceConfig2W(service,kind,data) ((void)(data),TRUE)
#define StartServiceW(...) (running=!test(L"service"))
#define CreateFileW(...) ((HANDLE)1)
#define ReadFile(handle,data,size,bytes,overlapped) read_data(data,bytes)
#define CloseHandle(handle) ((void)(handle))
#define GetFileAttributesW(path) attributes_fake()
#define CopyFileW(...) TRUE
#define CreateDirectoryW(...) mkdir_fake()
#define CryptCATAdminAcquireContext2(admin,...) (*(admin)=(HCATADMIN)1,TRUE)
#define CryptCATAdminAddCatalog(admin,...) ((void)(admin),test(L"catalog") ? NULL : (HCATINFO)1)
#define CryptCATAdminReleaseCatalogContext(...) ((void)0)
#define CryptCATAdminReleaseContext(...) ((void)0)
#define CreateProcessW(app,cmd,proc,thread,inherit,flags,env,dir,start,info) ((void)(start),process_fake(app,info))
#define WaitForSingleObject(...) WAIT_OBJECT_0
#define GetExitCodeProcess(handle,code) (*(code)=child_result,TRUE)
#define LoadLibraryExW(...) ((HMODULE)1)
#define GetProcAddress(module,name) resolve(name)
#define FreeLibrary(module) ((void)0)
#define CM_Get_Device_ID_ListW(filter,ids,...) list_fake(ids)
#define CM_Locate_DevNodeW(node,...) (*(node)=1,CR_SUCCESS)
#define CM_Get_DevNode_Registry_PropertyW(node,key,type,value,bytes,flags) ((void)(node),property_fake(key,type,value,bytes))
#define Sleep(...) ((void)0)
#include "wlan.c"
