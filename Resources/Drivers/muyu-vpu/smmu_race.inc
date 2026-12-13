#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "host_abi.h"

typedef LONG NTSTATUS;
typedef unsigned char KIRQL;
typedef struct {
    CRITICAL_SECTION ClientTableLock, SmmuLock, RscLock, ClkLock;
    struct { BOOL Active; } Clients[UKE_RPMH_MAX_CLIENTS];
    LONG ActiveClients, HwRundown;
    BOOL HwReady;
    UINT32 SmmuCbBaseOff, SmmuPageSize;
    UKE_SMMU_ALLOC SmmuAlloc;
    int RpmhAgg, ClkAgg;
} UKE_ARB_DEV_CTX, *PUKE_ARB_DEV_CTX;

#define STATUS_INVALID_DEVICE_STATE (-2)
#define STATUS_DEVICE_NOT_READY (-3)
#define STATUS_OBJECT_NAME_NOT_FOUND (-4)
#define PASSIVE_LEVEL 0
#define KeGetCurrentIrql() 0
#define ExAcquireRundownProtection(counter) InterlockedIncrement(counter)
#define ExReleaseRundownProtection(counter) InterlockedDecrement(counter)
#define KeWaitForSingleObject(lock, reason, mode, alert, timeout) EnterCriticalSection(lock)
#define KeReleaseMutex(lock, wait) LeaveCriticalSection(lock)
#define KeAcquireSpinLock(lock, level) do { *(level) = 0; EnterCriticalSection(lock); } while (0)
#define KeReleaseSpinLock(lock, level) do { assert(!(level)); LeaveCriticalSection(lock); } while (0)
#define UkeRpmhUnregisterClient(agg, cid) UKE_STATUS_OK
#define UkeClkAggUnregisterClient(agg, cid) UKE_STATUS_OK
#define MapStatusToNt(result) ((NTSTATUS)(result))
#define WriteDiagDword(name, value) ((void)(value))
#define UKE_ARB_SMMU_PHYS 0x15000000ULL
#include "host_methods.inc"

static UKE_ARB_DEV_CTX device;
static HANDLE gate;
static volatile LONG ready;
enum { WORKERS = 8 };
typedef enum { CLAIM, BIND, UNREGISTER, RELEASE } Operation;
typedef struct {
    Operation operation;
    UINT32 client;
    UKE_ARB_SMMU_REQ req;
    UKE_ARB_SMMU_GRANT grant;
    UINT32 extra;
    NTSTATUS status;
} Job;

static DWORD WINAPI compete(void *context)
{
    Job *job = context;
    InterlockedIncrement(&ready);
    assert(WaitForSingleObject(gate, 10000) == WAIT_OBJECT_0);
    switch (job->operation) {
    case CLAIM:
        job->status = ArbIfSmmuAcquire(&device, job->client, &job->req, &job->grant);
        break;
    case BIND:
        job->status = ArbIfSmmuBindExtraSid(&device, job->client, job->grant.Handle, 0x1947, 0, &job->extra);
        break;
    case UNREGISTER:
        job->status = ArbIfUnregisterClient(&device, job->client, TRUE);
        break;
    case RELEASE:
        job->status = ArbIfSmmuRelease(&device, job->client, job->grant.Handle, TRUE, 0);
        break;
    }
    return 0;
}

static unsigned run_jobs(Job *jobs)
{
    HANDLE threads[WORKERS];
    unsigned successes = 0;
    ready = 0;
    assert(ResetEvent(gate));
    for (unsigned pos = 0; pos < WORKERS; ++pos) {
        threads[pos] = CreateThread(NULL, 0, compete, &jobs[pos], 0, NULL);
        assert(threads[pos]);
    }
    while (InterlockedCompareExchange(&ready, 0, 0) != WORKERS)
        Sleep(1);
    assert(SetEvent(gate));
    assert(WaitForMultipleObjects(WORKERS, threads, TRUE, 10000) == WAIT_OBJECT_0);
    for (unsigned pos = 0; pos < WORKERS; ++pos) {
        assert(CloseHandle(threads[pos]));
        successes += jobs[pos].status == 0;
    }
    assert(!device.HwRundown);
    return successes;
}

