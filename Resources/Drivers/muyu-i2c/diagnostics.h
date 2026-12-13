#pragma once

#include <ntddk.h>
#include <wdf.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <spb.h>
#include "bus.h"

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
