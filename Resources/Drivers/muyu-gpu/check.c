#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <d3d11.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "triangle_vs.h"
#include "triangle_ps.h"

typedef HRESULT (WINAPI *CreateFactory)(REFIID, void **);

#ifndef MUYU_HOST_CONTROL
#include <cfgmgr32.h>

static BOOL use_dpu;
static const wchar_t dpu_id[] = L"ACPI\\MYUD0001\\0";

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
            BOOL basic_name = !_wcsicmp(display.DeviceString, L"Microsoft Basic Display Driver") ||
                              !_wcsicmp(display.DeviceString, L"Microsoft Basic Display Adapter");
            BOOL basic = display.DeviceID[0] ? !_wcsicmp(display.DeviceID, L"ROOT\\BasicDisplay") ||
                         !_wcsnicmp(display.DeviceID, L"ROOT\\BasicDisplay\\", 18) : basic_name;
            DWORD dimensions = DM_PELSWIDTH | DM_PELSHEIGHT;
            BOOL dpu = !_wcsicmp(display.DeviceID, L"ACPI\\MYUD0001") || !_wcsicmp(display.DeviceID, dpu_id);
            BOOL native = (use_dpu ? dpu && !basic_name && mode.dmDisplayOrientation == DMDO_DEFAULT &&
                           (mode.dmFields & DM_BITSPERPEL) && mode.dmBitsPerPel == 32 : basic) &&
                          (mode.dmFields & dimensions) == dimensions && mode.dmDisplayOrientation <= DMDO_270 &&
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
    wprintf(L"Native panel mode on %ls unconfirmed\n", use_dpu ? L"MuyuPanel" : L"Microsoft Basic Display");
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
        if (status && status != 4 && status != 11)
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

enum { SurfaceWidth = 257, SurfaceHeight = 113, TriangleLeft = 32, TriangleTop = 8,
       TriangleHeight = 96, TriangleWidth = 2 * TriangleHeight };

typedef enum {
    PerspectiveSpec,
    PerspectiveAdreno735
} PerspectiveProfile;

static PerspectiveProfile perspective_profile;

#ifndef MUYU_HOST_CONTROL
static DWORD preview_pixels[SurfaceHeight][SurfaceWidth];
static BOOL preview_painted;
static BOOL preview_ready;

static void save_preview(void)
{
    BITMAPFILEHEADER header = {0};
    BITMAPINFOHEADER info = {0};
    header.bfType = 0x4d42;
    header.bfOffBits = sizeof(header) + sizeof(info);
    header.bfSize = header.bfOffBits + sizeof(preview_pixels);
    info.biSize = sizeof(info);
    info.biWidth = SurfaceWidth;
    info.biHeight = -SurfaceHeight;
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biSizeImage = sizeof(preview_pixels);
    FILE *file = fopen("X:\\muyu-gpu.bmp", "wb");
    BOOL saved = FALSE;
    if (file) {
        saved = fwrite(&header, sizeof(header), 1, file) == 1 &&
                fwrite(&info, sizeof(info), 1, file) == 1 &&
                fwrite(preview_pixels, sizeof(preview_pixels), 1, file) == 1;
        if (fclose(file)) saved = FALSE;
        if (!saved) DeleteFileW(L"X:\\muyu-gpu.bmp");
    }
    wprintf(L"GPU readback BMP saved=%d\n", saved);
}

static BOOL desktop_matches(HWND window, int scale)
{
    static const POINT samples[] = {{40, 12}, {192, 16}, {36, 92}, {80, 60}, {12, 96}, {220, 16}};
    POINT origin = {0};
    if (!IsWindowVisible(window) || !ClientToScreen(window, &origin)) return FALSE;
    HDC desktop = GetDC(NULL);
    if (!desktop) return FALSE;
    unsigned matches = 0;
    for (unsigned index = 0; index < _countof(samples); ++index) {
        POINT point = samples[index];
        COLORREF color = GetPixel(desktop, origin.x + point.x * scale + scale / 2,
                                 origin.y + point.y * scale + scale / 2);
        DWORD expected = preview_pixels[point.y][point.x];
        if (color != CLR_INVALID && color == RGB(expected >> 16, expected >> 8, expected))
            ++matches;
        else
            wprintf(L"Desktop pixel %ld,%ld expected BGRX=%08lx got COLORREF=%08lx\n",
                    point.x, point.y, expected, color);
    }
    ReleaseDC(NULL, desktop);
    wprintf(L"%ls desktop samples=%u/%u\n", use_dpu ? L"MuyuPanel" : L"BasicDisplay",
            matches, (unsigned)_countof(samples));
    return matches == _countof(samples);
}

