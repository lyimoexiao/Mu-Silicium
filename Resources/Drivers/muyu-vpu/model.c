#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "uke_rpmh_agg.h"
#include "uke_smmu_alloc.h"

#ifdef NDEBUG
#error "The offline models require assertions"
#endif

static UKE_SMMU_ALLOC allocator;
static uke_u32 global[1024], banks[1024], writes;
static unsigned drop, misread, inject, intruder, stalled, stuckSmr;
static uke_u32 *unreliable;
static UKE_SMMU_ALLOC_REQ request = {
    0, 0x1940, 0, UKE_SMMU_ALLOC_STAGE1_LPAE, 0x25800000, 0xba800000,
    0x1f300, 0xff44, 3, 0, 255, 0, 0
};

static uke_u32 sample(uke_u32 *address)
{
    if (unreliable == address) {
        unreliable = NULL;
        return *address ^ 1U;
    }
    return *address;
}

static void store(uke_u32 *address, uke_u32 value)
{
    ++writes;
    if (writes != drop && !(stuckSmr && address == &global[UKE_SMMU_GR0_SMR(stuckSmr) / 4] && !value)) {
        *address = value;
    }
    if (writes == misread) {
        unreliable = address;
    }
    if (writes == inject) {
        global[UKE_SMMU_GR0_SMR(intruder) / 4] = 0x80031943;
        global[UKE_SMMU_GR0_S2CR(intruder) / 4] = 3;
    }
}

static uke_u32 read_global(void *context, uke_u32 offset)
{
    assert(context == global && offset < sizeof(global) && !(offset & 3));
    return sample(&global[offset / 4]);
}

static void write_global(void *context, uke_u32 offset, uke_u32 value)
{
    assert(context == global && offset < sizeof(global) && !(offset & 3));
    assert(offset != UKE_SMMU_GR0_SMR(0) && offset != UKE_SMMU_GR0_S2CR(0));
    if (offset >= 0x800 && offset < 0xc00 && (value & UKE_SMMU_SMR_VALID)) {
        assert(global[(offset + 0x400) / 4] != 0);
    }
    store(&global[offset / 4], value);
}

static uke_u32 read_bank(void *context, uke_u32 offset)
{
    assert(context == global && offset < sizeof(banks));
    return sample(&banks[offset / 4]);
}

static void write_bank(void *context, uke_u32 offset, uke_u32 value)
{
    assert(context == global && offset < sizeof(banks));
    assert(offset != 0 && offset != 0x800);
    store(&banks[offset / 4], value);
}

static uke_u32 read_context(void *context, uke_u32 bank, uke_u32 offset)
{
    assert(context == global && bank > 0 && bank < 8 && offset == UKE_SMMU_CB_TLBSTATUS);
    return stalled;
}

static void write_context(void *context, uke_u32 bank, uke_u32 offset, uke_u32 value)
{
    assert(context == global && bank > 0 && bank < 8 && value == 0);
    assert(offset == UKE_SMMU_CB_SCTLR || offset == UKE_SMMU_CB_TLBIALL || offset == UKE_SMMU_CB_TLBSYNC);
    ++writes;
}

static void init(uke_u32 prior)
{
    UKE_SMMU_HW_OPS ops = {global, read_global, write_global, read_bank, write_bank,
                           read_context, write_context, NULL};
    memset(global, 0, sizeof(global));
    memset(banks, 0, sizeof(banks));
    drop = misread = inject = stalled = stuckSmr = 0;
    unreliable = NULL;
    intruder = 15;
    writes = 0;
    global[UKE_SMMU_GR0_IDR0 / 4] = 16;
    global[UKE_SMMU_GR0_IDR1 / 4] = 8;
    global[UKE_SMMU_GR0_SMR(0) / 4] = 0x80021c00;
    global[UKE_SMMU_GR0_SMR(1) / 4] = prior;
    global[UKE_SMMU_GR0_S2CR(1) / 4] = 2;
    assert(UkeSmmuAllocInit(&allocator, &ops, 0) == UKE_STATUS_OK && !writes);
}

static unsigned matches(uke_u32 sid)
{
    unsigned count = 0;
    for (unsigned index = 0; index < allocator.NumSmrs; ++index) {
        uke_u32 entry = global[UKE_SMMU_GR0_SMR(index) / 4];
        if ((entry & UKE_SMMU_SMR_VALID) && !((sid ^ entry) & ~(entry >> 16) & 0x7fff))
            ++count;
    }
    return count;
}

