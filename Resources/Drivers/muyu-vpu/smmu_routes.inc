static uke_u32 ReadSmr(const UKE_SMMU_ALLOC *alloc, uke_u32 index)
{
    return alloc->Ops.ReadGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_SMR(index));
}

static uke_u32 ReadS2cr(const UKE_SMMU_ALLOC *alloc, uke_u32 index)
{
    return alloc->Ops.ReadGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_S2CR(index));
}

static uke_bool TryRegister(const UKE_SMMU_ALLOC *alloc, uke_bool groupOne, uke_u32 offset,
                            uke_u32 before, uke_u32 after, uke_bool *attempted)
{
    const UKE_SMMU_HW_OPS *ops = &alloc->Ops;
    uke_u32 (*readReg)(void *, uke_u32) = groupOne ? ops->ReadGr1 : ops->ReadGr0;
    if (readReg(ops->Ctx, offset) != before) {
        return UKE_FALSE;
    }
    if (attempted) {
        *attempted = UKE_TRUE;
    }
    (groupOne ? ops->WriteGr1 : ops->WriteGr0)(ops->Ctx, offset, after);
    SmmuBarrier(alloc);
    return readReg(ops->Ctx, offset) == after;
}

static void Quarantine(UKE_SMMU_ALLOC *alloc, uke_u32 bank)
{
    if (!alloc->CbQuarantined[bank]) {
        alloc->CbQuarantined[bank] = 1U;
        ++alloc->QuarantinedRegions;
    }
}

static uke_bool Intersects(uke_u32 left, uke_u32 right)
{
    return (left & UKE_SMMU_SMR_VALID) &&
           (((left ^ right) & ~((left | right) >> 16) & 0x7fffU) == 0U);
}

static uke_bool FindRoute(const UKE_SMMU_ALLOC *alloc, uke_u32 wanted, uke_u32 *match, uke_u32 *target)
{
    *match = UKE_SMMU_INVALID_IDX;
    *target = 0U;
    for (uke_u32 index = 0; index < alloc->NumSmrs; ++index) {
        uke_u32 live = ReadSmr(alloc, index);
        uke_u32 expected = alloc->ExpectedSmr[index];
        if (!Intersects(live, wanted) && !Intersects(expected, wanted)) {
            continue;
        }
        if (live != wanted || *match != UKE_SMMU_INVALID_IDX) {
            return UKE_FALSE;
        }
        *match = index;
        *target = ReadS2cr(alloc, index);
        if (expected && (live != expected || *target != alloc->ExpectedS2cr[index] ||
                         !alloc->SmrRefCount[index])) {
            return UKE_FALSE;
        }
    }
    return UKE_TRUE;
}

static uke_bool RouteOwned(const UKE_SMMU_ALLOC *alloc, uke_u32 index, uke_u32 bank)
{
    return alloc->ExpectedSmr[index] && ReadSmr(alloc, index) == alloc->ExpectedSmr[index] &&
           ReadS2cr(alloc, index) == alloc->ExpectedS2cr[index] &&
           (alloc->ExpectedS2cr[index] & (UKE_SMMU_S2CR_TYPE_MASK | UKE_SMMU_S2CR_CBNDX_MASK)) == bank;
}

static uke_bool BankOwned(const UKE_SMMU_ALLOC *alloc, const UKE_SMMU_HANDLE_REC *handle)
{
    uke_u32 bank = handle->CbIdx;
    if (!RouteOwned(alloc, handle->SmrIdx, bank) || alloc->CbReservedHw[bank]) {
        return UKE_FALSE;
    }
    return handle->ExternalOwned || (!alloc->CbExternalOwned[bank] &&
           alloc->Ops.ReadGr1(alloc->Ops.Ctx, UKE_SMMU_GR1_CBAR(bank)) == handle->CbarAttr &&
           alloc->Ops.ReadGr1(alloc->Ops.Ctx, UKE_SMMU_GR1_CBA2R(bank)) == 1U);
}

