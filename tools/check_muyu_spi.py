"""Run the muyu SPI clock and touch transfer checks with simulated registers."""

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
gpio = source[source.index("static NTSTATUS gpio_exchange_fast"):source.index("static NTSTATUS exchange(")]
transfer = stub + r'''
#define _ARM64_ 1
#define ARM64_PREVENT_REGISTER_WRITEBACK(type, address) ((void)0)
#define min(left, right) ((left) < (right) ? (left) : (right))
#define STATUS_DEVICE_DATA_ERROR 104
#define STATUS_BUFFER_TOO_SMALL 105
''' + types + r'''
static ULONG pins[4096], phase, position, blocks, timeout_block, ticks, selected;
static ULONG wire, rejection, ordered_ticks;
static UCHAR frame[TOUCH_READ_BYTES], data[TOUCH_READ_BYTES+2];
static MUYU_SPI bus;
static void record(const wchar_t *name, ULONG value) {
    assert(!phase && pins[3073]==2);
    if(!wcscmp(name,L"OrderedRead")) selected=value;
    if(!wcscmp(name,L"OrderedReject")) rejection=value;
}
static void progress(MUYU_SPI *spi, ULONG stage) {spi->stage=stage;}
static ULONGLONG tick(void) {
    if(!pins[3073]) {
        ++blocks;
        assert(!phase && !pins[2049] && position==8*min(blocks*64,wire));
        ticks+=bus.use_ordered ? ordered_ticks : 5000;
        if(blocks==timeout_block) ticks=GPIO_TIMEOUT_TICKS;
    }
    return ticks;
}
#define KeQueryInterruptTimePrecise(counter) tick()
static void MemoryBarrier(void) {
    if(phase) {
        assert(!bus.use_ordered && (phase==1 || phase==3));
        ++phase;
    } else assert(!position);
}
static void WriteULongNoFence(volatile ULONG *address, ULONG value) {
    assert(address==pins+2049 && *address!=value && !pins[3073]);
    if(value) {
        assert(!phase && value==2);
        phase=bus.use_ordered ? 2 : 1;
    } else {
        assert(phase==4);
        phase=0;
        ++position;
    }
    *address=value;
}
static ULONG ReadULongNoFence(const volatile ULONG *address) {
    assert(address==pins+1 && phase==2 && position<8*wire);
    phase=bus.use_ordered ? 4 : 3;
    return 0xfffffffeU | ((frame[position/8] >> (7-position%8)) & 1);
}
static void WriteULongRelease(volatile ULONG *address, ULONG value) {
    assert(bus.use_ordered && value==2);
    WriteULongNoFence(address,value);
}
static ULONG ReadULongAcquire(const volatile ULONG *address) {
    assert(bus.use_ordered);
    return ReadULongNoFence(address);
}
static void write_reg(PULONG base, ULONG offset, ULONG value) {
    assert(base==pins && !phase && (offset==PIN_SELECT+4 || offset==PIN_MOSI+4));
    base[offset/4]=value;
}
static ULONG read_reg(PULONG base, ULONG offset) {assert(0);return 0;}
''' + gpio + r'''
static void make_payload(ULONG words) {
    ULONG sum=0;
    for(unsigned offset=278;offset<278+4*words;offset+=2)
        sum+=frame[offset]+256*frame[offset+1];
    frame[262]=(UCHAR)(0U-sum);
    frame[263]=(UCHAR)((0U-sum)>>8);
    frame[266]=(UCHAR)words;
    frame[267]=(UCHAR)(words>>8);
    frame[268]=frame[269]=0;
    for(unsigned index=262;index<270;index++) frame[index+8]=255-frame[index];
}
static void reset(void) {
    memset(&bus,0,sizeof(bus));
    bus.fast_frame=bus.logged_frame=TRUE;
    bus.buffer=data+1;
    bus.pins=pins;
    pins[3073]=2;
    timeout_block=selected=rejection=0;
    ordered_ticks=4000;
    for(unsigned index=0;index<TOUCH_READ_BYTES;index++) frame[index]=(UCHAR)index;
    frame[258]=0xa5;
    make_payload(0x509);
}
static void transfer_frame(ULONG length, NTSTATUS expected) {
    memset(data,0x5a,sizeof(data));
    wire=length;
    ticks=position=blocks=0;
    assert(gpio_exchange(&bus,length,TRUE)==expected);
    ULONG bytes=timeout_block ? min(64*timeout_block,length) : length;
    assert(position==8*bytes && !memcmp(frame,bus.buffer,bytes) && data[0]==0x5a);
    for(unsigned index=bytes+1;index<sizeof(data);index++) assert(data[index]==0x5a);
    assert(!phase && !pins[2049] && pins[3073]==2 && !pins[1025]);
}
static void run(int valid) {
    frame[259]=valid!=0 ? 0x61 : 0;
    NTSTATUS status=timeout_block ? STATUS_IO_TIMEOUT : (valid!=1 && bus.use_ordered ? STATUS_DEVICE_DATA_ERROR : STATUS_SUCCESS);
    transfer_frame(TOUCH_READ_BYTES,status);
}
static void touch_frame(unsigned words, unsigned residue) {
    memset(frame,0,sizeof(frame));
    frame[258]=0xa5;
    frame[259]=0x61;
    frame[282]=2;
    frame[306]=60;
    frame[307]=40;
    frame[314]=3;
    for(unsigned offset=322;offset<5122;offset+=2) {
        frame[offset]=0x10;
        frame[offset+1]=0x27;
    }
    make_payload(words);
    unsigned sum=frame[262]+256*frame[263]+residue;
    frame[262]=(UCHAR)sum;
    frame[263]=(UCHAR)(sum>>8);
    frame[270]=255-frame[262];
    frame[271]=255-frame[263];
}
static void probe(unsigned residue, ULONG length) {
    reset();
    bus.probing=GPIO_PROBE_LIMIT;
    touch_frame(0x4bf,residue);
    for(unsigned index=0;index<GPIO_CONFIRM_FRAMES;index++) {
        frame[260]=(UCHAR)index;
        transfer_frame(length,STATUS_SUCCESS);
    }
    assert(!bus.probing && !bus.trial_frames && !bus.use_ordered);
    assert(bus.stats.trial_guard==(residue ? GPIO_GUARD_SHAPE : GPIO_GUARD_SUM));
    assert(bus.stats.confirmed==!residue && bus.stats.shape_probes==(residue ? GPIO_CONFIRM_FRAMES : 0));
    assert(bus.stats.first_sum==residue && !bus.stats.drops);
}
static void check_guards(ULONG length) {
    probe(0xe95,TOUCH_READ_BYTES);
    for(unsigned index=0;index<16;index++) {
        assert(bus.use_ordered==(index&1));
        touch_frame(0x4bf,index&1 ? 0xf652 : 0xe95);
        unsigned offset=322+2*(180+3*index);
        frame[offset]=0xf8;
        frame[offset+1]=0x2a;
        transfer_frame(length,STATUS_SUCCESS);
    }
    assert(selected && bus.use_ordered && bus.stats.ordered_wins==8 && bus.stats.trial_bytes==length);
    assert(bus.stats.bad_short==24 && bus.stats.bad[1]==8 && !bus.stats.drops);
    assert(bus.stats.short_frames==(length==TOUCH_SHORT_BYTES ? 16 : 0));
    frame[5121]=0xff;
    transfer_frame(length,STATUS_DEVICE_DATA_ERROR);
    assert(!selected && !bus.use_ordered && rejection==4 && !bus.stats.reject_trial);
    assert(bus.stats.shape_rejects==1 && bus.stats.reject_mode==2);
    touch_frame(0x4bf,0xf652);
    transfer_frame(length,STATUS_SUCCESS);
    assert(!bus.use_ordered && bus.fast_frame);
    probe(0xe95,length);
    ordered_ticks=5000;
    for(unsigned index=0;index<16;index++) transfer_frame(length,STATUS_SUCCESS);
    assert(!bus.use_ordered && !selected && !bus.stats.ordered_wins);
    for(unsigned timing=4950;timing<=4951;timing++) {
        probe(0xe95,length);
        ordered_ticks=timing;
        for(unsigned index=0;index<16;index++) transfer_frame(length,STATUS_SUCCESS);
        assert(bus.stats.ordered_wins==8 && bus.use_ordered==(timing==4950));
    }
    probe(0xf652,length);
    transfer_frame(length,STATUS_SUCCESS);
    touch_frame(0x4bf,0);
    transfer_frame(length,STATUS_SUCCESS);
    touch_frame(0x4bf,0xe95);
    transfer_frame(length,STATUS_SUCCESS);
    assert(rejection==3 && !bus.use_ordered && bus.stats.reject_mode==1);
    probe(0xe95,length);
    transfer_frame(length,STATUS_SUCCESS);
    frame[306]=0;
    transfer_frame(length,STATUS_DEVICE_DATA_ERROR);
    assert(rejection==4 && !bus.use_ordered && bus.stats.reject_trial==2);
    probe(0xe95,length);
    transfer_frame(length,STATUS_SUCCESS);
    frame[270]^=1;
    transfer_frame(length,STATUS_DEVICE_DATA_ERROR);
    assert(rejection==1 && !bus.use_ordered && bus.stats.headers[1]==1);
    probe(0,length);
    frame[5137]^=8;
    transfer_frame(length,STATUS_DEVICE_DATA_ERROR);
    assert(rejection==3 && bus.stats.reject_mode==1 && bus.stats.drops==1);
    transfer_frame(length,STATUS_DEVICE_DATA_ERROR);
    assert(bus.stats.fallbacks==1 && !bus.stats.confirmed);
    transfer_frame(length,STATUS_SUCCESS);
    assert(!bus.use_ordered && bus.stats.drops==2);
    probe(0,length);
    transfer_frame(length,STATUS_SUCCESS);
    frame[322]^=8;
    transfer_frame(length,STATUS_DEVICE_DATA_ERROR);
    assert(rejection==3 && bus.stats.reject_mode==2 && !bus.use_ordered);
}
static void check_lengths(void) {
    assert(TOUCH_SHORT_BYTES==TOUCH_HEADER_OFFSET+20+4*0x4bf);
    assert(TOUCH_READ_BYTES==5435 && TOUCH_SHORT_BYTES==5138);
    probe(0xe95,TOUCH_SHORT_BYTES);
    frame[258]=0;
    transfer_frame(TOUCH_SHORT_BYTES,STATUS_DEVICE_DATA_ERROR);
    assert(rejection==1 && !bus.stats.short_mismatch && !bus.use_ordered);
    transfer_frame(TOUCH_SHORT_BYTES,STATUS_DEVICE_DATA_ERROR);
    assert(!bus.fast_frame && bus.stats.headers[0]==2);
    for(unsigned scenario=0;scenario<4;scenario++) {
        probe(0xe95,TOUCH_SHORT_BYTES);
        transfer_frame(TOUCH_SHORT_BYTES,STATUS_SUCCESS);
        if(scenario==0) touch_frame(0x509,0);
        if(scenario==1) frame[314]=0x1d;
        if(scenario==2) frame[314]=0;
        if(scenario==3) {frame[269]=1;frame[277]=254;}
        transfer_frame(TOUCH_SHORT_BYTES,STATUS_BUFFER_TOO_SMALL);
        assert(!bus.use_ordered && bus.stats.short_mismatch==1 && rejection==2);
        assert(bus.stats.lengths[1]==1 && !bus.stats.bad_long);
        touch_frame(0x509,0);
        transfer_frame(TOUCH_READ_BYTES,STATUS_SUCCESS);
    }
    probe(0xf652,TOUCH_READ_BYTES);
    transfer_frame(TOUCH_READ_BYTES,STATUS_SUCCESS);
    assert(bus.use_ordered);
    transfer_frame(TOUCH_SHORT_BYTES,STATUS_SUCCESS);
    assert(bus.trial_frames==1 && !bus.stats.frames[1] && bus.trial_us[0][0]==40500);
    for(unsigned index=1;index<16;index++) transfer_frame(TOUCH_SHORT_BYTES,STATUS_SUCCESS);
    assert(selected && bus.stats.trial_bytes==5138 && bus.trial_us[1][0]==32400);
    probe(0xe95,TOUCH_READ_BYTES);
    for(unsigned index=0;index<33;index++)
        transfer_frame(index&1 ? TOUCH_SHORT_BYTES : TOUCH_READ_BYTES,STATUS_SUCCESS);
    assert(!selected && !bus.use_ordered && !bus.stats.frames[1] && rejection==5);
}
static void check_untrusted(void) {
    for(unsigned scenario=0;scenario<6;scenario++) {
        reset();
        bus.probing=GPIO_PROBE_LIMIT;
        for(unsigned index=0;index<GPIO_PROBE_LIMIT;index++) {
            touch_frame(scenario==0 ? 0x509 : 0x4bf,scenario==1 && !index ? 0 : 0xe95);
            if(scenario==2) frame[314]=0x1d;
            if(scenario==3) memset(frame+322,0,4800);
            if(scenario==4) frame[282]=index&1 ? 2 : 4;
            if(scenario==5) memset(frame+322,0x38,4800);
            transfer_frame(TOUCH_READ_BYTES,STATUS_SUCCESS);
        }
        assert(!bus.probing && !bus.stats.trial_guard && !bus.stats.drops);
        assert(bus.trial_frames==16 && !bus.use_ordered && !bus.stats.frames[1]);
    }
}
int main(void) {
    check_guards(TOUCH_READ_BYTES);
    check_guards(TOUCH_SHORT_BYTES);
    check_lengths();
    check_untrusted();
    puts("PASS THP17 5435/5138, synthetic 0x4bf headers, guard isolation, truncation, canaries, matched pairs and fallback");
    reset();
    for(unsigned index=0;index<2*GPIO_TRIAL_PAIRS;index++) {
        assert(bus.use_ordered==(index&1));
        run(1);
    }
    assert(selected && bus.use_ordered && bus.trial_us[0][0]==42500 && bus.trial_us[1][0]==34000);
    assert(!bus.window_frames);
    for(unsigned index=0;index<64;index++) run(1);
    assert(bus.logged_window && bus.window_min_us==34000);
    frame[723]^=8;
    run(2);
    frame[723]^=8;
    assert(!bus.failed && !bus.logged_window);
    run(1);
    run(0);
    assert(!selected && !bus.use_ordered && bus.fast_frame);
    run(0);
    assert(!bus.fast_frame);
    for(unsigned scenario=0;scenario<4;scenario++) {
        reset();
        for(unsigned index=0;index<GPIO_TRIAL_PAIRS;index++) {
            gpio_select_read(&bus,42000);
            gpio_select_read(&bus,scenario==0 ? 42000 : scenario==1 ? 42100 :
                scenario==2 ? 41999 : index<5 ? 32000 : 44000);
        }
        assert(!selected && !bus.use_ordered);
    }
    for(unsigned words=0x4bf;words<=0x509;words+=0x4a) {
        reset();
        make_payload(words);
        run(1);
        assert(bus.use_ordered);
        frame[277+4*words]^=1;
        run(2);
        assert(!bus.use_ordered && !bus.failed && bus.fast_frame);
    }
    reset();
    frame[269]=255;
    frame[277]=0;
    run(2);
    assert(!bus.use_ordered && !bus.failed && bus.fast_frame && bus.trial_frames==2*GPIO_TRIAL_PAIRS);
    for(unsigned index=0;index<2*GPIO_TRIAL_PAIRS;index++) {
        reset();
        for(unsigned trial=0;trial<=index;trial++) run(trial!=index);
        assert(!selected && !bus.use_ordered && bus.trial_frames==2*GPIO_TRIAL_PAIRS);
    }
    for(unsigned mode=0;mode<=1;mode++) {
        for(unsigned variant=0;variant<2;variant++) {
            ULONG length=variant ? TOUCH_SHORT_BYTES : TOUCH_READ_BYTES;
            for(unsigned block=1;block<=(length+63)/64;block++) {
                reset();
                timeout_block=block;
                bus.use_ordered=mode;
                bus.stats.trial_bytes=length;
                transfer_frame(length,STATUS_IO_TIMEOUT);
                assert(bus.failed && !bus.window_frames);
            }
        }
    }
    puts("PASS GPIO medians, outliers, both checksums, bad lengths, headers, fallback, wire payload and 332 timeouts");
}
'''
with tempfile.TemporaryDirectory() as work:
    for name, program in (("clocks", test), ("transfer", transfer)):
        output = Path(work, name + ".exe")
        subprocess.run([args.zig, "cc", "-std=c11", "-O2", "-UNDEBUG", "-DPAGE_SIZE=4096",
                        "-I", helpers, helpers / "uke_qup_spi_hw.c", "-x", "c", "-", "-o", output],
                       input=program.encode(), check=True)
        subprocess.run([output], check=True)
