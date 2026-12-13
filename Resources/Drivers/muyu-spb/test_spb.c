#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "spb_bus.h"
#include "backlight.h"
#include "muyu_media.h"

typedef enum {
    Normal, Nack, Lost, Timeout, Abort, Stuck, Short, Excess, BadLast, Readback, LateError, BadTx, BadRx
} SCENARIO;

typedef struct {
    const MUYU_PORT *port;
    uke_u8 address;
    uke_u32 regs[UKE_GENI_SE_SPAN / 4];
    uke_u32 commands, writes, waits, cancels, aborts;
    uke_u32 tx, rx, reply, selector;
    SCENARIO scenario;
    int stopped;
} MOCK;

static uke_u32 mock_read(void *context, uke_u32 offset)
{
    MOCK *mock = context;
    assert(offset % 4 == 0 && offset < UKE_GENI_SE_SPAN);
    if (offset == UKE_GENI_RX_FIFO0) {
        assert(mock->regs[UKE_GENI_RX_FIFO_STATUS / 4]);
        mock->regs[UKE_GENI_RX_FIFO_STATUS / 4] = 0;
        return mock->reply;
    }
    return mock->regs[offset / 4];
}

static void mock_write(void *context, uke_u32 offset, uke_u32 value)
{
    MOCK *mock = context;
    assert(offset % 4 == 0 && offset < UKE_GENI_SE_SPAN);
    ++mock->writes;
    switch (offset) {
    case UKE_GENI_M_CMD0: {
        int receive = mock->commands++ % 2;
        assert(value == ((receive ? 0x10000000U : 0x08000004U) | ((uke_u32)mock->address << 9)));
        assert(mock->regs[UKE_I2C_TX_TRANS_LEN / 4] == (receive ? 0 : mock->tx));
        assert(mock->regs[UKE_I2C_RX_TRANS_LEN / 4] == (receive ? mock->rx : 0));
        assert(mock->regs[UKE_GENI_CLK_SEL / 4] == 3);
        assert(mock->regs[UKE_GENI_SER_M_CLK_CFG / 4] == (mock->port->number == 8 ? 0x11 : 0x21));
        assert(mock->regs[UKE_I2C_SCL_COUNTERS / 4] == (mock->port->number == 8 ? 0x302412 : 0x702818));
        assert(!mock->regs[UKE_GENI_M_IRQ_STATUS / 4]);
        uke_u32 irq = UKE_M_IRQ_CMD_DONE;
        if (mock->scenario == Nack || (mock->scenario == LateError && receive))
            irq |= UKE_M_IRQ_GP_IRQ_1_NACK;
        else if (mock->scenario == Lost)
            irq |= UKE_M_IRQ_GP_IRQ_4_ARB_LOST;
        else if (mock->scenario == Timeout || mock->scenario == Abort || mock->scenario == Stuck) {
            mock->regs[UKE_GENI_STATUS / 4] = 1;
            irq = 0;
        } else if (receive) {
            uke_u32 fifo = 0x80000001U | (mock->rx << 28);
            if (mock->scenario == Short)
                fifo = mock->rx == 1 ? 0 : 0x90000001U;
            if (mock->scenario == Excess)
                fifo = 0x90000002U;
            if (mock->scenario == BadLast)
                fifo = 0xD0000001U;
            mock->regs[UKE_GENI_RX_FIFO_STATUS / 4] = fifo;
        }
        mock->regs[UKE_GENI_M_IRQ_STATUS / 4] = irq;
        return;
    }
    case UKE_GENI_TX_FIFO0:
        assert(mock->commands % 2 && value == mock->selector);
        return;
    case UKE_GENI_M_IRQ_CLEAR:
        assert(value == mock->regs[UKE_GENI_M_IRQ_STATUS / 4]);
        mock->regs[UKE_GENI_M_IRQ_STATUS / 4] = 0;
        return;
    case UKE_GENI_M_CMD_CTRL_REG:
        if (value == UKE_GENI_M_CMD_CANCEL)
            ++mock->cancels;
        else {
            assert(value == UKE_GENI_M_CMD_ABORT && mock->cancels == 1);
            ++mock->aborts;
        }
        if (mock->scenario == Timeout || (mock->scenario == Abort && mock->aborts))
            mock->regs[UKE_GENI_STATUS / 4] = 0;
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
        if ((mock->scenario != Readback || offset != UKE_GENI_TX_PACKING_CFG0) &&
            (mock->scenario != BadTx || offset != UKE_I2C_TX_TRANS_LEN) &&
            (mock->scenario != BadRx || offset != UKE_I2C_RX_TRANS_LEN))
            mock->regs[offset / 4] = value;
        return;
    default:
        assert(0);
    }
}

