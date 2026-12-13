#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <cfgmgr32.h>
#include "power.h"
#include "rails.h"
#include "backlight.h"
#ifdef MUYU_ADSP_STATUS
#define UKE_BASIC_TYPES_DEFINED
#include <uke/adsp_ioctl.h>
#endif

static void Print(const char *format, DWORD first, DWORD second, DWORD third, DWORD fourth)
{
    static char text[320];
    DWORD_PTR arguments[] = {first, second, third, fourth};
    DWORD size = FormatMessageA(FORMAT_MESSAGE_FROM_STRING | FORMAT_MESSAGE_ARGUMENT_ARRAY,
        format, 0, 0, text, sizeof(text), (va_list *)arguments);
    DWORD written;
    if (size) WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, size, &written, NULL);
}

static DWORD Query(PCWSTR path, DWORD code, void *result, DWORD length)
{
    HANDLE handle = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (handle == INVALID_HANDLE_VALUE) return GetLastError();
    DWORD bytes = 0;
    DWORD error = DeviceIoControl(handle, code, NULL, 0, result, length, &bytes, NULL)
        ? (bytes == length ? ERROR_SUCCESS : ERROR_BAD_LENGTH) : GetLastError();
    CloseHandle(handle);
    return error;
}

static DWORD ReadMonitor(const GUID *id, DWORD code, void *result, DWORD length)
{
    static WCHAR paths[1024];
    CONFIGRET status = CM_Get_Device_Interface_ListW((LPGUID)id, NULL, paths, ARRAYSIZE(paths),
        CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (status != CR_SUCCESS) return CM_MapCrToWin32Err(status, ERROR_GEN_FAILURE);
    if (!paths[0]) return ERROR_NOT_FOUND;
    if (paths[lstrlenW(paths) + 1]) return ERROR_DUP_NAME;
    DWORD error = Query(paths, code, result, length);
    if (!error && *(const ULONG *)result != 1) return ERROR_REVISION_MISMATCH;
    return error;
}

void ReportEntry(void)
{
    static const GUID powerId = MUYU_POWER_INTERFACE;
    static const GUID lightId = MUYU_BACKLIGHT_INTERFACE;
    static MUYU_POWER power;
    static MUYU_BACKLIGHT light;
    DWORD missing = 0;
    DWORD error;
    for (unsigned attempt = 0; ; ++attempt) {
        error = ReadMonitor(&powerId, IOCTL_MUYU_POWER_QUERY, &power, sizeof(power));
        if (attempt == 10 || (error != ERROR_NOT_READY && error != ERROR_NOT_FOUND)) break;
        Sleep(50);
    }
    if (error) {
        Print("PMIC unavailable (Win32 %1!u!)%n", error, 0, 0, 0);
        missing |= 3;
    } else {
        Print("PMIC sample %1!u! blocked mask 0x%2!02X!%n", power.sequence, power.blockedChannels, 0, 0);
        if (power.bclValid) {
            Print("BCL %1!u! mV, %2!d! mA, ADC 0x%3!04X!/0x%4!04X!%n",
                  power.bcl.millivolts, (DWORD)power.bcl.milliamps, power.bcl.rawVoltage, power.bcl.rawCurrent);
        } else {
            Print("BCL unavailable%n", 0, 0, 0, 0);
            missing |= 1;
        }
        if (power.portValid) {
            Print("Type-C attached=%1!u! VBUS=%2!u! Rp=0x%3!02X! misc=0x%4!02X!%n",
                  power.port.attached, power.port.vbusDetected, power.port.sinkRp, power.port.misc);
        } else {
            Print("Type-C unavailable%n", 0, 0, 0, 0);
            missing |= 2;
        }
    }
    static MUYU_RAIL_SNAPSHOT supplies;
    error = ReadMonitor(&powerId, IOCTL_MUYU_RAILS_QUERY, &supplies, sizeof(supplies));
    if (error) {
        Print("Rail snapshot unavailable (Win32 %1!u!)%n", error, 0, 0, 0);
    } else {
        for (unsigned index = 0; index < MuyuRailCount; ++index) {
            const MUYU_RAIL_SAMPLE *sample = &supplies.sample[index];
            Print("S%1!u!B sample=%2!u! PPID=0x%3!03X! result=%4!u!%n",
                  index + 1, supplies.sequence, sample->ppid, supplies.result[index]);
            if (supplies.result[index] != MuyuRailStable) continue;
            Print("  ready=%1!u! mode=0x%2!02X! enable=0x%3!02X! valid=%4!u!%n",
                  sample->vregOk, sample->modeControl, sample->enableControl, sample->runningValid);
            Print("  programmed=%1!u! mV matches AP=%2!u! RF=%3!u!%n", sample->programmed.rawMv,
                  sample->programmed.matchesApInit, sample->programmed.matchesRfUp, 0);
            if (sample->vregOk)
                Print("  running=%1!u! mV matches AP=%2!u! RF=%3!u!%n", sample->running.rawMv,
                      sample->running.matchesApInit, sample->running.matchesRfUp, 0);
        }
    }
    error = ReadMonitor(&lightId, IOCTL_MUYU_BACKLIGHT_QUERY, &light, sizeof(light));
    if (error) {
        Print("KTZ8866 pair unavailable (Win32 %1!u!)%n", error, 0, 0, 0);
        missing |= 4;
    } else {
        Print("KTZ8866 I2C0 DAC=%1!u! enable=%2!u!, IC12 DAC=%3!u! enable=%4!u!%n",
              light.light[0].dac, light.light[0].enabled, light.light[1].dac, light.light[1].enabled);
    }
#ifdef MUYU_ADSP_STATUS
    static UKE_ADSP_STATUS status;
    error = Query(UKE_ADSP_USER_PATH_W, IOCTL_UKE_ADSP_GET_STATUS, &status, sizeof(status));
    if (error) {
        Print("UkeAdsp GET_STATUS unavailable (Win32 %1!u!)%n", error, 0, 0, 0);
    } else {
        Print("UkeAdsp stage=%1!u! error=0x%2!X! GLINK=%3!u! PMIC channel bit=%4!u!%n",
              status.Stage, status.LastError, status.GlinkVersionAgreed,
              (status.ChannelUpMask >> UKE_ADSP_CH_PMIC_RTR) & 1);
    }
#endif
    Print("Battery percentage and charging state unknown. No PMIC GLINK exchange.%n", 0, 0, 0, 0);
    ExitProcess(missing);
}
