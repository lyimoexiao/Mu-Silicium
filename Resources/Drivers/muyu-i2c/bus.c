#include "bus.h"

#define GENI_IF_DISABLE 0x64U
#define GENI_FW_REVISION 0x68U
#define FIFO_ERRORS 0x33000000U
#define WAIT_POLLS 2000U

int MuyuConnection(const uke_u8 *properties, uke_u32 size)
{
    static const uke_u8 source[] = "\\_SB.I2C3";
    UKE_I2C_TARGET_PARAMS target;
    if (!properties || (size != 26 && size != 26 + sizeof(source)) ||
        !UkeI2cParseRhConnectionProperties(properties, size, &target))
        return 0;
    const uke_u8 *descriptor = properties + 8;
    if (properties[0] != 1 || properties[1] || properties[2] || properties[3] ||
        properties[4] != size - 8 || descriptor[1] != 15 + sizeof(source) ||
        descriptor[2] || descriptor[3] != 2 || descriptor[4] || descriptor[6] != 2 ||
        descriptor[7] || descriptor[8] || descriptor[9] != 1 || descriptor[10] != 6 ||
        descriptor[11] || !(descriptor[12] | descriptor[13] | descriptor[14] | descriptor[15]) ||
        target.SlaveAddress != MUYU_KBD_ADDRESS || target.ConnectionSpeed != MUYU_KBD_HZ)
        return 0;
    if (size > 26) {
        for (uke_u32 index = 0; index < sizeof(source); ++index)
            if (descriptor[18 + index] != source[index])
                return 0;
    }
    return 1;
}

static uke_u32 read_reg(MUYU_BUS *bus, uke_u32 offset)
{
    return bus->read(bus->context, offset);
}

static void write_reg(MUYU_BUS *bus, uke_u32 offset, uke_u32 value)
{
    bus->write(bus->context, offset, value);
}

MUYU_RESULT MuyuInspect(MUYU_BUS *bus)
{
    bus->revision = read_reg(bus, GENI_FW_REVISION);
    bus->interfaces = read_reg(bus, GENI_IF_DISABLE);
    if ((bus->revision >> 8 & 0xFFU) != UKE_GENI_PROTO_I2C)
        return MuyuWrongProtocol;
    if (!UkeI2cIsEngineUsable(bus->revision, bus->interfaces) ||
        read_reg(bus, UKE_GENI_DMA_MODE_EN) || read_reg(bus, UKE_GENI_GSI_EVENT_EN))
        return MuyuNotFifo;
    if (read_reg(bus, UKE_GENI_STATUS) || read_reg(bus, UKE_GENI_M_IRQ_STATUS) ||
        read_reg(bus, UKE_GENI_S_IRQ_STATUS) ||
        (read_reg(bus, UKE_GENI_TX_FIFO_STATUS) & 0x0FFFFFFFU) ||
        (read_reg(bus, UKE_GENI_RX_FIFO_STATUS) & UKE_GENI_RX_FIFO_WORD_COUNT))
        return MuyuBusy;
    uke_u32 tx = read_reg(bus, UKE_GENI_HW_PARAM_0);
    uke_u32 rx = read_reg(bus, UKE_GENI_HW_PARAM_1);
    bus->depth = (rx >> 16) & 0xFFU;
    if (((tx >> 24) & 63U) != 32 || ((rx >> 24) & 63U) != 32 ||
        ((tx >> 16) & 0xFFU) < 4 || bus->depth < 4 || bus->depth > 64)
        return MuyuBadFifo;
    bus->lines = read_reg(bus, UKE_GENI_IOS);
    if (bus->lines == 0xFFFFFFFFU || (bus->lines & 3U) != 3U ||
        read_reg(bus, UKE_GENI_OUTPUT_CTRL) != 0x7FU)
        return MuyuLinesLow;
    UKE_I2C_TIMING_SPEC timing;
    UkeI2cSelectTiming(MUYU_KBD_HZ, &timing);
    if (bus->slot > 7 || read_reg(bus, UKE_GENI_CLK_SEL) != bus->slot ||
        read_reg(bus, UKE_GENI_SER_M_CLK_CFG) != UkeI2cBuildSerClkCfg(&timing) ||
        read_reg(bus, UKE_I2C_SCL_COUNTERS) != UkeI2cBuildSclCounters(&timing))
        return MuyuNoXo;
    return MuyuReady;
}