static uke_bool ForeignRoute(const UKE_SMMU_ALLOC *alloc, uke_u32 bank, uke_u32 except)
{
    for (uke_u32 index = 0; index < alloc->NumSmrs; ++index) {
        if (index != except && (ReadSmr(alloc, index) & UKE_SMMU_SMR_VALID) &&
            (ReadS2cr(alloc, index) & (UKE_SMMU_S2CR_TYPE_MASK | UKE_SMMU_S2CR_CBNDX_MASK)) == bank &&
            !RouteOwned(alloc, index, bank)) {
            return UKE_TRUE;
        }
    }
    return UKE_FALSE;
}

static uke_bool Available(const UKE_SMMU_ALLOC *alloc, uke_u32 wanted)
{
    uke_u32 index, target;
    return FindRoute(alloc, wanted, &index, &target) && index == UKE_SMMU_INVALID_IDX;
}

static uke_bool Unique(const UKE_SMMU_ALLOC *alloc, uke_u32 wanted, uke_u32 index, uke_u32 target)
{
    uke_u32 current, route;
    return FindRoute(alloc, wanted, &current, &route) && current == index && route == target;
}

static uke_bool CanBind(const UKE_SMMU_ALLOC *alloc, const UKE_SMMU_HANDLE_REC *handle, uke_u32 installing)
{
    return BankOwned(alloc, handle) && !alloc->CbQuarantined[handle->CbIdx] &&
           (handle->ExternalOwned || !ForeignRoute(alloc, handle->CbIdx, installing)) &&
           Unique(alloc, alloc->ExpectedSmr[handle->SmrIdx], handle->SmrIdx,
                  alloc->ExpectedS2cr[handle->SmrIdx]);
}

static uke_bool Restore(const UKE_SMMU_ALLOC *alloc, uke_bool groupOne, uke_u32 offset,
                        uke_u32 written, uke_u32 prior)
{
    const UKE_SMMU_HW_OPS *ops = &alloc->Ops;
    return (groupOne ? ops->ReadGr1 : ops->ReadGr0)(ops->Ctx, offset) == prior ||
           TryRegister(alloc, groupOne, offset, written, prior, NULL);
}

static uke_bool UndoSmr(const UKE_SMMU_ALLOC *alloc, uke_u32 index, uke_u32 bank,
                        uke_u32 wanted, uke_u32 prior)
{
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        if (ReadS2cr(alloc, index) != bank) {
            return UKE_FALSE;
        }
        if (Restore(alloc, UKE_FALSE, UKE_SMMU_GR0_SMR(index), wanted, prior)) {
            return UKE_TRUE;
        }
    }
    if (ReadSmr(alloc, index) == wanted) {
        TryRegister(alloc, UKE_FALSE, UKE_SMMU_GR0_S2CR(index), bank, UKE_SMMU_S2CR_TYPE_FAULT, NULL);
    }
    return UKE_FALSE;
}

