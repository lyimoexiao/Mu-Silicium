#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <ntddser.h>
#include <reshub.h>
#include <sercx.h>
#include "muyu_uart_policy.h"

typedef struct {
    PULONG Votes;
    PULONG Pins;
    ULONG VotesBefore;
    ULONG VotesObserved;
    ULONG VotesLost;
    ULONG PinMismatchMask;
    ULONG ProblemPin;
    ULONG PinConfig;
    ULONG ClockFaultOffset;
    ULONG ClockFaultValue;
    uke_u32 Cfg[UKE_RCG2_DFS_SLOTS];
    uke_u32 Numerator[UKE_RCG2_DFS_SLOTS];
    uke_u32 Denominator[UKE_RCG2_DFS_SLOTS];
} MUYU_BOARD;

#include "uart_context.inc"

static VOID UkeUartWriteParamDword(PCWSTR name, ULONG value)
{
    UNICODE_STRING field;
    WDFKEY key;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        !NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_SET_VALUE,
            WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    RtlInitUnicodeString(&field, name);
    WdfRegistryAssignULong(key, &field, value);
    WdfRegistryClose(key);
}

static PULONG MapPage(ULONGLONG address, ULONG length, ULONG protection)
{
    PHYSICAL_ADDRESS start;
    start.QuadPart = address;
    return MmMapIoSpaceEx(start, length, protection | PAGE_NOCACHE);
}

static ULONG ReadPage(PULONG page, ULONG offset)
{
    return READ_REGISTER_ULONG(page + (offset % PAGE_SIZE) / sizeof(ULONG));
}

static VOID ReleaseBoard(PUKE_UART_DEV_CTX ctx)
{
    MUYU_BOARD *board = &ctx->Board;
    ctx->ClocksReady = FALSE;
    if (board->VotesLost) {
        UkeUartWriteParamDword(L"VotesLost", board->VotesLost);
        UkeUartWriteParamDword(L"UartClocksReady", 0);
    }
    if (board->Pins)
        MmUnmapIoSpace(board->Pins, MUYU_PIN_COUNT * PAGE_SIZE);
    if (board->Votes)
        MmUnmapIoSpace(board->Votes, sizeof(ULONG));
    RtlZeroMemory(board, sizeof(*board));
}

static BOOLEAN VotesPresent(MUYU_BOARD *board)
{
    if (!board->Votes)
        return FALSE;
    ULONG missing = MuyuMissingVotes(READ_REGISTER_ULONG(board->Votes));
    if (missing)
        board->VotesLost = missing;
    return !missing;
}

static NTSTATUS CheckVotes(MUYU_BOARD *board)
{
    board->VotesObserved = READ_REGISTER_ULONG(board->Votes);
    if (board->VotesObserved == MAXULONG)
        return STATUS_DEVICE_HARDWARE_ERROR;
    return MuyuMissingVotes(board->VotesObserved) ? STATUS_DEVICE_NOT_READY : STATUS_SUCCESS;
}

static NTSTATUS CheckPinsAndVotes(MUYU_BOARD *board)
{
    board->PinMismatchMask = 0;
    for (ULONG index = 0; index < MUYU_PIN_COUNT; ++index) {
        ULONG value = READ_REGISTER_ULONG(board->Pins + index * (PAGE_SIZE / sizeof(ULONG)));
        if (MuyuPinReady(value))
            continue;
        if (!board->PinMismatchMask) {
            board->ProblemPin = MUYU_FIRST_PIN + index;
            board->PinConfig = value;
        }
        board->PinMismatchMask |= 1U << index;
    }
    NTSTATUS status = CheckVotes(board);
    if (!NT_SUCCESS(status) || !board->PinMismatchMask)
        return status;
    if (board->PinConfig == MAXULONG)
        return STATUS_DEVICE_HARDWARE_ERROR;
    return (board->PinConfig & 0x23CU) || (board->PinConfig & 0x1800U) == 0x800U ?
        STATUS_DEVICE_BUSY : STATUS_DEVICE_NOT_READY;
}

static BOOLEAN CheckWrapper(MUYU_BOARD *board, PULONG wrapper, ULONG offset, uke_bool allowHw)
{
    ULONG value = ReadPage(wrapper, offset);
    if (value != MAXULONG && UkeUartIsBranchClockReady(value, allowHw))
        return TRUE;
    board->ClockFaultOffset = offset;
    board->ClockFaultValue = value;
    return FALSE;
}