static LRESULT CALLBACK preview_proc(HWND window, UINT message, WPARAM param, LPARAM data)
{
    if (message == WM_PAINT) {
        PAINTSTRUCT paint;
        RECT area;
        BITMAPINFO bitmap = {0};
        bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bitmap.bmiHeader.biWidth = SurfaceWidth;
        bitmap.bmiHeader.biHeight = -SurfaceHeight;
        bitmap.bmiHeader.biPlanes = 1;
        bitmap.bmiHeader.biBitCount = 32;
        bitmap.bmiHeader.biCompression = BI_RGB;
        preview_painted = FALSE;
        HDC canvas = BeginPaint(window, &paint);
        if (canvas && GetClientRect(window, &area)) {
            int lines = StretchDIBits(canvas, 0, 0, area.right, area.bottom, 0, 0,
                                      SurfaceWidth, SurfaceHeight, preview_pixels,
                                      &bitmap, DIB_RGB_COLORS, SRCCOPY);
            preview_painted = lines > 0;
        }
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, param, data);
}

static BOOL show_preview(void)
{
    WNDCLASSW preview = {0};
    preview.lpfnWndProc = preview_proc;
    preview.hInstance = GetModuleHandleW(NULL);
    preview.lpszClassName = L"MuyuAdrenoPreview";
    if (!RegisterClassW(&preview)) return FALSE;
    int width = GetSystemMetrics(SM_CXSCREEN);
    int height = GetSystemMetrics(SM_CYSCREEN);
    int scale = min(width / SurfaceWidth, height / SurfaceHeight) * 3 / 4;
    if (scale < 1) {
        UnregisterClassW(preview.lpszClassName, preview.hInstance);
        return FALSE;
    }
    int image_width = SurfaceWidth * scale, image_height = SurfaceHeight * scale;
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                  preview.lpszClassName, L"", WS_POPUP,
                                  (width - image_width) / 2, (height - image_height) / 2,
                                  image_width, image_height, NULL, NULL, preview.hInstance, NULL);
    preview_painted = FALSE;
    unsigned attempts = 0, matches = 0;
    BOOL complete = FALSE;
    if (window) {
        ShowWindow(window, SW_SHOWNOACTIVATE);
        UpdateWindow(window);
        ULONGLONG start = GetTickCount64();
        while (GetTickCount64() - start < 3000 && IsWindow(window)) {
            if (attempts < 2 && GetTickCount64() - start >= 1000 * (attempts + 1)) {
                ++attempts;
                if (preview_painted && desktop_matches(window, scale)) ++matches;
            }
            MSG event;
            if (PeekMessageW(&event, window, 0, 0, PM_REMOVE))
                DispatchMessageW(&event);
            else
                MsgWaitForMultipleObjects(0, NULL, FALSE, 50, QS_ALLINPUT);
        }
        if (IsWindow(window)) {
            complete = TRUE;
            DestroyWindow(window);
        }
    }
    UnregisterClassW(preview.lpszClassName, preview.hInstance);
    wprintf(use_dpu ? L"MuyuPanel GDI preview painted=%d size=%dx%d desktop=%u/2 complete=%d (physical output unconfirmed)\n" :
            L"BasicDisplay GDI preview painted=%d size=%dx%d desktop=%u/2 complete=%d (physical output unconfirmed)\n",
            preview_painted, image_width, image_height, matches, complete);
    return preview_painted && complete && matches == 2;
}
#endif

static HRESULT draw_triangle(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11RenderTargetView *view)
{
    ID3D11VertexShader *vertex = NULL;
    ID3D11PixelShader *pixel = NULL;
    const D3D11_VIEWPORT viewport = {TriangleLeft, TriangleTop, TriangleWidth, TriangleHeight, 0, 1};
    wprintf(L"Drawing offscreen triangle VS/PS 5.0\n");
    fflush(stdout);
    HRESULT status = ID3D11Device_CreateVertexShader(device, triangle_vs, sizeof(triangle_vs), NULL, &vertex);
    if (FAILED(status)) {
        wprintf(L"CreateVertexShader failed %08lx\n", (DWORD)status);
        return status;
    }
    status = ID3D11Device_CreatePixelShader(device, triangle_ps, sizeof(triangle_ps), NULL, &pixel);
    if (SUCCEEDED(status)) {
        ID3D11DeviceContext_OMSetRenderTargets(context, 1, &view, NULL);
        ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
        ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(context, vertex, NULL, 0);
        ID3D11DeviceContext_PSSetShader(context, pixel, NULL, 0);
        ID3D11DeviceContext_Draw(context, 3, 0);
        ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, NULL);
        ID3D11DeviceContext_VSSetShader(context, NULL, NULL, 0);
        ID3D11DeviceContext_PSSetShader(context, NULL, NULL, 0);
        ID3D11PixelShader_Release(pixel);
    } else {
        wprintf(L"CreatePixelShader failed %08lx\n", (DWORD)status);
    }
    ID3D11VertexShader_Release(vertex);
    return status;
}

