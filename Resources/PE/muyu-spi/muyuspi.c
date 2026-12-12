#include <ntddk.h>
#include <wdf.h>
#include <reshub.h>
#include <spb.h>
#include <spbcx.h>
#include "uke_qup_spi_hw.h"

#define ENGINE_BASE 0x00A90000ULL
#define MAX_TRANSFER 65536U
#define CLOCK_PAGE 0x00118000ULL
#define WRAPPER_CLOCK_PAGE 0x00123000ULL
#define VOTE_PAGE 0x00152000ULL
#define PIN_BASE 0x0F110000ULL
#define PIN_MASK 0x3FFU
#define SPI_HZ 19200000U
#define FIFO_LIMIT 128U
#define TX_WORD_COUNT 0x0FFFFFFFU
#define RX_WORD_COUNT 0x01FFFFFFU
#define CMD_FAILURES 0x0000003EU
#define FIFO_FAILURES 0x33000000U
#define GENI_IF_DISABLE_RO 0x64U

typedef struct {
    PULONG engine;
    PULONG votes;
    PULONG pins;
    ULONG saved_pins[4];
    ULONG pin_count;
    ULONG added_votes;
    ULONG slot;
    ULONG clock_config;
    ULONG tx_depth;
    ULONG rx_depth;
    ULONG stage;
    BOOLEAN failed;
    PUCHAR buffer;
} MUYU_SPI;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MUYU_SPI, SpiContext)
DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD AddController;
static EVT_WDF_DEVICE_PREPARE_HARDWARE PrepareHardware;
static EVT_WDF_DEVICE_D0_ENTRY EnterD0;
static EVT_WDF_DEVICE_D0_EXIT LeaveD0;
static EVT_SPB_TARGET_CONNECT ConnectTarget;
static EVT_SPB_CONTROLLER_READ ReadTarget;
static EVT_SPB_CONTROLLER_WRITE WriteTarget;
static EVT_SPB_CONTROLLER_SEQUENCE SequenceTarget;

static ULONG read_reg(PULONG base, ULONG offset)
{
    return READ_REGISTER_ULONG(base + offset / sizeof(ULONG));
}

static void write_reg(PULONG base, ULONG offset, ULONG value)
{
    WRITE_REGISTER_ULONG(base + offset / sizeof(ULONG), value);
}

static PULONG map_regs(ULONGLONG address, ULONG length)
{
    PHYSICAL_ADDRESS physical;
    physical.QuadPart = address;
    return MmMapIoSpaceEx(physical, length, PAGE_READWRITE | PAGE_NOCACHE);
}

static void record(PCWSTR name, ULONG value)
{
    WDFKEY key;
    UNICODE_STRING field;
    if (KeGetCurrentIrql() == PASSIVE_LEVEL &&
        NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_SET_VALUE,
            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        RtlInitUnicodeString(&field, name);
        WdfRegistryAssignULong(key, &field, value);
        WdfRegistryClose(key);
    }
}

static void progress(MUYU_SPI *spi, ULONG stage)
{
    if (stage > spi->stage) {
        spi->stage = stage;
        record(L"Stage", stage);
    }
}

