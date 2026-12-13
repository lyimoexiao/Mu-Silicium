#pragma once

#include <stdint.h>

#define MUYU_AW_LINK L"\\\\.\\MuyuAwId"
#define MUYU_AW_VERSION 1U
#define MUYU_AW_FIRST 0x34U
#define MUYU_AW_COUNT 4U
#define MUYU_AW_ALL 0x0FU
#define IOCTL_MUYU_AW_PROBE CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_READ_ACCESS)
#define IOCTL_MUYU_AW_REPORT CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS)

typedef struct {
    uint32_t address;
    int32_t status;
    uint32_t bytes;
    uint32_t observed;
} MUYU_AW_RESULT;

typedef struct {
    uint32_t version;
    int32_t status;
    uint32_t attempted;
    uint32_t matched;
    uint32_t openFailed;
    MUYU_AW_RESULT channel[MUYU_AW_COUNT];
} MUYU_AW_REPORT;

_Static_assert(sizeof(MUYU_AW_REPORT) == 84, "AW report ABI");
