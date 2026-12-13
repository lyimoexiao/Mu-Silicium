#include <ntddk.h>
#include <wdf.h>
#include <reshub.h>
#include <spb.h>
#include <spbcx.h>
#include "uke_qup_spi_hw.h"

#define ENGINE_BASE 0x00A90000ULL
#define MAX_TRANSFER 65536U
#define CLOCK_BASE 0x001183BCULL
#define CLOCK_SIZE 0x48U
#define WRAPPER_CLOCK_PAGE 0x00123000ULL
#define WRAPPER_CLOCK_SIZE 0x1CU
#define VOTE_REGISTER 0x00152008ULL
#define WRAPPER_VOTES 0x003C0000U
#define SPI4_VOTE 0x04000000U
#define OTHER_SE_VOTES (0x1FC00000U & ~SPI4_VOTE)
#define PIN_BASE 0x0F110000ULL
#define PIN_MASK 0x3FFU
#define PIN_FUNCTION 0x3CU
#define PIN_OUTPUT 0x200U
#define PIN_DRIVE_6MA 0x80U
#define PIN_DATA 4U
#define PIN_HIGH 2U
#define PIN_MISO 0U
#define PIN_MOSI PAGE_SIZE
#define PIN_CLOCK (2 * PAGE_SIZE)
#define PIN_SELECT (3 * PAGE_SIZE)
#define TOUCH_READ_BYTES 5435U
#define GPIO_BLOCK_BYTES 64U
#define GPIO_TIMEOUT_TICKS 4000000ULL
#define FAST_WINDOW_FRAMES 64U
#define GPIO_TRIAL_PAIRS 8U
#define TOUCH_HEADER_OFFSET 258U
#define TOUCH_SHORT_BYTES (TOUCH_HEADER_OFFSET + 20U + 0x4bfU * 4U)
#define GPIO_HEADER_BYTES (((TOUCH_HEADER_OFFSET + 57U + GPIO_BLOCK_BYTES - 1U) / GPIO_BLOCK_BYTES) * GPIO_BLOCK_BYTES)
#define GPIO_LEGACY_READ 1U
#define GPIO_ACQUIRE_READ 2U
#define GPIO_EARLY_CHECK 4U
#define GPIO_CONFIRM_FRAMES 8U
#define GPIO_RECOVERY_FRAMES 8U
#define GPIO_PROBE_LIMIT 32U
#define GPIO_GUARD_SUM 1U
#define GPIO_GUARD_SHAPE 2U
#if defined(_ARM64_) && defined(ARM64_PREVENT_REGISTER_WRITEBACK)
#define READ_FIXED_PIN ReadULongNoFence
#define WRITE_FIXED_PIN WriteULongNoFence
#else
#define READ_FIXED_PIN READ_REGISTER_NOFENCE_ULONG
#define WRITE_FIXED_PIN WRITE_REGISTER_NOFENCE_ULONG
#endif
#define SPI_HZ 19200000U
#define FIFO_LIMIT 128U
#define TX_WORD_COUNT 0x01FFFFFFU
#define RX_WORD_COUNT 0x01FFFFFFU
#define CMD_FAILURES 0x0000003EU
#define FIFO_FAILURES 0x33000000U
#define DMA_IF_PRESENT 1U
#define DMA_EVENTS (UKE_SE_DMA_DONE | UKE_SE_DMA_EOT | UKE_SE_DMA_AHB_ERR)
#define HW_TIMEOUT_TICKS 1500000ULL
#define SMMU_BASE 0x15000000ULL
#define SMMU_PAGE_MAP 0x10000U
#define SMMU_IDR0 0x20U
#define SMMU_IDR1 0x24U
#define SMMU_SMR_BASE 0x800U
#define SMMU_S2CR_BASE 0xC00U
#define SMMU_CBAR_BASE 0x0U
#define SMMU_CBA2R_BASE 0x800U
#define SMMU_CB_SCTLR 0x0U
#define SMMU_CB_FSR 0x58U
#define SMMU_CB_TLBIALL 0x618U
#define SMMU_CB_TLBSYNC 0x7F0U
#define SMMU_CB_TLBSTATUS 0x7F4U
#define SMMU_SMR_VALID 0x80000000U
#define SMMU_S2CR_TYPE_TRANS 0U
#define SMMU_S2CR_TYPE_FAULT 0x00020000U
#define SMMU_S2CR_TYPE_MASK 0x00030000U
#define SMMU_S2CR_CBNDX_MASK 0xFFU
#define SMMU_SID_MASK 0x7FFFU
#define SMMU_CBAR_STAGE1_BYPASS 0x00010000U
#define SMMU_CBA2R_VA64 1U
#define SMMU_MAX_INDEX 128U
#define QUP0_SPI4_SID 0xA3U
#define DMA_BLOCK_NOT_ALLOWED 1U
#define DMA_BLOCK_NO_INTERFACE 2U
#define DMA_BLOCK_ALLOC 4U
#define DMA_BLOCK_SMMU 8U
#define DMA_BLOCK_LOOPBACK 16U
#define DMA_BLOCK_RUNTIME 32U
#define DMA_BLOCK_FIFO 64U

typedef struct {
    PVOID allocation;
    volatile UCHAR *bytes;
    PHYSICAL_ADDRESS physical;
    ULONG length;
    ULONG smr;
    ULONG cb;
    BOOLEAN smmu_owned;
} DMA_BUFFER;

typedef struct {
    ULONG frames[3];
    ULONG bad[3];
    ULONG headers[3];
    ULONG lengths[3];
    ULONG drops;
    ULONG fallbacks;
    ULONG reject_mode;
    ULONG reject_trial;
    ULONG first_mode;
    ULONG first_words;
    ULONG first_type;
    ULONG first_sum;
    ULONG first_us;
    ULONG first_block;
    ULONG first_frame;
    ULONG bad_short;
    ULONG bad_long;
    ULONG slow_bad;
    ULONG slow_blocks;
    ULONG confirmed;
    ULONG probe_frames;
    ULONG short_frames;
    ULONG short_mismatch;
    ULONG early_rejects;
    ULONG early_saved_bytes;
    ULONG early_saved_us;
    ULONG early_recovery_us;
    ULONG early_failures;
    ULONG trial_guard;
    ULONG trial_bytes;
    ULONG ordered_wins;
    ULONG shape_probes;
    ULONG shape_rejects;
    ULONG shape_fields;
    ULONG samples;
    ULONG min_us;
    ULONG mean_us;
    ULONG max_us;
    ULONG block_us;
    ULONG bad_headers;
    ULONG idle_frames;
    ULONG idle_us;
    ULONG hardware_frames;
    ULONG hardware_fallbacks;
    ULONG hardware_status;
    ULONG smmu_status;
} GPIO_STATS;

typedef struct {
    PULONG engine;
    PULONG votes;
    PULONG pins;
    ULONG saved_pins[4];
    ULONG saved_outputs[4];
    ULONG pin_count;
    ULONG added_votes;
    ULONG slot;
    ULONG clock_config;
    ULONG tx_depth;
    ULONG rx_depth;
    ULONG stage;
    BOOLEAN failed;
    PUCHAR buffer;
    BOOLEAN use_dma;
    BOOLEAN use_gpio;
    BOOLEAN logged_read;
    BOOLEAN logged_frame;
    BOOLEAN fast_frame;
    BOOLEAN logged_window;
    BOOLEAN fast_restored;
    BOOLEAN early_pending;
    ULONG slow_run;
    ULONG bad_headers;
    ULONG window_frames;
    ULONG window_min_us;
    ULONG window_max_us;
    ULONG window_block_us;
    ULONGLONG window_total_us;
    ULONG trial_frames;
    ULONG trial_us[2][GPIO_TRIAL_PAIRS];
    BOOLEAN use_ordered;
    BOOLEAN gpio_v14;
    ULONG last_short_us;
    ULONGLONG early_start;
    UCHAR confidence[2][256];
    ULONG probing;
    ULONG shape_run;
    ULONG trial_reads;
    BOOLEAN touch_sum_seen;
    BOOLEAN idle_cut;
    ULONG idle_scan_mode;
    GPIO_STATS stats;
    BOOLEAN publish;
    DMA_BUFFER dma;
    ULONG deferred_votes;
#ifdef _KERNEL_MODE
    WDFWORKITEM stats_work;
    volatile LONG stats_busy;
    GPIO_STATS snapshot;
#endif
} MUYU_SPI;

static BOOLEAN gpio_valid_header(const UCHAR *header)
{
    if (header[0] != 0xa5 || header[1] != 0x61)
        return FALSE;
    for (ULONG index = 4; index < 12; ++index)
        if (index != 6 && index != 7 && (header[index] ^ header[index + 8]) != 255)
            return FALSE;
    return TRUE;
}

static ULONG gpio_frame_words(const UCHAR *header)
{
    ULONG words = header[8] | (header[9] << 8);
    if (header[10] || header[11] || (words != 0x4bfU && words != 0x509U))
        return 0;
    return words;
}

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MUYU_SPI, SpiContext)
DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD AddController;
static EVT_WDF_DEVICE_PREPARE_HARDWARE PrepareHardware;
static EVT_WDF_DEVICE_D0_ENTRY EnterD0;
static EVT_WDF_DEVICE_D0_EXIT LeaveD0;
static EVT_SPB_TARGET_CONNECT ConnectTarget;
static EVT_SPB_CONTROLLER_READ ReadTarget;
static EVT_SPB_CONTROLLER_WRITE WriteTarget;
static EVT_SPB_CONTROLLER_SEQUENCE SequenceTarget;

static ULONG read_reg(PULONG base, ULONG offset)
{
    return READ_REGISTER_ULONG(base + offset / sizeof(ULONG));
}

static void write_reg(PULONG base, ULONG offset, ULONG value)
{
    WRITE_REGISTER_ULONG(base + offset / sizeof(ULONG), value);
}

static PULONG map_regs(ULONGLONG address, ULONG length, ULONG access)
{
    PHYSICAL_ADDRESS physical;
    physical.QuadPart = address;
    return MmMapIoSpaceEx(physical, length, access | PAGE_NOCACHE);
}

static void record(PCWSTR name, ULONG value)
{
    WDFKEY key;
    UNICODE_STRING field;
    if (KeGetCurrentIrql() == PASSIVE_LEVEL &&
        NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_SET_VALUE,
            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        RtlInitUnicodeString(&field, name);
        WdfRegistryAssignULong(key, &field, value);
        WdfRegistryClose(key);
    }
}

static void progress(MUYU_SPI *spi, ULONG stage)
{
    if (stage > spi->stage) {
        spi->stage = stage;
        record(L"Stage", stage);
    }
}

static EVT_WDF_WORKITEM PublishStats;