static NTSTATUS enable_clocks(MUYU_SPI *spi, const UKE_SPI_HW_CONFIG *config)
{
    PULONG clocks = map_regs(CLOCK_PAGE, PAGE_SIZE);
    PULONG wrapper = map_regs(WRAPPER_CLOCK_PAGE, PAGE_SIZE);
    NTSTATUS status = STATUS_INSUFFICIENT_RESOURCES;
    spi->votes = map_regs(VOTE_PAGE, PAGE_SIZE);
    if (!clocks || !wrapper || !spi->votes)
        goto done;
    ULONG previous = read_reg(spi->votes, 8);
    spi->added_votes = config->VoteMask & ~previous;
    write_reg(spi->votes, 8, previous | config->VoteMask);
    status = STATUS_IO_TIMEOUT;
    for (ULONG attempt = 0; attempt < 200; ++attempt) {
        if (UkeSpiIsBranchClockReady(read_reg(clocks, 0x3bc), 0) &&
            UkeSpiIsBranchClockReady(read_reg(wrapper, 0x08), 0) &&
            UkeSpiIsBranchClockReady(read_reg(wrapper, 0x18), 0) &&
            UkeSpiIsBranchClockReady(read_reg(wrapper, 0x00), 1) &&
            UkeSpiIsBranchClockReady(read_reg(wrapper, 0x04), 1)) {
            status = STATUS_SUCCESS;
            break;
        }
        KeStallExecutionProcessor(10);
    }
    if (!NT_SUCCESS(status))
        goto done;
    progress(spi, 2);
    ULONG rcg = config->CmdRcgrOffset & (PAGE_SIZE - 1);
    ULONG rate = 0;
    if (read_reg(clocks, rcg + UKE_RCG2_DFS_CTRL_OFFSET) & UKE_RCG2_DFS_EN) {
        for (ULONG slot = 0; slot < UKE_RCG2_DFS_SLOTS; ++slot) {
            ULONG cfg = read_reg(clocks, rcg + UKE_RCG2_PERF_DFS_CFG_BASE + 4 * slot);
            if ((cfg & 0x371fU) == 1U) {
                spi->slot = slot;
                rate = SPI_HZ;
                break;
            }
        }
    } else {
        rate = UkeSpiEstimateFreqFromRcg(read_reg(clocks, rcg + 4),
            read_reg(clocks, rcg + 8), read_reg(clocks, rcg + 12));
    }
    record(L"CoreHz", rate);
    if (!rate || rate > UKE_SPI_MAX_VALID_CORE_HZ) {
        status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto done;
    }
    spi->clock_config = UkeSpiCalcClkCfg(rate, SPI_HZ, 1, NULL);
done:
    if (wrapper)
        MmUnmapIoSpace(wrapper, PAGE_SIZE);
    if (clocks)
        MmUnmapIoSpace(clocks, PAGE_SIZE);
    return status;
}

static NTSTATUS PrepareHardware(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    MUYU_SPI *spi = SpiContext(device);
    BOOLEAN found = FALSE;
    UNREFERENCED_PARAMETER(raw);
    RtlZeroMemory(spi, sizeof(*spi));
    progress(spi, 1);
    for (ULONG index = 0; index < WdfCmResourceListGetCount(translated); ++index) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR resource = WdfCmResourceListGetDescriptor(translated, index);
        if (resource && resource->Type == CmResourceTypeMemory) {
            if (found || resource->u.Memory.Start.QuadPart != ENGINE_BASE ||
                resource->u.Memory.Length != UKE_GENI_SE_SPAN)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            found = TRUE;
        }
    }
    return found ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

