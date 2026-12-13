#define SMR(index) global[UKE_SMMU_GR0_SMR(index) / 4]
#define ROUTE(index) global[UKE_SMMU_GR0_S2CR(index) / 4]

typedef struct {
    uke_u32 handle, index, bank;
    uke_u8 shared;
} Grant;

static UKE_STATUS acquire(UKE_SMMU_ALLOC_REQ req, Grant *grant)
{
    Grant prior = {55, 66, 77, 88};
    *grant = prior;
    UKE_STATUS result = UkeSmmuAcquire(&allocator, &req, &grant->handle, &grant->index,
                                       &grant->bank, &grant->shared);
    if (result != UKE_STATUS_OK) {
        assert(grant->handle == prior.handle && grant->index == prior.index &&
               grant->bank == prior.bank && grant->shared == prior.shared);
    }
    return result;
}

static void unchanged(UKE_SMMU_ALLOC_REQ req, UKE_STATUS expected)
{
    Grant grant;
    UKE_SMMU_ALLOC original = allocator;
    unsigned count = writes;
    assert(acquire(req, &grant) == expected);
    assert(writes == count && !memcmp(&original, &allocator, sizeof(original)));
}

static void unchanged_extra(Grant grant, uke_u16 sid, uke_u16 mask, UKE_STATUS expected)
{
    UKE_SMMU_ALLOC original = allocator;
    unsigned count = writes;
    uke_u32 index = 99;
    assert(UkeSmmuBindExtraSid(&allocator, 0, grant.handle, sid, mask, &index) == expected);
    assert(index == 99 && writes == count && !memcmp(&original, &allocator, sizeof(original)));
}

static void intersections(void)
{
    Grant grant;
    UKE_SMMU_ALLOC_REQ req = request;
    for (unsigned left = 0; left < 64; ++left) {
        for (unsigned right = 0; right < 64; ++right) {
            unsigned common = 0;
            for (unsigned sid = 0; sid < 8; ++sid) {
                unsigned inLeft = (sid | (left >> 3)) == ((left & 7) | (left >> 3));
                unsigned inRight = (sid | (right >> 3)) == ((right & 7) | (right >> 3));
                common += inLeft && inRight;
            }
            init(0);
            SMR(15) = 0x80001940 | (left & 7) | ((left >> 3) << 16);
            ROUTE(15) = 2;
            req.Sid = 0x1940 | (right & 7);
            req.SidMask = right >> 3;
            if (common) {
                unchanged(req, UKE_STATUS_BUSY);
            } else {
                assert(acquire(req, &grant) == UKE_STATUS_OK && !grant.shared);
                for (unsigned sid = 0; sid < 8; ++sid)
                    assert(matches(0x1940 | sid) <= 1);
            }
            init(0);
            UKE_SMMU_ALLOC_REQ parent = request;
            parent.Sid = 0x2000;
            assert(acquire(parent, &grant) == UKE_STATUS_OK);
            SMR(15) = 0x80001940 | (left & 7) | ((left >> 3) << 16);
            ROUTE(15) = 2;
            if (common) {
                unchanged_extra(grant, req.Sid, req.SidMask, UKE_STATUS_BUSY);
            } else {
                uke_u32 index;
                assert(UkeSmmuBindExtraSid(&allocator, 0, grant.handle, req.Sid, req.SidMask, &index) == UKE_STATUS_OK);
                for (unsigned sid = 0; sid < 8; ++sid)
                    assert(matches(0x1940 | sid) <= 1);
            }
        }
    }
    init(0xc0005940);
    unchanged(request, UKE_STATUS_BUSY);
    req = request;
    req.SidMask = 0x7fff;
    init(0);
    unchanged(req, UKE_STATUS_BUSY);
    req.SidMask = 0x8000;
    unchanged(req, UKE_STATUS_INVALID_PARAM);
    req.Sid = 0x9940;
    req.SidMask = 0;
    unchanged(req, UKE_STATUS_INVALID_PARAM);
    assert(acquire(request, &grant) == UKE_STATUS_OK);
    unchanged_extra(grant, 0x9947, 0, UKE_STATUS_INVALID_PARAM);
    unchanged_extra(grant, 0x1947, 0x8000, UKE_STATUS_INVALID_PARAM);
    puts("PASS 4096 primary + 4096 extra mask pairs vs set enumeration, bit 14, full wildcard and invalid bit 15");
}

