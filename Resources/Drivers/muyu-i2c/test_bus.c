#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "bus.h"
#include "reports.h"

typedef enum { Normal, Nack, Fault, NoReply, Short, BadCount, Overflow, Wedged, Abort, Readback } SCENARIO;

typedef struct {
    uke_u32 regs[UKE_GENI_SE_SPAN / 4];
    SCENARIO scenario;
    uke_u32 writes;
    uke_u32 commands;
    uke_u32 waits;
    uke_u32 words;
    uke_u32 cancels;
    uke_u32 aborts;
} MOCK;

static uke_u32 read_mock(void *context, uke_u32 offset)
{
    MOCK *mock = context;
    assert(offset % 4 == 0 && offset < UKE_GENI_SE_SPAN);
    if (offset == UKE_GENI_RX_FIFO0) {
        assert(mock->words && mock->words <= 17);
        return mock->words-- == 17 ? 0x05390057U : 0;
    }
    if (offset == UKE_GENI_RX_FIFO_STATUS && mock->commands == 2 && mock->words) {
        if (mock->scenario == BadCount)
            return 0xFFFFFFFFU;
        if (mock->scenario == Overflow && mock->words == 1)
            return 2;
        if (mock->words > 4)
            return 4;
        return (mock->scenario == Short ? 0xA0000000U : 0x80000000U) | mock->words;
    }
    if (offset == UKE_GENI_M_IRQ_STATUS && mock->commands) {
        if (mock->scenario == Nack)
            return UKE_M_IRQ_GP_IRQ_1_NACK | UKE_M_IRQ_CMD_DONE;
        if (mock->scenario == Fault)
            return UKE_M_IRQ_GP_IRQ_4_ARB_LOST;
        if (mock->scenario == NoReply || mock->scenario == Wedged || mock->scenario == Abort)
            return 0;
        return mock->words <= 4 ? UKE_M_IRQ_CMD_DONE : UKE_M_IRQ_RX_FIFO_WM;
    }
    return mock->regs[offset / 4];
}

static void write_mock(void *context, uke_u32 offset, uke_u32 value)
{
    MOCK *mock = context;
    assert(offset % 4 == 0 && offset < UKE_GENI_SE_SPAN);
    ++mock->writes;
    switch (offset) {
    case UKE_GENI_M_CMD0:
        assert(mock->commands < 2);
        assert(value == (mock->commands == 0 ? 0x08009804U : 0x10009800U));
        assert(mock->regs[UKE_I2C_TX_TRANS_LEN / 4] == (mock->commands == 0 ? 1 : 0));
        assert(mock->regs[UKE_I2C_RX_TRANS_LEN / 4] == (mock->commands == 0 ? 0 : 68));
        assert(mock->regs[UKE_GENI_SER_M_CLK_CFG / 4] == 0x21);
        assert(mock->regs[UKE_I2C_SCL_COUNTERS / 4] == 0x702818);
        assert(mock->regs[UKE_GENI_CLK_SEL / 4] == 2);
        if (++mock->commands == 2)
            mock->words = 17;
        if (mock->scenario == Wedged || mock->scenario == Abort || mock->scenario == NoReply)
            mock->regs[UKE_GENI_STATUS / 4] = 1;
        return;
    case UKE_GENI_TX_FIFO0:
        assert(mock->commands == 1 && value == 0x4C);
        return;
    case UKE_GENI_M_CMD_CTRL_REG:
        if (value == UKE_GENI_M_CMD_CANCEL)
            ++mock->cancels;
        else {
            assert(value == UKE_GENI_M_CMD_ABORT);
            ++mock->aborts;
        }
        if (mock->scenario == NoReply || (mock->scenario == Abort && mock->aborts))
            mock->regs[UKE_GENI_STATUS / 4] = 0;
        return;
    case UKE_GENI_M_IRQ_CLEAR:
        return;
    case UKE_GENI_SE_IRQ_EN:
    case UKE_GENI_M_IRQ_EN:
    case UKE_GENI_S_IRQ_EN:
    case UKE_GENI_TX_WATERMARK:
    case UKE_GENI_RX_WATERMARK:
    case UKE_GENI_RX_RFR_WATERMARK:
    case UKE_GENI_TX_PACKING_CFG0:
    case UKE_GENI_TX_PACKING_CFG1:
    case UKE_GENI_RX_PACKING_CFG0:
    case UKE_GENI_RX_PACKING_CFG1:
    case UKE_I2C_TX_TRANS_LEN:
    case UKE_I2C_RX_TRANS_LEN:
        if (mock->scenario != Readback || offset != UKE_GENI_TX_PACKING_CFG0)
            mock->regs[offset / 4] = value;
        return;
    default:
        assert(0);
    }
}

static void wait_mock(void *context)
{
    MOCK *mock = context;
    assert(++mock->waits <= 4300);
}