static NTSTATUS start_engine(MUYU_SPI *spi)
{
    UKE_SPI_HW_CONFIG config;
    if (!UkeSpiLookupHardwareConfig(ENGINE_BASE, &config) ||
        config.SeIndex != 4 || config.PinCount != 4 || config.VoteRegOffset != 0x52008 ||
        config.VoteMask != 0x043c0000 || config.CmdRcgrOffset != 0x183c8)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    NTSTATUS status = enable_clocks(spi, &config);
    if (!NT_SUCCESS(status))
        return status;
    progress(spi, 3);
    spi->engine = map_regs(ENGINE_BASE, PAGE_SIZE);
    if (!spi->engine)
        return STATUS_INSUFFICIENT_RESOURCES;
    PULONG engine = spi->engine;
    ULONG revision = read_reg(engine, UKE_GENI_FW_REVISION_RO);
    record(L"Revision", revision);
    if (!UkeSpiIsEngineUsable(revision))
        return STATUS_DEVICE_PROTOCOL_ERROR;
    if (read_reg(engine, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE)
        return STATUS_DEVICE_BUSY;
    ULONG tx = read_reg(engine, UKE_GENI_HW_PARAM_0);
    ULONG rx = read_reg(engine, UKE_GENI_HW_PARAM_1);
    record(L"Interface", read_reg(engine, GENI_IF_DISABLE_RO));
    spi->tx_depth = (tx >> 16) & 0xff;
    spi->rx_depth = (rx >> 16) & 0xff;
    record(L"Depth", (spi->tx_depth << 16) | spi->rx_depth);
    if (((tx >> 24) & 0x3f) != 32 || ((rx >> 24) & 0x3f) != 32 ||
        spi->tx_depth < 4 || spi->rx_depth < 4 ||
        spi->tx_depth > FIFO_LIMIT || spi->rx_depth > FIFO_LIMIT)
        return STATUS_NOT_SUPPORTED;
    progress(spi, 4);
    spi->pins = map_regs(PIN_BASE, 4 * PAGE_SIZE);
    spi->buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, MAX_TRANSFER, 'ipSM');
    if (!spi->pins || !spi->buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    for (ULONG index = 0; index < 4; ++index) {
        ULONG offset = index * PAGE_SIZE;
        ULONG before = read_reg(spi->pins, offset);
        ULONG after = UkeSpiBuildTlmmCtl(before, &config.Pins[index]);
        if (before == MAXULONG || config.Pins[index].Pin != 16 + index)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        spi->saved_pins[index] = before;
        spi->pin_count++;
        write_reg(spi->pins, offset, (before & ~PIN_MASK) | (after & PIN_MASK));
        if (((read_reg(spi->pins, offset) ^ after) & PIN_MASK) != 0)
            return STATUS_DEVICE_HARDWARE_ERROR;
    }
    write_reg(engine, UKE_GENI_SE_IRQ_EN, 0);
    write_reg(engine, UKE_GENI_GSI_EVENT_EN, 0);
    write_reg(engine, UKE_GENI_M_IRQ_EN, 0);
    write_reg(engine, UKE_GENI_S_IRQ_EN, 0);
    write_reg(engine, UKE_GENI_M_IRQ_CLEAR, MAXULONG);
    write_reg(engine, UKE_GENI_S_IRQ_CLEAR, MAXULONG);
    write_reg(engine, UKE_GENI_CGC_CTRL, read_reg(engine, UKE_GENI_CGC_CTRL) | 0x7f);
    write_reg(engine, UKE_GENI_DMA_MODE_EN, read_reg(engine, UKE_GENI_DMA_MODE_EN) & ~1U);
    write_reg(engine, UKE_GENI_OUTPUT_CTRL, 0x7f);
    write_reg(engine, UKE_GENI_FORCE_DEFAULT_REG, 1);
    write_reg(engine, UKE_GENI_BYTE_GRANULARITY, 0);
    write_reg(engine, UKE_GENI_TX_PACKING_CFG0, UKE_PACKING_8BIT_CFG0);
    write_reg(engine, UKE_GENI_TX_PACKING_CFG1, UKE_PACKING_8BIT_CFG1);
    write_reg(engine, UKE_GENI_RX_PACKING_CFG0, UKE_PACKING_8BIT_CFG0);
    write_reg(engine, UKE_GENI_RX_PACKING_CFG1, UKE_PACKING_8BIT_CFG1);
    write_reg(engine, UKE_SPI_TRANS_CFG, read_reg(engine, UKE_SPI_TRANS_CFG) & ~UKE_SPI_TRANS_CFG_CS_TOGGLE);
    write_reg(engine, UKE_SPI_WORD_LEN, UkeSpiCalcWordLenReg(8));
    write_reg(engine, UKE_SPI_CPOL, UkeSpiBuildCpolReg(read_reg(engine, UKE_SPI_CPOL), 0));
    write_reg(engine, UKE_SPI_CPHA, 0);
    write_reg(engine, UKE_SPI_LOOPBACK, 0);
    write_reg(engine, UKE_SPI_DEMUX_SEL, 0);
    write_reg(engine, UKE_SPI_DEMUX_OUTPUT_INV, 0);
    write_reg(engine, UKE_SPI_DELAY_COUNTERS, 0);
    write_reg(engine, UKE_GENI_CLK_SEL, spi->slot);
    write_reg(engine, UKE_GENI_SER_M_CLK_CFG, spi->clock_config);
    write_reg(engine, UKE_GENI_RX_WATERMARK, 0);
    write_reg(engine, UKE_GENI_RX_RFR_WATERMARK, spi->rx_depth - 2);
    write_reg(engine, UKE_GENI_TX_WATERMARK, 0);
    progress(spi, 5);
    return STATUS_SUCCESS;
}

static void stop_engine(MUYU_SPI *spi)
{
    if (spi->engine)
        MmUnmapIoSpace(spi->engine, PAGE_SIZE);
    if (spi->pins) {
        for (ULONG index = 0; index < spi->pin_count; ++index) {
            ULONG offset = index * PAGE_SIZE;
            ULONG current = read_reg(spi->pins, offset);
            write_reg(spi->pins, offset, (current & ~PIN_MASK) | (spi->saved_pins[index] & PIN_MASK));
        }
        MmUnmapIoSpace(spi->pins, 4 * PAGE_SIZE);
    }
    if (spi->votes) {
        if (spi->added_votes)
            write_reg(spi->votes, 8, read_reg(spi->votes, 8) & ~spi->added_votes);
        MmUnmapIoSpace(spi->votes, PAGE_SIZE);
    }
    if (spi->buffer)
        ExFreePoolWithTag(spi->buffer, 'ipSM');
    RtlZeroMemory(spi, sizeof(*spi));
}

static NTSTATUS EnterD0(WDFDEVICE device, WDF_POWER_DEVICE_STATE previous)
{
    MUYU_SPI *spi = SpiContext(device);
    UNREFERENCED_PARAMETER(previous);
    progress(spi, 1);
    record(L"Error", 0);
    record(L"Irq", 0);
    record(L"Revision", 0);
    NTSTATUS status = start_engine(spi);
    if (!NT_SUCCESS(status)) {
        record(L"Error", status);
        stop_engine(spi);
    }
    return status;
}

static NTSTATUS LeaveD0(WDFDEVICE device, WDF_POWER_DEVICE_STATE next)
{
    UNREFERENCED_PARAMETER(next);
    stop_engine(SpiContext(device));
    return STATUS_SUCCESS;
}

static NTSTATUS ConnectTarget(WDFDEVICE device, SPBTARGET target)
{
    SPB_CONNECTION_PARAMETERS connection;
    UKE_SPI_TARGET_PARAMS params;
    SPB_CONNECTION_PARAMETERS_INIT(&connection);
    SpbTargetGetConnectionParameters(target, &connection);
    PRH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER properties = connection.ConnectionParameters;
    if (!properties || properties->PropertiesLength > 4096 ||
        !UkeSpiParseRhConnectionProperties((const uke_u8 *)properties,
            8 + properties->PropertiesLength, &params) ||
        params.DeviceSelection || params.ThreeWire || params.CsActiveHigh ||
        params.ClockPhase || params.ClockPolarity || params.DataBitLength != 8 ||
        params.ConnectionSpeed != SPI_HZ)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    progress(SpiContext(device), 6);
    return STATUS_SUCCESS;
}

static NTSTATUS copy_chain(PMDL chain, PUCHAR buffer, ULONG length, BOOLEAN to_target)
{
    for (PMDL part = chain; part && length; part = part->Next) {
        ULONG count = min(length, MmGetMdlByteCount(part));
        PVOID address = MmGetSystemAddressForMdlSafe(part, NormalPagePriority | MdlMappingNoExecute);
        if (!address)
            return STATUS_INSUFFICIENT_RESOURCES;
        if (to_target)
            RtlCopyMemory(buffer, address, count);
        else
            RtlCopyMemory(address, buffer, count);
        buffer += count;
        length -= count;
    }
    return length ? STATUS_BUFFER_TOO_SMALL : STATUS_SUCCESS;
}

static NTSTATUS exchange(MUYU_SPI *spi, ULONG length, BOOLEAN reading)
{
    PULONG engine = spi->engine;
    ULONG sent = 0, received = 0;
    ULONG command = reading ? UKE_SPI_M_CMD_TX_AND_RX : UKE_SPI_M_CMD_TX_ONLY;
    ULONGLONG deadline = KeQueryInterruptTime() + 1500000;
    if (spi->failed || (read_reg(engine, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) ||
        (read_reg(engine, UKE_GENI_RX_FIFO_STATUS) & RX_WORD_COUNT) ||
        (read_reg(engine, UKE_GENI_TX_FIFO_STATUS) & TX_WORD_COUNT))
        return STATUS_DEVICE_NOT_READY;
    write_reg(engine, UKE_GENI_M_IRQ_CLEAR, MAXULONG);
    write_reg(engine, UKE_SPI_TX_TRANS_LEN, length);
    write_reg(engine, UKE_SPI_RX_TRANS_LEN, reading ? length : 0);
    write_reg(engine, UKE_GENI_M_CMD0, UkeSpiBuildMCmd0((uke_u8)command, 0));
    NTSTATUS result = STATUS_IO_TIMEOUT;
    do {
        ULONG flags = read_reg(engine, UKE_GENI_M_IRQ_STATUS);
        if (flags & (CMD_FAILURES | FIFO_FAILURES)) {
            result = STATUS_IO_DEVICE_ERROR;
            break;
        }
        if (reading) {
            ULONG pending = read_reg(engine, UKE_GENI_RX_FIFO_STATUS) & RX_WORD_COUNT;
            if (pending > spi->rx_depth || pending > (sent - received + 3) / 4) {
                result = STATUS_DATA_OVERRUN;
                break;
            }
            for (ULONG index = 0; index < pending; ++index) {
                ULONG count = min(length - received, 4U);
                UkeSpiUnpackFifoWord(read_reg(engine, UKE_GENI_RX_FIFO0), spi->buffer + received, count);
                received += count;
            }
        }
        if (flags & UKE_M_IRQ_CMD_DONE) {
            if (sent == length && (!reading || received == length)) {
                write_reg(engine, UKE_GENI_M_IRQ_CLEAR, flags);
                return STATUS_SUCCESS;
            }
            if (sent < length) {
                result = STATUS_DEVICE_DATA_ERROR;
                break;
            }
            continue;
        }
        ULONG used = read_reg(engine, UKE_GENI_TX_FIFO_STATUS) & TX_WORD_COUNT;
        if (used > spi->tx_depth) {
            result = STATUS_DEVICE_DATA_ERROR;
            break;
        }
        for (; used < spi->tx_depth && sent < length; ++used) {
            if (reading && sent - received >= 4 * (spi->rx_depth - 1))
                break;
            ULONG count = min(length - sent, 4U);
            write_reg(engine, UKE_GENI_TX_FIFO0, reading ? 0 :
                UkeSpiPackFifoWord(spi->buffer + sent, count));
            sent += count;
        }
    } while (KeQueryInterruptTime() < deadline);
    spi->failed = TRUE;
    ULONG irq = read_reg(engine, UKE_GENI_M_IRQ_STATUS);
    for (ULONG attempt = 0; attempt < 2; ++attempt) {
        if (!(read_reg(engine, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE))
            break;
        write_reg(engine, UKE_GENI_M_CMD_CTRL_REG, attempt ? UKE_GENI_M_CMD_ABORT : UKE_GENI_M_CMD_CANCEL);
        for (ULONG poll = 0; poll < 100 && (read_reg(engine, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE); ++poll)
            KeStallExecutionProcessor(10);
    }
    write_reg(engine, UKE_GENI_M_IRQ_CLEAR, MAXULONG);
    record(L"Error", result);
    record(L"Irq", irq);
    return result;
}

static void dispatch(WDFDEVICE device, SPBREQUEST request, size_t length, BOOLEAN reading)
{
    MUYU_SPI *spi = SpiContext(device);
    SPB_TRANSFER_DESCRIPTOR transfer;
    PMDL chain = NULL;
    SPB_TRANSFER_DESCRIPTOR_INIT(&transfer);
    SpbRequestGetTransferParameters(request, 0, &transfer, &chain);
    if (!chain || !length || length > MAX_TRANSFER || length != transfer.TransferLength ||
        transfer.Direction != (reading ? SpbTransferDirectionFromDevice : SpbTransferDirectionToDevice)) {
        SpbRequestComplete(request, STATUS_INVALID_PARAMETER);
        return;
    }
    NTSTATUS status = reading ? STATUS_SUCCESS : copy_chain(chain, spi->buffer, (ULONG)length, TRUE);
    if (NT_SUCCESS(status))
        status = exchange(spi, (ULONG)length, reading);
    if (NT_SUCCESS(status) && reading)
        status = copy_chain(chain, spi->buffer, (ULONG)length, FALSE);
    if (NT_SUCCESS(status)) {
        progress(spi, reading ? (length >= 5435 ? 9 : 8) : 7);
        WdfRequestSetInformation((WDFREQUEST)request, length);
    }
    SpbRequestComplete(request, status);
}

static VOID ReadTarget(WDFDEVICE device, SPBTARGET target, SPBREQUEST request, size_t length)
{
    UNREFERENCED_PARAMETER(target);
    dispatch(device, request, length, TRUE);
}

static VOID WriteTarget(WDFDEVICE device, SPBTARGET target, SPBREQUEST request, size_t length)
{
    UNREFERENCED_PARAMETER(target);
    dispatch(device, request, length, FALSE);
}

static VOID SequenceTarget(WDFDEVICE device, SPBTARGET target, SPBREQUEST request, ULONG count)
{
    UNREFERENCED_PARAMETER(target);
    if (count != 1) {
        SpbRequestComplete(request, STATUS_NOT_SUPPORTED);
        return;
    }
    SPB_TRANSFER_DESCRIPTOR transfer;
    SPB_TRANSFER_DESCRIPTOR_INIT(&transfer);
    SpbRequestGetTransferParameters(request, 0, &transfer, NULL);
    if (transfer.DelayInUs) {
        SpbRequestComplete(request, STATUS_NOT_SUPPORTED);
        return;
    }
    dispatch(device, request, transfer.TransferLength, transfer.Direction == SpbTransferDirectionFromDevice);
}

static NTSTATUS AddController(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    WDFDEVICE device;
    WDF_PNPPOWER_EVENT_CALLBACKS callbacks;
    WDF_OBJECT_ATTRIBUTES attributes;
    SPB_CONTROLLER_CONFIG config;
    UNREFERENCED_PARAMETER(driver);
    record(L"Load", 3);
    NTSTATUS status = SpbDeviceInitConfig(init);
    if (!NT_SUCCESS(status)) {
        record(L"Error", status);
        return status;
    }
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDevicePrepareHardware = PrepareHardware;
    callbacks.EvtDeviceD0Entry = EnterD0;
    callbacks.EvtDeviceD0Exit = LeaveD0;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &callbacks);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, MUYU_SPI);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(status)) {
        record(L"Error", status);
        return status;
    }
    record(L"Load", 4);
    SPB_CONTROLLER_CONFIG_INIT(&config);
    config.ControllerDispatchType = WdfIoQueueDispatchSequential;
    config.PowerManaged = WdfTrue;
    config.EvtSpbTargetConnect = ConnectTarget;
    config.EvtSpbIoRead = ReadTarget;
    config.EvtSpbIoWrite = WriteTarget;
    config.EvtSpbIoSequence = SequenceTarget;
    status = SpbDeviceInitialize(device, &config);
    if (NT_SUCCESS(status))
        record(L"Load", 5);
    else
        record(L"Error", status);
    return status;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    HANDLE key = NULL;
    UNICODE_STRING field;
    ULONG phase = 1;
    if (NT_SUCCESS(IoOpenDriverRegistryKey(driver, DriverRegKeyParameters, KEY_SET_VALUE, 0, &key))) {
        RtlInitUnicodeString(&field, L"Load");
        ZwSetValueKey(key, &field, 0, REG_DWORD, &phase, sizeof(phase));
        ZwClose(key);
    }
    WDF_DRIVER_CONFIG_INIT(&config, AddController);
    NTSTATUS status = WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
    if (NT_SUCCESS(status))
        record(L"Load", 2);
    return status;
}
