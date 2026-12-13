#pragma once

#include "uke_kbd_proto.h"

static uke_u32 MuyuReportTypes(const uke_u8 *frame, uke_u32 size)
{
    UKE_KBD_PARSED_REPORT report;
    uke_u32 offset = UKE_KBD_I2C_FRAME_HDR_LEN;
    uke_u32 mask = 0;
    if (size != UKE_KBD_I2C_READ_LEN || !UkeKbdValidateFrameHeader(frame, size))
        return 0;
    while (UkeKbdParseI2cFrameNext(frame, size, &offset, &report, 0)) {
        switch (report.ReportId) {
        case UKE_KBD_REPORT_ID_KBD: mask |= 1U; break;
        case UKE_KBD_REPORT_ID_MOUSE: mask |= 2U; break;
        case UKE_KBD_REPORT_ID_TP: mask |= 4U; break;
        case UKE_KBD_REPORT_ID_CONS: mask |= 8U; break;
        }
    }
    return mask;
}
