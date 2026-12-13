#pragma once

#include "observer.h"

#define IOCTL_MUYU_RAILS_QUERY CTL_CODE(FILE_DEVICE_UNKNOWN, 0x943, METHOD_BUFFERED, FILE_READ_ACCESS)

typedef enum {
    MuyuSmpb1,
    MuyuSmpb2,
    MuyuRailCount
} MUYU_RAIL_ID;

typedef enum {
    MuyuRailUnavailable,
    MuyuRailMapped,
    MuyuRailDuplicate,
    MuyuRailRemapped,
    MuyuRailWrongDevice,
    MuyuRailIoError,
    MuyuRailTimeout,
    MuyuRailInvalidData,
    MuyuRailChanging,
    MuyuRailStable
} MUYU_RAIL_RESULT;

typedef struct {
    const MUYU_OBSERVER *owner;
    unsigned long limit;
    unsigned long apid[MuyuRailCount];
    MUYU_RAIL_RESULT state[MuyuRailCount];
} MUYU_RAIL_BUS;

typedef struct {
    unsigned short rawMv;
    unsigned short modelSelector;
    unsigned char modelStepMv;
    unsigned char matchesApInit;
    unsigned char matchesRfUp;
    unsigned char reserved;
} MUYU_RAIL_LEVEL;

typedef struct {
    unsigned short ppid;
    unsigned char type;
    unsigned char subtype;
    unsigned char digitalMajor;
    unsigned char digitalMinor;
    unsigned char status1;
    unsigned char vregOk;
    unsigned char modeControl;
    unsigned char enableControl;
    unsigned char softwareEnabled;
    unsigned char runningValid;
    MUYU_RAIL_LEVEL programmed;
    MUYU_RAIL_LEVEL running;
} MUYU_RAIL_SAMPLE;

typedef struct {
    unsigned long version;
    unsigned long sequence;
    unsigned long result[MuyuRailCount];
    MUYU_RAIL_SAMPLE sample[MuyuRailCount];
} MUYU_RAIL_SNAPSHOT;

int MuyuRailsStart(MUYU_RAIL_BUS *rails, const MUYU_OBSERVER *owner);
MUYU_RAIL_RESULT MuyuReadRail(MUYU_RAIL_BUS *rails, MUYU_RAIL_ID id, MUYU_RAIL_SAMPLE *sample);
