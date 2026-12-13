static ULONG MuyuReadPin(PUKE_GPIO_CONTEXT context, ULONG pin, ULONG reg)
{
    if (pin < MUYU_FIRST_PIN || pin > MUYU_FIRST_PIN + 1U ||
        (reg != UKE_TLMM_REG_CTL && reg != UKE_TLMM_REG_IO)) {
        return MAXULONG;
    }
    ULONG offset = (pin - MUYU_FIRST_PIN) * UKE_TLMM_PIN_STRIDE + reg;
    return READ_REGISTER_ULONG((volatile ULONG *)(context->MmioBase + offset));
}

static BOOLEAN MuyuInputReady(PUKE_GPIO_CONTEXT context, ULONG pin)
{
    ULONG control = MuyuReadPin(context, pin, UKE_TLMM_REG_CTL);
    return (control & (UKE_TLMM_CTL_OE_BIT | UKE_TLMM_CTL_MUX_MASK)) == 0U;
}

static NTSTATUS UkeGpioStartController(PVOID Context, BOOLEAN RestoreContext, WDF_POWER_DEVICE_STATE PreviousPowerState)
{
    PUKE_GPIO_CONTEXT context = Context;
    UNREFERENCED_PARAMETER(RestoreContext);
    UNREFERENCED_PARAMETER(PreviousPowerState);
    if (!context->MmioBase) return STATUS_DEVICE_NOT_READY;
    UkeGpioWritePassiveDiag(L"Pin99Ctl", MuyuReadPin(context, 99U, UKE_TLMM_REG_CTL));
    UkeGpioWritePassiveDiag(L"Pin100Ctl", MuyuReadPin(context, 100U, UKE_TLMM_REG_CTL));
    UkeGpioWritePassiveDiag(L"DiagStep", 7U);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeGpioStopController(PVOID Context, BOOLEAN SaveContext, WDF_POWER_DEVICE_STATE TargetState)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(SaveContext);
    UNREFERENCED_PARAMETER(TargetState);
    return STATUS_SUCCESS;
}

static NTSTATUS MuyuChangeConnection(PUKE_GPIO_CONTEXT context, BANK_ID bank, PIN_NUMBER pin, BOOLEAN connect)
{
    if (!context->MmioBase || bank != 3U || (pin != 3U && pin != 4U)) {
        return STATUS_INVALID_PARAMETER;
    }
    ULONG globalPin = bank * UKE_TLMM_PINS_PER_BANK + pin;
    if (connect && !MuyuInputReady(context, globalPin)) return STATUS_DEVICE_CONFIGURATION_ERROR;

    KIRQL previousIrql;
    NTSTATUS status = STATUS_SUCCESS;
    KeAcquireSpinLock(&context->IoLock, &previousIrql);
    USHORT *references = &context->ConnectedIoRef[globalPin];
    if (connect) {
        if (*references == MAXUSHORT) {
            status = STATUS_INTEGER_OVERFLOW;
        } else {
            ++*references;
            context->ConnectedIoMask[bank] |= 1ULL << pin;
        }
    } else if (*references == 0U) {
        status = STATUS_INVALID_DEVICE_STATE;
    } else if (--*references == 0U) {
        context->ConnectedIoMask[bank] &= ~(1ULL << pin);
    }
    KeReleaseSpinLock(&context->IoLock, previousIrql);
    return status;
}

static NTSTATUS UkeGpioConnectIoPins(PVOID Context, PGPIO_CONNECT_IO_PINS_PARAMETERS parameters)
{
    if (!parameters || !parameters->PinNumberTable || parameters->PinCount != 1U ||
        parameters->ConnectMode != ConnectModeInput || parameters->PullConfiguration != UKE_ACPI_PULL_DEFAULT) {
        return STATUS_INVALID_PARAMETER;
    }
    return MuyuChangeConnection(Context, parameters->BankId, parameters->PinNumberTable[0], TRUE);
}

static NTSTATUS UkeGpioDisconnectIoPins(PVOID Context, PGPIO_DISCONNECT_IO_PINS_PARAMETERS parameters)
{
    if (!parameters || !parameters->PinNumberTable || parameters->PinCount != 1U ||
        parameters->DisconnectMode != ConnectModeInput) {
        return STATUS_INVALID_PARAMETER;
    }
    return MuyuChangeConnection(Context, parameters->BankId, parameters->PinNumberTable[0], FALSE);
}

static NTSTATUS UkeGpioReadGpioPinsUsingMask(PVOID Context, PGPIO_READ_PINS_MASK_PARAMETERS parameters)
{
    PUKE_GPIO_CONTEXT context = Context;
    if (!context->MmioBase || !parameters || !parameters->PinValues || parameters->BankId != 3U ||
        parameters->Flags.WriteConfiguredPins) {
        return STATUS_INVALID_PARAMETER;
    }
    KIRQL previousIrql;
    ULONG64 values = 0;
    NTSTATUS status = STATUS_SUCCESS;
    KeAcquireSpinLock(&context->IoLock, &previousIrql);
    ULONG64 connected = context->ConnectedIoMask[3] & UkeGpioBankValidMask(3U);
    if (!connected) status = STATUS_DEVICE_NOT_READY;
    for (ULONG pin = 3U; pin <= 4U; ++pin) {
        if (!(connected & (1ULL << pin))) continue;
        ULONG globalPin = 3U * UKE_TLMM_PINS_PER_BANK + pin;
        if (!MuyuInputReady(context, globalPin)) {
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
            break;
        }
        ULONG sample = MuyuReadPin(context, globalPin, UKE_TLMM_REG_IO);
        if (sample == MAXULONG) {
            status = STATUS_DEVICE_DATA_ERROR;
            break;
        }
        if (sample & UKE_TLMM_IO_IN_BIT) values |= 1ULL << pin;
    }
    KeReleaseSpinLock(&context->IoLock, previousIrql);
    *parameters->PinValues = NT_SUCCESS(status) ? values : 0;
    return status;
}