static MUYU_RESULT segment(MUYU_BUS *bus, uke_u8 *frame)
{
    int receive = frame != 0;
    write_reg(bus, UKE_I2C_TX_TRANS_LEN, receive ? 0 : 1);
    write_reg(bus, UKE_I2C_RX_TRANS_LEN, receive ? UKE_KBD_I2C_READ_LEN : 0);
    write_reg(bus, UKE_GENI_M_CMD0, UkeI2cBuildMCmd0(
        receive ? UKE_I2C_M_CMD_READ : UKE_I2C_M_CMD_WRITE, MUYU_KBD_ADDRESS, !receive));
    if (!receive)
        write_reg(bus, UKE_GENI_TX_FIFO0, UKE_KBD_I2C_READ_CMD_BYTE);
    for (uke_u32 poll = 0; poll < WAIT_POLLS; ++poll) {
        uke_u32 irq = read_reg(bus, UKE_GENI_M_IRQ_STATUS);
        bus->irq = irq;
        if (irq & UKE_M_IRQ_GP_IRQ_1_NACK)
            return MuyuNack;
        if (irq & (UKE_I2C_M_IRQ_ERROR_MASK | UKE_M_IRQ_CMD_CANCEL | FIFO_ERRORS))
            return MuyuTransferError;
        if (receive) {
            uke_u32 words, last;
            if (!UkeI2cDecodeRxFifoStatus(read_reg(bus, UKE_GENI_RX_FIFO_STATUS),
                                          bus->depth, &words, &last))
                return MuyuBadFifo;
            for (uke_u32 index = 0; index < words; ++index) {
                uke_u32 bytes = index + 1 == words ? last : 4;
                if (bytes > UKE_KBD_I2C_READ_LEN - bus->received)
                    return MuyuBadFifo;
                UkeI2cUnpackFifoWord(read_reg(bus, UKE_GENI_RX_FIFO0),
                                     frame + bus->received, bytes);
                bus->received += bytes;
            }
        }
        if (irq & UKE_M_IRQ_CMD_DONE) {
            write_reg(bus, UKE_GENI_M_IRQ_CLEAR, irq);
            return receive && bus->received != UKE_KBD_I2C_READ_LEN ? MuyuShortRead : MuyuReady;
        }
        bus->wait(bus->context);
    }
    return MuyuTimeout;
}

static int idle(MUYU_BUS *bus)
{
    for (uke_u32 attempt = 0; attempt < 100; ++attempt) {
        if (!(read_reg(bus, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE))
            return 1;
        bus->wait(bus->context);
    }
    return 0;
}

MUYU_RESULT MuyuReadFrame(MUYU_BUS *bus, uke_u8 *frame)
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
    bus->received = 0;
    bus->irq = 0;
    if (!frame || bus->slot > 7)
        return MuyuTransferError;
    MUYU_RESULT result = MuyuInspect(bus);
    if (result != MuyuReady)
        return result;
    const uke_u32 values[] = {
        0, 0, 0, 0, 0, bus->depth - 2,
        UKE_PACKING_8BIT_CFG0, UKE_PACKING_8BIT_CFG1,
        UKE_PACKING_8BIT_CFG0, UKE_PACKING_8BIT_CFG1
    };
    for (uke_u32 index = 0; index < count; ++index)
        saved[index] = read_reg(bus, registers[index]);
    for (uke_u32 index = 0; index < sizeof(values) / sizeof(values[0]); ++index) {
        write_reg(bus, registers[index], values[index]);
        if (read_reg(bus, registers[index]) != values[index]) {
            for (uke_u32 restore = index + 1; restore > 0; --restore)
                write_reg(bus, registers[restore - 1], saved[restore - 1]);
            return MuyuTransferError;
        }
    }
    result = segment(bus, 0);
    if (result == MuyuReady)
        result = segment(bus, frame);
    if (!idle(bus)) {
        write_reg(bus, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_CANCEL);
        if (!idle(bus)) {
            write_reg(bus, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_ABORT);
            if (!idle(bus))
                return MuyuStuck;
        }
        result = MuyuTimeout;
    }
    write_reg(bus, UKE_GENI_M_IRQ_CLEAR, read_reg(bus, UKE_GENI_M_IRQ_STATUS));
    for (uke_u32 index = count; index > 0; --index)
        write_reg(bus, registers[index - 1], saved[index - 1]);
    return result;
}