static UKE_STATUS Install(UKE_SMMU_ALLOC *alloc, uke_u32 index, uke_u32 bank, uke_u32 wanted,
                          uke_u32 attributes, const UKE_SMMU_HANDLE_REC *parent)
{
    uke_u32 priorSmr = ReadSmr(alloc, index);
    uke_u32 priorS2cr = ReadS2cr(alloc, index);
    uke_u32 priorCbar = 0U, priorCba2r = 0U;
    uke_bool cba2r = UKE_FALSE, cbar = UKE_FALSE, s2cr = UKE_FALSE, smr = UKE_FALSE;
    UKE_STATUS status = UKE_STATUS_HW_FAULT;
    if ((priorSmr & UKE_SMMU_SMR_VALID) || priorS2cr == 0xffffffffU || !Available(alloc, wanted)) {
        return UKE_STATUS_BUSY;
    }
    if (!parent) {
        priorCbar = alloc->Ops.ReadGr1(alloc->Ops.Ctx, UKE_SMMU_GR1_CBAR(bank));
        priorCba2r = alloc->Ops.ReadGr1(alloc->Ops.Ctx, UKE_SMMU_GR1_CBA2R(bank));
        if (priorCbar == 0xffffffffU || priorCba2r == 0xffffffffU || IsCbPhysicallyBusy(alloc, bank)) {
            return UKE_STATUS_BUSY;
        }
        if (!TryRegister(alloc, UKE_TRUE, UKE_SMMU_GR1_CBA2R(bank), priorCba2r, 1U, &cba2r) ||
            IsCbPhysicallyBusy(alloc, bank)) {
            goto rollback;
        }
        if (!TryRegister(alloc, UKE_TRUE, UKE_SMMU_GR1_CBAR(bank), priorCbar, attributes, &cbar)) {
            goto rollback;
        }
    }
    if ((parent && !CanBind(alloc, parent, UKE_SMMU_INVALID_IDX)) || !Available(alloc, wanted) ||
        ReadSmr(alloc, index) != priorSmr) {
        status = UKE_STATUS_BUSY;
        goto rollback;
    }
    if (!TryRegister(alloc, UKE_FALSE, UKE_SMMU_GR0_S2CR(index), priorS2cr, bank, &s2cr)) {
        goto rollback;
    }
    if ((parent ? !CanBind(alloc, parent, UKE_SMMU_INVALID_IDX) : IsCbPhysicallyBusy(alloc, bank)) ||
        !Available(alloc, wanted) || ReadS2cr(alloc, index) != bank) {
        status = UKE_STATUS_BUSY;
        goto rollback;
    }
    if (!TryRegister(alloc, UKE_FALSE, UKE_SMMU_GR0_SMR(index), priorSmr, wanted, &smr) ||
        !Unique(alloc, wanted, index, bank) ||
        (parent ? !CanBind(alloc, parent, index) :
         (ForeignRoute(alloc, bank, index) ||
          alloc->Ops.ReadGr1(alloc->Ops.Ctx, UKE_SMMU_GR1_CBAR(bank)) != attributes ||
          alloc->Ops.ReadGr1(alloc->Ops.Ctx, UKE_SMMU_GR1_CBA2R(bank)) != 1U))) {
        goto rollback;
    }
    return UKE_STATUS_OK;

rollback:
    if (smr && !UndoSmr(alloc, index, bank, wanted, priorSmr)) {
        goto uncertain;
    }
    if (s2cr && (ReadSmr(alloc, index) != priorSmr ||
                 !Restore(alloc, UKE_FALSE, UKE_SMMU_GR0_S2CR(index), bank, priorS2cr))) {
        goto uncertain;
    }
    if (!parent && (IsCbPhysicallyBusy(alloc, bank) ||
        (cbar && alloc->Ops.ReadGr1(alloc->Ops.Ctx, UKE_SMMU_GR1_CBA2R(bank)) != 1U) ||
        (cbar && !Restore(alloc, UKE_TRUE, UKE_SMMU_GR1_CBAR(bank), attributes, priorCbar)) ||
        (cba2r && !Restore(alloc, UKE_TRUE, UKE_SMMU_GR1_CBA2R(bank), 1U, priorCba2r)))) {
        Quarantine(alloc, bank);
        return UKE_STATUS_QUARANTINED;
    }
    return status;

uncertain:
    Quarantine(alloc, bank);
    alloc->ExpectedSmr[index] = wanted;
    alloc->ExpectedS2cr[index] = bank;
    return UKE_STATUS_QUARANTINED;
}