static VOID PublishStats(WDFWORKITEM work)
{
    MUYU_SPI *spi = SpiContext((WDFDEVICE)WdfWorkItemGetParentObject(work));
    const GPIO_STATS *stats = &spi->snapshot;
    WDFKEY key;
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_SET_VALUE,
            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        const struct { PCWSTR name; ULONG value; } fields[] = {
            {L"BarrierFrames", stats->frames[0]}, {L"OrderedFrames", stats->frames[1]},
            {L"BarrierBad", stats->bad[0]}, {L"OrderedBad", stats->bad[1]},
            {L"BarrierHeaders", stats->headers[0]}, {L"OrderedHeaders", stats->headers[1]},
            {L"BarrierLengths", stats->lengths[0]}, {L"OrderedLengths", stats->lengths[1]},
            {L"SlowFrames", stats->frames[2]}, {L"SlowBad", stats->bad[2]},
            {L"SlowHeaders", stats->headers[2]}, {L"SlowLengths", stats->lengths[2]},
            {L"PayloadDrops", stats->drops}, {L"PayloadFallbacks", stats->fallbacks},
            {L"RejectMode", stats->reject_mode}, {L"RejectTrial", stats->reject_trial},
            {L"FirstBadMode", stats->first_mode}, {L"FirstBadWords", stats->first_words},
            {L"FirstBadType", stats->first_type}, {L"FirstBadSum", stats->first_sum},
            {L"FirstBadUs", stats->first_us}, {L"FirstBadBlockUs", stats->first_block},
            {L"FirstBadFrame", stats->first_frame}, {L"Bad4BF", stats->bad_short},
            {L"Bad509", stats->bad_long}, {L"BadSlowBlock", stats->slow_bad},
            {L"PayloadConfirmed", stats->confirmed}, {L"ProbeFrames", stats->probe_frames},
            {L"ShortFrames", stats->short_frames}, {L"ShortMismatch", stats->short_mismatch},
            {L"EarlyRejects", stats->early_rejects}, {L"EarlySavedBytes", stats->early_saved_bytes},
            {L"EarlySavedUs", stats->early_saved_us}, {L"EarlyRecoveryUs", stats->early_recovery_us},
            {L"EarlyFailures", stats->early_failures},
            {L"TrialGuard", stats->trial_guard}, {L"TrialBytes", stats->trial_bytes},
            {L"OrderedWins", stats->ordered_wins}, {L"ShapeProbes", stats->shape_probes},
            {L"ShapeRejects", stats->shape_rejects}, {L"ShapeFields", stats->shape_fields},
            {L"SlowBlocks", stats->slow_blocks},
            {L"FastMinUs", stats->min_us}, {L"FastMeanUs", stats->mean_us},
            {L"FastMaxUs", stats->max_us}, {L"FastBlockMaxUs", stats->block_us},
            {L"FastBadHeaders", stats->bad_headers}, {L"FastSamples", stats->samples},
            {L"EarlyIdle", stats->idle_frames}, {L"IdleUs", stats->idle_us},
            {L"HwFrames", stats->hardware_frames}, {L"HwFallbacks", stats->hardware_fallbacks},
            {L"HwStatus", stats->hardware_status}, {L"SmmuStatus", stats->smmu_status}
        };
        for (ULONG index = 0; index < RTL_NUMBER_OF(fields); ++index) {
            UNICODE_STRING name;
            RtlInitUnicodeString(&name, fields[index].name);
            WdfRegistryAssignULong(key, &name, fields[index].value);
        }
        WdfRegistryClose(key);
    }
    InterlockedExchange(&spi->stats_busy, 0);
}

static void queue_stats(MUYU_SPI *spi)
{
    if (spi->stats_work && !InterlockedCompareExchange(&spi->stats_busy, 1, 0)) {
        spi->snapshot = spi->stats;
        spi->publish = FALSE;
        WdfWorkItemEnqueue(spi->stats_work);
    }
}

static NTSTATUS update_votes(MUYU_SPI *spi, BOOLEAN enable)
{
    for (ULONG attempt = 0; attempt < 4; ++attempt) {
        ULONG current = read_reg(spi->votes, 0);
        if (current == MAXULONG)
            return STATUS_IO_DEVICE_ERROR;
        ULONG required = SPI4_VOTE | WRAPPER_VOTES;
        ULONG release = spi->added_votes;
        if (current & OTHER_SE_VOTES)
            release &= SPI4_VOTE;
        ULONG next = enable ? current | required : current & ~release;
        if (next == MAXULONG)
            return STATUS_IO_DEVICE_ERROR;
        if (read_reg(spi->votes, 0) != current)
            continue;
        if (enable) {
            spi->added_votes = (required & ~current) | (spi->deferred_votes & current);
            spi->deferred_votes = 0;
        }
        if (next != current)
            write_reg(spi->votes, 0, next);
        ULONG observed = read_reg(spi->votes, 0);
        if (observed == MAXULONG)
            return STATUS_IO_DEVICE_ERROR;
        if (enable) {
            record(L"VotesBefore", current);
            record(L"VotesAdded", spi->added_votes);
            record(L"VotesAfter", observed);
            return (observed & required) == required ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
        }
        spi->deferred_votes = observed & spi->added_votes & WRAPPER_VOTES;
        record(L"VotesDeferred", spi->deferred_votes);
        if (!(observed & release))
            return STATUS_SUCCESS;
    }
    return STATUS_DEVICE_BUSY;
}

static NTSTATUS enable_clocks(MUYU_SPI *spi, const UKE_SPI_HW_CONFIG *config)
{
    PULONG clocks = map_regs(CLOCK_BASE, CLOCK_SIZE, PAGE_READONLY);
    PULONG wrapper = map_regs(WRAPPER_CLOCK_PAGE, WRAPPER_CLOCK_SIZE, PAGE_READONLY);
    NTSTATUS status = STATUS_INSUFFICIENT_RESOURCES;
    spi->votes = map_regs(VOTE_REGISTER, sizeof(ULONG), PAGE_READWRITE);
    if (!clocks || !wrapper || !spi->votes)
        goto done;
    status = update_votes(spi, TRUE);
    if (!NT_SUCCESS(status))
        goto done;
    status = STATUS_IO_TIMEOUT;
    for (ULONG attempt = 0; attempt < 200; ++attempt) {
        if (UkeSpiIsBranchClockReady(read_reg(clocks, 0), 0) &&
            UkeSpiIsBranchClockReady(read_reg(wrapper, 0x08), 0) &&
            UkeSpiIsBranchClockReady(read_reg(wrapper, 0x18), 0) &&
            UkeSpiIsBranchClockReady(read_reg(wrapper, 0x00), 1) &&
            UkeSpiIsBranchClockReady(read_reg(wrapper, 0x04), 1)) {
            status = STATUS_SUCCESS;
            break;
        }
        KeStallExecutionProcessor(10);
    }
    if (!NT_SUCCESS(status))
        goto done;
    progress(spi, 2);
    ULONG rcg = config->CmdRcgrOffset - config->HaltRegOffset;
    ULONG rate = 0;
    if (read_reg(clocks, rcg + UKE_RCG2_DFS_CTRL_OFFSET) & UKE_RCG2_DFS_EN) {
        for (ULONG slot = 0; slot < UKE_RCG2_DFS_SLOTS; ++slot) {
            ULONG cfg = read_reg(clocks, rcg + UKE_RCG2_PERF_DFS_CFG_BASE + 4 * slot);
            if ((cfg & 0x371fU) == 1U) {
                spi->slot = slot;
                rate = SPI_HZ;
                break;
            }
        }
    } else {
        rate = UkeSpiEstimateFreqFromRcg(read_reg(clocks, rcg + 4),
            read_reg(clocks, rcg + 8), read_reg(clocks, rcg + 12));
    }
    record(L"CoreHz", rate);
    if (!rate || rate > UKE_SPI_MAX_VALID_CORE_HZ) {
        status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto done;
    }
    spi->clock_config = UkeSpiCalcClkCfg(rate, SPI_HZ, 1, NULL);
done:
    if (wrapper)
        MmUnmapIoSpace(wrapper, WRAPPER_CLOCK_SIZE);
    if (clocks)
        MmUnmapIoSpace(clocks, CLOCK_SIZE);
    return status;
}

static NTSTATUS PrepareHardware(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    MUYU_SPI *spi = SpiContext(device);
    BOOLEAN found = FALSE;
    UNREFERENCED_PARAMETER(raw);
    RtlZeroMemory(spi, FIELD_OFFSET(MUYU_SPI, dma));
    spi->deferred_votes = 0;
    progress(spi, 1);
    for (ULONG index = 0; index < WdfCmResourceListGetCount(translated); ++index) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR resource = WdfCmResourceListGetDescriptor(translated, index);
        if (resource && resource->Type == CmResourceTypeMemory) {
            if (found || resource->u.Memory.Start.QuadPart != ENGINE_BASE ||
                resource->u.Memory.Length != UKE_GENI_SE_SPAN)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            found = TRUE;
        }
    }
    return found ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

static BOOLEAN setting_enabled(PCWSTR field)
{
    WDFKEY key;
    ULONG enabled = 0;
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, field);
    NTSTATUS status = WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_QUERY_VALUE,
        WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status))
        return FALSE;
    status = WdfRegistryQueryULong(key, &name, &enabled);
    WdfRegistryClose(key);
    return NT_SUCCESS(status) && enabled == 1;
}

static ULONG setting_value(PCWSTR field, ULONG fallback)
{
    WDFKEY key;
    ULONG value = fallback;
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, field);
    NTSTATUS status = WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_QUERY_VALUE,
        WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (NT_SUCCESS(status)) {
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &value)))
            value = fallback;
        WdfRegistryClose(key);
    }
    return value;
}

static NTSTATUS release_smmu(DMA_BUFFER *dma)
{
    if (!dma->smmu_owned)
        return STATUS_SUCCESS;
    PULONG gr = map_regs(SMMU_BASE, SMMU_PAGE_MAP, PAGE_READWRITE);
    if (!gr)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG idr1 = read_reg(gr, SMMU_IDR1);
    ULONG page_size = (idr1 & 0x80000000U) ? 0x10000U : 0x1000U;
    ULONG cb_base = page_size << (((idr1 >> 28) & 7U) + 1U);
    PULONG gr1 = map_regs(SMMU_BASE + page_size, page_size, PAGE_READWRITE);
    PULONG cb = map_regs(SMMU_BASE + cb_base + (ULONGLONG)dma->cb * page_size,
        page_size, PAGE_READWRITE);
    NTSTATUS status = STATUS_SUCCESS;
    if (!gr1 || !cb) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto done;
    }
    record(L"SmmuTeardown", (dma->smr << 16) | dma->cb);
    write_reg(cb, SMMU_CB_SCTLR, 0);
    KeMemoryBarrier();
    write_reg(cb, SMMU_CB_TLBIALL, 0);
    KeMemoryBarrier();
    write_reg(cb, SMMU_CB_TLBSYNC, 0);
    KeMemoryBarrier();
    for (ULONG poll = 0; poll < 1000; ++poll) {
        if (!(read_reg(cb, SMMU_CB_TLBSTATUS) & 1U))
            break;
        KeStallExecutionProcessor(1);
    }
    write_reg(gr, SMMU_S2CR_BASE + dma->smr * sizeof(ULONG), SMMU_S2CR_TYPE_FAULT);
    KeMemoryBarrier();
    write_reg(gr, SMMU_SMR_BASE + dma->smr * sizeof(ULONG), 0);
    KeMemoryBarrier();
    write_reg(gr1, SMMU_CBA2R_BASE + dma->cb * sizeof(ULONG), 0);
    KeMemoryBarrier();
done:
    if (cb)
        MmUnmapIoSpace(cb, page_size);
    if (gr1)
        MmUnmapIoSpace(gr1, page_size);
    MmUnmapIoSpace(gr, SMMU_PAGE_MAP);
    dma->smmu_owned = FALSE;
    return status;
}

static void free_dma(DMA_BUFFER *dma)
{
    if (dma->allocation) {
        MmFreeContiguousMemorySpecifyCache(dma->allocation, dma->length, MmNonCached);
        dma->allocation = NULL;
    }
    dma->bytes = NULL;
    dma->physical.QuadPart = 0;
    dma->length = 0;
    dma->smmu_owned = FALSE;
}

static void release_dma(DMA_BUFFER *dma)
{
    NTSTATUS status = release_smmu(dma);
    record(L"SmmuRelease", status);
    free_dma(dma);
}

