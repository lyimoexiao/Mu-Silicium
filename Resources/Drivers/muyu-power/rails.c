#include "rails.h"

static const struct {
    unsigned short ppid;
    unsigned short apInitMv;
    unsigned short rfUpMv;
} Supplies[MuyuRailCount] = {
    {0x19b, 1856, 1864},
    {0x19e, 1256, 1316}
};

enum { Revision, Identity, Status1, Programmed, Running, Mode, Enable, RegisterCount };

static const struct {
    unsigned char offset;
    unsigned char length;
} Registers[RegisterCount] = {
    {0x00, 2}, {0x04, 2}, {0x08, 1}, {0x40, 2}, {0x42, 2}, {0x45, 1}, {0x46, 1}
};

static unsigned long ChannelCount(const MUYU_OBSERVER *owner)
{
    if (!owner || !owner->core || !owner->observer || !owner->readCommand || !owner->delay ||
        owner->core(owner->context, 0) >> 28 != 7) return 0;
    unsigned long count = owner->core(owner->context, 4) & 0x7ff;
    return count <= 896 ? count : 0;
}

static unsigned long Ppid(const MUYU_OBSERVER *owner, unsigned long apid)
{
    return (owner->core(owner->context, 0x2000 + 4 * apid) >> 8) & 0xfff;
}

int MuyuRailsStart(MUYU_RAIL_BUS *rails, const MUYU_OBSERVER *owner)
{
    if (!rails) return 0;
    *rails = (MUYU_RAIL_BUS){0};
    rails->limit = ChannelCount(owner);
    if (!rails->limit) return 0;
    rails->owner = owner;
    for (unsigned long apid = 0; apid < rails->limit; ++apid) {
        unsigned long ppid = Ppid(owner, apid);
        for (unsigned index = 0; index < MuyuRailCount; ++index) {
            if (ppid != Supplies[index].ppid) continue;
            if (rails->state[index] == MuyuRailUnavailable) {
                rails->apid[index] = apid;
                rails->state[index] = MuyuRailMapped;
            } else {
                rails->state[index] = MuyuRailDuplicate;
            }
        }
    }
    return rails->state[MuyuSmpb1] == MuyuRailMapped || rails->state[MuyuSmpb2] == MuyuRailMapped;
}

static int ReadRegister(MUYU_RAIL_BUS *rails, MUYU_RAIL_ID id, unsigned reg, unsigned short *value)
{
    const MUYU_OBSERVER *owner = rails->owner;
    unsigned long apid = rails->apid[id];
    if (reg >= RegisterCount || rails->state[id] != MuyuRailMapped) return 0;
    if (apid >= rails->limit || ChannelCount(owner) != rails->limit ||
        Ppid(owner, apid) != Supplies[id].ppid) {
        rails->state[id] = MuyuRailRemapped;
        return 0;
    }
    unsigned long base = apid * 0x20;
    unsigned long command = (1UL << 27) | ((unsigned long)Registers[reg].offset << 4) |
                            (Registers[reg].length - 1UL);
    owner->readCommand(owner->context, base, command);
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        unsigned long status = owner->observer(owner->context, base + 8) & 15;
        if (status == 1) {
            unsigned long data = owner->observer(owner->context, base + 0x18);
            *value = (unsigned short)(data & (Registers[reg].length == 1 ? 0xffUL : 0xffffUL));
            return 1;
        }
        if (status) {
            rails->state[id] = MuyuRailIoError;
            return 0;
        }
        owner->delay();
    }
    rails->state[id] = MuyuRailTimeout;
    return 0;
}

static int UnifiedFts(unsigned short identity, unsigned short revision)
{
    unsigned subtype = identity >> 8;
    unsigned major = revision >> 8;
    unsigned minor = revision & 0xff;
    return (identity & 0xff) == 0x1c && subtype >= 0x0a && subtype <= 0x14 &&
           ((1UL << subtype) & 0x124f00UL) && major <= 2 && minor <= 15 &&
           (major * 16 + minor) < 0x21;
}

static MUYU_RAIL_LEVEL Level(MUYU_RAIL_ID id, unsigned short mv)
{
    MUYU_RAIL_LEVEL level = {0};
    level.rawMv = mv;
    level.matchesApInit = mv == Supplies[id].apInitMv;
    level.matchesRfUp = mv == Supplies[id].rfUpMv;
    if (mv >= 300 && mv <= 1368 && (mv - 300) % 4 == 0) {
        level.modelSelector = (unsigned short)((mv - 300) / 4);
        level.modelStepMv = 4;
    } else if (mv >= 1376 && mv <= 2736 && (mv - 1376) % 8 == 0) {
        level.modelSelector = (unsigned short)(268 + (mv - 1376) / 8);
        level.modelStepMv = 8;
    }
    return level;
}

MUYU_RAIL_RESULT MuyuReadRail(MUYU_RAIL_BUS *rails, MUYU_RAIL_ID id, MUYU_RAIL_SAMPLE *sample)
{
    unsigned short identity, revision, status;
    unsigned short previous[RegisterCount] = {0};
    if (!sample) return MuyuRailUnavailable;
    *sample = (MUYU_RAIL_SAMPLE){0};
    if (!rails || (unsigned)id >= MuyuRailCount) return MuyuRailUnavailable;
    sample->ppid = Supplies[id].ppid;
    if (rails->state[id] != MuyuRailMapped) return rails->state[id];
    if (!ReadRegister(rails, id, Identity, &identity) ||
        !ReadRegister(rails, id, Revision, &revision)) return rails->state[id];
    sample->type = (unsigned char)identity;
    sample->subtype = (unsigned char)(identity >> 8);
    sample->digitalMajor = (unsigned char)(revision >> 8);
    sample->digitalMinor = (unsigned char)revision;
    if (!UnifiedFts(identity, revision)) {
        rails->state[id] = MuyuRailWrongDevice;
        return rails->state[id];
    }
    if (!ReadRegister(rails, id, Status1, &status)) return rails->state[id];
    if (status == 0xff) return MuyuRailInvalidData;
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (unsigned reg = Programmed; reg <= Enable; ++reg) {
            unsigned short value;
            if (reg == Running && !(status & 0x80)) continue;
            if (!ReadRegister(rails, id, reg, &value)) return rails->state[id];
            if (value == (Registers[reg].length == 1 ? 0xff : 0xffff) ||
                (reg == Running && !value)) return MuyuRailInvalidData;
            if (pass && previous[reg] != value) return MuyuRailChanging;
            previous[reg] = value;
        }
        unsigned short after;
        if (!ReadRegister(rails, id, Status1, &after)) return rails->state[id];
        if (after != status) return MuyuRailChanging;
    }
    sample->status1 = (unsigned char)status;
    sample->vregOk = (unsigned char)(status >> 7);
    sample->modeControl = (unsigned char)previous[Mode];
    sample->enableControl = (unsigned char)previous[Enable];
    sample->softwareEnabled = (unsigned char)(previous[Enable] >> 7);
    sample->programmed = Level(id, previous[Programmed]);
    if (sample->vregOk) {
        sample->running = Level(id, previous[Running]);
        sample->runningValid = sample->running.modelStepMv != 0;
    }
    return MuyuRailStable;
}
