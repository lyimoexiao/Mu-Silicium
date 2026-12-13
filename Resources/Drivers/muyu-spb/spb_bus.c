#include "spb_bus.h"

static const MUYU_PORT ports[] = {
    { 0,  "I2C0", 0x00A80000, 0x00118004, 0x181, 0x007C0000, 400000 },
    { 12, "IC12", 0x00890000, 0x0011E4E4, 0x26A, 0x0000010F, 400000 },
    { 11, "IC11", 0x0088C000, 0x0011E3AC, 0x269, 0x0000008F, 400000 },
    { 8,  "I2C8", 0x00880000, 0x0011E004, 0x195, 0x0000001F, 1000000 }
};

const MUYU_PORT *MuyuPort(uke_u64 base)
{
    UKE_I2C_HW_CONFIG config;
    if (!UkeI2cLookupHardwareConfig(base, &config))
        return 0;
    for (uke_u32 index = 0; index < sizeof(ports) / sizeof(ports[0]); ++index) {
        const MUYU_PORT *port = &ports[index];
        if (base == port->engine && config.VoteMask == port->votes &&
            config.VoteRegOffset == (port->number ? 0x52010U : 0x52008U) &&
            config.HaltRegOffset + 0x100000U == port->branch &&
            config.CmdRcgrOffset == config.HaltRegOffset + 12)
            return port;
    }
    return 0;
}

int MuyuEnabled(const MUYU_PORT *port, uke_u32 mask)
{
    return port && !(mask & ~MUYU_BUS_MASK) && (mask & (1U << port->number));
}

MUYU_PART MuyuPart(const MUYU_PORT *port, uke_u32 address)
{
    if (!port)
        return SpbUnknown;
    switch (port->number) {
    case 0:
        return address == 0x11 ? SpbLight : address == 0x0E ? SpbUsbMux : SpbUnknown;
    case 12:
        return address == 0x11 ? SpbLight : address == 0x57 ? SpbNfc : SpbUnknown;
    case 11:
        return address >= 0x34 && address <= 0x37 ? SpbAmplifier : SpbUnknown;
    case 8:
        return address == 0x10 ? SpbFrontCamera : address == 0x51 ? SpbCameraEeprom : SpbUnknown;
    default:
        return SpbUnknown;
    }
}

int MuyuTarget(const MUYU_PORT *port, const uke_u8 *properties, uke_u32 size, uke_u8 *address)
{
    UKE_I2C_TARGET_PARAMS target;
    if (!port || !properties || !address || (size != 26 && size != 36 && size != 37) ||
        !UkeI2cParseRhConnectionProperties(properties, size, &target))
        return 0;
    const uke_u8 *desc = properties + 8;
    if (properties[0] != 1 || properties[1] || properties[2] || properties[3] ||
        properties[4] != size - 8 || properties[5] || properties[6] || properties[7] ||
        desc[2] || desc[3] != 2 || desc[4] || desc[6] != 2 || desc[7] || desc[8] ||
        desc[9] != 1 || desc[10] != 6 || desc[11] || !(desc[12] | desc[13] | desc[14] | desc[15]) ||
        target.ConnectionSpeed != port->speed)
        return 0;
    if (size == 26) {
        if (desc[1] != 15 && desc[1] != 25 && desc[1] != 26)
            return 0;
    } else {
        const char *prefix = size == 36 ? "\\_SB." : "\\_SB_.";
        if (desc[1] != size - 11)
            return 0;
        for (uke_u32 index = 0; index < size - 31; ++index)
            if (desc[18 + index] != prefix[index])
                return 0;
        for (uke_u32 index = 0; index < 5; ++index)
            if (properties[size - 5 + index] != port->name[index])
                return 0;
    }
    MUYU_PART part = MuyuPart(port, target.SlaveAddress);
    if (part != SpbLight && part != SpbAmplifier && part != SpbFrontCamera)
        return 0;
    *address = (uke_u8)target.SlaveAddress;
    return 1;
}

int MuyuAllowed(const MUYU_PORT *port, uke_u8 address, const uke_u8 *selector,
                uke_u32 tx, uke_u32 rx)
{
    if (!selector)
        return 0;
    switch (MuyuPart(port, address)) {
    case SpbLight:
        return tx == 1 && rx == 1 && (selector[0] == 4 || selector[0] == 5 || selector[0] == 8);
    case SpbAmplifier:
        return tx == 1 && rx == 2 && selector[0] == 0;
    case SpbFrontCamera:
        return tx == 2 && rx == 2 && selector[0] == 0x30 && selector[1] == 0x0A;
    default:
        return 0;
    }
}