@ACQUIRE@
    uke_u32 target;
    if ((req->Sid | req->SidMask) & 0x8000U) {
        return UKE_STATUS_INVALID_PARAM;
    }
    smrVal = UKE_SMMU_SMR_VALID | ((uke_u32)req->SidMask << 16) | req->Sid;
    if (!FindRoute(alloc, smrVal, &smrIdx, &target)) {
        return UKE_STATUS_BUSY;
    }
    if (smrIdx != UKE_SMMU_INVALID_IDX) {
        cbIdx = target & UKE_SMMU_S2CR_CBNDX_MASK;
        if ((target & UKE_SMMU_S2CR_TYPE_MASK) != UKE_SMMU_S2CR_TYPE_TRANS ||
            cbIdx >= alloc->NumCbs || alloc->CbReservedHw[cbIdx] || alloc->CbQuarantined[cbIdx]) {
            return UKE_STATUS_BUSY;
        }
        if (alloc->SmrRefCount[smrIdx]) {
            for (i = 0U; i < UKE_SMMU_MAX_HANDLES; ++i) {
                const UKE_SMMU_HANDLE_REC *owner = &alloc->Handles[i];
                if (owner->Active && owner->SmrIdx == smrIdx && owner->CbIdx == cbIdx) {
                    if (!req->AllowShare || !CheckSevenInvariants(alloc, cbIdx, req) ||
                        (owner->ExternalOwned && !req->AllowReuseExisting)) {
                        return UKE_STATUS_INCOMPATIBLE;
                    }
                    if (!CanBind(alloc, owner, UKE_SMMU_INVALID_IDX)) {
                        return UKE_STATUS_BUSY;
                    }
                    externalOwned = owner->ExternalOwned;
                    break;
                }
            }
            if (i == UKE_SMMU_MAX_HANDLES) {
                return UKE_STATUS_BUSY;
            }
        } else {
            if (!req->AllowReuseExisting || alloc->CbRefCount[cbIdx]) {
                return UKE_STATUS_BUSY;
            }
            externalOwned = 1U;
        }
        if (!Unique(alloc, smrVal, smrIdx, target)) {
            return UKE_STATUS_BUSY;
        }
        shared = 1U;
    } else {
        if (req->TransMode != UKE_SMMU_ALLOC_STAGE1_LPAE) {
            return UKE_STATUS_NOT_SUPPORTED;
        }
        cbIdx = PickFreeCb(alloc, req->PreferCbHint);
        smrIdx = PickFreeSmr(alloc);
        if (cbIdx == UKE_SMMU_INVALID_IDX || smrIdx == UKE_SMMU_INVALID_IDX) {
            return UKE_STATUS_NO_RESOURCES;
        }
        UKE_STATUS result = Install(alloc, smrIdx, cbIdx, smrVal, req->CbarAttr, NULL);
        if (result != UKE_STATUS_OK) {
            return result;
        }
        target = cbIdx;
    }
    alloc->ExpectedSmr[smrIdx] = smrVal;
    alloc->ExpectedS2cr[smrIdx] = target;
    alloc->CbExternalOwned[cbIdx] = externalOwned;
    alloc->Handles[slot].AllowShare = req->AllowShare;
@PUBLISH@

@BIND@
    uke_u32 target;
    if ((extraSid | extraSidMask) & 0x8000U) {
        return UKE_STATUS_INVALID_PARAM;
    }
    smrVal = UKE_SMMU_SMR_VALID | ((uke_u32)extraSidMask << 16) | extraSid;
    if (!CanBind(alloc, h, UKE_SMMU_INVALID_IDX) || !FindRoute(alloc, smrVal, &smrIdx, &target)) {
        return UKE_STATUS_BUSY;
    }
    if (smrIdx != UKE_SMMU_INVALID_IDX) {
        for (i = 0; i < h->ExtraSmrCount; ++i) {
            if (h->ExtraSmrIdx[i] == smrIdx && RouteOwned(alloc, smrIdx, h->CbIdx)) {
                *outExtraSmrIdx = smrIdx;
                return UKE_STATUS_OK;
            }
        }
        return UKE_STATUS_BUSY;
    }
    smrIdx = PickFreeSmr(alloc);
    if (h->ExtraSmrCount >= UKE_ARRAY_COUNT(h->ExtraSmrIdx) || smrIdx == UKE_SMMU_INVALID_IDX) {
        return UKE_STATUS_NO_RESOURCES;
    }
    UKE_STATUS result = Install(alloc, smrIdx, h->CbIdx, smrVal, 0U, h);
    if (result != UKE_STATUS_OK) {
        return result;
    }
    alloc->ExpectedSmr[smrIdx] = smrVal;
    alloc->ExpectedS2cr[smrIdx] = h->CbIdx;
    alloc->SmrRefCount[smrIdx]++;
    h->ExtraSmrIdx[h->ExtraSmrCount++] = smrIdx;
    *outExtraSmrIdx = smrIdx;
    return UKE_STATUS_OK;
}

static void ForgetRoute(UKE_SMMU_ALLOC *alloc, uke_u32 index)
{
    alloc->ExpectedSmr[index] = 0U;
    alloc->ExpectedS2cr[index] = 0U;
}

