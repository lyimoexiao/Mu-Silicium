#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <d3d11.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

typedef HRESULT (WINAPI *CreateFactory)(REFIID, void **);

#ifndef MUYU_HOST_CONTROL
#include <cfgmgr32.h>

static BOOL check_panel(void)
{
    DISPLAY_DEVICEW last = {0};
    DWORD orientation = DMDO_DEFAULT, frequency = 0;
    const DWORD required = DISPLAY_DEVICE_PRIMARY_DEVICE | DISPLAY_DEVICE_ATTACHED_TO_DESKTOP;
    unsigned stable = 0;
    for (unsigned attempt = 0; attempt < 21; ++attempt) {
        DISPLAY_DEVICEW display = {0};
        DEVMODEW mode = {0};
        display.cb = sizeof(display);
        mode.dmSize = sizeof(mode);
        BOOL primary = FALSE;
        for (DWORD index = 0; EnumDisplayDevicesW(NULL, index, &display, 0); ++index) {
            if ((display.StateFlags & required) == required &&
                !(display.StateFlags & (DISPLAY_DEVICE_MIRRORING_DRIVER | DISPLAY_DEVICE_REMOTE))) {
                primary = TRUE;
                break;
            }
        }
        if (primary && display.DeviceName[0] && EnumDisplaySettingsW(display.DeviceName, ENUM_CURRENT_SETTINGS, &mode)) {
            BOOL rotated = mode.dmDisplayOrientation == DMDO_90 || mode.dmDisplayOrientation == DMDO_270;
            BOOL basic = !_wcsicmp(display.DeviceString, L"Microsoft Basic Display Driver") ||
                         !_wcsicmp(display.DeviceString, L"Microsoft Basic Display Adapter") ||
                         !_wcsicmp(display.DeviceID, L"ROOT\\BasicDisplay") ||
                         !_wcsnicmp(display.DeviceID, L"ROOT\\BasicDisplay\\", 18);
            DWORD dimensions = DM_PELSWIDTH | DM_PELSHEIGHT;
            BOOL native = basic && (mode.dmFields & dimensions) == dimensions && mode.dmDisplayOrientation <= DMDO_270 &&
                          mode.dmPelsWidth == (rotated ? 2136u : 3200u) &&
                          mode.dmPelsHeight == (rotated ? 3200u : 2136u);
            wprintf(L"Panel %ls adapter=%ls id=%ls %lux%lu %luHz orientation=%lu basic=%d elapsed=%ums\n",
                    display.DeviceName, display.DeviceString, display.DeviceID, mode.dmPelsWidth, mode.dmPelsHeight,
                    mode.dmDisplayFrequency, mode.dmDisplayOrientation, basic, attempt * 250);
            if (wcscmp(last.DeviceName, display.DeviceName) || wcscmp(last.DeviceID, display.DeviceID) ||
                wcscmp(last.DeviceString, display.DeviceString) || orientation != mode.dmDisplayOrientation ||
                frequency != mode.dmDisplayFrequency)
                stable = 0;
            last = display;
            orientation = mode.dmDisplayOrientation;
            frequency = mode.dmDisplayFrequency;
            stable = native ? stable + 1 : 0;
            if (stable == 3)
                return TRUE;
        } else {
            wprintf(L"Panel primary=%d mode unavailable elapsed=%ums\n", primary, attempt * 250);
            stable = 0;
        }
        if (attempt < 20)
            Sleep(250);
    }
    wprintf(L"Native panel mode on Microsoft Basic Display unconfirmed\n");
    return FALSE;
}

typedef struct {
    BOOL valid;
    ULONG flags;
    ULONG problem;
    wchar_t service[64];
} DeviceState;

static const wchar_t gpu_id[] = L"ACPI\\MYUG0735\\0";
static const wchar_t panel_id[] = L"ROOT\\BasicDisplay\\0000";

static DeviceState device_state(const wchar_t *id)
{
    DeviceState state = {0};
    DEVINST node;
    wchar_t instance[MAX_DEVICE_ID_LEN];
    wcscpy(instance, id);
    CONFIGRET result = CM_Locate_DevNodeW(&node, instance, CM_LOCATE_DEVNODE_NORMAL);
    if (result == CR_SUCCESS)
        result = CM_Get_DevNode_Status(&state.flags, &state.problem, node, 0);
    if (result == CR_SUCCESS) {
        ULONG size = sizeof(state.service), type = 0;
        result = CM_Get_DevNode_Registry_PropertyW(node, CM_DRP_SERVICE, &type, state.service, &size, 0);
        if (result == CR_NO_SUCH_VALUE) {
            state.service[0] = 0;
            state.valid = TRUE;
        } else {
            state.valid = result == CR_SUCCESS && type == REG_SZ && size <= sizeof(state.service);
            state.service[_countof(state.service) - 1] = 0;
        }
    }
    wprintf(L"[%llu ms] %ls valid=%d cr=%lu service=%ls flags=%08lx problem=%lu\n",
            GetTickCount64(), id, state.valid, result, state.service, state.flags, state.problem);
    return state;
}