static uke_u32 read_reg(MUYU_ENGINE *engine, uke_u32 offset)
{
    return engine->read(engine->context, offset);
}

static void write_reg(MUYU_ENGINE *engine, uke_u32 offset, uke_u32 value)
{
    engine->write(engine->context, offset, value);
}

static int dirty_fifo(MUYU_ENGINE *engine)
{
    return (read_reg(engine, UKE_GENI_TX_FIFO_STATUS) & 0x0FFFFFFFU) ||
           (read_reg(engine, UKE_GENI_RX_FIFO_STATUS) & UKE_GENI_RX_FIFO_WORD_COUNT);
}

static MUYU_RESULT inspect(MUYU_ENGINE *engine)
{
    uke_u32 revision = read_reg(engine, 0x68);
    if (((revision >> 8) & 0xFF) != UKE_GENI_PROTO_I2C)
        return BusWrongProtocol;
    if (!UkeI2cIsEngineUsable(revision, read_reg(engine, 0x64)) ||
        read_reg(engine, UKE_GENI_DMA_MODE_EN) || read_reg(engine, UKE_GENI_GSI_EVENT_EN))
        return BusNotFifo;
    if (read_reg(engine, UKE_GENI_STATUS) || read_reg(engine, UKE_GENI_M_IRQ_STATUS) ||
        read_reg(engine, UKE_GENI_S_IRQ_STATUS) || dirty_fifo(engine))
        return BusBusy;
    uke_u32 tx = read_reg(engine, UKE_GENI_HW_PARAM_0);
    uke_u32 rx = read_reg(engine, UKE_GENI_HW_PARAM_1);
    engine->depth = (rx >> 16) & 0xFFU;
    uke_u32 txDepth = (tx >> 16) & 0xFFU;
    if (((tx >> 24) & 63U) != 32 || ((rx >> 24) & 63U) != 32 ||
        txDepth < 4 || txDepth > 64 || engine->depth < 4 || engine->depth > 64)
        return BusBadFifo;
    uke_u32 lines = read_reg(engine, UKE_GENI_IOS);
    if (lines == 0xFFFFFFFFU || (lines & 3) != 3 || read_reg(engine, UKE_GENI_OUTPUT_CTRL) != 0x7F)
        return BusLinesLow;
    return BusReady;
}

static MUYU_RESULT segment(MUYU_ENGINE *engine, uke_u8 address, const uke_u8 *selector,
                           uke_u32 length, uke_u8 *output)
{
    int receive = output != 0;
    write_reg(engine, UKE_I2C_TX_TRANS_LEN, receive ? 0 : length);
    write_reg(engine, UKE_I2C_RX_TRANS_LEN, receive ? length : 0);
    if (read_reg(engine, UKE_I2C_TX_TRANS_LEN) != (receive ? 0 : length) ||
        read_reg(engine, UKE_I2C_RX_TRANS_LEN) != (receive ? length : 0)) {
        engine->stopped = 1;
        return BusTransferError;
    }
    write_reg(engine, UKE_GENI_M_CMD0, UkeI2cBuildMCmd0(
        receive ? UKE_I2C_M_CMD_READ : UKE_I2C_M_CMD_WRITE, address, !receive));
    if (!receive)
        write_reg(engine, UKE_GENI_TX_FIFO0, UkeI2cPackFifoWord(selector, length));
    for (uke_u32 poll = 0; poll < 2000; ++poll) {
        engine->irq = read_reg(engine, UKE_GENI_M_IRQ_STATUS);
        if (engine->irq & UKE_M_IRQ_GP_IRQ_1_NACK)
            return BusNack;
        if (engine->irq & (UKE_I2C_M_IRQ_ERROR_MASK | UKE_M_IRQ_CMD_CANCEL | 0x33000000U))
            return BusTransferError;
        if (engine->irq & UKE_M_IRQ_CMD_DONE) {
            if (receive) {
                uke_u32 words, last;
                if (!UkeI2cDecodeRxFifoStatus(read_reg(engine, UKE_GENI_RX_FIFO_STATUS),
                                              engine->depth, &words, &last) || words > 1 || last > length)
                    return BusBadFifo;
                if (!words || last != length)
                    return BusShortRead;
                UkeI2cUnpackFifoWord(read_reg(engine, UKE_GENI_RX_FIFO0), output, length);
            }
            write_reg(engine, UKE_GENI_M_IRQ_CLEAR, engine->irq);
            return BusReady;
        }
        engine->wait(engine->context);
    }
    return BusTimeout;
}

