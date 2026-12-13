#pragma once

#define ACPI_PROVIDER 0x41435049u
#define MYDP_TABLE 0x5044594du
#define MYDP_LIMIT 76u
#define PANEL_PATH L"SYSTEM\\CurrentControlSet\\Control\\MiniNT\\MuyuPanel19"
#define FRAME_BASE 0xE3940000ull

static ULONG WordAt(const UCHAR *data)
{
    return data[0] | ((ULONG)data[1] << 8) | ((ULONG)data[2] << 16) | ((ULONG)data[3] << 24);
}

static ULONGLONG QuadAt(const UCHAR *data)
{
    return WordAt(data) | ((ULONGLONG)WordAt(data + 4) << 32);
}

static ULONGLONG VerifiedTicks(const UCHAR *table, ULONG length)
{
    if (!table || length != MYDP_LIMIT || WordAt(table) != MYDP_TABLE ||
        WordAt(table + 4) != length || table[8] != 1) return 0;
    UCHAR sum = 0;
    for (ULONG index = 0; index < length; ++index) sum += table[index];
    if (sum || WordAt(table + 36) != 1 || WordAt(table + 40) != 3200 ||
        WordAt(table + 44) != 2136 || WordAt(table + 48) != 12800 ||
        WordAt(table + 52) != 1 || WordAt(table + 56) != 27340800 ||
        QuadAt(table + 60) != FRAME_BASE) return 0;
    return QuadAt(table + 68);
}