static BOOL running(DeviceState state, const wchar_t *service)
{
    return state.valid && !_wcsicmp(state.service, service) && !state.problem &&
           (state.flags & (DN_STARTED | DN_HAS_PROBLEM)) == DN_STARTED;
}

static DWORD run_tool(const wchar_t *path, const wchar_t *args, DWORD timeout, BOOL probe)
{
    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION process = {0};
    wchar_t command[512];
    startup.cb = sizeof(startup);
    swprintf(command, _countof(command), L"\"%ls\" %ls", path, args);
    wprintf(L"Starting %ls\n", command);
    fflush(stdout);
    if (!CreateProcessW(path, command, NULL, NULL, TRUE, 0, NULL, L"X:\\Windows\\System32", &startup, &process)) {
        wprintf(L"CreateProcess failed %lu\n", GetLastError());
        return ERROR_PROCESS_ABORTED;
    }
    CloseHandle(process.hThread);
    DWORD code = ERROR_TIMEOUT;
    if (WaitForSingleObject(process.hProcess, timeout) == WAIT_OBJECT_0) {
        if (!GetExitCodeProcess(process.hProcess, &code))
            code = ERROR_PROCESS_ABORTED;
    } else if (probe) {
        TerminateProcess(process.hProcess, ERROR_TIMEOUT);
        WaitForSingleObject(process.hProcess, 2000);
    }
    CloseHandle(process.hProcess);
    wprintf(L"%ls returned %lu\n", path, code);
    fflush(stdout);
    return code;
}

static BOOL recover_panel(void)
{
    const wchar_t *pnp = L"X:\\Windows\\System32\\pnputil.exe";
    DeviceState gpu = device_state(gpu_id);
    if (!gpu.valid || _wcsicmp(gpu.service, L"Adreno735"))
        return FALSE;
    DWORD status = run_tool(pnp, L"/disable-device ACPI\\MYUG0735\\0", 10000, FALSE);
    if (check_panel())
        return TRUE;
    gpu = device_state(gpu_id);
    DeviceState panel = device_state(panel_id);
    if (status || !gpu.valid || _wcsicmp(gpu.service, L"Adreno735") ||
        (gpu.flags & DN_STARTED) || gpu.problem != CM_PROB_DISABLED ||
        !panel.valid || _wcsicmp(panel.service, L"BasicDisplay") || panel.problem == CM_PROB_DISABLED)
        return FALSE;
    run_tool(pnp, L"/restart-device ROOT\\BasicDisplay\\0000", 10000, FALSE);
    return check_panel();
}

static DWORD load_render_driver(void)
{
    const wchar_t *name = L"DisableAutoAcpiPostDeivce";
    HKEY graphics;
    LSTATUS result = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers",
                                   0, KEY_QUERY_VALUE | KEY_SET_VALUE, &graphics);
    if (result) {
        wprintf(L"GraphicsDrivers unavailable %ld\n", result);
        return ERROR_ACCESS_DENIED;
    }
    DWORD previous = 0, bytes = sizeof(previous), enabled = 1;
    result = RegGetValueW(graphics, NULL, name, RRF_RT_REG_DWORD, NULL, &previous, &bytes);
    BOOL missing = result == ERROR_FILE_NOT_FOUND;
    if ((!missing && (result || bytes != sizeof(previous))) || previous > 1) {
        wprintf(L"Unexpected %ls state %ld\n", name, result);
        RegCloseKey(graphics);
        return ERROR_INVALID_DATA;
    }
    wprintf(L"%ls prior=%ls\n", name, missing ? L"absent" : previous ? L"1" : L"0");
    if (!previous && RegSetValueExW(graphics, name, 0, REG_DWORD, (BYTE *)&enabled, sizeof(enabled))) {
        wprintf(L"Cannot guard ACPI POST selection\n");
        RegCloseKey(graphics);
        return ERROR_ACCESS_DENIED;
    }
    DWORD readback = 0, status = ERROR_INVALID_DATA;
    bytes = sizeof(readback);
    if (!RegGetValueW(graphics, NULL, name, RRF_RT_REG_DWORD, NULL, &readback, &bytes) &&
        bytes == sizeof(readback) && readback == enabled) {
        wprintf(L"ACPI automatic POST selection disabled for driver load\n");
        status = run_tool(L"X:\\Windows\\System32\\drvload.exe",
                          L"X:\\Muyu\\Graphics\\Adreno735\\Adreno735.inf", 30000, FALSE);
    }
    if (!previous) {
        result = missing ? RegDeleteValueW(graphics, name) :
                 RegSetValueExW(graphics, name, 0, REG_DWORD, (BYTE *)&previous, sizeof(previous));
        wprintf(L"Restore %ls result=%ld\n", name, result);
        if (result && !status)
            status = ERROR_WRITE_FAULT;
    }
    RegCloseKey(graphics);
    return status;
}

