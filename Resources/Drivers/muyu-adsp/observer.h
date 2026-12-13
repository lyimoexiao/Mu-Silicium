#pragma once

#define MUYU_SMEM_BASE 0x81d00000u
#define MUYU_SMEM_SIZE 0x00200000u
#define MUYU_ADSP_ABI 1u
#define MUYU_ADSP_LINK L"\\\\.\\MuyuAdsp"

typedef unsigned int AdspWord;
typedef AdspWord (*AdspReadWord)(const void *context, AdspWord offset);

typedef enum {
    AdspUnstable,
    AdspInvalidSource,
    AdspBadToc,
    AdspPartitionMissing,
    AdspBadPartition,
    AdspBadEntry,
    AdspDuplicate,
    AdspCached,
    AdspBadSmp2p,
    AdspSlaveMissing,
    AdspNotReady,
    AdspFault,
    AdspStopping,
    AdspGlinkMissing,
    AdspBadFifo,
    AdspObserved
} AdspState;

enum {
    AdspIn = 1, AdspOut = 2, AdspDesc = 4, AdspTx = 8, AdspRx = 16,
    AdspSlave = 32, AdspMaster = 64
};

enum {
    AdspIpcrtr = 1, AdspPmic = 2, AdspLogs = 4, AdspFastRpc = 8, AdspGpr = 16
};

enum {
    AdspTruncated = 1, AdspUnsupported = 2, AdspBatchLimit = 4, AdspBadQrtr = 8
};

typedef struct {
    AdspWord Size;
    AdspWord Tail;
    AdspWord Head;
    AdspWord Pending;
    AdspWord Frames;
    AdspWord Channels;
    AdspWord Qrtr;
    AdspWord SscAnnouncements;
    AdspWord Issues;
} AdspPipe;

typedef struct {
    AdspWord Version;
    AdspWord State;
    AdspWord Attempts;
    AdspWord Present;
    AdspWord Slave;
    AdspWord Master;
    AdspWord InFlags;
    AdspWord OutFlags;
    AdspPipe Tx;
    AdspPipe Rx;
} AdspReport;

void MuyuAdspObserve(AdspReadWord readWord, const void *context, AdspWord bytes, AdspReport *report);
