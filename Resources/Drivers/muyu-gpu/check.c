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