static NTSTATUS configure_smmu(DMA_BUFFER *dma)
{
    PULONG gr = map_regs(SMMU_BASE, SMMU_PAGE_MAP, PAGE_READWRITE);
    if (!gr) {
        record(L"SmmuStatus", STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    ULONG idr0 = read_reg(gr, SMMU_IDR0);
    ULONG idr1 = read_reg(gr, SMMU_IDR1);
    ULONG page_size = (idr1 & 0x80000000U) ? 0x10000U : 0x1000U;
    ULONG cb_base = page_size << (((idr1 >> 28) & 7U) + 1U);
    ULONG smrs = idr0 & 0xFFU;
    ULONG cbs = idr1 & 0xFFU;
    PULONG gr1 = NULL;
    PULONG cb = NULL;
    NTSTATUS status = STATUS_DEVICE_CONFIGURATION_ERROR;
    ULONG smr_index = MAXULONG;
    ULONG cb_index = MAXULONG;
    ULONG existing_smr = MAXULONG;
    BOOLEAN own = TRUE;
    record(L"SmmuIdr", idr0 ^ (idr1 * 3U));
    if (!smrs || smrs > SMMU_MAX_INDEX)
        smrs = SMMU_MAX_INDEX;
    if (!cbs || cbs > SMMU_MAX_INDEX || cb_base > 0x100000U - page_size)
        goto done;
    gr1 = map_regs(SMMU_BASE + page_size, page_size, PAGE_READWRITE);
    if (!gr1) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto done;
    }
    ULONG wanted_smr = SMMU_SMR_VALID |
        ((QUP0_SPI4_SID & SMMU_SID_MASK) << 0) | (0 << 16);
    for (ULONG index = 0; index < smrs; ++index) {
        ULONG smr = read_reg(gr, SMMU_SMR_BASE + index * sizeof(ULONG));
        if (smr != wanted_smr)
            continue;
        ULONG s2cr = read_reg(gr, SMMU_S2CR_BASE + index * sizeof(ULONG));
        ULONG target = s2cr & SMMU_S2CR_CBNDX_MASK;
        if ((s2cr & SMMU_S2CR_TYPE_MASK) == SMMU_S2CR_TYPE_TRANS && target < cbs) {
            dma->smr = index;
            dma->cb = target;
            dma->smmu_owned = FALSE;
            record(L"SmmuReused", (index << 16) | target);
            record(L"SmmuStatus", STATUS_SUCCESS);
            status = STATUS_SUCCESS;
            goto done;
        }
        existing_smr = index;
        break;
    }
    BOOLEAN used[SMMU_MAX_INDEX] = {0};
    used[0] = TRUE;
    for (ULONG index = 0; index < smrs; ++index) {
        ULONG smr = read_reg(gr, SMMU_SMR_BASE + index * sizeof(ULONG));
        if (!(smr & SMMU_SMR_VALID))
            continue;
        ULONG s2cr = read_reg(gr, SMMU_S2CR_BASE + index * sizeof(ULONG));
        if ((s2cr & SMMU_S2CR_TYPE_MASK) != SMMU_S2CR_TYPE_TRANS)
            continue;
        ULONG target = s2cr & SMMU_S2CR_CBNDX_MASK;
        if (target < cbs)
            used[target] = TRUE;
    }
    for (ULONG index = 1; index < cbs; ++index) {
        if (!used[index] && !read_reg(gr1, SMMU_CBAR_BASE + index * sizeof(ULONG))) {
            cb_index = index;
            break;
        }
    }
    if (cb_index == MAXULONG) {
        for (ULONG index = 1; index < cbs; ++index) {
            if (!used[index]) {
                cb_index = index;
                break;
            }
        }
    }
    if (existing_smr != MAXULONG) {
        smr_index = existing_smr;
    } else {
        for (ULONG index = 0; index < smrs; ++index) {
            if (!(read_reg(gr, SMMU_SMR_BASE + index * sizeof(ULONG)) & SMMU_SMR_VALID)) {
                smr_index = index;
                break;
            }
        }
    }
    if (cb_index == MAXULONG || smr_index == MAXULONG) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto done;
    }
    cb = map_regs(SMMU_BASE + cb_base + (ULONGLONG)cb_index * page_size,
        page_size, PAGE_READWRITE);
    if (!cb) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto done;
    }
    write_reg(gr1, SMMU_CBA2R_BASE + cb_index * sizeof(ULONG), SMMU_CBA2R_VA64);
    write_reg(gr1, SMMU_CBAR_BASE + cb_index * sizeof(ULONG), SMMU_CBAR_STAGE1_BYPASS);
    KeMemoryBarrier();
    write_reg(cb, SMMU_CB_SCTLR, 0);
    write_reg(cb, SMMU_CB_FSR, MAXULONG);
    KeMemoryBarrier();
    write_reg(gr, SMMU_S2CR_BASE + smr_index * sizeof(ULONG),
        SMMU_S2CR_TYPE_TRANS | (cb_index & SMMU_S2CR_CBNDX_MASK));
    KeMemoryBarrier();
    write_reg(gr, SMMU_SMR_BASE + smr_index * sizeof(ULONG), wanted_smr);
    KeMemoryBarrier();
    BOOLEAN valid =
        read_reg(gr1, SMMU_CBA2R_BASE + cb_index * sizeof(ULONG)) == SMMU_CBA2R_VA64 &&
        read_reg(gr1, SMMU_CBAR_BASE + cb_index * sizeof(ULONG)) == SMMU_CBAR_STAGE1_BYPASS &&
        read_reg(cb, SMMU_CB_SCTLR) == 0 &&
        read_reg(gr, SMMU_S2CR_BASE + smr_index * sizeof(ULONG)) ==
            (SMMU_S2CR_TYPE_TRANS | cb_index) &&
        read_reg(gr, SMMU_SMR_BASE + smr_index * sizeof(ULONG)) == wanted_smr;
    if (!valid) {
        status = STATUS_ACCESS_DENIED;
        goto done;
    }
    dma->smr = smr_index;
    dma->cb = cb_index;
    dma->smmu_owned = own;
    record(L"SmmuSlot", (smr_index << 16) | cb_index);
    record(L"SmmuStatus", STATUS_SUCCESS);
    status = STATUS_SUCCESS;
done:
    if (!NT_SUCCESS(status) && cb && dma->smmu_owned) {
        dma->smr = smr_index;
        dma->cb = cb_index;
    }
    if (!NT_SUCCESS(status)) {
        record(L"SmmuStatus", status);
        if (cb_index != MAXULONG && smr_index != MAXULONG && cb) {
            write_reg(gr, SMMU_S2CR_BASE + smr_index * sizeof(ULONG), SMMU_S2CR_TYPE_FAULT);
            write_reg(gr, SMMU_SMR_BASE + smr_index * sizeof(ULONG), 0);
            write_reg(gr1, SMMU_CBA2R_BASE + cb_index * sizeof(ULONG), 0);
        }
    }
    if (cb)
        MmUnmapIoSpace(cb, page_size);
    if (gr1)
        MmUnmapIoSpace(gr1, page_size);
    MmUnmapIoSpace(gr, SMMU_PAGE_MAP);
    return status;
}

