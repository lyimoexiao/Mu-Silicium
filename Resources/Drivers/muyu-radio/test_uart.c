#include <assert.h>
#include <stdio.h>
#include "muyu_uart_policy.h"

int main(void)
{
    UKE_UART_HW_CONFIG hardware;
    UKE_UART_DFS_SLOT_SELECT choice;
    UKE_UART_LINE_CONFIG line;
    uke_u32 config[8] = { 0x2601U, 0x2601U, 0x2601U, 0x2601U };
    uke_u32 numerator[8] = { 384U, 768U, 4U, 64U };
    uke_u32 denominator[8] = { ~(15625U - 384U), ~(15625U - 768U), ~(25U - 4U), ~(375U - 64U) };
    assert(MuyuController(MUYU_ENGINE, 0x4000U, &hardware));
    assert(!MuyuController(MUYU_ENGINE + 4U, 0x4000U, &hardware));
    assert(!MuyuController(MUYU_ENGINE, 0x1000U, &hardware));
    assert(!MuyuController(MUYU_ENGINE, 0x8000U, &hardware));
    assert(!MuyuController(0x00A90000U, 0x4000U, &hardware));
    assert(!MuyuController(MUYU_UART_PORT == 5 ? 0x888000U : 0xA94000U, 0x4000U, &hardware));
    assert(MUYU_REQUIRED_VOTES == (MUYU_UART_PORT == 5 ? 0x083C0000U : 0x4FU));
    assert(MuyuMissingVotes(0U) == MUYU_REQUIRED_VOTES);
    assert(MuyuMissingVotes(0xFFFFFFFFU) == 0xFFFFFFFFU);
    assert(MuyuMissingVotes(MUYU_SHARED) == MUYU_BRANCH);
    for (uke_u32 bit = 1; bit; bit <<= 1)
        assert(MuyuMissingVotes(MUYU_REQUIRED_VOTES ^ bit) == (bit & MUYU_REQUIRED_VOTES));
    for (uke_u32 value = 0; value < 8192; ++value) {
        uke_u32 function = (value >> 2) & 15U;
        uke_u32 owner = (value >> 11) & 3U;
        assert(MuyuPinReady(value) == (function == 1 && owner != 1));
    }
    assert(!MuyuPinReady(0xFFFFFFFFU));
    assert(MuyuChooseClock(config, numerator, denominator, 115200U, &choice));
    assert(choice.Slot == 0U && choice.SerClkCfg == 0x41U);
    assert(MuyuChooseClock(config, numerator, denominator, 3000000U, &choice));
    assert(choice.Slot == 2U && choice.ActualBaud == 3000000U);
    assert(MuyuChooseClock(config, numerator, denominator, 3200000U, &choice));
    assert(choice.Slot == 3U && choice.ActualBaud == 3200000U);
    config[3] = 0U;
    assert(!MuyuChooseClock(config, numerator, denominator, 3200000U, &choice));
    assert(!MuyuChooseClock(config, numerator, denominator, 0U, &choice));
    assert(!MuyuChooseClock(config, numerator, denominator, MUYU_MAX_BAUD + 1, &choice));
    assert(MuyuDecodeConnection(0x34, 115200U, 0U, &line));
    assert(line.DataBits == 8 && line.StopBits == UKE_UART_STOP_1 && !line.CtsFlowControl);
    assert(MuyuDecodeConnection(0x35, 3200000U, 0U, &line) == (MUYU_UART_PORT == 10));
    if (MUYU_UART_PORT == 10)
        assert(line.CtsFlowControl && line.Parity == UKE_UART_PARITY_NONE);
    assert(!MuyuDecodeConnection(0x36, 115200U, 0U, &line));
    assert(!MuyuDecodeConnection(0xB4, 115200U, 0U, &line));
    assert(!MuyuDecodeConnection(0x30, 115200U, 0U, &line));
    assert(!MuyuDecodeConnection(0x34, 115200U, 5U, &line));
    assert(!MuyuDecodeConnection(0x44, 115200U, 0U, &line));
    uke_u8 descriptor[32] = { 0x8E, 0x1D, 0, 2, 0, 3, 2, 0x35, 0, 1, 10, 0,
        0, 0xC2, 1, 0, 32, 0, 32, 0, 0, 0xC0, '\\', '_', 'S', 'B', '.', 'U', 'R', '1', '0', 0 };
    assert(MuyuParseUart(descriptor, sizeof(descriptor), &line) == (MUYU_UART_PORT == 10));
    descriptor[21] = 0;
    assert(!MuyuParseUart(descriptor, sizeof(descriptor), &line));
    descriptor[7] = 0x34;
    assert(MuyuParseUart(descriptor, sizeof(descriptor), &line));
    assert(line.BaudRate == 115200 && line.DataBits == 8 && line.StopBits == UKE_UART_STOP_1);
    for (uke_u32 length = 0; length < sizeof(descriptor); ++length)
        assert(!MuyuParseUart(descriptor, length, &line));
    descriptor[10] = 9;
    assert(!MuyuParseUart(descriptor, sizeof(descriptor), &line));
    descriptor[10] = 255;
    assert(!MuyuParseUart(descriptor, sizeof(descriptor), &line));
    const uke_u32 valid = 0x20100000U;
    assert(MuyuCanUsePio(0x202, 0, 0, 0, 0, valid, valid));
    assert(!MuyuCanUsePio(0x102, 0, 0, 0, 0, valid, valid));
    assert(!MuyuCanUsePio(0x202, 1, 0, 0, 0, valid, valid));
    assert(!MuyuCanUsePio(0x202, 0, 1, 0, 0, valid, valid));
    assert(!MuyuCanUsePio(0x202, 0, 0, 0, 15, valid, valid));
    assert(!MuyuCanUsePio(0x202, 0, 0, UKE_GENI_S_ACTIVE, 0, valid, valid));
    assert(!MuyuCanUsePio(0x202, 0, 0, UKE_GENI_M_ACTIVE, 0, valid, valid));
    for (uke_u32 depth = 0; depth < 256; ++depth) {
        for (uke_u32 width = 0; width < 64; ++width) {
            uke_u32 encoded = (width << 24) | (depth << 16);
            assert(MuyuFifoValid(encoded) == (width == 32 && depth >= 4 && depth <= 64));
        }
    }
    printf("UART%d policy PASS - MMIO, 32 vote bits, 8192 pin states, framing, DMA, 16384 FIFO cases\n",
           MUYU_UART_PORT);
    return 0;
}