static void routes(void)
{
    uke_u32 handle, primary, bank, extra;
    uke_u8 shared;
    for (unsigned stopped = 0; stopped <= 1; ++stopped) {
        init(0);
        assert(UkeSmmuAcquire(&allocator, &request, &handle, &primary, &bank, &shared) == UKE_STATUS_OK);
        assert(bank && !shared && matches(0x1940) == 1);
        assert(UkeSmmuBindExtraSid(&allocator, 0, handle, 0x1947, 0, &extra) == UKE_STATUS_OK);
        assert(primary != extra && matches(0x1947) == 1 && matches(0x1944) == 0);
        assert(global[UKE_SMMU_GR0_S2CR(extra) / 4] == bank);
        assert(global[UKE_SMMU_GR0_S2CR(primary) / 4] == bank);
        assert(UkeSmmuRelease(&allocator, 0, handle, stopped, 4096) ==
               (stopped ? UKE_STATUS_OK : UKE_STATUS_QUARANTINED));
        assert(allocator.CbQuarantined[bank] == !stopped);
        assert(global[UKE_SMMU_GR0_S2CR(extra) / 4] == UKE_SMMU_S2CR_TYPE_FAULT);
        assert(global[UKE_SMMU_GR0_S2CR(primary) / 4] == UKE_SMMU_S2CR_TYPE_FAULT);
        assert(global[UKE_SMMU_GR0_SMR(0) / 4] == 0x80021c00);
    }
    init(0x80001947);
    assert(UkeSmmuAcquire(&allocator, &request, &handle, &primary, &bank, &shared) == UKE_STATUS_OK);
    assert(UkeSmmuBindExtraSid(&allocator, 0, handle, 0x1947, 0, &extra) == UKE_STATUS_BUSY);
    assert(global[UKE_SMMU_GR0_S2CR(1) / 4] == 2);
    assert(UkeSmmuReleaseClient(&allocator, 0, 1) == UKE_STATUS_OK);
    assert(!allocator.ActiveHandleCount && !matches(0x1940) && matches(0x1947) == 1);
    assert(global[UKE_SMMU_GR0_SMR(1) / 4] == 0x80001947 && global[UKE_SMMU_GR0_S2CR(1) / 4] == 2);
    puts("PASS UKE RAM model, dual SID, display isolation, clean release, quarantine, busy secondary");
    for (unsigned mask = 0; mask <= 7; ++mask) {
        init(0x80001940 | (mask << 16));
        assert(matches(0x1940) == 1);
#ifdef UKE_BASELINE
        assert(UkeSmmuAcquire(&allocator, &request, &handle, &primary, &bank, &shared) == UKE_STATUS_OK);
        assert(bank != 2 && matches(0x1940) == 2);
#else
        UKE_SMMU_ALLOC prior = allocator;
        assert(UkeSmmuAcquire(&allocator, &request, &handle, &primary, &bank, &shared) == UKE_STATUS_BUSY);
        assert(!writes && matches(0x1940) == 1 && !memcmp(&allocator, &prior, sizeof(prior)));
#endif
    }
#ifdef UKE_BASELINE
    puts("BASELINE reproduced duplicate 0x1940 for 8/8 pre-existing masks 0..7");
#else
    puts("PASS candidate rejected 8/8 masks 0..7, one original match, zero writes and no allocator changes");
#endif
}

static UKE_STATUS emit(void *context, const UKE_RPMH_CMD *commands, uke_u32 count)
{
    assert(context == &writes && count == 1 && commands->Addr == 0x100 + writes);
    ++writes;
    return UKE_STATUS_OK;
}

static void power(void)
{
    static UKE_RPMH_AGG aggregator;
    UKE_RPMH_HW_OPS ops = {&writes, emit};
    uke_u32 client;
    uke_u16 levels[] = {0, 0x80, 0x100};
    writes = 0;
    assert(UkeRpmhInit(&aggregator, &ops) == UKE_STATUS_OK);
    assert(UkeRpmhRegisterClient(&aggregator, &client) == UKE_STATUS_OK);
    assert(UkeRpmhBindArcAddr(&aggregator, "mmcx.lvl", 0x100, levels, 3) == UKE_STATUS_OK);
    assert(UkeRpmhBindArcAddr(&aggregator, "mxc.lvl", 0x101, levels, 3) == UKE_STATUS_OK);
    assert(UkeRpmhBindBcmAddr(&aggregator, "MM1", 0x102) == UKE_STATUS_OK);
    assert(UkeRpmhBindBcmAddr(&aggregator, "CN0", 0x103) == UKE_STATUS_OK);
    assert(UkeRpmhVoteArc(&aggregator, client, "mmcx.lvl", 256) == UKE_STATUS_OK);
    assert(UkeRpmhVoteArc(&aggregator, client, "mxc.lvl", 256) == UKE_STATUS_OK);
    assert(UkeRpmhVoteBcm(&aggregator, client, "MM1", 0, 1) == UKE_STATUS_OK);
    assert(UkeRpmhVoteBcm(&aggregator, client, "CN0", 0, 1) == UKE_STATUS_OK);
    assert(writes == 4);
    puts("PASS UKE RAM model, four votes with synthetic CmdDb bindings");
}

#ifdef MUYU_CANDIDATE
#include "smmu_test.inc"
#include "smmu_race.inc"
#endif

int main(void)
{
    routes();
    power();
#ifdef MUYU_CANDIDATE
    intersections();
    owners();
    faults();
    races();
#endif
    return 0;
}
