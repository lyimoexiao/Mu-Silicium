#pragma once

#if defined(_KERNEL_MODE) || !defined(MUYU_GLINK_OFFLINE) || MUYU_GLINK_OFFLINE != 1
#error This model is for offline user-mode tests only
#endif

#include <stdint.h>
#include "../observer.h"

enum {
    GlFifoSize = 0x4000, GlReserve = 16, GlMtu = 0x1000, GlMessage = 8320,
    GlCredits = 32, GlSscPort = 0x3142, GlLocalNode = 1,
    GlRouter = 0, GlPmic = 1, GlChannels = 2,
    GlAllowRouter = 1, GlAllowPmic = 2
};

enum {
    GlNoOwnership = 1, GlBadReport = 2, GlPriorTraffic = 4, GlRouterSeen = 8,
    GlPmicSeen = 16, GlOtherChannel = 32, GlEfiAttempt = 64
};

typedef enum {
    GlOk, GlWait, GlFull, GlDenied, GlInvalid, GlConflict, GlMalformed, GlClosed
} GlResult;

typedef struct {
    uint32_t Epoch, Channel, Owner;
} GlLease;

typedef struct {
    uint32_t Head, Tail;
    uint8_t Bytes[GlFifoSize];
} GlFifo;

typedef struct {
    uint32_t Id, Size, Busy;
} GlCredit;

typedef struct {
    uint32_t Owner, Local, Remote, SentOpen, Acked, Retired;
    uint32_t Posted, Received, Left, Complete, Offset, Ready;
    uint32_t Queued, Requested, Buffered, Waiting, Dropped;
    uint32_t Node, Port, Instance, Ambiguous, Transaction, Opcode, Property;
    GlCredit Credit[GlCredits];
    uint8_t Input[GlMessage], Output[GlMessage];
} GlChannel;

typedef struct {
    uint32_t Epoch, Allowed, PeerVersion, Agreed, Reuse, Next;
    GlResult Fault;
    GlChannel Lane[GlChannels];
    GlFifo Tx, Rx;
} GlSimulation;

uint32_t MuyuGlinkBarriers(const AdspReport *report, int efiPmicAttempted);
GlResult MuyuGlinkStart(GlSimulation *sim, uint32_t epoch, uint32_t allowed);
GlResult MuyuGlinkClaim(GlSimulation *sim, GlLease lease);
GlResult MuyuGlinkStop(GlSimulation *sim, uint32_t epoch);
GlResult MuyuGlinkFeed(GlSimulation *sim, uint32_t epoch, const uint8_t *bytes, uint32_t length);
GlResult MuyuGlinkDrain(GlSimulation *sim, uint32_t epoch, uint8_t *bytes, uint32_t capacity, uint32_t *length);
GlResult MuyuGlinkPump(GlSimulation *sim, uint32_t epoch);
GlResult MuyuGlinkSend(GlSimulation *sim, GlLease lease, const uint8_t *data, uint32_t length);
GlResult MuyuGlinkRead(GlSimulation *sim, GlLease lease, uint8_t *data, uint32_t capacity, uint32_t *length);