static void owners(void)
{
    Grant first, second;
    uke_u32 extra, repeat;
    UKE_SMMU_ALLOC_REQ reuse = request;
    reuse.AllowReuseExisting = 1;
    for (unsigned type = 1; type < 4; ++type) {
        init(0x80001940);
        ROUTE(1) = type << 16;
        unchanged(reuse, UKE_STATUS_BUSY);
        init(0x80001947);
        ROUTE(1) = type << 16;
        assert(acquire(request, &first) == UKE_STATUS_OK);
        unchanged_extra(first, 0x1947, 0, UKE_STATUS_BUSY);
    }
    init(0x80001940);
    SMR(2) = 0x80071947;
    unchanged(reuse, UKE_STATUS_BUSY);
    SMR(2) = SMR(1);
    unchanged(reuse, UKE_STATUS_BUSY);
    SMR(2) = 0;
    ROUTE(1) = 0;
    unchanged(reuse, UKE_STATUS_BUSY);
    ROUTE(1) = 8;
    unchanged(reuse, UKE_STATUS_BUSY);
    ROUTE(1) = 2;
    allocator.CbQuarantined[2] = 1;
    unchanged(reuse, UKE_STATUS_BUSY);
    allocator.CbQuarantined[2] = 0;
    SMR(2) = 0x80001947;
    ROUTE(2) = 2;
    assert(acquire(reuse, &first) == UKE_STATUS_OK && first.shared && first.bank == 2 && !writes);
    unchanged_extra(first, 0x1947, 0, UKE_STATUS_BUSY);
    assert(UkeSmmuTlbiSync(&allocator, 0, first.handle) == UKE_STATUS_BUSY);
    assert(UkeSmmuReleaseClient(&allocator, 0, 1) == UKE_STATUS_OK && !writes);
    assert(acquire(reuse, &first) == UKE_STATUS_OK && first.bank == 2);
    assert(UkeSmmuBindExtraSid(&allocator, 0, first.handle, 0x2000, 0, &extra) == UKE_STATUS_OK);
    assert(UkeSmmuReleaseClient(&allocator, 0, 1) == UKE_STATUS_OK && !SMR(extra));
    assert(SMR(1) == 0x80001940 && SMR(2) == 0x80001947 && ROUTE(1) == 2 && ROUTE(2) == 2);
    init(0);
    UKE_SMMU_ALLOC_REQ shared = request;
    shared.AllowShare = 1;
    shared.IovaBase = 0x110000000ULL;
    shared.ClientId = 1;
    assert(acquire(request, &first) == UKE_STATUS_OK);
    unchanged(shared, UKE_STATUS_INCOMPATIBLE);
    assert(UkeSmmuReleaseClient(&allocator, 0, 1) == UKE_STATUS_OK);
    UKE_SMMU_ALLOC_REQ owner = request;
    owner.AllowShare = 1;
    assert(acquire(owner, &first) == UKE_STATUS_OK && acquire(shared, &second) == UKE_STATUS_OK);
    assert(first.index == second.index && first.bank == second.bank && second.shared);
    unchanged_extra(first, 0x1940, 0, UKE_STATUS_BUSY);
    unchanged_extra(first, 0x1941, 1, UKE_STATUS_BUSY);
    for (unsigned pos = 0; pos < 4; ++pos)
        assert(UkeSmmuBindExtraSid(&allocator, 0, first.handle, 0x1944 + pos, 0, &extra) == UKE_STATUS_OK);
    unsigned count = writes;
    assert(UkeSmmuBindExtraSid(&allocator, 0, first.handle, 0x1947, 0, &repeat) == UKE_STATUS_OK);
    assert(repeat == extra && allocator.SmrRefCount[extra] == 1 && writes == count);
    unchanged_extra(first, 0x2001, 0, UKE_STATUS_NO_RESOURCES);
    assert(UkeSmmuBindExtraSid(&allocator, 1, second.handle, 0x1947, 0, &repeat) == UKE_STATUS_BUSY);
    assert(UkeSmmuBindExtraSid(&allocator, 1, first.handle, 0x1947, 0, &repeat) == UKE_STATUS_NOT_FOUND);
    reuse.Sid = 0x1947;
    unchanged(reuse, UKE_STATUS_BUSY);
    SMR(extra) = 0;
    unchanged(reuse, UKE_STATUS_BUSY);
    SMR(extra) = 0x80001947;
    assert(UkeSmmuReleaseClient(&allocator, 0, 1) == UKE_STATUS_OK);
    assert(!SMR(extra) && matches(0x1940) == 1 && allocator.ActiveHandleCount == 1);
    assert(UkeSmmuReleaseClient(&allocator, 1, 1) == UKE_STATUS_OK && !matches(0x1940));
    init(0);
    assert(acquire(owner, &first) == UKE_STATUS_OK && acquire(shared, &second) == UKE_STATUS_OK);
    assert(UkeSmmuReleaseClient(&allocator, 0, 0) == UKE_STATUS_QUARANTINED);
    assert(ROUTE(first.index) == second.bank && allocator.CbRefCount[first.bank] == 1);
    assert(UkeSmmuReleaseClient(&allocator, 1, 1) == UKE_STATUS_QUARANTINED);
    assert(ROUTE(first.index) == UKE_SMMU_S2CR_TYPE_FAULT && allocator.QuarantinedRegions == 1);
    unchanged(owner, UKE_STATUS_BUSY);
    init(0);
    for (unsigned pos = 1; pos < 16; ++pos)
        SMR(pos) = 0x80003000 | pos;
    unchanged(request, UKE_STATUS_NO_RESOURCES);
    init(0);
    memset(allocator.CbReservedHw, 1, sizeof(allocator.CbReservedHw));
    unchanged(request, UKE_STATUS_NO_RESOURCES);
    init(0);
    UKE_SMMU_ALLOC_REQ bypass = request;
    bypass.TransMode = UKE_SMMU_ALLOC_BYPASS_S1_OFF;
    unchanged(bypass, UKE_STATUS_NOT_SUPPORTED);
    UKE_SMMU_ALLOC scratch;
    global[UKE_SMMU_GR0_IDR0 / 4] = 129;
    assert(UkeSmmuAllocInit(&scratch, &allocator.Ops, 0) == UKE_STATUS_OUT_OF_RANGE);
    global[UKE_SMMU_GR0_IDR0 / 4] = 16;
    global[UKE_SMMU_GR0_IDR1 / 4] = 0;
    assert(UkeSmmuAllocInit(&scratch, &allocator.Ops, 0) == UKE_STATUS_OUT_OF_RANGE && !writes);
    puts("PASS exact adoption, foreign/FAULT/BYPASS/display isolation, sharing consent, idempotence, exhaustion and quarantine");
}