static int idle(MUYU_ENGINE *engine)
{
    for (uke_u32 poll = 0; poll < 100; ++poll) {
        if (!(read_reg(engine, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE))
            return 1;
        engine->wait(engine->context);
    }
    return 0;
}

MUYU_RESULT MuyuRead(MUYU_ENGINE *engine, const MUYU_PORT *port, uke_u8 address,
                     const uke_u8 *selector, uke_u32 tx, uke_u8 *output, uke_u32 rx)
{
    static const uke_u32 registers[] = {
        UKE_GENI_SE_IRQ_EN, UKE_GENI_M_IRQ_EN, UKE_GENI_S_IRQ_EN,
        UKE_GENI_TX_WATERMARK, UKE_GENI_RX_WATERMARK, UKE_GENI_RX_RFR_WATERMARK,
        UKE_GENI_TX_PACKING_CFG0, UKE_GENI_TX_PACKING_CFG1,
        UKE_GENI_RX_PACKING_CFG0, UKE_GENI_RX_PACKING_CFG1,
        UKE_I2C_TX_TRANS_LEN, UKE_I2C_RX_TRANS_LEN
    };
    enum { count = sizeof(registers) / sizeof(registers[0]) };
    uke_u32 saved[count];
    uke_u8 buffer[2] = {0};
    if (!engine || engine->stopped || engine->slot > 7 || !output ||
        !MuyuAllowed(port, address, selector, tx, rx))
        return BusDenied;
    MUYU_RESULT result = inspect(engine);
    if (result != BusReady)
        return result;
    UKE_I2C_TIMING_SPEC timing;
    UkeI2cSelectTiming(port->speed, &timing);
    if (port->speed == 1000000) {
        timing.THigh = 3;
        timing.TLow = 9;
    }
    if (read_reg(engine, UKE_GENI_CLK_SEL) != engine->slot ||
        read_reg(engine, UKE_GENI_SER_M_CLK_CFG) != UkeI2cBuildSerClkCfg(&timing) ||
        read_reg(engine, UKE_I2C_SCL_COUNTERS) != UkeI2cBuildSclCounters(&timing))
        return BusNoXo;
    const uke_u32 settings[] = {
        0, 0, 0, 0, 0, engine->depth - 2,
        UKE_PACKING_8BIT_CFG0, UKE_PACKING_8BIT_CFG1, UKE_PACKING_8BIT_CFG0, UKE_PACKING_8BIT_CFG1
    };
    for (uke_u32 index = 0; index < count; ++index)
        saved[index] = read_reg(engine, registers[index]);
    uke_u32 changed = 0;
    for (uke_u32 index = 0; index < sizeof(settings) / sizeof(settings[0]); ++index) {
        write_reg(engine, registers[index], settings[index]);
        ++changed;
        if (read_reg(engine, registers[index]) != settings[index]) {
            result = BusTransferError;
            goto restore;
        }
    }
    changed = count;
    result = segment(engine, address, selector, tx, 0);
    if (result == BusReady)
        result = segment(engine, address, 0, rx, buffer);
    if (!idle(engine)) {
        write_reg(engine, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_CANCEL);
        if (!idle(engine)) {
            write_reg(engine, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_ABORT);
            if (!idle(engine)) {
                engine->stopped = 1;
                return BusStuck;
            }
        }
        result = BusTimeout;
    }
    uke_u32 pending = read_reg(engine, UKE_GENI_M_IRQ_STATUS);
    if (pending && pending != 0xFFFFFFFFU)
        write_reg(engine, UKE_GENI_M_IRQ_CLEAR, pending);
    if (pending == 0xFFFFFFFFU || read_reg(engine, UKE_GENI_STATUS) ||
        read_reg(engine, UKE_GENI_S_IRQ_STATUS)) {
        engine->stopped = 1;
        return BusStuck;
    }
    if (dirty_fifo(engine)) {
        engine->stopped = 1;
        if (result == BusReady)
            result = BusBadFifo;
    }
restore:
    while (changed) {
        if (engine->stopped && changed <= 3)
            break;
        --changed;
        write_reg(engine, registers[changed], saved[changed]);
        if (read_reg(engine, registers[changed]) != saved[changed]) {
            engine->stopped = 1;
            result = BusStuck;
        }
    }
    if (result == BusTimeout)
        engine->stopped = 1;
    if (result == BusReady) {
        for (uke_u32 index = 0; index < rx; ++index)
            output[index] = buffer[index];
    }
    return result;
}