static uke_bool RetireRoute(UKE_SMMU_ALLOC *alloc, uke_u32 index, uke_u32 bank)
{
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        if (!RouteOwned(alloc, index, bank)) {
            return UKE_FALSE;
        }
        if (TryRegister(alloc, UKE_FALSE, UKE_SMMU_GR0_S2CR(index), alloc->ExpectedS2cr[index],
                        UKE_SMMU_S2CR_TYPE_FAULT, NULL)) {
            break;
        }
    }
    if (ReadS2cr(alloc, index) != UKE_SMMU_S2CR_TYPE_FAULT ||
        ReadSmr(alloc, index) != alloc->ExpectedSmr[index]) {
        return UKE_FALSE;
    }
    if (alloc->CbQuarantined[bank]) {
        return UKE_TRUE;
    }
    if (!TryRegister(alloc, UKE_FALSE, UKE_SMMU_GR0_SMR(index), alloc->ExpectedSmr[index], 0U, NULL)) {
        return UKE_FALSE;
    }
    ForgetRoute(alloc, index);
    return UKE_TRUE;
}

UKE_STATUS UkeSmmuRelease(UKE_SMMU_ALLOC *alloc, uke_u32 clientId, uke_u32 handleId,
                          uke_bool dmaConfirmedStopped, uke_u64 quarantinedBytesIfUnstopped)
{
    UKE_SMMU_HANDLE_REC *handle = NULL;
    if (!alloc || !handleId) {
        return UKE_STATUS_INVALID_PARAM;
    }
    for (uke_u32 slot = 0; slot < UKE_SMMU_MAX_HANDLES; ++slot) {
        UKE_SMMU_HANDLE_REC *current = &alloc->Handles[slot];
        if (current->Active && current->ClientId == clientId && current->HandleId == handleId) {
            handle = current;
            break;
        }
    }
    if (!handle) {
        return UKE_STATUS_NOT_FOUND;
    }
    uke_u32 bank = handle->CbIdx;
    uke_u32 primary = handle->SmrIdx;
    uke_bool owned = BankOwned(alloc, handle) &&
                     (handle->ExternalOwned || !ForeignRoute(alloc, bank, UKE_SMMU_INVALID_IDX));
    if (!owned || !dmaConfirmedStopped) {
        Quarantine(alloc, bank);
    }
    if (!dmaConfirmedStopped) {
        alloc->QuarantinedBytes += quarantinedBytesIfUnstopped;
    }
    handle->Active = 0U;
    --alloc->ActiveHandleCount;
    --alloc->CbRefCount[bank];
    --alloc->SmrRefCount[primary];
    for (uke_u32 pos = 0; pos < handle->ExtraSmrCount; ++pos) {
        uke_u32 index = handle->ExtraSmrIdx[pos];
        if (!--alloc->SmrRefCount[index] && !RetireRoute(alloc, index, bank)) {
            Quarantine(alloc, bank);
        }
    }
    if (handle->ExternalOwned) {
        if (!alloc->SmrRefCount[primary] && !alloc->CbQuarantined[bank]) {
            ForgetRoute(alloc, primary);
        }
    } else if (!alloc->CbRefCount[bank]) {
        if (owned && !alloc->CbQuarantined[bank] && BankOwned(alloc, handle) &&
            !ForeignRoute(alloc, bank, UKE_SMMU_INVALID_IDX)) {
            alloc->Ops.WriteCb(alloc->Ops.Ctx, bank, UKE_SMMU_CB_SCTLR, 0U);
            SmmuBarrier(alloc);
            if (!SmmuTlbiAndSync(alloc, bank)) {
                Quarantine(alloc, bank);
            }
        } else {
            Quarantine(alloc, bank);
        }
        if (!RetireRoute(alloc, primary, bank)) {
            Quarantine(alloc, bank);
        }
        if (!alloc->CbQuarantined[bank] && (IsCbPhysicallyBusy(alloc, bank) ||
            !TryRegister(alloc, UKE_TRUE, UKE_SMMU_GR1_CBA2R(bank), 1U, 0U, NULL))) {
            Quarantine(alloc, bank);
        }
    }
    if (owned && !handle->ExternalOwned && !dmaConfirmedStopped &&
        !ForeignRoute(alloc, bank, UKE_SMMU_INVALID_IDX)) {
        SmmuTlbiAndSync(alloc, bank);
    }
    return alloc->CbQuarantined[bank] ? UKE_STATUS_QUARANTINED : UKE_STATUS_OK;
}