static MUYU_BUS setup(MOCK *mock)
{
    memset(mock, 0, sizeof(*mock));
    mock->regs[0x68 / 4] = 0x301;
    mock->regs[UKE_GENI_IOS / 4] = 3;
    mock->regs[UKE_GENI_OUTPUT_CTRL / 4] = 0x7F;
    mock->regs[UKE_GENI_HW_PARAM_0 / 4] = 0x20100000U;
    mock->regs[UKE_GENI_HW_PARAM_1 / 4] = 0x20100000U;
    mock->regs[UKE_GENI_SE_IRQ_EN / 4] = 15;
    mock->regs[UKE_GENI_RX_WATERMARK / 4] = 1;
    mock->regs[UKE_GENI_CLK_SEL / 4] = 2;
    mock->regs[UKE_GENI_SER_M_CLK_CFG / 4] = 0x21;
    mock->regs[UKE_I2C_SCL_COUNTERS / 4] = 0x702818;
    MUYU_BUS bus = { .context = mock, .read = read_mock, .write = write_mock,
                     .wait = wait_mock, .slot = 2 };
    return bus;
}

static void test_targets(void)
{
    uke_u8 properties[] = {
        1,0,0,0,28,0,0,0,0x8E,25,0,2,0,1,2,0,0,1,6,0,
        0x80,0x1A,6,0,0x4C,0,0x5C,0x5F,0x53,0x42,0x2E,0x49,0x32,0x43,0x33,0
    };
    assert(MuyuConnection(properties, sizeof(properties)));
    for (uke_u32 length = 0; length < sizeof(properties); ++length)
        assert(!MuyuConnection(properties, length));
    for (uke_u32 index = 0; index < sizeof(properties); ++index) {
        properties[index] ^= 1;
        assert(!MuyuConnection(properties, sizeof(properties)));
        properties[index] ^= 1;
    }
    properties[4] = 18;
    assert(MuyuConnection(properties, 26));
    for (uke_u32 address = 0; address < 65536; ++address) {
        properties[24] = (uke_u8)address;
        properties[25] = (uke_u8)(address >> 8);
        assert(MuyuConnection(properties, 26) == (address == 0x4C));
    }
    properties[24] = 0x4C;
    properties[25] = 0;
    memset(properties + 20, 0, 4);
    assert(!MuyuConnection(properties, 26));
}

int main(void)
{
    MOCK mock;
    uke_u8 frame[70] = {0xCC};
    frame[69] = 0xDD;
    test_targets();
    const uke_u32 bad[][2] = {
        {0x68, 0x102}, {0x64, 1}, {UKE_GENI_GSI_EVENT_EN, 1}, {UKE_GENI_DMA_MODE_EN, 1},
        {UKE_GENI_STATUS, 1}, {UKE_GENI_M_IRQ_STATUS, 1}, {UKE_GENI_S_IRQ_STATUS, 1},
        {UKE_GENI_TX_FIFO_STATUS, 1}, {UKE_GENI_RX_FIFO_STATUS, 1}, {UKE_GENI_HW_PARAM_0, 0},
        {UKE_GENI_HW_PARAM_1, 0x20000000U}, {UKE_GENI_IOS, 1}, {UKE_GENI_OUTPUT_CTRL, 0},
        {UKE_GENI_CLK_SEL, 5}, {UKE_GENI_SER_M_CLK_CFG, ~0U}, {UKE_I2C_SCL_COUNTERS, 0}
    };
    for (size_t index = 0; index < sizeof(bad) / sizeof(bad[0]); ++index) {
        MUYU_BUS bus = setup(&mock);
        mock.regs[bad[index][0] / 4] = bad[index][1];
        assert(MuyuReadFrame(&bus, frame + 1) != MuyuReady && mock.writes == 0);
    }
    const MUYU_RESULT expected[] = {
        MuyuReady, MuyuNack, MuyuTransferError, MuyuTimeout, MuyuShortRead, MuyuBadFifo,
        MuyuBadFifo, MuyuStuck, MuyuTimeout, MuyuTransferError
    };
    for (int scenario = Normal; scenario <= Readback; ++scenario) {
        MUYU_BUS bus = setup(&mock);
        mock.scenario = (SCENARIO)scenario;
        MOCK before = mock;
        assert(MuyuInspect(&bus) == MuyuReady && mock.writes == 0);
        assert(MuyuReadFrame(&bus, frame + 1) == expected[scenario]);
        assert(frame[0] == 0xCC && frame[69] == 0xDD);
        if (scenario != Wedged)
            assert(!memcmp(before.regs, mock.regs, sizeof(mock.regs)));
        if (scenario == Normal)
            assert(bus.received == 68 && MuyuReportTypes(frame + 1, 68) == 1);
        if (scenario == Readback)
            assert(mock.commands == 0);
        if (scenario == NoReply || scenario == Abort || scenario == Wedged)
            assert(mock.cancels == 1 && mock.aborts == (scenario != NoReply));
    }
    uke_u8 mixed[68] = {0x57,0x2C,0x39,0x06};
    mixed[8] = 0x05;
    mixed[17] = 0x02;
    mixed[25] = 0x19;
    assert(MuyuReportTypes(mixed, 68) == 15);
    for (uke_u32 size = 0; size < 68; ++size)
        assert(!MuyuReportTypes(mixed, size));
    mixed[0] = 0x5C;
    assert(!MuyuReportTypes(mixed, 68));
    puts("PASS muyu I2C3 RH 65536 addresses, 16 no-write guards, 10 FIFO scenarios and frame types");
    return 0;
}