static NTSTATUS prepare_dma(MUYU_SPI *spi)
{
    DMA_BUFFER *dma = &spi->dma;
    PHYSICAL_ADDRESS low = {0};
    PHYSICAL_ADDRESS high;
    PHYSICAL_ADDRESS boundary = {0};
    high.QuadPart = 0xFFFFFFFFLL;
    dma->length = MAX_TRANSFER * 2;
    dma->allocation = MmAllocateContiguousMemorySpecifyCache(dma->length, low, high,
        boundary, MmNonCached);
    if (!dma->allocation) {
        record(L"DmaAlloc", STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    dma->bytes = (volatile UCHAR *)dma->allocation;
    dma->physical = MmGetPhysicalAddress(dma->allocation);
    if (dma->physical.QuadPart > 0xFFFFFFFFLL ||
        dma->physical.QuadPart + dma->length - 1 > 0xFFFFFFFFLL) {
        free_dma(dma);
        record(L"DmaAlloc", STATUS_CONFLICTING_ADDRESSES);
        return STATUS_CONFLICTING_ADDRESSES;
    }
    RtlZeroMemory(dma->allocation, dma->length);
    KeMemoryBarrier();
    record(L"DmaPhysLow", dma->physical.LowPart);
    record(L"DmaPhysHigh", dma->physical.HighPart);
    NTSTATUS status = configure_smmu(dma);
    if (!NT_SUCCESS(status)) {
        free_dma(dma);
        return status;
    }
    record(L"DmaAlloc", STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS dma_loopback(MUYU_SPI *spi);
static NTSTATUS fifo_transfer(MUYU_SPI *spi, ULONG offset, ULONG length, BOOLEAN reading,
    BOOLEAN loopback);
static NTSTATUS fifo_loopback(MUYU_SPI *spi);
static void cancel_command(PULONG engine);
static void clear_dma(PULONG engine);

static NTSTATUS start_gpio(MUYU_SPI *spi)
{
    PULONG pins = spi->pins;
    for (ULONG index = 0; index < 4; ++index) {
        ULONG offset = index * PAGE_SIZE;
        ULONG control = read_reg(pins, offset);
        ULONG data = read_reg(pins, offset + PIN_DATA);
        if (control == MAXULONG || data == MAXULONG ||
            (control & PIN_FUNCTION) > 4U || ((control & 0x1800U) == 0x800U))
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        spi->saved_pins[index] = control;
        spi->saved_outputs[index] = data & PIN_HIGH;
    }
    record(L"GpioBefore", (spi->saved_pins[0] & 0xffU) | ((spi->saved_pins[1] & 0xffU) << 8) |
        ((spi->saved_pins[2] & 0xffU) << 16) | ((spi->saved_pins[3] & 0xffU) << 24));
    spi->pin_count = 4;
    for (ULONG remaining = 4; remaining; --remaining) {
        ULONG index = remaining - 1;
        ULONG offset = index * PAGE_SIZE;
        ULONG control = (spi->saved_pins[index] & ~PIN_MASK) | PIN_DRIVE_6MA;
        if (index) {
            write_reg(pins, offset + PIN_DATA, offset == PIN_SELECT ? PIN_HIGH : 0);
            control |= PIN_OUTPUT;
        }
        write_reg(pins, offset, control);
        if ((read_reg(pins, offset) ^ control) & PIN_MASK)
            return STATUS_DEVICE_HARDWARE_ERROR;
    }
    KeStallExecutionProcessor(2);
    ULONG lines = 0;
    for (ULONG index = 0; index < 4; ++index)
        lines |= (read_reg(pins, index * PAGE_SIZE + PIN_DATA) & 3U) << (4 * index);
    record(L"GpioIdle", lines);
    if ((lines & 0x2220U) != 0x2000U)
        return STATUS_DEVICE_HARDWARE_ERROR;
    record(L"GpioSpi", 1);
    progress(spi, 5);
    return STATUS_SUCCESS;
}

static void restore_pins(MUYU_SPI *spi)
{
    for (ULONG index = 0; spi->pins && index < spi->pin_count; ++index)
        write_reg(spi->pins, index * PAGE_SIZE, spi->saved_pins[index]);
    KeMemoryBarrier();
}

static BOOLEAN fallback_gpio(MUYU_SPI *spi, ULONG block, NTSTATUS status)
{
    record(L"HwFallback", block);
    record(L"HwStatus", status);
    record(L"DmaBlocked", block);
    spi->stats.hardware_fallbacks++;
    spi->stats.hardware_status = status;
    spi->publish = TRUE;
    if (!setting_enabled(L"AllowGpioSpi"))
        return FALSE;
    if (spi->engine) {
        write_reg(spi->engine, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_CANCEL);
        for (ULONG poll = 0; poll < 100 &&
            (read_reg(spi->engine, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE); ++poll)
            KeStallExecutionProcessor(10);
        write_reg(spi->engine, UKE_GENI_DMA_MODE_EN,
            read_reg(spi->engine, UKE_GENI_DMA_MODE_EN) & ~1U);
        write_reg(spi->engine, UKE_GENI_M_IRQ_CLEAR, MAXULONG);
    }
    release_dma(&spi->dma);
    restore_pins(spi);
    spi->pin_count = 0;
    spi->use_dma = FALSE;
    spi->use_gpio = TRUE;
    spi->failed = FALSE;
    spi->logged_read = FALSE;
    spi->logged_frame = FALSE;
    spi->fast_frame = FALSE;
    spi->logged_window = FALSE;
    spi->fast_restored = FALSE;
    spi->early_pending = FALSE;
    spi->slow_run = 0;
    spi->bad_headers = 0;
    spi->window_frames = 0;
    spi->trial_frames = 0;
    spi->use_ordered = FALSE;
    spi->probing = GPIO_PROBE_LIMIT;
    spi->gpio_v14 = setting_enabled(L"AllowGpioV14");
    spi->idle_scan_mode = setting_value(L"IdleScanMode", 2);
    spi->idle_cut = spi->gpio_v14 && spi->idle_scan_mode == 2 &&
        setting_enabled(L"AllowIdleCut");
    if (!NT_SUCCESS(start_gpio(spi))) {
        spi->failed = TRUE;
        record(L"HwStatus", STATUS_DEVICE_HARDWARE_ERROR);
        return FALSE;
    }
    record(L"GpioVariant", spi->gpio_v14);
    record(L"IdleScanMode", spi->idle_scan_mode);
    record(L"IdleCut", spi->idle_cut);
    record(L"HwFallback", block);
    return TRUE;
}

static NTSTATUS start_engine(WDFDEVICE device, MUYU_SPI *spi)
{
    UKE_SPI_HW_CONFIG config;
    UNREFERENCED_PARAMETER(device);
    if (!UkeSpiLookupHardwareConfig(ENGINE_BASE, &config) ||
        config.SeIndex != 4 || config.PinCount != 4 || config.VoteRegOffset != 0x52008 ||
        config.VoteMask != (SPI4_VOTE | WRAPPER_VOTES) ||
        config.HaltRegOffset != 0x183bc || config.CmdRcgrOffset != 0x183c8)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    NTSTATUS status = enable_clocks(spi, &config);
    if (!NT_SUCCESS(status))
        return status;
    progress(spi, 3);
    spi->engine = map_regs(ENGINE_BASE, PAGE_SIZE, PAGE_READWRITE);
    if (!spi->engine)
        return STATUS_INSUFFICIENT_RESOURCES;
    PULONG engine = spi->engine;
    ULONG revision = read_reg(engine, UKE_GENI_FW_REVISION_RO);
    record(L"Revision", revision);
    if (!UkeSpiIsEngineUsable(revision))
        return STATUS_DEVICE_PROTOCOL_ERROR;
    if (read_reg(engine, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE)
        return STATUS_DEVICE_BUSY;
    ULONG tx = read_reg(engine, UKE_GENI_HW_PARAM_0);
    ULONG rx = read_reg(engine, UKE_GENI_HW_PARAM_1);
    ULONG hardware_if = read_reg(engine, UKE_GENI_DMA_IF_EN_RO);
    spi->tx_depth = (tx >> 16) & 0x3f;
    spi->rx_depth = (rx >> 16) & 0x3f;
    if (spi->tx_depth < 4)
        spi->tx_depth = 16;
    if (spi->rx_depth < 4)
        spi->rx_depth = 16;
    record(L"Depth", (spi->tx_depth << 16) | spi->rx_depth);
    record(L"Interface", hardware_if);
    record(L"GeniStatus", read_reg(engine, UKE_GENI_STATUS));
    ULONG events = read_reg(engine, UKE_GENI_GSI_EVENT_EN);
    ULONG mode_before = read_reg(engine, UKE_GENI_DMA_MODE_EN);
    record(L"GsiEvents", events);
    record(L"InitialMode", mode_before);
    BOOLEAN dma_capable = hardware_if != MAXULONG && (hardware_if & DMA_IF_PRESENT);
    spi->use_dma = dma_capable && setting_enabled(L"AllowSeDma");
    spi->use_gpio = FALSE;
    record(L"HwPath", spi->use_dma ? 1 : 2);
    record(L"DmaBlocked", 0);
    if (((tx >> 24) & 0x3f) != 32 || ((rx >> 24) & 0x3f) != 32 ||
        spi->tx_depth < 4 || spi->rx_depth < 4 ||
        spi->tx_depth > FIFO_LIMIT || spi->rx_depth > FIFO_LIMIT)
        return STATUS_NOT_SUPPORTED;
    NTSTATUS dma_status = STATUS_SUCCESS;
    if (spi->use_dma) {
        dma_status = prepare_dma(spi);
        record(L"HwPrepare", dma_status);
        if (!NT_SUCCESS(dma_status)) {
            release_dma(&spi->dma);
            spi->use_dma = FALSE;
            record(L"DmaBlocked", DMA_BLOCK_SMMU);
            record(L"HwStatus", dma_status);
            record(L"HwPath", 2);
        }
    }
    progress(spi, 4);
    spi->pins = map_regs(PIN_BASE, 4 * PAGE_SIZE, PAGE_READWRITE);
    spi->buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, MAX_TRANSFER, 'ipSM');
    if (!spi->pins || !spi->buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (spi->use_gpio)
        return start_gpio(spi);
    for (ULONG index = 0; index < 4; ++index) {
        ULONG offset = index * PAGE_SIZE;
        ULONG before = read_reg(spi->pins, offset);
        ULONG after = UkeSpiBuildTlmmCtl(before, &config.Pins[index]);
        if (before == MAXULONG || config.Pins[index].Pin != 16 + index)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        spi->saved_pins[index] = before;
        spi->pin_count++;
        write_reg(spi->pins, offset, (before & ~PIN_MASK) | (after & PIN_MASK));
        if (((read_reg(spi->pins, offset) ^ after) & PIN_MASK) != 0)
            return STATUS_DEVICE_HARDWARE_ERROR;
    }
    write_reg(engine, UKE_GENI_SE_IRQ_EN, 0);
    write_reg(engine, UKE_GENI_GSI_EVENT_EN, 0);
    write_reg(engine, UKE_GENI_M_IRQ_EN, 0);
    write_reg(engine, UKE_GENI_S_IRQ_EN, 0);
    write_reg(engine, UKE_GENI_M_IRQ_CLEAR, MAXULONG);
    write_reg(engine, UKE_GENI_S_IRQ_CLEAR, MAXULONG);
    write_reg(engine, UKE_GENI_CGC_CTRL, read_reg(engine, UKE_GENI_CGC_CTRL) | 0x7f);
    if (spi->use_dma)
        write_reg(engine, UKE_SE_DMA_GENERAL_CFG,
            read_reg(engine, UKE_SE_DMA_GENERAL_CFG) | 0xf);
    ULONG mode = (read_reg(engine, UKE_GENI_DMA_MODE_EN) & ~1U) | spi->use_dma;
    write_reg(engine, UKE_GENI_DMA_MODE_EN, mode);
    ULONG mode_readback = read_reg(engine, UKE_GENI_DMA_MODE_EN);
    record(L"Mode", mode_readback);
    if ((mode_readback ^ mode) & 1U)
        return STATUS_DEVICE_HARDWARE_ERROR;
    write_reg(engine, UKE_GENI_OUTPUT_CTRL, 0x7f);
    write_reg(engine, UKE_GENI_FORCE_DEFAULT_REG, 1);
    write_reg(engine, UKE_GENI_BYTE_GRANULARITY, 0);
    write_reg(engine, UKE_GENI_TX_PACKING_CFG0, UKE_PACKING_8BIT_CFG0);
    write_reg(engine, UKE_GENI_TX_PACKING_CFG1, UKE_PACKING_8BIT_CFG1);
    write_reg(engine, UKE_GENI_RX_PACKING_CFG0, UKE_PACKING_8BIT_CFG0);
    write_reg(engine, UKE_GENI_RX_PACKING_CFG1, UKE_PACKING_8BIT_CFG1);
    write_reg(engine, UKE_SPI_TRANS_CFG, read_reg(engine, UKE_SPI_TRANS_CFG) & ~UKE_SPI_TRANS_CFG_CS_TOGGLE);
    write_reg(engine, UKE_SPI_WORD_LEN, UkeSpiCalcWordLenReg(8));
    write_reg(engine, UKE_SPI_CPOL, UkeSpiBuildCpolReg(read_reg(engine, UKE_SPI_CPOL), 0));
    write_reg(engine, UKE_SPI_CPHA, 0);
    write_reg(engine, UKE_SPI_LOOPBACK, 0);
    write_reg(engine, UKE_SPI_DEMUX_SEL, 0);
    write_reg(engine, UKE_SPI_DEMUX_OUTPUT_INV, 0);
    write_reg(engine, UKE_SPI_DELAY_COUNTERS, 0);
    write_reg(engine, UKE_GENI_CLK_SEL, spi->slot);
    write_reg(engine, UKE_GENI_SER_M_CLK_CFG, spi->clock_config);
    if (spi->use_dma) {
        status = dma_loopback(spi);
        record(L"Loop", status);
        if (!NT_SUCCESS(status)) {
            if (fallback_gpio(spi, DMA_BLOCK_LOOPBACK, status))
                return STATUS_SUCCESS;
            return status;
        }
        record(L"HwSpi", 1);
        record(L"DmaBlocked", 0);
    } else {
        write_reg(engine, UKE_GENI_RX_WATERMARK, 0);
        write_reg(engine, UKE_GENI_RX_RFR_WATERMARK, spi->rx_depth - 2);
        write_reg(engine, UKE_GENI_TX_WATERMARK, 0);
        status = fifo_loopback(spi);
        record(L"Loop", status);
        if (!NT_SUCCESS(status)) {
            if (fallback_gpio(spi, DMA_BLOCK_FIFO, status))
                return STATUS_SUCCESS;
            return status;
        }
        record(L"HwSpi", 2);
        record(L"DmaBlocked", 0);
    }
    progress(spi, 5);
    return STATUS_SUCCESS;
}

static void stop_engine(MUYU_SPI *spi)
{
    if (spi->engine) {
        cancel_command(spi->engine);
        write_reg(spi->engine, UKE_GENI_DMA_MODE_EN,
            read_reg(spi->engine, UKE_GENI_DMA_MODE_EN) & ~1U);
        clear_dma(spi->engine);
    }
    release_dma(&spi->dma);
    if (spi->engine)
        MmUnmapIoSpace(spi->engine, PAGE_SIZE);
    if (spi->pins) {
        for (ULONG index = 0; index < spi->pin_count; ++index) {
            ULONG offset = index * PAGE_SIZE;
            ULONG current = spi->use_gpio && spi->stage < 5 ?
                spi->saved_pins[index] : read_reg(spi->pins, offset);
            if (spi->use_gpio && index && !(spi->saved_pins[index] & PIN_FUNCTION))
                write_reg(spi->pins, offset + PIN_DATA, spi->saved_outputs[index]);
            write_reg(spi->pins, offset, (current & ~PIN_MASK) | (spi->saved_pins[index] & PIN_MASK));
            if (spi->use_gpio && index && (spi->saved_pins[index] & PIN_FUNCTION))
                write_reg(spi->pins, offset + PIN_DATA, spi->saved_outputs[index]);
        }
        MmUnmapIoSpace(spi->pins, 4 * PAGE_SIZE);
    }
    if (spi->votes) {
        if (spi->added_votes)
            record(L"VotesReleaseStatus", update_votes(spi, FALSE));
        MmUnmapIoSpace(spi->votes, sizeof(ULONG));
    }
    if (spi->buffer)
        ExFreePoolWithTag(spi->buffer, 'ipSM');
    RtlZeroMemory(spi, FIELD_OFFSET(MUYU_SPI, dma));
}

static NTSTATUS EnterD0(WDFDEVICE device, WDF_POWER_DEVICE_STATE previous)
{
    MUYU_SPI *spi = SpiContext(device);
    UNREFERENCED_PARAMETER(previous);
    progress(spi, 1);
    record(L"Error", 0);
    record(L"Irq", 0);
    record(L"Revision", 0);
    record(L"Mode", 0);
    record(L"DmaBlocked", 0);
    record(L"HwPath", 0);
    record(L"HwSpi", 0);
    record(L"HwFrames", 0);
    record(L"HwFallbacks", 0);
    record(L"HwStatus", 0);
    record(L"SmmuStatus", 0);
    record(L"GpioSpi", 0);
    record(L"GpioIdle", 0);
    record(L"GpioBefore", 0);
    record(L"ProbeBytes", 0);
    record(L"FrameUs", 0);
    record(L"FastFrameUs", 0);
    record(L"FastRead", 0);
    record(L"FastSamples", 0);
    record(L"FastTimeoutBytes", 0);
    record(L"EarlyIdle", 0);
    record(L"IdleUs", 0);
    record(L"IdleCut", 0);
    record(L"IdleScanMode", 0);
    record(L"OrderedRead", 0);
    record(L"BarrierMedianUs", 0);
    record(L"OrderedMedianUs", 0);
    record(L"OrderedReject", 0);
    spi->probing = GPIO_PROBE_LIMIT;
    queue_stats(spi);
    record(L"Loop", STATUS_NOT_SUPPORTED);
    NTSTATUS status = start_engine(device, spi);
    spi->gpio_v14 = NT_SUCCESS(status) && spi->use_gpio && setting_enabled(L"AllowGpioV14");
    spi->idle_scan_mode = setting_value(L"IdleScanMode", 2);
    spi->idle_cut = NT_SUCCESS(status) && spi->gpio_v14 && spi->idle_scan_mode == 2 &&
        setting_enabled(L"AllowIdleCut");
    record(L"GpioVariant", spi->gpio_v14);
    record(L"IdleScanMode", spi->idle_scan_mode);
    record(L"IdleCut", spi->idle_cut);
    if (!NT_SUCCESS(status)) {
        record(L"Error", status);
        stop_engine(spi);
    }
    return status;
}

static NTSTATUS LeaveD0(WDFDEVICE device, WDF_POWER_DEVICE_STATE next)
{
    UNREFERENCED_PARAMETER(next);
    MUYU_SPI *spi = SpiContext(device);
    if (spi->stats_work)
        WdfWorkItemFlush(spi->stats_work);
    stop_engine(spi);
    return STATUS_SUCCESS;
}

static NTSTATUS ConnectTarget(WDFDEVICE device, SPBTARGET target)
{
    SPB_CONNECTION_PARAMETERS connection;
    UKE_SPI_TARGET_PARAMS params;
    SPB_CONNECTION_PARAMETERS_INIT(&connection);
    SpbTargetGetConnectionParameters(target, &connection);
    PRH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER properties = connection.ConnectionParameters;
    if (!properties || properties->PropertiesLength > 4096 ||
        !UkeSpiParseRhConnectionProperties((const uke_u8 *)properties,
            8 + properties->PropertiesLength, &params) ||
        params.DeviceSelection || params.ThreeWire || params.CsActiveHigh ||
        params.ClockPhase || params.ClockPolarity || params.DataBitLength != 8 ||
        params.ConnectionSpeed != SPI_HZ)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    progress(SpiContext(device), 6);
    return STATUS_SUCCESS;
}

static NTSTATUS copy_chain(PMDL chain, PUCHAR buffer, ULONG length, BOOLEAN to_target)
{
    for (PMDL part = chain; part && length; part = part->Next) {
        ULONG count = min(length, MmGetMdlByteCount(part));
        PVOID address = MmGetSystemAddressForMdlSafe(part, NormalPagePriority | MdlMappingNoExecute);
        if (!address)
            return STATUS_INSUFFICIENT_RESOURCES;
        if (to_target)
            RtlCopyMemory(buffer, address, count);
        else
            RtlCopyMemory(address, buffer, count);
        buffer += count;
        length -= count;
    }
    return length ? STATUS_BUFFER_TOO_SMALL : STATUS_SUCCESS;
}

static void cancel_command(PULONG engine)
{
    for (ULONG attempt = 0; attempt < 2; ++attempt) {
        if (!(read_reg(engine, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE))
            break;
        write_reg(engine, UKE_GENI_M_CMD_CTRL_REG, attempt ? UKE_GENI_M_CMD_ABORT : UKE_GENI_M_CMD_CANCEL);
        for (ULONG poll = 0; poll < 100 && (read_reg(engine, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE); ++poll)
            KeStallExecutionProcessor(10);
    }
    write_reg(engine, UKE_GENI_M_IRQ_CLEAR, MAXULONG);
}

static void clear_dma(PULONG engine)
{
    write_reg(engine, UKE_SE_DMA_TX_IRQ_CLR, MAXULONG);
    write_reg(engine, UKE_SE_DMA_RX_IRQ_CLR, MAXULONG);
    write_reg(engine, UKE_GENI_M_IRQ_CLEAR, MAXULONG);
}

static void recover_dma(MUYU_SPI *spi)
{
    PULONG engine = spi->engine;
    spi->failed = TRUE;
    cancel_command(engine);
    write_reg(engine, UKE_SE_DMA_TX_FSM_RST, 1);
    write_reg(engine, UKE_SE_DMA_RX_FSM_RST, 1);
    for (ULONG poll = 0; poll < 200; ++poll) {
        if (read_reg(engine, UKE_SE_DMA_TX_IRQ_STAT) &
            read_reg(engine, UKE_SE_DMA_RX_IRQ_STAT) & UKE_SE_DMA_RESET_DONE)
            break;
        KeStallExecutionProcessor(5);
    }
    record(L"AfterReset", read_reg(engine, UKE_GENI_STATUS));
    clear_dma(engine);
}

static NTSTATUS dma_exchange(MUYU_SPI *spi, ULONG length, BOOLEAN reading, BOOLEAN loopback)
{
    PULONG engine = spi->engine;
    volatile UCHAR *tx = spi->dma.bytes;
    volatile UCHAR *rx = tx + MAX_TRANSFER;
    ULONG64 tx_physical = spi->dma.physical.QuadPart;
    ULONG64 rx_physical = tx_physical + MAX_TRANSFER;
    ULONG tx_status = 0, rx_status = 0, irq = 0;
    NTSTATUS status = STATUS_IO_TIMEOUT;
    if (read_reg(engine, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE)
        return STATUS_DEVICE_BUSY;
    for (ULONG index = 0; index < length; ++index)
        tx[index] = reading && !loopback ? 0 : spi->buffer[index];
    KeMemoryBarrier();
    clear_dma(engine);
    write_reg(engine, UKE_SPI_TX_TRANS_LEN, length);
    write_reg(engine, UKE_SPI_RX_TRANS_LEN, reading ? length : 0);
    write_reg(engine, UKE_GENI_M_CMD0, UkeSpiBuildMCmd0(
        reading ? UKE_SPI_M_CMD_TX_AND_RX : UKE_SPI_M_CMD_TX_ONLY, 0));
    if (reading) {
        write_reg(engine, UKE_SE_DMA_RX_IRQ_EN_SET, DMA_EVENTS);
        write_reg(engine, UKE_SE_DMA_RX_PTR_L, (ULONG)rx_physical);
        write_reg(engine, UKE_SE_DMA_RX_PTR_H, (ULONG)(rx_physical >> 32));
        write_reg(engine, UKE_SE_DMA_RX_ATTR, 0);
        write_reg(engine, UKE_SE_DMA_RX_LEN, length);
    }
    write_reg(engine, UKE_SE_DMA_TX_IRQ_EN_SET, DMA_EVENTS);
    write_reg(engine, UKE_SE_DMA_TX_PTR_L, (ULONG)tx_physical);
    write_reg(engine, UKE_SE_DMA_TX_PTR_H, (ULONG)(tx_physical >> 32));
    write_reg(engine, UKE_SE_DMA_TX_ATTR, UKE_SE_DMA_TX_ATTR_EOT_BUF);
    write_reg(engine, UKE_SE_DMA_TX_LEN, length);
    ULONGLONG deadline = KeQueryInterruptTime() + HW_TIMEOUT_TICKS;
    do {
        tx_status = read_reg(engine, UKE_SE_DMA_TX_IRQ_STAT);
        rx_status = reading ? read_reg(engine, UKE_SE_DMA_RX_IRQ_STAT) : 0;
        irq = read_reg(engine, UKE_GENI_M_IRQ_STATUS);
        if (((tx_status | rx_status) & UKE_SE_DMA_AHB_ERR) ||
            (irq & (CMD_FAILURES | UKE_M_IRQ_CMD_CANCEL | UKE_M_IRQ_CMD_ABORT))) {
            status = STATUS_IO_DEVICE_ERROR;
            break;
        }
        if ((tx_status & UKE_SE_DMA_DONE) && (!reading || (rx_status & UKE_SE_DMA_DONE)) &&
            !(read_reg(engine, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE)) {
            status = STATUS_SUCCESS;
            break;
        }
        KeStallExecutionProcessor(1);
    } while (KeQueryInterruptTime() < deadline);
    ULONG tx_count = read_reg(engine, UKE_SE_DMA_TX_LEN_IN);
    ULONG rx_count = reading ? read_reg(engine, UKE_SE_DMA_RX_LEN_IN) : 0;
    if (NT_SUCCESS(status) && reading && rx_count != length)
        status = STATUS_DEVICE_DATA_ERROR;
    if (loopback || !NT_SUCCESS(status)) {
        record(L"TxStatus", tx_status);
        record(L"RxStatus", rx_status);
        record(L"TxCount", tx_count);
        record(L"RxCount", rx_count);
        record(L"Length", length);
        record(L"Irq", irq);
        record(L"GeniStatus", read_reg(engine, UKE_GENI_STATUS));
    }
    if (!NT_SUCCESS(status)) {
        recover_dma(spi);
        record(L"Error", status);
        return status;
    }
    clear_dma(engine);
    KeMemoryBarrier();
    if (reading) {
        for (ULONG index = 0; index < length; ++index)
            spi->buffer[index] = rx[index];
    }
    return STATUS_SUCCESS;
}

static NTSTATUS dma_loopback(MUYU_SPI *spi)
{
    UCHAR pattern[16];
    for (ULONG index = 0; index < sizeof(pattern); ++index) {
        pattern[index] = (UCHAR)(0xA5U ^ (index * 17U));
        spi->buffer[index] = pattern[index];
        spi->dma.bytes[MAX_TRANSFER + index] = (UCHAR)~pattern[index];
    }
    write_reg(spi->engine, UKE_SPI_LOOPBACK, 1);
    NTSTATUS status = dma_exchange(spi, sizeof(pattern), TRUE, TRUE);
    write_reg(spi->engine, UKE_SPI_LOOPBACK, 0);
    if (NT_SUCCESS(status) && RtlCompareMemory(spi->buffer, pattern, sizeof(pattern)) != sizeof(pattern))
        return STATUS_DEVICE_DATA_ERROR;
    return status;
}

#ifdef _ARM64_
__declspec(noinline)
#endif
static NTSTATUS gpio_exchange_fast(PULONG pins, PUCHAR buffer, ULONGLONG start,
    PULONG completed, PULONG longest_block_us, ULONG options, ULONG length, BOOLEAN resume)
{
    volatile ULONG *clock = pins + (PIN_CLOCK + PIN_DATA) / sizeof(ULONG);
    volatile ULONG *miso = pins + (PIN_MISO + PIN_DATA) / sizeof(ULONG);
#if defined(_ARM64_) && defined(ARM64_PREVENT_REGISTER_WRITEBACK)
    ARM64_PREVENT_REGISTER_WRITEBACK(ULONG, clock);
    ARM64_PREVENT_REGISTER_WRITEBACK(ULONG, miso);
#endif
    volatile ULONG *const clock_pin = clock;
    volatile ULONG *const input_pin = miso;
    ULONGLONG counter, previous = start, longest = 0;
    ULONG index = 0;
    if (!resume)
        MemoryBarrier();
    while (index < length) {
        ULONG count = min(GPIO_BLOCK_BYTES, length - index);
        PUCHAR cursor = buffer + index;
        index += count;
        do {
            ULONG input = 0;
#if defined(_ARM64_) && defined(__clang__)
            if (options & GPIO_ACQUIRE_READ) {
                for (ULONG bit = 0; bit < 8; ++bit) {
                    WRITE_FIXED_PIN(clock_pin, PIN_HIGH);
                    MemoryBarrier();
                    ULONG sample = ReadULongAcquire(input_pin);
                    WRITE_FIXED_PIN(clock_pin, 0);
                    input |= (sample & 1U) << (7U - bit);
                }
            } else if (options & GPIO_LEGACY_READ) {
                for (ULONG bit = 0; bit < 8; ++bit) {
                    WriteULongRelease(clock_pin, PIN_HIGH);
                    ULONG sample = ReadULongAcquire(input_pin);
                    WRITE_FIXED_PIN(clock_pin, 0);
                    input |= (sample & 1U) << (7U - bit);
                }
            } else
#endif
            {
                for (ULONG bit = 0; bit < 8; ++bit) {
                    WRITE_FIXED_PIN(clock_pin, PIN_HIGH);
                    MemoryBarrier();
                    ULONG sample = READ_FIXED_PIN(input_pin);
                    MemoryBarrier();
                    WRITE_FIXED_PIN(clock_pin, 0);
                    input |= (sample & 1U) << (7U - bit);
                }
            }
            *cursor++ = (UCHAR)input;
        } while (--count);
        ULONGLONG now = KeQueryInterruptTimePrecise(&counter);
        if (now - start >= GPIO_TIMEOUT_TICKS) {
            *completed = index;
            return STATUS_IO_TIMEOUT;
        }
        if (now - previous > longest)
            longest = now - previous;
        if ((options & GPIO_EARLY_CHECK) && index == GPIO_HEADER_BYTES &&
            !gpio_valid_header(buffer + TOUCH_HEADER_OFFSET)) {
            *completed = index;
            *longest_block_us = (ULONG)(longest / 10);
            return STATUS_DEVICE_DATA_ERROR;
        }
        previous = now;
    }
    *longest_block_us = (ULONG)(longest / 10);
    return STATUS_SUCCESS;
}

#if defined(_ARM64_) && defined(__clang__)
static ULONG gpio_payload_status(const UCHAR *header, ULONG length, PULONG residue)
{
    ULONG words = gpio_frame_words(header);
    if (!words || length < TOUCH_HEADER_OFFSET + 20U + words * 4U)
        return 2;
    ULONG sum = header[4] | (header[5] << 8);
    for (ULONG offset = 20; offset < 20 + words * 4; offset += 2)
        sum += header[offset] | (header[offset + 1] << 8);
    *residue = sum & 0xffffU;
    return *residue ? 3 : 0;
}

static BOOLEAN gpio_touch_matrix(const UCHAR *header)
{
    ULONG near_base = 0;
    for (ULONG offset = 64; offset < 64 + 60 * 40 * 2; offset += 2) {
        ULONG sample = header[offset] | (header[offset + 1] << 8);
        if (sample < 10000U - 8192U || sample > 10000U + 8192U)
            return FALSE;
        near_base += sample >= 10000U - 2048U && sample <= 10000U + 2048U;
    }
    return near_base >= 60 * 40 * 7 / 8;
}

static void gpio_reject_read(MUYU_SPI *spi, ULONG reason)
{
    GPIO_STATS *stats = &spi->stats;
    stats->reject_mode = spi->use_ordered + 1;
    stats->reject_trial = spi->trial_frames < 2 * GPIO_TRIAL_PAIRS ? spi->trial_frames + 1 : 0;
    spi->trial_frames = 2 * GPIO_TRIAL_PAIRS;
    spi->use_ordered = FALSE;
    spi->logged_window = FALSE;
    spi->window_frames = 0;
    spi->publish = TRUE;
    record(L"OrderedReject", reason);
    record(L"OrderedRead", 0);
    stats->samples = 0;
}

static BOOLEAN gpio_check_frame(MUYU_SPI *spi, const UCHAR *header, BOOLEAN valid,
    ULONG elapsed, ULONG block_us, ULONG length, BOOLEAN touch, BOOLEAN header_only)
{
    GPIO_STATS *stats = &spi->stats;
    ULONG mode = spi->fast_frame ? spi->use_ordered : 2U;
    ULONG residue = 0;
    ULONG reject = !valid ? 1 : (header_only ? 0 : gpio_payload_status(header, length, &residue));
    ULONG words = header[8] | (header[9] << 8);
    ULONG subtype = header[56];
    UCHAR *confidence = &spi->confidence[words == 0x509U][subtype];
    BOOLEAN drop = FALSE;
    BOOLEAN comparing = spi->trial_frames < 2 * GPIO_TRIAL_PAIRS;
    BOOLEAN shape_guard = stats->trial_guard == GPIO_GUARD_SHAPE && (comparing || mode == 1);
    ULONG fields = header[24] | (header[48] << 8) | (header[49] << 16) | ((ULONG)header[56] << 24);
    if (header_only)
        return FALSE;
    if (touch && !reject)
        spi->touch_sum_seen = TRUE;
    if (length == TOUCH_SHORT_BYTES && valid && !touch)
        reject = 2;
    ++stats->frames[mode];
    ULONG frame = stats->frames[0] + stats->frames[1] + stats->frames[2];
    stats->slow_blocks += block_us >= 2000U;
    if (!(frame % FAST_WINDOW_FRAMES))
        spi->publish = TRUE;
    if (reject == 1) {
        ++stats->headers[mode];
        if (mode != 2)
            ++stats->bad_headers;
    } else if (reject == 2) {
        ++stats->lengths[mode];
    } else if (reject == 3) {
        ++stats->bad[mode];
        stats->bad_short += words == 0x4bfU;
        stats->bad_long += words == 0x509U;
        stats->slow_bad += block_us >= 2000U;
        if (!stats->first_mode) {
            stats->first_mode = mode + 1;
            stats->first_words = words;
            stats->first_type = subtype;
            stats->first_sum = residue;
            stats->first_us = elapsed;
            stats->first_block = block_us;
            stats->first_frame = frame;
            spi->publish = TRUE;
        }
        if (*confidence >= GPIO_CONFIRM_FRAMES) {
            drop = TRUE;
            if (++*confidence == GPIO_CONFIRM_FRAMES + 2) {
                *confidence = 0;
                --stats->confirmed;
                ++stats->fallbacks;
            }
        } else {
            *confidence = 0;
        }
    } else if (*confidence >= GPIO_CONFIRM_FRAMES) {
        *confidence = GPIO_CONFIRM_FRAMES;
    } else if (mode != 1 && ++*confidence == GPIO_CONFIRM_FRAMES) {
        ++stats->confirmed;
    }
    if (mode != 2 && spi->probing) {
        ++stats->probe_frames;
        if (touch && reject == 3 && !spi->touch_sum_seen && gpio_touch_matrix(header)) {
            ++stats->shape_probes;
            if (stats->shape_fields != fields)
                spi->shape_run = 0;
            stats->shape_fields = fields;
            ++spi->shape_run;
        } else {
            spi->shape_run = 0;
        }
        if (!reject && *confidence >= GPIO_CONFIRM_FRAMES) {
            stats->trial_guard = GPIO_GUARD_SUM;
            spi->probing = 0;
        } else if (spi->shape_run >= GPIO_CONFIRM_FRAMES) {
            stats->trial_guard = GPIO_GUARD_SHAPE;
            spi->probing = 0;
        } else if (!--spi->probing) {
            spi->trial_frames = 2 * GPIO_TRIAL_PAIRS;
        }
        if (!spi->probing)
            spi->publish = TRUE;
    } else if (mode != 2 && (comparing || mode == 1)) {
        ULONG reason = reject;
        if (shape_guard && (reject == 0 || reject == 3)) {
            if (!touch || fields != stats->shape_fields || !gpio_touch_matrix(header)) {
                ++stats->shape_rejects;
                reason = 4;
            } else if (!spi->touch_sum_seen && !drop) {
                reason = 0;
            }
        }
        if (reason) {
            gpio_reject_read(spi, reason);
            if (mode == 1)
                drop = TRUE;
        }
    }
    if (drop && reject == 3)
        ++stats->drops;
    return drop;
}

static ULONG gpio_median(ULONG *samples)
{
    for (ULONG index = 1; index < GPIO_TRIAL_PAIRS; ++index) {
        ULONG value = samples[index], dest = index;
        while (dest && value < samples[dest - 1]) {
            samples[dest] = samples[dest - 1];
            --dest;
        }
        samples[dest] = value;
    }
    return (samples[GPIO_TRIAL_PAIRS / 2 - 1] + samples[GPIO_TRIAL_PAIRS / 2]) / 2;
}

static void gpio_select_read(MUYU_SPI *spi, ULONG elapsed)
{
    spi->trial_us[spi->use_ordered][spi->trial_frames / 2] = elapsed;
    ++spi->trial_frames;
    if (spi->trial_frames == 2 * GPIO_TRIAL_PAIRS) {
        ULONG wins = 0;
        for (ULONG index = 0; index < GPIO_TRIAL_PAIRS; ++index)
            wins += spi->trial_us[1][index] < spi->trial_us[0][index];
        ULONG barrier = gpio_median(spi->trial_us[0]);
        ULONG ordered = gpio_median(spi->trial_us[1]);
        spi->stats.ordered_wins = wins;
        spi->publish = TRUE;
        ULONG percent = spi->gpio_v14 ? 95U : 99U;
        spi->use_ordered = wins >= 6 && ordered && ordered * 100U <= barrier * percent;
        record(L"BarrierMedianUs", barrier);
        record(L"OrderedMedianUs", ordered);
        record(L"OrderedRead", spi->use_ordered);
    } else {
        spi->use_ordered = !spi->use_ordered;
    }
}
#endif

static void gpio_frame_stats(MUYU_SPI *spi, ULONG elapsed, ULONG longest_block_us)
{
    if (!spi->window_frames) {
        spi->window_min_us = elapsed;
        spi->window_max_us = elapsed;
        spi->window_block_us = 0;
        spi->window_total_us = 0;
    }
    ++spi->window_frames;
    spi->window_total_us += elapsed;
    if (elapsed < spi->window_min_us)
        spi->window_min_us = elapsed;
    if (elapsed > spi->window_max_us)
        spi->window_max_us = elapsed;
    if (longest_block_us > spi->window_block_us)
        spi->window_block_us = longest_block_us;
    if (spi->window_frames < FAST_WINDOW_FRAMES && spi->fast_frame)
        return;
    if (!spi->logged_window || !spi->fast_frame) {
        spi->stats.min_us = spi->window_min_us;
        spi->stats.mean_us = (ULONG)(spi->window_total_us / spi->window_frames);
        spi->stats.max_us = spi->window_max_us;
        spi->stats.block_us = spi->window_block_us;
        spi->stats.samples = spi->window_frames;
        spi->publish = TRUE;
        spi->logged_window = TRUE;
    }
    spi->window_frames = 0;
}

static void gpio_fail_recovery(MUYU_SPI *spi)
{
    spi->early_pending = FALSE;
    spi->early_start = 0;
    spi->stats.early_recovery_us = 0;
    spi->stats.early_failures = 1;
    spi->last_short_us = 0;
    spi->publish = TRUE;
}

static void gpio_frame_mode(MUYU_SPI *spi, BOOLEAN header_ok, BOOLEAN accepted,
    BOOLEAN finger, ULONG elapsed)
{
    if (!spi->logged_frame) {
        if (accepted) {
            spi->logged_frame = TRUE;
            spi->fast_frame = TRUE;
            record(L"FrameUs", elapsed);
            record(L"FastRead", 1);
        }
        return;
    }
    if (spi->fast_frame) {
        if (header_ok) {
            spi->bad_headers = 0;
            if (accepted && spi->stage < 10) {
                record(L"FastFrameUs", elapsed);
                progress(spi, 10);
            }
        } else if (++spi->bad_headers >= 2) {
            spi->fast_frame = FALSE;
            spi->slow_run = 0;
            spi->probing = 0;
            spi->trial_frames = 2 * GPIO_TRIAL_PAIRS;
            spi->use_ordered = FALSE;
            spi->publish = TRUE;
            record(L"OrderedRead", 0);
            record(L"FastRead", 0);
        }
        return;
    }
    if (spi->fast_restored || !finger) {
        spi->slow_run = 0;
        return;
    }
    if (++spi->slow_run == GPIO_RECOVERY_FRAMES) {
        spi->fast_restored = TRUE;
        spi->fast_frame = TRUE;
        spi->bad_headers = 0;
        spi->window_frames = 0;
        spi->logged_window = FALSE;
        spi->stats.samples = 0;
        spi->publish = TRUE;
        record(L"FastRead", 1);
    }
}

static NTSTATUS gpio_exchange(MUYU_SPI *spi, ULONG length, BOOLEAN reading)
{
    PULONG pins = spi->pins;
    BOOLEAN short_read = reading && length == TOUCH_SHORT_BYTES;
    BOOLEAN frame = reading && (length == TOUCH_READ_BYTES || short_read);
    BOOLEAN fast = frame && spi->fast_frame;
    BOOLEAN header_split = fast && spi->idle_cut &&
        (length == TOUCH_READ_BYTES || length == TOUCH_SHORT_BYTES) &&
        spi->logged_frame && !spi->probing && spi->trial_frames >= 2 * GPIO_TRIAL_PAIRS;
    BOOLEAN header_only = FALSE;
#if defined(_ARM64_) && defined(__clang__)
    if (fast && !spi->probing && spi->trial_frames < 2 * GPIO_TRIAL_PAIRS) {
        if (++spi->trial_reads > 4 * GPIO_TRIAL_PAIRS) {
            gpio_reject_read(spi, 5);
        } else if (spi->stats.trial_bytes != length) {
            spi->stats.trial_bytes = length;
            spi->trial_frames = 0;
            spi->use_ordered = FALSE;
        }
    }
#endif
    ULONG completed = 0, longest_block_us = 0;
    ULONG options = spi->use_ordered ? (spi->gpio_v14 ? GPIO_ACQUIRE_READ : GPIO_LEGACY_READ) : 0;
    if (fast && short_read && spi->gpio_v14 && spi->last_short_us && !spi->stats.early_failures)
        options |= GPIO_EARLY_CHECK;
    ULONGLONG counter;
    ULONGLONG start = KeQueryInterruptTimePrecise(&counter);
    NTSTATUS status = STATUS_SUCCESS;
    write_reg(pins, PIN_SELECT + PIN_DATA, 0);
    if (fast) {
        if (header_split) {
            ULONG first_completed = 0;
            status = gpio_exchange_fast(pins, spi->buffer, start, &first_completed,
                &longest_block_us, options, GPIO_HEADER_BYTES, FALSE);
            if (first_completed)
                completed = first_completed;
            if (NT_SUCCESS(status)) {
                PUCHAR header = spi->buffer + TOUCH_HEADER_OFFSET;
                BOOLEAN valid = gpio_valid_header(header);
                ULONG words = valid ? gpio_frame_words(header) : 0;
                if (valid && words == 0x4bfU && header[56] == 3U &&
                    header[24] == spi->idle_scan_mode) {
                    for (ULONG index = GPIO_HEADER_BYTES; index < length; ++index)
                        spi->buffer[index] = 0;
                    completed = GPIO_HEADER_BYTES;
                    header_only = TRUE;
                } else if (!valid) {
                    completed = GPIO_HEADER_BYTES;
                } else {
                    ULONG rest_completed = 0, rest_longest = 0;
                    status = gpio_exchange_fast(pins, spi->buffer + GPIO_HEADER_BYTES, start,
                        &rest_completed, &rest_longest, options, length - GPIO_HEADER_BYTES, TRUE);
                    if (NT_SUCCESS(status))
                        completed = length;
                    else if (rest_completed)
                        completed = GPIO_HEADER_BYTES + rest_completed;
                    else
                        completed = GPIO_HEADER_BYTES;
                    if (rest_longest > longest_block_us)
                        longest_block_us = rest_longest;
                }
            }
        } else {
            status = gpio_exchange_fast(pins, spi->buffer, start, &completed, &longest_block_us,
                options, length, FALSE);
        }
    } else {
        ULONG previous_output = MAXULONG;
        for (ULONG index = 0; index < length; ++index) {
            UCHAR output = reading ? 0 : spi->buffer[index];
            UCHAR input = 0;
            for (ULONG bit = 0x80; bit; bit >>= 1) {
                if (!reading) {
                    ULONG level = (output & bit) ? PIN_HIGH : 0;
                    if (!spi->gpio_v14 || previous_output != level)
                        write_reg(pins, PIN_MOSI + PIN_DATA, level);
                    previous_output = level;
                }
                write_reg(pins, PIN_CLOCK + PIN_DATA, PIN_HIGH);
                if (reading)
                    input = (UCHAR)((input << 1) | (read_reg(pins, PIN_MISO + PIN_DATA) & 1U));
                write_reg(pins, PIN_CLOCK + PIN_DATA, 0);
            }
            if (reading)
                spi->buffer[index] = input;
            if (((index & (GPIO_BLOCK_BYTES - 1U)) == GPIO_BLOCK_BYTES - 1U || index + 1 == length) &&
                KeQueryInterruptTimePrecise(&counter) - start >= GPIO_TIMEOUT_TICKS) {
                status = STATUS_IO_TIMEOUT;
                break;
            }
        }
    }
    write_reg(pins, PIN_SELECT + PIN_DATA, PIN_HIGH);
    write_reg(pins, PIN_MOSI + PIN_DATA, 0);
    BOOLEAN early = status == STATUS_DEVICE_DATA_ERROR && (options & GPIO_EARLY_CHECK) &&
        completed == GPIO_HEADER_BYTES;
    if (spi->early_pending && (!NT_SUCCESS(status) || (reading && !frame)))
        gpio_fail_recovery(spi);
    if (!NT_SUCCESS(status) && !early) {
        spi->failed = TRUE;
        if (fast)
            record(L"FastTimeoutBytes", completed);
        record(L"Length", length);
        record(L"Error", status);
    } else if (frame) {
        ULONGLONG finish = KeQueryInterruptTimePrecise(&counter);
        ULONG elapsed = (ULONG)((finish - start) / 10);
        PUCHAR header = spi->buffer + TOUCH_HEADER_OFFSET;
        BOOLEAN valid = !early && gpio_valid_header(header);
        ULONG words = valid ? gpio_frame_words(header) : 0;
        BOOLEAN touch = words == 0x4bfU && header[56] == 3;
        BOOLEAN mismatch = short_read && valid && !touch;
        BOOLEAN drop = FALSE;
#if defined(_ARM64_) && defined(__clang__)
        BOOLEAN probing = spi->probing != 0;
        drop = (spi->logged_frame || !words || mismatch) &&
            gpio_check_frame(spi, header, valid, elapsed, longest_block_us, length, touch, header_only);
#endif
        BOOLEAN accepted = words && !mismatch && !drop;
        BOOLEAN finger = accepted && header[56] == 3 && !header_only;
#if defined(_ARM64_) && defined(__clang__)
        if (finger && (spi->early_pending || (!fast && spi->logged_frame && !spi->fast_restored)))
            finger = gpio_touch_matrix(header);
        if (early) {
            ++spi->stats.early_rejects;
            ULONG saved = length - completed;
            spi->stats.early_saved_bytes += min(saved, MAXULONG - spi->stats.early_saved_bytes);
            spi->stats.early_saved_us = spi->last_short_us > elapsed ? spi->last_short_us - elapsed : 0;
            spi->stats.early_recovery_us = 0;
            spi->early_start = start;
            spi->early_pending = TRUE;
            spi->publish = TRUE;
        } else if (spi->early_pending) {
            if (!short_read && finger) {
                ULONGLONG recovery = (finish - spi->early_start) / 10;
                spi->stats.early_recovery_us = (ULONG)min(recovery, MAXULONG);
                spi->early_pending = FALSE;
                spi->early_start = 0;
                spi->publish = TRUE;
            } else {
                gpio_fail_recovery(spi);
            }
        }
        spi->last_short_us = fast && short_read && accepted && !header_only && !probing && !spi->stats.early_failures &&
            spi->trial_frames == 2 * GPIO_TRIAL_PAIRS ? elapsed : 0;
        if (short_read) {
            if (++spi->stats.short_frames == 1)
                spi->publish = TRUE;
            if (mismatch && ++spi->stats.short_mismatch == 1)
                spi->publish = TRUE;
        }
#endif
        gpio_frame_mode(spi, words != 0, accepted, finger, elapsed);
        if (mismatch)
            return STATUS_BUFFER_TOO_SMALL;
        if (!words && !short_read)
            return STATUS_DEVICE_PROTOCOL_ERROR;
        if (!accepted)
            return STATUS_DEVICE_DATA_ERROR;
        if (fast) {
#if defined(_ARM64_) && defined(__clang__)
            if (probing)
                return status;
            if (spi->trial_frames < 2 * GPIO_TRIAL_PAIRS) {
                gpio_select_read(spi, elapsed);
                return status;
            }
#endif
            if (header_only) {
                ++spi->stats.idle_frames;
                spi->stats.idle_us = elapsed;
                spi->publish = TRUE;
            } else {
                gpio_frame_stats(spi, elapsed, longest_block_us);
            }
        }
    } else if (reading && !spi->logged_read && length >= 4) {
        spi->logged_read = TRUE;
        record(L"ProbeBytes", ((ULONG)spi->buffer[0] << 24) | ((ULONG)spi->buffer[1] << 16) |
            ((ULONG)spi->buffer[2] << 8) | spi->buffer[3]);
    }
    return status;
}

static NTSTATUS fifo_transfer(MUYU_SPI *spi, ULONG offset, ULONG length, BOOLEAN reading,
    BOOLEAN loopback)
{
    PULONG engine = spi->engine;
    PUCHAR buffer = spi->buffer + offset;
    ULONG sent = 0, received = 0;
    ULONG command = reading ? UKE_SPI_M_CMD_TX_AND_RX : UKE_SPI_M_CMD_TX_ONLY;
    ULONGLONG deadline = KeQueryInterruptTime() + HW_TIMEOUT_TICKS;
    if (spi->failed || !length || offset > MAX_TRANSFER || length > MAX_TRANSFER - offset)
        return STATUS_INVALID_PARAMETER;
    if (read_reg(engine, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE)
        return STATUS_DEVICE_BUSY;
    if ((read_reg(engine, UKE_GENI_RX_FIFO_STATUS) & RX_WORD_COUNT) ||
        (read_reg(engine, UKE_GENI_TX_FIFO_STATUS) & TX_WORD_COUNT))
        return STATUS_DEVICE_NOT_READY;
    write_reg(engine, UKE_GENI_M_IRQ_CLEAR, MAXULONG);
    write_reg(engine, UKE_SPI_TX_TRANS_LEN, length);
    write_reg(engine, UKE_SPI_RX_TRANS_LEN, reading ? length : 0);
    write_reg(engine, UKE_GENI_TX_WATERMARK, 1);
    write_reg(engine, UKE_GENI_M_CMD0, UkeSpiBuildMCmd0((uke_u8)command, 0));
    NTSTATUS result = STATUS_IO_TIMEOUT;
    do {
        ULONG flags = read_reg(engine, UKE_GENI_M_IRQ_STATUS);
        if (flags & (CMD_FAILURES | FIFO_FAILURES | UKE_M_IRQ_CMD_CANCEL |
            UKE_M_IRQ_CMD_ABORT)) {
            result = STATUS_IO_DEVICE_ERROR;
            break;
        }
        if (reading) {
            ULONG pending = read_reg(engine, UKE_GENI_RX_FIFO_STATUS) & RX_WORD_COUNT;
            BOOLEAN overrun = FALSE;
            if (pending > spi->rx_depth || pending > (sent - received + 3) / 4) {
                result = STATUS_DATA_OVERRUN;
                break;
            }
            for (ULONG index = 0; index < pending; ++index) {
                ULONG count = min(length - received, 4U);
                if (!count) {
                    overrun = TRUE;
                    break;
                }
                UkeSpiUnpackFifoWord(read_reg(engine, UKE_GENI_RX_FIFO0),
                    buffer + received, count);
                received += count;
            }
            if (overrun) {
                result = STATUS_DATA_OVERRUN;
                break;
            }
        }
        if (flags & UKE_M_IRQ_CMD_DONE) {
            if (sent == length && (!reading || received == length)) {
                if (read_reg(engine, UKE_GENI_RX_FIFO_STATUS) & RX_WORD_COUNT)
                    continue;
                if ((read_reg(engine, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) ||
                    (read_reg(engine, UKE_GENI_TX_FIFO_STATUS) & TX_WORD_COUNT)) {
                    KeStallExecutionProcessor(1);
                    continue;
                }
                write_reg(engine, UKE_GENI_M_IRQ_CLEAR, flags);
                write_reg(engine, UKE_GENI_TX_WATERMARK, 0);
                return STATUS_SUCCESS;
            }
            if (sent < length) {
                result = STATUS_DEVICE_DATA_ERROR;
                break;
            }
            continue;
        }
        ULONG used = read_reg(engine, UKE_GENI_TX_FIFO_STATUS) & TX_WORD_COUNT;
        if (used > spi->tx_depth) {
            result = STATUS_DEVICE_DATA_ERROR;
            break;
        }
        for (; used < spi->tx_depth && sent < length; ++used) {
            if (reading && sent - received >= 4 * (spi->rx_depth - 1))
                break;
            ULONG count = min(length - sent, 4U);
            write_reg(engine, UKE_GENI_TX_FIFO0, reading && !loopback ? 0 :
                UkeSpiPackFifoWord(buffer + sent, count));
            sent += count;
        }
    } while (KeQueryInterruptTime() < deadline);
    write_reg(engine, UKE_GENI_TX_WATERMARK, 0);
    spi->failed = TRUE;
    ULONG irq = read_reg(engine, UKE_GENI_M_IRQ_STATUS);
    cancel_command(engine);
    record(L"Error", result);
    record(L"Irq", irq);
    record(L"TxCount", sent);
    record(L"RxCount", received);
    record(L"Length", length);
    return result;
}

static NTSTATUS fifo_loopback(MUYU_SPI *spi)
{
    UCHAR pattern[16];
    for (ULONG index = 0; index < sizeof(pattern); ++index) {
        pattern[index] = (UCHAR)(0x5AU ^ (index * 13U));
        spi->buffer[index] = pattern[index];
    }
    write_reg(spi->engine, UKE_SPI_LOOPBACK, 1);
    NTSTATUS status = fifo_transfer(spi, 0, sizeof(pattern), TRUE, TRUE);
    write_reg(spi->engine, UKE_SPI_LOOPBACK, 0);
    if (NT_SUCCESS(status) &&
        RtlCompareMemory(spi->buffer, pattern, sizeof(pattern)) != sizeof(pattern))
        status = STATUS_DEVICE_DATA_ERROR;
    if (!NT_SUCCESS(status))
        spi->failed = FALSE;
    return status;
}

static void hardware_frame_account(MUYU_SPI *spi, ULONG length, BOOLEAN reading, ULONG elapsed)
{
    if (!reading || (length != TOUCH_READ_BYTES && length != TOUCH_SHORT_BYTES))
        return;
    PUCHAR header = spi->buffer + TOUCH_HEADER_OFFSET;
    BOOLEAN valid = gpio_valid_header(header);
    ULONG words = valid ? gpio_frame_words(header) : 0;
    BOOLEAN idle = words == 0x4bfU && header[56] == 3U &&
        header[24] == spi->idle_scan_mode;
    if (!valid || !words) {
        ++spi->stats.bad_headers;
        spi->publish = TRUE;
        return;
    }
    if (!spi->logged_frame) {
        spi->logged_frame = TRUE;
        spi->fast_frame = TRUE;
        record(L"FrameUs", elapsed);
        record(L"FastRead", 1);
    }
    if (idle) {
        ++spi->stats.idle_frames;
        spi->stats.idle_us = elapsed;
        spi->publish = TRUE;
    } else {
        gpio_frame_stats(spi, elapsed, 0);
    }
}

static NTSTATUS exchange(MUYU_SPI *spi, ULONG length, BOOLEAN reading)
{
    if (spi->use_gpio)
        return gpio_exchange(spi, length, reading);
    ULONGLONG start = KeQueryInterruptTime();
    NTSTATUS status = spi->use_dma ?
        dma_exchange(spi, length, reading, FALSE) :
        fifo_transfer(spi, 0, length, reading, FALSE);
    if (!NT_SUCCESS(status)) {
        ULONG block = spi->use_dma ? DMA_BLOCK_RUNTIME : DMA_BLOCK_FIFO;
        if (fallback_gpio(spi, block, status))
            return gpio_exchange(spi, length, reading);
        return status;
    }
    ++spi->stats.hardware_frames;
    ULONG elapsed = (ULONG)((KeQueryInterruptTime() - start) / 10);
    hardware_frame_account(spi, length, reading, elapsed);
    if (!(spi->stats.hardware_frames % FAST_WINDOW_FRAMES))
        spi->publish = TRUE;
    return STATUS_SUCCESS;
}

static void dispatch(WDFDEVICE device, SPBREQUEST request, size_t length, BOOLEAN reading)
{
    MUYU_SPI *spi = SpiContext(device);
    BOOLEAN recovering = spi->early_pending;
    SPB_TRANSFER_DESCRIPTOR transfer;
    PMDL chain = NULL;
    SPB_TRANSFER_DESCRIPTOR_INIT(&transfer);
    SpbRequestGetTransferParameters(request, 0, &transfer, &chain);
    if (!chain || !length || length > MAX_TRANSFER || length != transfer.TransferLength ||
        transfer.Direction != (reading ? SpbTransferDirectionFromDevice : SpbTransferDirectionToDevice)) {
        if (recovering) {
            gpio_fail_recovery(spi);
            queue_stats(spi);
        }
        SpbRequestComplete(request, STATUS_INVALID_PARAMETER);
        return;
    }
    NTSTATUS status = reading ? STATUS_SUCCESS : copy_chain(chain, spi->buffer, (ULONG)length, TRUE);
    if (NT_SUCCESS(status))
        status = exchange(spi, (ULONG)length, reading);
    if (NT_SUCCESS(status) && reading)
        status = copy_chain(chain, spi->buffer, (ULONG)length, FALSE);
    if (!NT_SUCCESS(status)) {
        spi->slow_run = 0;
        if (recovering && !spi->stats.early_failures)
            gpio_fail_recovery(spi);
    }
    if (spi->publish)
        queue_stats(spi);
    if (NT_SUCCESS(status)) {
        progress(spi, reading ? (length >= TOUCH_READ_BYTES ? 9 : 8) : 7);
        WdfRequestSetInformation((WDFREQUEST)request, length);
    }
    SpbRequestComplete(request, status);
}

static VOID ReadTarget(WDFDEVICE device, SPBTARGET target, SPBREQUEST request, size_t length)
{
    UNREFERENCED_PARAMETER(target);
    dispatch(device, request, length, TRUE);
}

static VOID WriteTarget(WDFDEVICE device, SPBTARGET target, SPBREQUEST request, size_t length)
{
    UNREFERENCED_PARAMETER(target);
    dispatch(device, request, length, FALSE);
}

static VOID SequenceTarget(WDFDEVICE device, SPBTARGET target, SPBREQUEST request, ULONG count)
{
    UNREFERENCED_PARAMETER(target);
    if (count != 1) {
        SpbRequestComplete(request, STATUS_NOT_SUPPORTED);
        return;
    }
    SPB_TRANSFER_DESCRIPTOR transfer;
    SPB_TRANSFER_DESCRIPTOR_INIT(&transfer);
    SpbRequestGetTransferParameters(request, 0, &transfer, NULL);
    if (transfer.DelayInUs) {
        SpbRequestComplete(request, STATUS_NOT_SUPPORTED);
        return;
    }
    dispatch(device, request, transfer.TransferLength, transfer.Direction == SpbTransferDirectionFromDevice);
}

static NTSTATUS AddController(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    WDFDEVICE device;
    WDF_PNPPOWER_EVENT_CALLBACKS callbacks;
    WDF_OBJECT_ATTRIBUTES attributes;
    SPB_CONTROLLER_CONFIG config;
    UNREFERENCED_PARAMETER(driver);
    record(L"Load", 3);
    NTSTATUS status = SpbDeviceInitConfig(init);
    if (!NT_SUCCESS(status)) {
        record(L"Error", status);
        return status;
    }
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDevicePrepareHardware = PrepareHardware;
    callbacks.EvtDeviceD0Entry = EnterD0;
    callbacks.EvtDeviceD0Exit = LeaveD0;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &callbacks);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, MUYU_SPI);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(status)) {
        record(L"Error", status);
        return status;
    }
    WDF_WORKITEM_CONFIG work;
    WDF_WORKITEM_CONFIG_INIT(&work, PublishStats);
    work.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    if (!NT_SUCCESS(WdfWorkItemCreate(&work, &attributes, &SpiContext(device)->stats_work)))
        SpiContext(device)->stats_work = NULL;
    WdfDeviceSetAlignmentRequirement(device, FILE_64_BYTE_ALIGNMENT);
    record(L"Load", 4);
    SPB_CONTROLLER_CONFIG_INIT(&config);
    config.ControllerDispatchType = WdfIoQueueDispatchSequential;
    config.PowerManaged = WdfTrue;
    config.EvtSpbTargetConnect = ConnectTarget;
    config.EvtSpbIoRead = ReadTarget;
    config.EvtSpbIoWrite = WriteTarget;
    config.EvtSpbIoSequence = SequenceTarget;
    status = SpbDeviceInitialize(device, &config);
    if (NT_SUCCESS(status))
        record(L"Load", 5);
    else
        record(L"Error", status);
    return status;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    HANDLE key = NULL;
    UNICODE_STRING field;
    ULONG phase = 1;
    if (NT_SUCCESS(IoOpenDriverRegistryKey(driver, DriverRegKeyParameters, KEY_SET_VALUE, 0, &key))) {
        RtlInitUnicodeString(&field, L"Load");
        ZwSetValueKey(key, &field, 0, REG_DWORD, &phase, sizeof(phase));
        ZwClose(key);
    }
    WDF_DRIVER_CONFIG_INIT(&config, AddController);
    NTSTATUS status = WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
    if (NT_SUCCESS(status))
        record(L"Load", 2);
    return status;
}
