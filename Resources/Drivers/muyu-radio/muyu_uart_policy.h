#pragma once

#include "uke_qup_uart_hw.h"

#if MUYU_UART_PORT == 5
#define MUYU_ENGINE 0x00A94000ULL
#define MUYU_VOTE 0x52008U
#define MUYU_SHARED 0x003C0000U
#define MUYU_BRANCH 0x08000000U
#define MUYU_RCG 0x18500U
#define MUYU_HALT 0x184F4U
#define MUYU_FIRST_PIN 22U
#define MUYU_PIN_COUNT 2U
#define MUYU_MAX_BAUD 4000000U
#elif MUYU_UART_PORT == 10
#define MUYU_ENGINE 0x00888000ULL
#define MUYU_VOTE 0x52010U
#define MUYU_SHARED 0x0000000FU
#define MUYU_BRANCH 0x00000040U
#define MUYU_RCG 0x1E280U
#define MUYU_HALT 0x1E274U
#define MUYU_FIRST_PIN 40U
#define MUYU_PIN_COUNT 4U
#define MUYU_MAX_BAUD 3200000U
#else
#error Unknown muyu UART
#endif

#define MUYU_REQUIRED_VOTES (MUYU_SHARED | MUYU_BRANCH)

static uke_u32 MuyuMissingVotes(uke_u32 value)
{
    return value == 0xFFFFFFFFU ? 0xFFFFFFFFU : MUYU_REQUIRED_VOTES & ~value;
}

static uke_bool MuyuPinReady(uke_u32 value)
{
    return (value & 0x3CU) == 4U && (value & 0x1800U) != 0x800U;
}

static uke_bool MuyuController(uke_u64 address, uke_u32 span, UKE_UART_HW_CONFIG *config)
{
    if (address != MUYU_ENGINE || span != UKE_UART_SE_SPAN ||
        !UkeUartLookupConfig(address, config) ||
        config->WrapVoteRegOffset != MUYU_VOTE ||
        config->WrapVoteMask != MUYU_REQUIRED_VOTES ||
        config->SeCmdRcgrOffset != MUYU_RCG || config->SeBranchHaltOffset != MUYU_HALT ||
        config->HasFlowPins != (MUYU_UART_PORT == 10) ||
        config->IsConsoleUart != (MUYU_UART_PORT == 5) || config->PinCount != MUYU_PIN_COUNT)
        return UKE_FALSE;
    for (uke_u32 index = 0; index < MUYU_PIN_COUNT; ++index) {
        if (config->Pins[index].Pin != MUYU_FIRST_PIN + index || config->Pins[index].Func != 1U)
            return UKE_FALSE;
    }
    return UKE_TRUE;
}

static uke_bool MuyuFifoValid(uke_u32 parameter)
{
    uke_u32 words = (parameter >> 16) & 0xFFU;
    return ((parameter >> 24) & 0x3FU) == 32U && words >= 4U && words <= 64U;
}

static uke_bool MuyuCanUsePio(uke_u32 revision, uke_u32 disabled, uke_u32 mode,
                             uke_u32 status, uke_u32 events, uke_u32 tx, uke_u32 rx)
{
    return ((revision >> 8) & 0xFFU) == UKE_GENI_HW_PROTO_UART &&
        !(disabled & 1U) && !(mode & 1U) && events == 0U &&
        !(status & (UKE_GENI_M_ACTIVE | UKE_GENI_S_ACTIVE)) &&
        MuyuFifoValid(tx) && MuyuFifoValid(rx);
}

static uke_bool MuyuChooseClock(const uke_u32 *config, const uke_u32 *numerator,
                                const uke_u32 *denominator, uke_u32 baud,
                                UKE_UART_DFS_SLOT_SELECT *choice)
{
    uke_u32 valid[UKE_RCG2_DFS_SLOTS];
    if (!config || !numerator || !denominator || baud > MUYU_MAX_BAUD)
        return UKE_FALSE;
    for (uke_u32 slot = 0; slot < UKE_RCG2_DFS_SLOTS; ++slot) {
        uke_u32 mode = (config[slot] >> 12) & 3U;
        uke_bool fractional = mode == 2U && (numerator[slot] & 0xFFFFU) != 0U;
        valid[slot] = (!mode || fractional) ? config[slot] : 0xFFFFFFFFU;
    }
    if (!UkeUartSelectDfsSlot(valid, numerator, denominator, baud, choice))
        return UKE_FALSE;
    uke_u64 desired = (uke_u64)baud * UKE_UART_OVERSAMPLING * choice->SerClkDiv;
    uke_u64 delta = desired > choice->CoreHz ? desired - choice->CoreHz : choice->CoreHz - desired;
    return choice->CoreHz <= 100000000U && delta * 100U <= desired;
}

static uke_bool MuyuDecodeConnection(uke_u16 flags, uke_u32 baud, uke_u8 parity,
                                     UKE_UART_LINE_CONFIG *line)
{
    const uke_u8 parities[] = { UKE_UART_PARITY_NONE, UKE_UART_PARITY_EVEN,
        UKE_UART_PARITY_ODD, UKE_UART_PARITY_MARK, UKE_UART_PARITY_SPACE };
    uke_u32 bits = (flags >> 4) & 7U;
    uke_u32 stops = (flags >> 2) & 3U;
    uke_u32 flow = flags & 3U;
    if (!line || !baud || baud > MUYU_MAX_BAUD || parity >= sizeof(parities) ||
        (flags & 0xFF80U) || bits > 3U || !stops || flow > 1U ||
        (flow && MUYU_UART_PORT != 10))
        return UKE_FALSE;
    line->BaudRate = baud;
    line->DataBits = (uke_u8)(5U + bits);
    line->StopBits = (uke_u8)(stops - 1U);
    line->Parity = parities[parity];
    line->CtsFlowControl = flow != 0U;
    line->Loopback = UKE_FALSE;
    UKE_UART_REG_FRAME frame;
    return UkeUartBuildLineRegs(line, &frame);
}

static uke_bool MuyuParseUart(const uke_u8 *data, uke_u32 length, UKE_UART_LINE_CONFIG *line)
{
    if (!data || length < 22U || data[0] != 0x8EU ||
        (data[3] != 1U && data[3] != 2U) || data[5] != 3U || data[9] != 1U)
        return UKE_FALSE;
    uke_u32 payload = data[1] | ((uke_u32)data[2] << 8);
    uke_u32 typeLength = data[10] | ((uke_u32)data[11] << 8);
    if (payload + 3U > length || typeLength < 10U || typeLength + 9U > payload)
        return UKE_FALSE;
    uke_u16 flags = (uke_u16)(data[7] | ((uke_u16)data[8] << 8));
    uke_u32 baud = data[12] | ((uke_u32)data[13] << 8) |
        ((uke_u32)data[14] << 16) | ((uke_u32)data[15] << 24);
    if ((flags & 3U) == 1U && (data[21] & 0xC0U) != 0xC0U)
        return UKE_FALSE;
    return MuyuDecodeConnection(flags, baud, data[20], line);
}