static DWORD triangle_color(UINT column, UINT row, PerspectiveProfile profile)
{
    if (column < TriangleLeft || row < TriangleTop) return 0;
    UINT horizontal = 2 * (column - TriangleLeft) + 1;
    UINT vertical = 2 * (2 * (row - TriangleTop) + 1);
    if (horizontal + vertical >= 2 * TriangleWidth) return 0;
    UINT remaining = 2 * TriangleWidth - horizontal - vertical;
    UINT red = (profile == PerspectiveAdreno735 ? 6 : 4) * remaining;
    UINT green = (profile == PerspectiveAdreno735 ? 3 : 2) * horizontal;
    UINT blue = (profile == PerspectiveAdreno735 ? 2 : 1) * vertical;
    UINT total = red + green + blue;
    return 0xff000000u | ((255 * red + total / 2) / total) |
           (((255 * green + total / 2) / total) << 8) | (((255 * blue + total / 2) / total) << 16);
}

typedef struct {
    UINT peak, squared[3], above_one, invalid;
} ColorErrors;

static BOOL check_rgb(DWORD actual, DWORD expected, ColorErrors *errors)
{
    if ((actual >> 24) != (expected >> 24)) return FALSE;
    UINT peak = 0;
    for (UINT shift = 0; shift < 24; shift += 8) {
        int delta = (int)((actual >> shift) & 255) - (int)((expected >> shift) & 255);
        errors->squared[shift / 8] += delta * delta;
        if (delta < 0) delta = -delta;
        if ((UINT)delta > peak) peak = delta;
    }
    if (peak > errors->peak) errors->peak = peak;
    if (peak > 1) ++errors->above_one;
    return peak <= 2;
}