static void mock_wait(void *context)
{
    MOCK *mock = context;
    assert(++mock->waits <= 2300);
}

static void initialize(MOCK *mock, const MUYU_PORT *port, uke_u8 address)
{
    memset(mock, 0, sizeof(*mock));
    mock->port = port;
    mock->address = address;
    mock->regs[0x68 / 4] = 0x301;
    mock->regs[UKE_GENI_OUTPUT_CTRL / 4] = 0x7F;
    mock->regs[UKE_GENI_IOS / 4] = 3;
    mock->regs[UKE_GENI_HW_PARAM_0 / 4] = 0x20100000;
    mock->regs[UKE_GENI_HW_PARAM_1 / 4] = 0x20100000;
    mock->regs[UKE_GENI_SE_IRQ_EN / 4] = 15;
    mock->regs[UKE_GENI_CLK_SEL / 4] = 3;
    mock->regs[UKE_GENI_SER_M_CLK_CFG / 4] = port->number == 8 ? 0x11 : 0x21;
    mock->regs[UKE_I2C_SCL_COUNTERS / 4] = port->number == 8 ? 0x302412 : 0x702818;
    mock->regs[UKE_GENI_M_IRQ_EN / 4] = 0x102;
    mock->regs[UKE_GENI_TX_WATERMARK / 4] = 2;
    mock->regs[UKE_GENI_RX_RFR_WATERMARK / 4] = 9;
}

static MUYU_RESULT transfer(MOCK *mock, const uke_u8 *selector, uke_u32 tx, uke_u8 *output, uke_u32 rx)
{
    MUYU_ENGINE engine = { .context = mock, .read = mock_read, .write = mock_write,
                           .wait = mock_wait, .slot = 3 };
    mock->tx = tx;
    mock->rx = rx;
    mock->selector = UkeI2cPackFifoWord(selector, tx);
    engine.stopped = mock->stopped;
    MUYU_RESULT result = MuyuRead(&engine, mock->port, mock->address, selector, tx, output, rx);
    mock->stopped = engine.stopped;
    return result;
}

static long light_read(void *target, unsigned char selector, unsigned char *value)
{
    MOCK *mock = target;
    const uke_u8 order[] = {4, 5, 8};
    assert(selector == order[mock->commands / 2 % 3]);
    mock->reply = selector == 4 ? 5 : selector == 5 ? 0xA0 : mock->port->number ? 0x3F : 0x7F;
    return transfer(mock, &selector, 1, value, 1);
}