static void faults(void)
{
    Grant grant;
    uke_u32 originalGlobal[1024], originalBanks[1024], extra;
    UKE_SMMU_ALLOC_REQ preferred = request;
    preferred.PreferCbHint = 1;
    for (unsigned secondary = 0; secondary <= 1; ++secondary) {
        for (unsigned transient = 0; transient <= 1; ++transient) {
            for (unsigned step = 1; step <= (secondary ? 2U : 4U); ++step) {
                init(0x00110042);
                banks[UKE_SMMU_GR1_CBAR(1) / 4] = 0x55;
                banks[UKE_SMMU_GR1_CBA2R(1) / 4] = 0x22;
                if (secondary) {
                    assert(acquire(preferred, &grant) == UKE_STATUS_OK && grant.bank == 1);
                    ROUTE(2) = UKE_SMMU_S2CR_TYPE_FAULT;
                    SMR(2) = 0x00120043;
                }
                UKE_SMMU_ALLOC prior = allocator;
                memcpy(originalGlobal, global, sizeof(global));
                memcpy(originalBanks, banks, sizeof(banks));
                if (transient)
                    misread = writes + step;
                else
                    drop = writes + step;
                if (secondary) {
                    extra = 99;
                    assert(UkeSmmuBindExtraSid(&allocator, 0, grant.handle, 0x1947, 0, &extra) == UKE_STATUS_HW_FAULT);
                    assert(extra == 99);
                } else {
                    assert(acquire(preferred, &grant) == UKE_STATUS_HW_FAULT);
                }
                assert(!memcmp(originalGlobal, global, sizeof(global)) && !memcmp(originalBanks, banks, sizeof(banks)));
                assert(!memcmp(&prior, &allocator, sizeof(prior)));
                if (secondary)
                    assert(UkeSmmuBindExtraSid(&allocator, 0, grant.handle, 0x1947, 0, &extra) == UKE_STATUS_OK);
                else
                    assert(acquire(preferred, &grant) == UKE_STATUS_OK);
                assert(UkeSmmuReleaseClient(&allocator, 0, 1) == UKE_STATUS_OK);
            }
        }
    }
    for (unsigned step = 1; step <= 4; ++step) {
        init(0);
        inject = step;
        UKE_SMMU_ALLOC prior = allocator;
        assert(acquire(preferred, &grant) == (step == 4 ? UKE_STATUS_HW_FAULT : UKE_STATUS_BUSY));
        assert(!memcmp(&prior, &allocator, sizeof(prior)));
        assert(SMR(15) == 0x80031943 && ROUTE(15) == 3 && matches(0x1940) == 1 && !SMR(1) && ROUTE(1) == 2);
        assert(!banks[UKE_SMMU_GR1_CBAR(1) / 4] && !banks[UKE_SMMU_GR1_CBA2R(1) / 4]);
    }
    init(0);
    inject = 3;
    intruder = 1;
    assert(acquire(preferred, &grant) == UKE_STATUS_QUARANTINED);
    assert(SMR(1) == 0x80031943 && ROUTE(1) == 3 && allocator.CbQuarantined[1] && !allocator.ActiveHandleCount);
    init(0);
    inject = 4;
    drop = 5;
    assert(acquire(preferred, &grant) == UKE_STATUS_HW_FAULT);
    assert(matches(0x1940) == 1 && SMR(15) == 0x80031943 && !SMR(1) && ROUTE(1) == 2);
    assert(!allocator.QuarantinedRegions && !allocator.ActiveHandleCount);
    init(0);
    inject = 4;
    stuckSmr = 1;
    assert(acquire(preferred, &grant) == UKE_STATUS_QUARANTINED);
    assert(allocator.CbQuarantined[1] && !allocator.ActiveHandleCount && !allocator.SmrRefCount[1]);
    assert(ROUTE(1) == UKE_SMMU_S2CR_TYPE_FAULT && SMR(15) == 0x80031943 && ROUTE(15) == 3);
    unchanged(preferred, UKE_STATUS_BUSY);
    init(0);
    assert(acquire(preferred, &grant) == UKE_STATUS_OK);
    assert(UkeSmmuBindExtraSid(&allocator, 0, grant.handle, 0x1947, 0, &extra) == UKE_STATUS_OK);
    SMR(extra) = 0x80001234;
    ROUTE(extra) = 3;
    assert(UkeSmmuReleaseClient(&allocator, 0, 1) == UKE_STATUS_QUARANTINED);
    assert(SMR(extra) == 0x80001234 && ROUTE(extra) == 3);
    init(0);
    assert(acquire(preferred, &grant) == UKE_STATUS_OK);
    SMR(grant.index) = 0x80001234;
    unsigned count = writes;
    unchanged_extra(grant, 0x1947, 0, UKE_STATUS_BUSY);
    assert(UkeSmmuReleaseClient(&allocator, 0, 1) == UKE_STATUS_QUARANTINED && writes == count);
    init(0);
    assert(acquire(preferred, &grant) == UKE_STATUS_OK);
    stalled = 1;
    assert(UkeSmmuReleaseClient(&allocator, 0, 1) == UKE_STATUS_QUARANTINED);
    assert(ROUTE(grant.index) == UKE_SMMU_S2CR_TYPE_FAULT && allocator.CbQuarantined[grant.bank]);
    init(0);
    assert(acquire(preferred, &grant) == UKE_STATUS_OK);
    assert(UkeSmmuBindExtraSid(&allocator, 0, grant.handle, 0x1947, 0, &extra) == UKE_STATUS_OK);
    drop = writes + 1;
    assert(UkeSmmuReleaseClient(&allocator, 0, 1) == UKE_STATUS_OK && !SMR(extra) && !SMR(grant.index));
    init(0);
    assert(acquire(preferred, &grant) == UKE_STATUS_OK);
    stuckSmr = grant.index;
    assert(UkeSmmuReleaseClient(&allocator, 0, 1) == UKE_STATUS_QUARANTINED);
    assert(ROUTE(grant.index) == UKE_SMMU_S2CR_TYPE_FAULT && allocator.CbQuarantined[grant.bank]);
    unchanged(preferred, UKE_STATUS_BUSY);
    init(0);
    assert(acquire(preferred, &grant) == UKE_STATUS_OK);
    SMR(15) = 0x80001234;
    ROUTE(15) = grant.bank;
    unchanged_extra(grant, 0x1947, 0, UKE_STATUS_BUSY);
    assert(UkeSmmuReleaseClient(&allocator, 0, 1) == UKE_STATUS_QUARANTINED);
    assert(SMR(15) == 0x80001234 && ROUTE(15) == grant.bank && banks[UKE_SMMU_GR1_CBA2R(grant.bank) / 4] == 1);
    puts("PASS release retry, stuck release quarantine, foreign route on managed bank retained");
    puts("PASS 12 dropped-write/readback faults with full restoration and retry, 4 late overlaps, lost ownership, undo retry, stuck SMR containment and TLB timeout");
}