static void races(void)
{
    Job jobs[WORKERS];
    UKE_ARB_SMMU_REQ req = {0};
    req.Sid = request.Sid;
    req.TransMode = UKE_SMMU_MODE_STAGE1_LPAE;
    req.CbarAttr = request.CbarAttr;
    req.IovaBase = request.IovaBase;
    req.IovaSize = request.IovaSize;
    req.PreferCbHint = 255;
    gate = CreateEventW(NULL, TRUE, FALSE, NULL);
    assert(gate);
    InitializeCriticalSection(&device.ClientTableLock);
    InitializeCriticalSection(&device.SmmuLock);
    InitializeCriticalSection(&device.RscLock);
    InitializeCriticalSection(&device.ClkLock);
    device.HwReady = TRUE;
    for (unsigned round = 0; round < 16; ++round) {
        init(0);
        device.SmmuAlloc = allocator;
        device.ActiveClients = WORKERS;
        memset(jobs, 0, sizeof(jobs));
        for (unsigned pos = 0; pos < WORKERS; ++pos) {
            device.Clients[pos].Active = TRUE;
            jobs[pos].client = pos + 1;
            jobs[pos].req = req;
            jobs[pos].req.SidMask = pos;
        }
        if (round & 1)
            drop = 4;
        assert(run_jobs(jobs) == 1 && matches(0x1940) == 1 && device.SmmuAlloc.ActiveHandleCount == 1);
        unsigned failed = 0;
        for (unsigned pos = 0; pos < WORKERS; ++pos) {
            assert(jobs[pos].status == 0 || jobs[pos].status == UKE_STATUS_HW_FAULT ||
                   jobs[pos].status == UKE_STATUS_BUSY || jobs[pos].status == UKE_STATUS_INCOMPATIBLE);
            failed += jobs[pos].status == UKE_STATUS_HW_FAULT;
            if (!jobs[pos].status) {
                assert(!ArbIfSmmuTlbiSync(&device, pos + 1, jobs[pos].grant.Handle));
                assert(!ArbIfSmmuRelease(&device, pos + 1, jobs[pos].grant.Handle, TRUE, 0));
            }
        }
        assert(failed == (round & 1) && !device.SmmuAlloc.ActiveHandleCount && !matches(0x1940));
        UKE_ARB_SMMU_GRANT grant;
        assert(!ArbIfSmmuAcquire(&device, 1, &req, &grant));
        jobs[0].operation = BIND;
        jobs[0].grant = grant;
        for (unsigned pos = 1; pos < WORKERS; ++pos) {
            jobs[pos].req.Sid = 0x1947;
            jobs[pos].req.SidMask = 0;
        }
        assert(run_jobs(jobs) == 1 && matches(0x1947) == 1 && matches(0x1940) == 1);
        for (unsigned pos = 0; pos < WORKERS; ++pos) {
            if (!jobs[pos].status) {
                assert(!ArbIfSmmuRelease(&device, pos + 1, jobs[pos].grant.Handle, TRUE, 0));
                if (pos == 0)
                    assert(!ArbIfSmmuAcquire(&device, 1, &req, &grant));
            }
        }
        assert(!matches(0x1947) && matches(0x1940) == 1 && device.SmmuAlloc.ActiveHandleCount == 1);
        for (unsigned pos = 0; pos < WORKERS; ++pos) {
            jobs[pos].operation = BIND;
            jobs[pos].client = 1;
            jobs[pos].grant = grant;
        }
        unsigned before = writes;
        assert(run_jobs(jobs) == WORKERS && matches(0x1947) == 1 && writes == before + 2);
        assert(device.SmmuAlloc.SmrRefCount[jobs[0].extra] == 1);
        jobs[0].operation = UNREGISTER;
        jobs[1].operation = RELEASE;
        for (unsigned pos = 2; pos < WORKERS; pos += 2) {
            jobs[pos].operation = CLAIM;
            jobs[pos].req.Sid = 0x2100 + pos;
            jobs[pos].req.SidMask = 0;
        }
        run_jobs(jobs);
        assert(!jobs[0].status && !device.Clients[0].Active && device.ActiveClients == WORKERS - 1);
        assert(!device.SmmuAlloc.ActiveHandleCount && !matches(0x1940) && !matches(0x1947));
        for (unsigned index = 1; index < 16; ++index)
            assert(!SMR(index) && !device.SmmuAlloc.SmrRefCount[index] && !device.SmmuAlloc.ExpectedSmr[index]);
        before = writes;
        assert(ArbIfSmmuAcquire(&device, 1, &req, &grant) == STATUS_OBJECT_NAME_NOT_FOUND);
        assert(ArbIfSmmuBindExtraSid(&device, 1, grant.Handle, 0x1947, 0, &jobs[0].extra) == STATUS_OBJECT_NAME_NOT_FOUND);
        assert(ArbIfSmmuRelease(&device, 1, grant.Handle, TRUE, 0) == STATUS_OBJECT_NAME_NOT_FOUND);
        assert(ArbIfSmmuTlbiSync(&device, 1, grant.Handle) == STATUS_OBJECT_NAME_NOT_FOUND);
        assert(!device.HwRundown && writes == before);
    }
    assert(CloseHandle(gate));
    DeleteCriticalSection(&device.ClientTableLock);
    DeleteCriticalSection(&device.SmmuLock);
    DeleteCriticalSection(&device.RscLock);
    DeleteCriticalSection(&device.ClkLock);
    puts("PASS generated provider methods, 16 rounds x 4 races x 8 threads, overlapping claims, fault retry, primary vs extra, idempotent bind, release/unregister");
}