static int test_session(void)
{
    SYSTEM_INFO system;
    wchar_t directory[MAX_PATH];
    HKEY key;
    GetNativeSystemInfo(&system);
    UINT length = GetWindowsDirectoryW(directory, _countof(directory));
    if (system.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_ARM64 || !length || length >= _countof(directory) ||
        _wcsicmp(directory, L"X:\\Windows") ||
        RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\MiniNT", 0, KEY_READ, &key))
        return 2;
    RegCloseKey(key);
    DeviceState gpu = device_state(gpu_id);
    DeviceState panel = device_state(panel_id);
    device_state(L"ROOT\\BasicRender\\0000");
    if (!gpu.valid || *gpu.service || (gpu.flags & DN_STARTED) || gpu.problem != CM_PROB_FAILED_INSTALL ||
        !running(panel, L"BasicDisplay") || !check_panel()) {
        wprintf(L"Unexpected initial PnP or panel state. Skipping driver load.\n");
        return 4;
    }
    DWORD status = load_render_driver();
    if (status == ERROR_TIMEOUT) {
        wprintf(L"Install timeout. No concurrent PnP operations. Restart PE.\n");
        return 8;
    }
    if (status)
        status = 9;
    BOOL native = check_panel();
    gpu = device_state(gpu_id);
    panel = device_state(panel_id);
    device_state(L"ROOT\\BasicRender\\0000");
    if (!status && (!running(gpu, L"Adreno735") || !running(panel, L"BasicDisplay")))
        status = 6;
    if (!status && native) {
        status = run_tool(L"X:\\Muyu\\Graphics\\muyu-gpu.exe", L"", 20000, TRUE);
        if (status && status != 4)
            status = 10;
        native = check_panel();
        gpu = device_state(gpu_id);
        panel = device_state(panel_id);
        if (!status && (!running(gpu, L"Adreno735") || !running(panel, L"BasicDisplay")))
            status = 6;
    }
    if (!native) {
        wprintf(L"Primary display lost, status=%lu. Attempting recovery.\n", status);
        fflush(stdout);
        BOOL restored = recover_panel();
        wprintf(L"Basic display recovery %ls\n", restored ? L"native mode detected" : L"unconfirmed");
        return restored ? 5 : 7;
    }
    return (int)status;
}
#endif

static HRESULT check_surface(ID3D11Device *device, ID3D11DeviceContext *context)
{
    ID3D11Texture2D *target = NULL;
    ID3D11Texture2D *copy = NULL;
    ID3D11RenderTargetView *view = NULL;
    D3D11_TEXTURE2D_DESC desc = {0};
    desc.Width = 257;
    desc.Height = 113;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    HRESULT status = ID3D11Device_CreateTexture2D(device, &desc, NULL, &target);
    if (FAILED(status)) goto finish;
    status = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &view);
    if (FAILED(status)) goto finish;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    status = ID3D11Device_CreateTexture2D(device, &desc, NULL, &copy);
    if (FAILED(status)) goto finish;
    for (unsigned pass = 0; pass < 4; ++pass) {
        const float color[4] = {pass == 0, pass == 1, pass == 2, pass != 3};
        const DWORD expected = pass == 3 ? 0 : (0xff000000u | (255u << (pass * 8)));
        D3D11_MAPPED_SUBRESOURCE mapped = {0};
        ID3D11DeviceContext_ClearRenderTargetView(context, view, color);
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)copy, (ID3D11Resource *)target);
        status = ID3D11DeviceContext_Map(context, (ID3D11Resource *)copy, 0, D3D11_MAP_READ, 0, &mapped);
        if (FAILED(status)) goto finish;
        if (!mapped.pData || mapped.RowPitch < desc.Width * sizeof(DWORD)) status = E_UNEXPECTED;
        for (UINT row = 0; SUCCEEDED(status) && row < desc.Height; ++row) {
            const DWORD *pixels = (const DWORD *)((BYTE *)mapped.pData + (size_t)row * mapped.RowPitch);
            for (UINT column = 0; column < desc.Width; ++column) {
                if (pixels[column] != expected) {
                    wprintf(L"Mismatch at %u,%u expected %08lx got %08lx\n", column, row, expected, pixels[column]);
                    status = E_FAIL;
                    break;
                }
            }
        }
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)copy, 0);
        if (FAILED(status)) goto finish;
        wprintf(L"Verified %ux%u RGBA %08lx\n", desc.Width, desc.Height, expected);
    }
    status = ID3D11Device_GetDeviceRemovedReason(device);