static void test_connections(void)
{
    const uke_u32 bases[] = {0xA80000, 0x890000, 0x88C000, 0x880000};
    const uke_u32 branches[] = {0x118004, 0x11E4E4, 0x11E3AC, 0x11E004};
    const uke_u32 gsis[] = {0x181, 0x26A, 0x269, 0x195};
    const uke_u32 sda[] = {52, 176, 44, 0};
    const uke_u32 numbers[] = {0, 12, 11, 8};
    const uke_u8 mapping[] = {0, 1, 2, 2, 2, 2, 3};
    const uke_u8 addresses[] = {0x11, 0x11, 0x34, 0x35, 0x36, 0x37, 0x10};
    MOCK lights[2];
    FILE *input = NULL;
    assert(fopen_s(&input, "connections.bin", "rb") == 0);
    assert(input && !MuyuPort(0xA8C000) && !MuyuPort(0x100A80000ULL));
    for (uke_u32 index = 0; index < 7; ++index) {
        uke_u32 which = mapping[index];
        const MUYU_PORT *port = MuyuPort(bases[which]);
        UKE_I2C_HW_CONFIG setup;
        assert(port && port->branch == branches[which] && port->gsi == gsis[which]);
        assert(port->number == numbers[which] && (MUYU_BUS_MASK & (1U << port->number)));
        assert(UkeI2cLookupHardwareConfig(port->engine, &setup));
        assert(setup.Pins[0].Pin == sda[which] && setup.Pins[1].Pin == sda[which] + 1);
        uke_u8 props[37] = {1, 0, 0, 0, 28};
        assert(fread(props + 8, 1, 28, input) == 28);
        uke_u8 address = 0;
        assert(MuyuTarget(port, props, 36, &address) && address == addresses[index]);
        for (uke_u32 other = 0; other < 4; ++other)
            if (other != which)
                assert(!MuyuTarget(MuyuPort(bases[other]), props, 36, &address));
        for (uke_u32 length = 0; length < 36; ++length)
            assert(!MuyuTarget(port, props, length, &address));
        for (uke_u32 byte = 0; byte < 36; ++byte) {
            if (byte == 24)
                continue;
            props[byte] ^= 1;
            assert(!MuyuTarget(port, props, 36, &address));
            props[byte] ^= 1;
        }
        if (index < 2) {
            assert(MuyuLightBus(props + 8, 28) == (int)index);
            initialize(&lights[index], port, address);
        } else {
            MUYU_MEDIA_BUS media = index == 6 ? MuyuI2C8 : MuyuIC11;
            const MUYU_ID_READ *request = MuyuIdentity(media, address);
            assert(request);
            MOCK mock;
            initialize(&mock, port, address);
            mock.reply = index == 6 ? 0x3256 : 0x1321;
            uke_u8 response[4] = {0xAC, 0, 0, 0xCD};
            assert(transfer(&mock, request->selector, request->selectorBytes, response + 1, 2) == BusReady);
            assert(response[0] == 0xAC && response[3] == 0xCD && mock.commands == 2);
            assert(MuyuCheckIdentity(media, address, response + 1, 2));
        }
        memmove(props + 31, props + 30, 6);
        props[30] = '_';
        props[4] = 29;
        props[9] = 26;
        assert(MuyuTarget(port, props, 37, &address));
        if (index < 2)
            assert(MuyuLightBus(props + 8, 29) == (int)index);
        props[4] = 18;
        assert(MuyuTarget(port, props, 26, &address));
        props[9] = 25;
        for (uke_u32 candidate = 0; candidate < 65536; ++candidate) {
            props[24] = (uke_u8)candidate;
            props[25] = (uke_u8)(candidate >> 8);
            int valid = which < 2 ? candidate == 17 : which == 2 ?
                candidate >= 52 && candidate <= 55 : candidate == 16;
            assert(MuyuTarget(port, props, 26, &address) == valid);
        }
    }
    assert(fgetc(input) == EOF);
    fclose(input);
    MUYU_BACKLIGHT result;
    assert(MuyuReadLights(light_read, lights, lights + 1, &result));
    assert(lights[0].commands == 12 && lights[1].commands == 12);
    assert(result.version == 1 && result.light[0].enabled && !result.light[1].enabled);
    assert(result.light[0].dac == 1285 && result.light[1].dac == 1285);
    puts("PASS Resource Hub paths and all 16-bit addresses, 12 muyulight sequences, four AW88261 IDs, OV32D40 ID");
}

