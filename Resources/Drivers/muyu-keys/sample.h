#pragma once
#include "power.h"

enum { VolumeUp = 1, VolumeDown = 2, PowerKey = 4, AllKeys = 7 };

typedef struct {
    unsigned char previous;
    unsigned char valid;
    unsigned char enabled;
    unsigned char stable;
} MUYU_KEY_FILTER;

static unsigned char SampleKeys(MUYU_KEY_FILTER *filter, MUYU_READ_BYTES readBytes, void *context)
{
    unsigned char pon, gpio, sample = 0, valid = 0;
    if (readBytes(context, 0, 0x13, 0x10, &pon, 1) == 0 && pon != 0xff) {
        valid |= PowerKey | VolumeDown;
        if (pon & 0x80) sample |= PowerKey;
        if (pon & 0x40) sample |= VolumeDown;
    }
    if (readBytes(context, 1, 0x8d, 0x10, &gpio, 1) == 0 && gpio != 0xff) {
        valid |= VolumeUp;
        if (!(gpio & 1)) sample |= VolumeUp;
    }
    unsigned char confirmed = (unsigned char)(valid & filter->valid & ~(sample ^ filter->previous));
    filter->enabled = (unsigned char)((filter->enabled | (confirmed & ~sample)) & valid);
    filter->stable = (unsigned char)(((filter->stable & ~confirmed) | (sample & confirmed)) & filter->enabled);
    filter->previous = sample;
    filter->valid = valid;
    return filter->stable;
}

static int ReadRtc(MUYU_READ_BYTES readBytes, void *context, unsigned long *seconds)
{
    unsigned char ctrl, bytes[4], after;
    *seconds = 0;
    if (readBytes(context, 0, 0x61, 0x46, &ctrl, 1) || ctrl == 0xff || !(ctrl & 0x80))
        return 0;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        if (readBytes(context, 0, 0x61, 0x48, bytes, 4) ||
            readBytes(context, 0, 0x61, 0x48, &after, 1))
            return 0;
        if (after < bytes[0]) continue;
        unsigned long raw = bytes[0] | ((unsigned long)bytes[1] << 8) |
            ((unsigned long)bytes[2] << 16) | ((unsigned long)bytes[3] << 24);
        if (raw == 0xffffffffUL) return 0;
        *seconds = raw;
        return 1;
    }
    return 0;
}