finish:
    if (copy) ID3D11Texture2D_Release(copy);
    if (view) ID3D11RenderTargetView_Release(view);
    if (target) ID3D11Texture2D_Release(target);
    return status;
}

int main(int argc, char **argv)
{
#ifndef MUYU_HOST_CONTROL
    if (argc == 2 && !strcmp(argv[1], "--panel"))
        return check_panel() ? 0 : 4;
    if (argc == 2 && !strcmp(argv[1], "--session"))
        return test_session();
    if (argc != 1)
        return 2;
#endif
    HMODULE dxgi = LoadLibraryExW(L"dxgi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE runtime = LoadLibraryExW(L"d3d11.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dxgi || !runtime) {
        wprintf(L"Missing System32 DXGI or D3D11 runtime\n");
        return 2;
    }
    CreateFactory create_factory = (CreateFactory)GetProcAddress(dxgi, "CreateDXGIFactory1");
    PFN_D3D11_CREATE_DEVICE create_device = (PFN_D3D11_CREATE_DEVICE)GetProcAddress(runtime, "D3D11CreateDevice");
    if (!create_factory || !create_device) return 2;
    IDXGIFactory1 *factory = NULL;
    IDXGIAdapter1 *adapter = NULL;
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    D3D_FEATURE_LEVEL level = 0;
    BOOL panel = TRUE;
    const D3D_FEATURE_LEVEL requested[] = {D3D_FEATURE_LEVEL_11_0};
    HRESULT status = create_factory(&IID_IDXGIFactory1, (void **)&factory);
    if (FAILED(status)) goto finish;
#ifdef MUYU_HOST_CONTROL
    D3D_DRIVER_TYPE type = D3D_DRIVER_TYPE_WARP;
    wprintf(L"Software control only\n");
#else
    D3D_DRIVER_TYPE type = D3D_DRIVER_TYPE_UNKNOWN;
    for (UINT index = 0; ; ++index) {
        DXGI_ADAPTER_DESC1 info = {0};
        status = IDXGIFactory1_EnumAdapters1(factory, index, &adapter);
        if (FAILED(status)) goto finish;
        status = IDXGIAdapter1_GetDesc1(adapter, &info);
        if (FAILED(status)) goto finish;
        wprintf(L"Adapter %ls vendor=%04x device=%04x flags=%x\n",
                info.Description, info.VendorId, info.DeviceId, info.Flags);
        if (!(info.Flags & (DXGI_ADAPTER_FLAG_SOFTWARE | DXGI_ADAPTER_FLAG_REMOTE)) &&
            wcsstr(info.Description, L"Adreno") && wcsstr(info.Description, L"735")) break;
        IDXGIAdapter1_Release(adapter);
        adapter = NULL;
    }
#endif
    status = create_device((IDXGIAdapter *)adapter, type, NULL, 0, requested, 1, D3D11_SDK_VERSION,
                           &device, &level, &context);
    if (FAILED(status)) goto finish;
    wprintf(L"Feature level %04x\n", level);
    status = check_surface(device, context);
#ifndef MUYU_HOST_CONTROL
    if (SUCCEEDED(status)) {
        panel = check_panel();
        wprintf(L"Native panel %ls\n", panel ? L"PASS" : L"UNCONFIRMED");
        status = ID3D11Device_GetDeviceRemovedReason(device);
    }
#endif
finish:
    if (context) ID3D11DeviceContext_Release(context);
    if (device) ID3D11Device_Release(device);
    if (adapter) IDXGIAdapter1_Release(adapter);
    if (factory) IDXGIFactory1_Release(factory);
    wprintf(L"D3D11 %ls HRESULT=%08lx\n", SUCCEEDED(status) ? L"PASS" : L"FAIL", (DWORD)status);
    return FAILED(status) ? 1 : panel ? 0 : 4;
}
