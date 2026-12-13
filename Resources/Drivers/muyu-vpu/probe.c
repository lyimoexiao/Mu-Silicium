#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <cfgmgr32.h>
#include "fingerprints.h"

#define ARB_DIAG L"SYSTEM\\CurrentControlSet\\Services\\uke_soc_arb\\Parameters\\Diag"
#define DECODER L"{7A85501D-3C14-4F90-B217-5348454E4701}"
#define ENCODER L"{7A85501D-3C14-4F90-B217-5348454E4702}"
#define CATEGORIES L"MediaFoundation\\Transforms\\Categories\\"

static GUID arbiter = {0x554b4501, 0x534f, 0x4341, {0x52, 0x42, 0, 0, 0, 0, 0, 1}};
static WCHAR paths[4096];
static BYTE contents[2331337];
static unsigned missing;

static void print(const char *text)
{
    DWORD written, length = 0;
    while (text[length])
        ++length;
    if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, length, &written, NULL) || written != length)
        ExitProcess(2);
}

static void result(const char *name, BOOL found)
{
    print(name);
    print(found ? "=observed\r\n" : "=missing-or-mismatch\r\n");
    if (!found)
        ++missing;
}

static void diagnostic(const char *name, const WCHAR *field, DWORD minimum, DWORD maximum, BOOL required)
{
    DWORD value = 0, bytes = sizeof(value);
    LSTATUS status = RegGetValueW(HKEY_LOCAL_MACHINE, ARB_DIAG, field, RRF_RT_REG_DWORD,
                                  NULL, &value, &bytes);
    print(name);
    if (status != ERROR_SUCCESS) {
        print("=unknown\r\n");
        if (required)
            ++missing;
        return;
    }
    if (value < minimum || value > maximum)
        ++missing;
    char digits[] = "=0x00000000\r\n";
    for (unsigned index = 0; index < 8; ++index) {
        digits[10 - index] = "0123456789ABCDEF"[value & 15];
        value >>= 4;
    }
    print(digits);
}

static BOOL match(const WCHAR *path, const BYTE *expected, DWORD size)
{
    if (size >= sizeof(contents))
        return FALSE;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return FALSE;
    DWORD bytes = 0;
    LARGE_INTEGER length;
    BOOL ok = GetFileType(file) == FILE_TYPE_DISK && GetFileSizeEx(file, &length) &&
              length.QuadPart == size && ReadFile(file, contents, size, &bytes, NULL) && bytes == size;
    CloseHandle(file);
    BYTE digest[32];
    if (!ok || BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0, contents, size, digest, sizeof(digest)) < 0)
        return FALSE;
    for (unsigned index = 0; index < sizeof(digest); ++index)
        if (digest[index] != expected[index])
            return FALSE;
    return TRUE;
}

static BOOL server(const WCHAR *subkey)
{
    DWORD bytes = sizeof(paths);
    return RegGetValueW(HKEY_CLASSES_ROOT, subkey, NULL, RRF_RT_REG_SZ, NULL, paths, &bytes) == ERROR_SUCCESS &&
           lstrcmpiW(paths, L"C:\\Windows\\System32\\WinQcomIrisMft.dll") == 0;
}

static BOOL exists(const WCHAR *subkey)
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, subkey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return FALSE;
    RegCloseKey(key);
    return TRUE;
}

static __declspec(noinline) void observe(void)
{
    print("muyu SM8635 / QcomIris 2.6.1.0 / read-only preflight\r\n");
    UINT length = GetWindowsDirectoryW(paths, ARRAYSIZE(paths));
    BOOL target = length > 0 && length < ARRAYSIZE(paths) && lstrcmpiW(paths, L"C:\\Windows") == 0;
    result("WindowsAtFixedRoot", target);
    if (target) {
        result("StockFirmwareSHA256",
               match(L"C:\\Windows\\System32\\drivers\\WinUkeFw\\fw_video\\vpu30_2v.mbn",
                     firmware_hash, firmware_size));
        result("NativeMftSHA256", match(L"C:\\Windows\\System32\\WinQcomIrisMft.dll", mft_hash, mft_size));
        DWORD flags = GetFileAttributesW(L"C:\\Windows\\System32\\mfplat.dll");
        result("MFPlatFile", flags != INVALID_FILE_ATTRIBUTES && !(flags & FILE_ATTRIBUTE_DIRECTORY));
    } else {
        print("FixedPathChecks=skipped (will not inspect another Windows volume)\r\n");
    }
    CONFIGRET status = CM_Get_Device_Interface_ListW(&arbiter, NULL, paths, ARRAYSIZE(paths),
                                                      CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    result("LiveArbiterInterface", status == CR_SUCCESS && paths[0] != 0);
    diagnostic("ArbReady", L"ArbReady", 1, 1, TRUE);
    diagnostic("CmdDbArcBound", L"CmdDbArcBound", 2, MAXDWORD, TRUE);
    diagnostic("CmdDbBcmBound", L"CmdDbBcmBound", 2, MAXDWORD, TRUE);
    diagnostic("SmmuNumSmrs", L"SmmuNumSmrs", 2, 128, TRUE);
    diagnostic("SmmuNumCbs", L"SmmuNumCbs", 2, 128, TRUE);
    diagnostic("SmmuCbBaseOff", L"SmmuCbBaseOff", 0x2000, 0xff000, TRUE);
    diagnostic("SmmuQuarantinedCbs", L"SmmuQuarantinedCbs", 0, 0, FALSE);
    result("IrisDosLink", QueryDosDeviceW(L"QcomIris", paths, ARRAYSIZE(paths)) != 0 ||
                          QueryDosDeviceW(L"WinQcomIris", paths, ARRAYSIZE(paths)) != 0);
    result("DecoderComServer", server(L"CLSID\\" DECODER L"\\InprocServer32"));
    result("EncoderComServer", server(L"CLSID\\" ENCODER L"\\InprocServer32"));
    result("DecoderCategory", exists(CATEGORIES L"{D6C02D4B-6833-45B4-971A-05A4B04BAB91}\\" DECODER));
    result("EncoderCategory", exists(CATEGORIES L"{F79EAC7D-E545-4387-BDEE-D647D7BDE42A}\\" ENCODER));
    print("PasAuthentication=untested SmmuOwnership=untested Decode=untested Encode=untested\r\n");
    print(missing ? "Preflight=incomplete\r\n" : "Preflight=observations-only\r\n");
    ExitProcess(missing ? 3 : 0);
}

void __cdecl __security_init_cookie(void);

void VpuCheck(void)
{
    __security_init_cookie();
    observe();
}