static NTSTATUS ReadClocks(PUKE_UART_DEV_CTX ctx)
{
    MUYU_BOARD *board = &ctx->Board;
    UKE_UART_WRAP_CLOCK_SPEC wrap;
    if (!UkeUartGetWrapClockSpec(MUYU_ENGINE, &wrap))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    board->Votes = MapPage(UKE_GCC_PHYS_BASE + MUYU_VOTE, sizeof(ULONG), PAGE_READONLY);
    if (!board->Votes)
        return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS status = CheckVotes(board);
    board->VotesBefore = board->VotesObserved;
    if (!NT_SUCCESS(status))
        return status;
    PULONG wrapper = MapPage(UKE_GCC_PHYS_BASE + 0x23000U, PAGE_SIZE, PAGE_READONLY);
    PULONG source = MapPage(UKE_GCC_PHYS_BASE + (MUYU_RCG & ~0xFFFU), PAGE_SIZE, PAGE_READONLY);
    status = STATUS_INSUFFICIENT_RESOURCES;
    if (!wrapper || !source)
        goto done;
    status = STATUS_DEVICE_NOT_READY;
    if (!CheckWrapper(board, wrapper, wrap.CoreCbcrOffset, UKE_FALSE) ||
        !CheckWrapper(board, wrapper, wrap.Core2xCbcrOffset, UKE_FALSE) ||
        !CheckWrapper(board, wrapper, wrap.MAhbCbcrOffset, UKE_TRUE) ||
        !CheckWrapper(board, wrapper, wrap.SAhbCbcrOffset, UKE_TRUE))
        goto done;
    status = STATUS_IO_TIMEOUT;
    ULONG branch = MAXULONG;
    for (ULONG attempt = 0; attempt < 200; ++attempt) {
        branch = ReadPage(source, MUYU_HALT);
        if (branch == MAXULONG) {
            status = STATUS_DEVICE_HARDWARE_ERROR;
            break;
        }
        if (UkeUartIsBranchClockReady(branch, UKE_FALSE)) {
            status = STATUS_SUCCESS;
            break;
        }
        KeStallExecutionProcessor(10);
    }
    if (!NT_SUCCESS(status)) {
        board->ClockFaultOffset = MUYU_HALT;
        board->ClockFaultValue = branch;
        goto done;
    }
    ctx->LastDfsCtrl = ReadPage(source, MUYU_RCG + UKE_RCG2_DFS_CTRL_OFFSET);
    if (ctx->LastDfsCtrl == MAXULONG) {
        board->ClockFaultOffset = MUYU_RCG + UKE_RCG2_DFS_CTRL_OFFSET;
        board->ClockFaultValue = MAXULONG;
        status = STATUS_DEVICE_HARDWARE_ERROR;
        goto done;
    }
    BOOLEAN dfs = (ctx->LastDfsCtrl & UKE_RCG2_DFS_EN) != 0;
    for (ULONG slot = 0; slot < UKE_RCG2_DFS_SLOTS; ++slot) {
        ULONG offset = MUYU_RCG + 4 * slot;
        board->Cfg[slot] = ReadPage(source, offset +
            (dfs ? UKE_RCG2_PERF_DFS_CFG_BASE : UKE_RCG2_CFG_OFFSET));
        board->Numerator[slot] = ReadPage(source, offset +
            (dfs ? UKE_RCG2_PERF_DFS_M_BASE : UKE_RCG2_M_OFFSET));
        board->Denominator[slot] = ReadPage(source, offset +
            (dfs ? UKE_RCG2_PERF_DFS_N_BASE : UKE_RCG2_N_OFFSET));
        if (!dfs)
            break;
    }
    if (!dfs)
        for (ULONG slot = 1; slot < UKE_RCG2_DFS_SLOTS; ++slot)
            board->Cfg[slot] = MAXULONG;
done:
    if (source)
        MmUnmapIoSpace(source, PAGE_SIZE);
    if (wrapper)
        MmUnmapIoSpace(wrapper, PAGE_SIZE);
    return status;
}

