#include "diagnostics.h"
#include "reports.h"

typedef struct {
    LARGE_INTEGER connection;
    BOOLEAN attempted;
    UCHAR command;
    UCHAR frame[UKE_KBD_I2C_READ_LEN];
} MUYU_KEYBOARD;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MUYU_KEYBOARD, KeyboardContext)
DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD add_keyboard;
static EVT_WDF_DEVICE_PREPARE_HARDWARE prepare;
static EVT_WDF_DEVICE_D0_ENTRY enter;

static NTSTATUS prepare(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(raw);
    MUYU_KEYBOARD *keyboard = KeyboardContext(device);
    ULONG count = WdfCmResourceListGetCount(translated);
    BOOLEAN found = FALSE;
    for (ULONG index = 0; index < count; ++index) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR resource = WdfCmResourceListGetDescriptor(translated, index);
        if (!resource)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        if (resource->Type != CmResourceTypeConnection)
            continue;
        if (found || resource->u.Connection.Class != CM_RESOURCE_CONNECTION_CLASS_SERIAL ||
            resource->u.Connection.Type != CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        keyboard->connection.LowPart = resource->u.Connection.IdLowPart;
        keyboard->connection.HighPart = resource->u.Connection.IdHighPart;
        found = TRUE;
    }
    return found ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

static NTSTATUS read_frame(WDFDEVICE device, MUYU_KEYBOARD *keyboard)
{
    DECLARE_UNICODE_STRING_SIZE(path, RESOURCE_HUB_PATH_CHARS);
    WDFIOTARGET target;
    WDF_IO_TARGET_OPEN_PARAMS open;
    WDF_REQUEST_SEND_OPTIONS options;
    WDF_MEMORY_DESCRIPTOR input;
    SPB_TRANSFER_LIST_AND_ENTRIES(2) transfers;
    ULONG_PTR bytes = 0;
    NTSTATUS status = RESOURCE_HUB_CREATE_PATH_FROM_ID(&path,
        keyboard->connection.LowPart, keyboard->connection.HighPart);
    if (!NT_SUCCESS(status))
        return status;
    status = WdfIoTargetCreate(device, WDF_NO_OBJECT_ATTRIBUTES, &target);
    if (!NT_SUCCESS(status))
        return status;
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&open, &path, GENERIC_READ | GENERIC_WRITE);
    open.ShareAccess = 0;
    status = WdfIoTargetOpen(target, &open);
    if (NT_SUCCESS(status)) {
        keyboard->command = UKE_KBD_I2C_READ_CMD_BYTE;
        SPB_TRANSFER_LIST_INIT(&transfers.List, 2);
        transfers.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
            SpbTransferDirectionToDevice, 0, &keyboard->command, 1);
        transfers.ExtraTransfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
            SpbTransferDirectionFromDevice, 0, keyboard->frame, sizeof(keyboard->frame));
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input, &transfers, sizeof(transfers));
        WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
        WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, WDF_REL_TIMEOUT_IN_MS(500));
        status = WdfIoTargetSendIoctlSynchronously(target, NULL, IOCTL_SPB_EXECUTE_SEQUENCE,
                                                  &input, NULL, &options, &bytes);
        WdfIoTargetClose(target);
        if (NT_SUCCESS(status) && bytes != 1 + sizeof(keyboard->frame))
            status = STATUS_DEVICE_DATA_ERROR;
    }
    WdfObjectDelete(target);
    record(L"Bytes", (ULONG)bytes);
    return status;
}

static NTSTATUS enter(WDFDEVICE device, WDF_POWER_DEVICE_STATE previous)
{
    UNREFERENCED_PARAMETER(previous);
    MUYU_KEYBOARD *keyboard = KeyboardContext(device);
    if (keyboard->attempted)
        return STATUS_SUCCESS;
    keyboard->attempted = TRUE;
    record(L"Bytes", 0);
    record(L"HeaderValid", 0);
    record(L"ReportTypes", 0);
    NTSTATUS status = read_frame(device, keyboard);
    if (NT_SUCCESS(status)) {
        ULONG valid = UkeKbdValidateFrameHeader(keyboard->frame, sizeof(keyboard->frame));
        record(L"HeaderValid", valid);
        record(L"ReportTypes", MuyuReportTypes(keyboard->frame, sizeof(keyboard->frame)));
        if (!valid)
            status = STATUS_DEVICE_DATA_ERROR;
    }
    RtlSecureZeroMemory(keyboard->frame, sizeof(keyboard->frame));
    record(L"ReadStatus", status);
    return STATUS_SUCCESS;
}

static NTSTATUS add_keyboard(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    WDFDEVICE device;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_PNPPOWER_EVENT_CALLBACKS callbacks;
    UNREFERENCED_PARAMETER(driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDevicePrepareHardware = prepare;
    callbacks.EvtDeviceD0Entry = enter;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &callbacks);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, MUYU_KEYBOARD);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    return WdfDeviceCreate(&init, &attributes, &device);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, add_keyboard);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