static void test_guards(void)
{
    const uke_u32 bases[] = {0xA80000, 0x890000, 0x88C000, 0x880000};
    const uke_u8 addresses[] = {17, 17, 52, 16};
    for (uke_u32 index = 0; index < 4; ++index) {
        const MUYU_PORT *port = MuyuPort(bases[index]);
        assert(!MuyuEnabled(port, 0) && !MuyuEnabled(port, ~0U) && MuyuEnabled(port, MUYU_BUS_MASK));
        assert(MuyuEnabled(port, 0x1001) == (index < 2));
        for (uke_u32 bit = 0; bit < 32; ++bit)
            assert(MuyuEnabled(port, 1U << bit) == (bit == port->number));
        for (uke_u32 reg = 0; reg < (index == 3 ? 65536U : 256U); ++reg) {
            uke_u8 command[] = {(uke_u8)reg, (uke_u8)(reg >> 8)};
            int valid = index < 2 ? reg == 4 || reg == 5 || reg == 8 : index == 2 ? !reg : reg == 0x0A30;
            assert(MuyuAllowed(port, addresses[index], command, index == 3 ? 2 : 1, index < 2 ? 1 : 2) == valid);
            assert(!MuyuAllowed(port, addresses[index], command, 0, 1));
            assert(!MuyuAllowed(port, addresses[index], command, 3, 2));
            assert(!MuyuAllowed(port, addresses[index], command, 1, 0));
            assert(!MuyuAllowed(port, addresses[index], command, 1, 3));
        }
    }
    assert(MuyuPart(MuyuPort(bases[0]), 14) == SpbUsbMux);
    assert(MuyuPart(MuyuPort(bases[1]), 87) == SpbNfc);
    assert(MuyuPart(MuyuPort(bases[3]), 81) == SpbCameraEeprom);
    const uke_u32 bad[][2] = {
        {0x68, 0x110}, {0x64, 1}, {UKE_GENI_GSI_EVENT_EN, 1}, {UKE_GENI_DMA_MODE_EN, 1},
        {UKE_GENI_STATUS, 1}, {UKE_GENI_M_IRQ_STATUS, 1}, {UKE_GENI_S_IRQ_STATUS, 1},
        {UKE_GENI_TX_FIFO_STATUS, 1}, {UKE_GENI_RX_FIFO_STATUS, 1}, {UKE_GENI_HW_PARAM_0, 0},
        {UKE_GENI_HW_PARAM_1, 0x20000000}, {UKE_GENI_IOS, 1}, {UKE_GENI_OUTPUT_CTRL, 0},
        {UKE_GENI_CLK_SEL, ~0U}, {UKE_GENI_SER_M_CLK_CFG, 0x11}, {UKE_I2C_SCL_COUNTERS, 0}
    };
    MOCK mock;
    uke_u8 selector[] = {4, 0};
    uke_u8 output = 0x55;
    for (size_t index = 0; index < sizeof(bad) / sizeof(bad[0]); ++index) {
        initialize(&mock, MuyuPort(bases[0]), 17);
        mock.regs[bad[index][0] / 4] = bad[index][1];
        assert(transfer(&mock, selector, 1, &output, 1) != BusReady && !mock.writes);
    }
    initialize(&mock, MuyuPort(bases[0]), 17);
    assert(transfer(&mock, selector, 2, &output, 1) == BusDenied && !mock.writes && output == 0x55);
    puts("PASS read-only timing, register allowlists, malformed lengths, 16 no-write guards");
}

static void test_faults(void)
{
    const MUYU_RESULT expected[] = {
        BusReady, BusNack, BusTransferError, BusTimeout, BusTimeout, BusStuck,
        BusShortRead, BusBadFifo, BusBadFifo, BusTransferError, BusNack, BusTransferError, BusTransferError
    };
    for (int scenario = Normal; scenario <= BadRx; ++scenario) {
        MOCK mock;
        initialize(&mock, MuyuPort(0x890000), 17);
        mock.reply = 0x7F;
        mock.scenario = (SCENARIO)scenario;
        MOCK before = mock;
        uke_u8 selector = 8, value = 0x53;
        assert(transfer(&mock, &selector, 1, &value, 1) == expected[scenario]);
        assert(value == (scenario == Normal ? 0x7F : 0x53));
        if (scenario == Timeout || scenario == Abort || scenario == Stuck)
            assert(mock.cancels == 1 && mock.aborts == (scenario != Timeout));
        if (scenario == Stuck || scenario == Excess || scenario == BadLast || scenario == BadTx || scenario == BadRx) {
            assert(mock.regs[UKE_GENI_SE_IRQ_EN / 4] == 0 && mock.stopped);
            if (scenario == Stuck)
                assert(mock.regs[UKE_GENI_STATUS / 4]);
            if (scenario == Excess || scenario == BadLast)
                assert(mock.regs[UKE_GENI_RX_FIFO_STATUS / 4]);
        } else {
            assert(!memcmp(before.regs, mock.regs, sizeof(mock.regs)));
        }
        if (scenario == Timeout || scenario == Abort)
            assert(mock.stopped);
        if (mock.stopped) {
            uke_u32 writes = mock.writes;
            assert(transfer(&mock, &selector, 1, &value, 1) == BusDenied && mock.writes == writes);
        }
        if (scenario == Readback || scenario == BadTx)
            assert(!mock.commands);
        if (scenario == BadRx)
            assert(mock.commands == 1);
    }
    puts("PASS FIFO repeated START, NACK in both phases, arbitration, bounded cancel/abort, short reads, register restore");
}

int main(void)
{
    test_connections();
    test_guards();
    test_faults();
    return 0;
}