static VOID CommitRate(PUKE_UART_DEV_CTX ctx, const UKE_UART_DFS_SLOT_SELECT *choice)
{
    ctx->ActiveDfsSlot = choice->Slot;
    ctx->ActiveCoreHz = choice->CoreHz;
    ctx->LastCfgRcgr = ctx->Board.Cfg[choice->Slot];
    ctx->LastMReg = ctx->Board.Numerator[choice->Slot];
    ctx->LastNReg = ctx->Board.Denominator[choice->Slot];
}

#include "uart_line.inc"

static NTSTATUS UkeUartReconfigureLinePassive(PUKE_UART_DEV_CTX ctx, const UKE_UART_LINE_CONFIG *line)
{
    UKE_UART_REG_FRAME frame;
    UKE_UART_DFS_SLOT_SELECT choice;
    if (!UkeUartBuildLineRegs(line, &frame) ||
        (line->CtsFlowControl && !ctx->HwCfg.HasFlowPins))
        return STATUS_INVALID_PARAMETER;
    if (!ExAcquireRundownProtection(&ctx->IoRundown))
        return STATUS_DEVICE_NOT_READY;
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    if (MuyuChooseClock(ctx->Board.Cfg, ctx->Board.Numerator, ctx->Board.Denominator,
                        line->BaudRate, &choice)) {
        WdfInterruptAcquireLock(ctx->Interrupt);
        status = STATUS_DEVICE_BUSY;
        if (ctx->InD0 && !ctx->TxActive &&
            !(UkeRead32(ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE)) {
            WdfInterruptReleaseLock(ctx->Interrupt);
            UkeUartStopCommand(ctx, UKE_GENI_S_CMD_CTRL, UKE_GENI_S_ACTIVE, UKE_GENI_S_IRQ_CLEAR,
                               UKE_S_IRQ_CMD_CANCEL | UKE_S_IRQ_CMD_ABORT);
            WdfInterruptAcquireLock(ctx->Interrupt);
            ULONG active = UkeRead32(ctx, UKE_GENI_STATUS);
            if (!ctx->InD0) {
                status = STATUS_DEVICE_NOT_READY;
            } else if (active & UKE_GENI_S_ACTIVE) {
                status = STATUS_IO_TIMEOUT;
            } else if (ctx->TxActive || (active & UKE_GENI_M_ACTIVE)) {
                UkeUartStartRxLocked(ctx);
            } else {
                ctx->LineCfg = *line;
                CommitRate(ctx, &choice);
                UkeUartApplyHardwareRegsLocked(ctx);
                UkeUartStartRxLocked(ctx);
                status = STATUS_SUCCESS;
            }
        }
        WdfInterruptReleaseLock(ctx->Interrupt);
    }
    if (ctx->TelemetryWorkItem)
        WdfWorkItemEnqueue(ctx->TelemetryWorkItem);
    ExReleaseRundownProtection(&ctx->IoRundown);
    return status;
}

#include "uart_interrupt.inc"

NTSTATUS UkeUartEvtPrepareHardware(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(device);
    ULONG memory = 0;
    ULONG interrupts = 0;
    UNREFERENCED_PARAMETER(raw);
    UkeUartWriteParamDword(L"Stage", 1);
    for (ULONG index = 0; index < WdfCmResourceListGetCount(translated); ++index) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR item = WdfCmResourceListGetDescriptor(translated, index);
        if (!item)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        if (item->Type == CmResourceTypeMemory) {
            if (++memory != 1 || !MuyuController(item->u.Memory.Start.QuadPart,
                                                item->u.Memory.Length, &ctx->HwCfg))
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            ctx->SePhysBase = item->u.Memory.Start;
            ctx->SeSpan = item->u.Memory.Length;
        } else if (item->Type == CmResourceTypeInterrupt) {
            if (item->Flags & (CM_RESOURCE_INTERRUPT_LATCHED | CM_RESOURCE_INTERRUPT_MESSAGE))
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            ++interrupts;
        }
    }
    if (memory != 1 || interrupts != 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    ctx->SeBase = MapPage(MUYU_ENGINE, ctx->SeSpan, PAGE_READWRITE);
    if (!ctx->SeBase)
        return STATUS_INSUFFICIENT_RESOURCES;
#if MUYU_UART_PORT == 5
    UkeUartSetupOptionalComSymLink(ctx);
#endif
    return STATUS_SUCCESS;
}

static NTSTATUS StartEngine(PUKE_UART_DEV_CTX ctx)
{
    UKE_UART_DFS_SLOT_SELECT choice;
    MUYU_BOARD *board = &ctx->Board;
    board->VotesBefore = board->VotesObserved = MAXULONG;
    board->PinMismatchMask = board->ProblemPin = board->PinConfig = MAXULONG;
    board->ClockFaultOffset = board->ClockFaultValue = MAXULONG;
    UkeUartWriteParamDword(L"Stage", 2);
    ctx->ClockStatus = ReadClocks(ctx);
    if (!NT_SUCCESS(ctx->ClockStatus))
        return ctx->ClockStatus;
    UkeUartWriteParamDword(L"Stage", 3);
    board->Pins = MapPage(UKE_TLMM_PHYS_BASE + MUYU_FIRST_PIN * UKE_TLMM_PIN_STRIDE,
        MUYU_PIN_COUNT * PAGE_SIZE, PAGE_READONLY);
    if (!board->Pins)
        return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS status = CheckPinsAndVotes(board);
    if (!NT_SUCCESS(status))
        return status;
    ctx->HwRev = UkeRead32(ctx, UKE_GENI_FW_REVISION_RO);
    ctx->HwProto = (ctx->HwRev >> 8) & 0xFFU;
    if (ctx->HwProto != UKE_GENI_HW_PROTO_UART) {
        UkeUartWriteParamDword(L"Stage", 4);
        UkeUartWriteParamDword(L"UartHwRev", ctx->HwRev);
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }
    ULONG disabled = UkeRead32(ctx, 0x64U);
    ULONG mode = UkeRead32(ctx, UKE_GENI_DMA_MODE_EN);
    ULONG active = UkeRead32(ctx, UKE_GENI_STATUS);
    ULONG events = UkeRead32(ctx, UKE_SE_GSI_EVENT_EN);
    ULONG tx = UkeRead32(ctx, UKE_SE_HW_PARAM_0);
    ULONG rx = UkeRead32(ctx, UKE_SE_HW_PARAM_1);
    ctx->DmaIfEnRo = UkeRead32(ctx, 0xE20U);
    UkeUartWriteParamDword(L"Stage", 4);
    UkeUartWriteParamDword(L"UartHwRev", ctx->HwRev);
    UkeUartWriteParamDword(L"FifoDisable", disabled);
    UkeUartWriteParamDword(L"DmaMode", mode);
    UkeUartWriteParamDword(L"GeniActive", active);
    UkeUartWriteParamDword(L"GsiEvents", events);
    UkeUartWriteParamDword(L"TxParam", tx);
    UkeUartWriteParamDword(L"RxParam", rx);
    if (!MuyuCanUsePio(ctx->HwRev, disabled, mode, active, events, tx, rx))
        return STATUS_NOT_SUPPORTED;
    ctx->TxFifoWords = (tx >> 16) & 0xFFU;
    ctx->RxFifoWords = (rx >> 16) & 0xFFU;
    UkeUartWriteParamDword(L"Stage", 5);
    UkeUartWriteParamDword(L"Baud3200000Available", MuyuChooseClock(ctx->Board.Cfg,
        ctx->Board.Numerator, ctx->Board.Denominator, 3200000U, &choice));
    if (!MuyuChooseClock(ctx->Board.Cfg, ctx->Board.Numerator, ctx->Board.Denominator,
                         ctx->LineCfg.BaudRate, &choice))
        return STATUS_NOT_SUPPORTED;
    CommitRate(ctx, &choice);
    UkeUartWriteParamDword(L"UartCoreHz", choice.CoreHz);
    UkeUartWriteParamDword(L"UartActiveDfsSlot", choice.Slot);
    status = CheckPinsAndVotes(board);
    if (!NT_SUCCESS(status))
        return status;
    if ((UkeRead32(ctx, UKE_GENI_DMA_MODE_EN) & 1U) ||
        UkeRead32(ctx, UKE_SE_GSI_EVENT_EN) ||
        (UkeRead32(ctx, UKE_GENI_STATUS) & (UKE_GENI_M_ACTIVE | UKE_GENI_S_ACTIVE)))
        return STATUS_DEVICE_BUSY;
    ctx->ClocksReady = TRUE;
    UkeUartDisableIrqsLocked(ctx);
    UkeWrite32(ctx, UKE_GENI_CGC_CTRL, UkeRead32(ctx, UKE_GENI_CGC_CTRL) | UKE_GENI_CGC_CTRL_DEFAULT);
    UkeWrite32(ctx, UKE_GENI_OUTPUT_CTRL, UKE_GENI_OUTPUT_CTRL_DEFAULT);
    UkeWrite32(ctx, UKE_GENI_FORCE_DEFAULT_REG, 1U);
    UkeUartDrainRxFifoLocked(ctx, FALSE);
    UkeUartApplyHardwareRegsLocked(ctx);
    UkeUartWriteParamDword(L"Stage", 6);
    return STATUS_SUCCESS;
}

NTSTATUS UkeUartEvtD0Entry(WDFDEVICE device, WDF_POWER_DEVICE_STATE previous)
{
    UNREFERENCED_PARAMETER(previous);
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(device);
    NTSTATUS status = StartEngine(ctx);
    MUYU_BOARD *board = &ctx->Board;
    UkeUartWriteParamDword(L"VotesRequired", MUYU_REQUIRED_VOTES);
    UkeUartWriteParamDword(L"VotesBefore", board->VotesBefore);
    UkeUartWriteParamDword(L"VotesObserved", board->VotesObserved);
    UkeUartWriteParamDword(L"VotesMissing", MuyuMissingVotes(board->VotesObserved));
    UkeUartWriteParamDword(L"VotesLost", 0);
    UkeUartWriteParamDword(L"PinMismatchMask", board->PinMismatchMask);
    UkeUartWriteParamDword(L"ProblemPin", board->ProblemPin);
    UkeUartWriteParamDword(L"PinConfig", board->PinConfig);
    UkeUartWriteParamDword(L"ClockFaultOffset", board->ClockFaultOffset);
    UkeUartWriteParamDword(L"ClockFaultValue", board->ClockFaultValue);
    UkeUartWriteParamDword(L"UartClocksReady", ctx->ClocksReady);
    UkeUartWriteParamDword(L"StartStatus", (ULONG)status);
    if (!NT_SUCCESS(status))
        ReleaseBoard(ctx);
    else
        ExReInitializeRundownProtection(&ctx->IoRundown);
    return status;
}

static EVT_WDF_INTERRUPT_ENABLE MuyuEnableInterrupt;

static NTSTATUS MuyuEnableInterrupt(WDFINTERRUPT interrupt, WDFDEVICE device)
{
    UNREFERENCED_PARAMETER(interrupt);
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(device);
    if (!ctx->ClocksReady || !VotesPresent(&ctx->Board))
        return STATUS_DEVICE_NOT_READY;
    ctx->InD0 = TRUE;
    UkeUartEnableIrqsLocked(ctx);
    UkeUartUpdateManualRfrLocked(ctx);
    UkeUartStartRxLocked(ctx);
    return STATUS_SUCCESS;
}

NTSTATUS UkeUartEvtReleaseHardware(WDFDEVICE device, WDFCMRESLIST resources)
{
    UNREFERENCED_PARAMETER(resources);
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(device);
    if (ctx->TelemetryWorkItem)
        WdfWorkItemFlush(ctx->TelemetryWorkItem);
    if (ctx->HasDosSymLink) {
        if (ctx->PdoNameBuf[0])
            RtlDeleteRegistryValue(RTL_REGISTRY_DEVICEMAP, L"SERIALCOMM", ctx->PdoNameBuf);
        IoDeleteSymbolicLink(&ctx->DosSymLink);
        ctx->HasDosSymLink = FALSE;
    }
    ReleaseBoard(ctx);
    if (ctx->SeBase) {
        MmUnmapIoSpace((PVOID)ctx->SeBase, ctx->SeSpan);
        ctx->SeBase = NULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS UkeUartEvtApplyConfig(WDFDEVICE device, PVOID parameters)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(device);
    const RH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER *connection = parameters;
    UKE_UART_LINE_CONFIG line;
    if (!connection || connection->Version != RH_QUERY_CONNECTION_PROPERTIES_OUTPUT_VERSION ||
        !MuyuParseUart(connection->ConnectionProperties, connection->PropertiesLength, &line))
        return STATUS_INVALID_PARAMETER;
    return UkeUartReconfigureLinePassive(ctx, &line);
}

#include "uart_io.inc"
