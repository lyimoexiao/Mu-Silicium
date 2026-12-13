static VOID MuyuSnapshotRadioPins(PHYSICAL_ADDRESS hallBase)
{
    static const struct { ULONG pin; PCWSTR control; PCWSTR data; } pins[] = {
        {33, L"PerstCtl", L"PerstIo"}, {34, L"WlanSwCtl", L"WlanSwIo"},
        {35, L"WlanEnCtl", L"WlanEnIo"}, {40, L"BtCtsCtl", L"BtCtsIo"},
        {41, L"BtRtsCtl", L"BtRtsIo"}, {42, L"BtTxCtl", L"BtTxIo"},
        {43, L"BtRxCtl", L"BtRxIo"}, {80, L"BtSwCtl", L"BtSwIo"},
        {81, L"WlanWakeCtl", L"WlanWakeIo"}, {118, L"ClkReqCtl", L"ClkReqIo"},
        {156, L"BtEnCtl", L"BtEnIo"}
    };
    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        hallBase.QuadPart != UKE_TLMM_DIRECT_PHYS_BASE + MUYU_HALL_OFFSET)
        return;
    ULONG valid = 0, uart = 0;
    UkeGpioWritePassiveDiag(L"RadioPinValid", 0);
    for (ULONG index = 0; index < RTL_NUMBER_OF(pins); ++index) {
        ULONG pin = pins[index].pin;
        PHYSICAL_ADDRESS address;
        address.QuadPart = UKE_TLMM_DIRECT_PHYS_BASE + pin * UKE_TLMM_PIN_STRIDE;
        ULONG length = UKE_TLMM_REG_IO + sizeof(ULONG);
        PUCHAR base = MmMapIoSpaceEx(address, length, PAGE_READONLY | PAGE_NOCACHE);
        ULONG control = MAXULONG, data = MAXULONG;
        if (base) {
            control = READ_REGISTER_ULONG((PULONG)(base + UKE_TLMM_REG_CTL));
            if (control != MAXULONG) {
                data = READ_REGISTER_ULONG((PULONG)(base + UKE_TLMM_REG_IO));
                if (control != READ_REGISTER_ULONG((PULONG)(base + UKE_TLMM_REG_CTL)))
                    data = MAXULONG;
            }
            MmUnmapIoSpace(base, length);
        }
        UkeGpioWritePassiveDiag(pins[index].control, control);
        UkeGpioWritePassiveDiag(pins[index].data, data);
        if (data == MAXULONG)
            continue;
        valid |= 1U << index;
        if (pin >= 40 && pin <= 43 && (control & UKE_TLMM_CTL_MUX_MASK) == (1U << UKE_TLMM_CTL_MUX_SHIFT) &&
            (control & (UKE_TLMM_CTL_EGPIO_PRESENT | UKE_TLMM_CTL_EGPIO_ENABLE)) != UKE_TLMM_CTL_EGPIO_PRESENT)
            uart |= 1U << (pin - 40);
    }
    UkeGpioWritePassiveDiag(L"BtUartMuxMask", uart);
    UkeGpioWritePassiveDiag(L"RadioPinValid", valid);
}
