"""Run the muyu SPI clock lifecycle with simulated registers and no device access."""

import argparse
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--zig", default="zig")
parser.add_argument("--reference", type=Path, default=root / "pe-work/uke-ref")
args = parser.parse_args()
source = (root / "Resources/PE/muyu-spi/muyuspi.c").read_text()
helpers = args.reference / "drivers/uke-qup-spi/src"
stub = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "uke_qup_spi_hw.h"
typedef uint32_t ULONG, *PULONG;
typedef uint64_t ULONGLONG;
typedef uint8_t UCHAR, *PUCHAR;
typedef void *WDFDMAENABLER, *WDFCOMMONBUFFER;
typedef int NTSTATUS, BOOLEAN;
#define NT_SUCCESS(value) ((value)==0)
#define FALSE 0
#define TRUE 1
#define MAXULONG UINT32_MAX
enum { STATUS_SUCCESS, STATUS_DEVICE_BUSY, STATUS_IO_TIMEOUT, STATUS_IO_DEVICE_ERROR };
'''
types = source[source.index('#define ENGINE_BASE'):source.index('WDF_DECLARE_CONTEXT_TYPE')]
clocks = source[source.index("static NTSTATUS update_votes"):source.index("static NTSTATUS PrepareHardware")]
stop = source[source.index('static void stop_engine'):source.index('static NTSTATUS EnterD0')]
test = stub + types + r'''
#define PAGE_READONLY 2
#define PAGE_READWRITE 4
#define STATUS_INSUFFICIENT_RESOURCES 88
#define STATUS_DEVICE_CONFIGURATION_ERROR 89
#define RtlZeroMemory(ptr,bytes) memset(ptr,0,bytes)
#define FIELD_OFFSET(type,member) __builtin_offsetof(type,member)
#define ExFreePoolWithTag(ptr,tag) assert(0)
static ULONG vote, clocks[18], wrapper[7], maps, writes, reads, drop, alter, invalid, unstable, missing;
static MUYU_SPI bus;
static UKE_SPI_HW_CONFIG config;
static void record(const wchar_t *name, ULONG value) {}
static void progress(MUYU_SPI *spi, ULONG stage) {spi->stage = stage;}
static void KeStallExecutionProcessor(ULONG delay) {}
static PULONG map_regs(ULONGLONG pa, ULONG length, ULONG protect) {
    if (pa == 0x1183bc) {
        assert(length==sizeof(clocks) && protect==2);
        if(missing == 1) return NULL;
        ++maps;
        return clocks;
    }
    if (pa == 0x123000) {
        assert(length==sizeof(wrapper) && protect==2);
        if(missing == 2) return NULL;
        ++maps;
        return wrapper;
    }
    assert(pa == 0x152008 && length == 4 && protect == 4);
    if(missing == 3) return NULL;
    ++maps;
    return &vote;
}
static void MmUnmapIoSpace(PULONG ptr, ULONG size) {
    assert(maps && ((ptr == clocks && size==sizeof(clocks)) ||
        (ptr == wrapper && size==sizeof(wrapper)) || (ptr == &vote && size==4)));
    --maps;
}
static ULONG read_reg(PULONG ptr, ULONG offset) {
    assert(!(offset & 3));
    if (ptr == &vote) {
        assert(!offset);
        ++reads;
        if (reads == invalid) return MAXULONG;
        if (reads == alter) vote |= 0x8000042U;
        if (unstable) vote ^= 1U;
    } else assert((ptr == clocks && offset < sizeof(clocks)) || (ptr == wrapper && offset < sizeof(wrapper)));
    return ptr[offset/4];
}
static void write_reg(PULONG ptr, ULONG offset, ULONG value) {
    assert(ptr==&vote && !offset && value != MAXULONG && !((vote ^ value) & ~0x043c0000U));
    if (vote & 0x1bc00000U) assert(!((vote & ~value) & 0x3c0000U));
    ++writes;
    vote = value & ~drop;
}
''' + clocks + stop + r'''
static void reset(ULONG initial) {
    assert(!maps);
    memset(&bus,0,sizeof(bus));
    memset(clocks,0,sizeof(clocks));
    vote = initial;
    writes = reads = drop = alter = invalid = unstable = missing = 0;
    clocks[8] = UKE_RCG2_DFS_EN;
    clocks[17] = 1;
}
static int start(void) { return enable_clocks(&bus,&config); }
int main(void) {
    assert(UkeSpiLookupHardwareConfig(0xa90000,&config));
    ULONG cases = 0;
    for (ULONG shared = 0; shared < 16; ++shared)
    for (ULONG private = 0; private < 2; ++private)
    for (ULONG initial = 0; initial < 64; ++initial)
    for (ULONG final = 0; final < 64; ++final) {
        ULONG original = (shared << 18) | (private << 26) | 0x80000015;
        ULONG other = ((initial & 15) << 22) | ((initial >> 4) << 27);
        ULONG peers = ((final & 15) << 22) | ((final >> 4) << 27);
        reset(original | other);
        assert(!start() && bus.slot == 7 && maps == 1 && vote==(original|other|0x043c0000));
        vote = (vote & ~other) | peers | 0x42;
        stop_engine(&bus);
        assert(!maps && vote==(original|peers|0x42|(peers?0x3c0000:0)));
        vote &= ~peers;
        assert(!start());
        stop_engine(&bus);
        assert(!maps && vote==(original|0x42) && !bus.deferred_votes);
        ++cases;
    }
    printf("PASS %u SPI4 transitions, DFS slot 7, all peer combinations, firmware and PCIe votes, D0 re-entry\n",cases);
    reset(0x0A400000);
    assert(!start() && vote==0x0e7c0000);
    stop_engine(&bus);
    assert(vote==0x0a7c0000);
    reset(0x043c0000);
    assert(!start());
    stop_engine(&bus);
    assert(!writes);
    for (ULONG index=1; index<=3; ++index) {
        reset(0); missing=index;
        assert(start()==STATUS_INSUFFICIENT_RESOURCES);
        stop_engine(&bus);
        assert(!writes && !maps);
    }
    reset(MAXULONG);
    assert(start()==STATUS_IO_DEVICE_ERROR);
    stop_engine(&bus);
    assert(!writes);
    reset(0x22); invalid=3;
    assert(start()==STATUS_IO_DEVICE_ERROR);
    stop_engine(&bus);
    assert(vote==0x22);
    reset(0x11); drop=SPI4_VOTE;
    assert(start()==STATUS_IO_DEVICE_ERROR);
    stop_engine(&bus);
    assert(vote==0x11);
    reset(0x22); clocks[0]=0x80000000;
    assert(start()==STATUS_IO_TIMEOUT);
    stop_engine(&bus);
    assert(vote==0x22);
    reset(0x02000001); clocks[17]=0;
    assert(start()==STATUS_DEVICE_CONFIGURATION_ERROR);
    stop_engine(&bus);
    assert(vote==0x023c0001);
    reset(1); unstable=1;
    assert(start()==STATUS_DEVICE_BUSY);
    stop_engine(&bus);
    assert(!writes);
    reset(0); alter=2;
    assert(!start());
    stop_engine(&bus);
    assert(vote==0x083c0042);
    reset(0);
    assert(!start());
    alter=reads+2;
    stop_engine(&bus);
    assert(vote==0x083c0042);
    reset(0);
    assert(!start());
    invalid=reads+1;
    stop_engine(&bus);
    assert(vote==0x043c0000 && writes==1 && !maps);
    puts("PASS mapping failures, readback, invalid register, unstable samples, timeout, rollback and concurrent changes");
}
'''
with tempfile.TemporaryDirectory() as work:
    output = Path(work, "clocks.exe")
    subprocess.run([args.zig, "cc", "-std=c11", "-O2", "-UNDEBUG", "-DPAGE_SIZE=4096",
                    "-I", helpers, helpers / "uke_qup_spi_hw.c", "-x", "c", "-", "-o", output],
                   input=test.encode(), check=True)
    subprocess.run([output], check=True)