static HRESULT check_surface(ID3D11Device *device, ID3D11DeviceContext *context)
{
    ID3D11Texture2D *target = NULL;
    ID3D11Texture2D *copy = NULL;
    ID3D11RenderTargetView *view = NULL;
    D3D11_TEXTURE2D_DESC desc = {0};
#ifndef MUYU_HOST_CONTROL
    preview_ready = FALSE;
#endif
    desc.Width = SurfaceWidth;
    desc.Height = SurfaceHeight;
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
    for (unsigned pass = 0; pass <= 4; ++pass) {
        const BOOL draw = pass == 4;
        const DWORD clear = pass < 3 ? (0xff000000u | (255u << (pass * 8))) : 0;
        UINT covered = 0;
        ColorErrors errors = {0};
        D3D11_MAPPED_SUBRESOURCE mapped = {0};
        if (draw) {
            status = draw_triangle(device, context, view);
            if (FAILED(status)) goto finish;
        } else {
            const float color[4] = {pass == 0, pass == 1, pass == 2, pass != 3};
            ID3D11DeviceContext_ClearRenderTargetView(context, view, color);
        }
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)copy, (ID3D11Resource *)target);
        status = ID3D11DeviceContext_Map(context, (ID3D11Resource *)copy, 0, D3D11_MAP_READ, 0, &mapped);
        if (FAILED(status)) {
            wprintf(L"Map pass %u failed %08lx\n", pass, (DWORD)status);
            goto finish;
        }
        if (!mapped.pData || mapped.RowPitch < desc.Width * sizeof(DWORD)) status = E_UNEXPECTED;
        for (UINT row = 0; SUCCEEDED(status) && row < desc.Height; ++row) {
            const DWORD *pixels = (const DWORD *)((BYTE *)mapped.pData + (size_t)row * mapped.RowPitch);
            for (UINT column = 0; column < desc.Width; ++column) {
                DWORD expected = draw ? triangle_color(column, row, perspective_profile) : clear;
                if (draw && expected) ++covered;
                if (pixels[column] != expected && !(draw && expected && check_rgb(pixels[column], expected, &errors))) {
                    if (++errors.invalid <= 3)
                        wprintf(L"Mismatch at %u,%u expected %08lx got %08lx\n", column, row, expected, pixels[column]);
                }
#ifndef MUYU_HOST_CONTROL
                if (draw) {
                    DWORD rgba = pixels[column];
                    preview_pixels[row][column] = ((rgba & 255) << 16) | (rgba & 0xff00) | ((rgba >> 16) & 255);
                }
#endif
            }
        }
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)copy, 0);
        if (FAILED(status)) goto finish;
        if (draw) {
#ifndef MUYU_HOST_CONTROL
            preview_ready = TRUE;
#endif
            wprintf(L"Triangle peak=%u aboveOne=%u invalid=%u sumSquaredRGB=%u,%u,%u samples=%u\n",
                    errors.peak, errors.above_one, errors.invalid, errors.squared[0], errors.squared[1],
                    errors.squared[2], covered);
            if (covered != TriangleWidth * TriangleHeight / 2) {
                status = E_UNEXPECTED;
                goto finish;
            }
            if (errors.invalid || errors.squared[0] > covered || errors.squared[1] > covered ||
                errors.squared[2] > covered) {
                status = E_FAIL;
                goto finish;
            }
            wprintf(L"Verified %ux%u perspective triangle covered=%u background=%u\n",
                    desc.Width, desc.Height, covered, desc.Width * desc.Height - covered);
        } else if (errors.invalid) {
            status = E_FAIL;
            goto finish;
        } else {
            wprintf(L"Verified %ux%u RGBA %08lx\n", desc.Width, desc.Height, clear);
        }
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
    SetProcessDPIAware();
    if (argc == 2 && !strcmp(argv[1], "--panel"))
        return check_panel() ? 0 : 4;
    if (argc == 2 && !strcmp(argv[1], "--session"))
        return test_session();
    if (argc == 2 && !strcmp(argv[1], "--dpu-session")) {
        if (!running(device_state(dpu_id), L"MuyuPanel") || !running(device_state(gpu_id), L"Adreno735"))
            return 4;
        return (int)run_tool(L"X:\\Muyu\\Graphics\\muyu-gpu.exe", L"--dpu", 20000, TRUE);
    }
    use_dpu = argc == 2 && !strcmp(argv[1], "--dpu");
    if (use_dpu) {
        if (!running(device_state(dpu_id), L"MuyuPanel") || !running(device_state(gpu_id), L"Adreno735") ||
            !check_panel()) return 4;
    } else if (argc != 1)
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
    BOOL preview = TRUE;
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
            wcsstr(info.Description, L"Adreno") && wcsstr(info.Description, L"735")) {
            perspective_profile = PerspectiveAdreno735;
            break;
        }
        IDXGIAdapter1_Release(adapter);
        adapter = NULL;
    }
#endif
    status = create_device((IDXGIAdapter *)adapter, type, NULL, 0, requested, 1, D3D11_SDK_VERSION,
                           &device, &level, &context);
    if (FAILED(status)) goto finish;
    wprintf(L"Feature level %04x\n", level);
    wprintf(L"Triangle perspective profile=%ls\n",
            perspective_profile == PerspectiveAdreno735 ? L"Adreno735" : L"spec");
    status = check_surface(device, context);
#ifndef MUYU_HOST_CONTROL
    if (preview_ready) {
        save_preview();
        panel = check_panel();
        if (panel) {
            preview = show_preview();
            panel = check_panel();
        }
        if (use_dpu)
            panel = panel && running(device_state(dpu_id), L"MuyuPanel") && running(device_state(gpu_id), L"Adreno735");
        wprintf(use_dpu ? L"MuyuPanel native mode %ls\n" : L"BasicDisplay native mode %ls\n",
                panel ? L"PASS" : L"UNCONFIRMED");
        HRESULT removed = ID3D11Device_GetDeviceRemovedReason(device);
        if (FAILED(removed)) status = removed;
    }
#endif
finish:
    if (context) ID3D11DeviceContext_Release(context);
    if (device) ID3D11Device_Release(device);
    if (adapter) IDXGIAdapter1_Release(adapter);
    if (factory) IDXGIFactory1_Release(factory);
    wprintf(L"D3D11 %ls HRESULT=%08lx\n", SUCCEEDED(status) ? L"PASS" : L"FAIL", (DWORD)status);
    return FAILED(status) ? 1 : !panel ? 4 : preview ? 0 : 11;
}
