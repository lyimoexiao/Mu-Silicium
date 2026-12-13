"""Check the muyu RC0 windows and run the EFI observer against a simulated SPMI bus."""

import argparse
import re
import struct
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--zig", default="zig")
args = parser.parse_args()
if not __debug__:
    raise SystemExit("Assertions required")

memory = (root / "Platforms/Xiaomi/muyuPkg/Library/MemoryMapLib/MemoryMapLib.c").read_text()
drivers = root / "Binaries/muyu/QcomPkg/Drivers"
dal = (drivers / "DALSYSDxe/DALSYSDxe.efi").read_bytes()
pmic = (drivers / "PmicDxe/PmicDxeLa.efi").read_bytes()
for offset, step in ((0x32958, 0x100), (0x32c22, 0x300)):
    assert struct.unpack_from("<HH", pmic, offset) == (step, 8)
    assert struct.unpack_from("<HH", pmic, offset + 20) == (0x42, 0x43)
for name, base, length in (("AHB", 0x1c00000, 0x8000), ("AXI", 0x60000000, 0x2000000)):
    assert struct.pack("<QQQ", base, length, base) in dal
    entries = []
    for row in re.findall(r'\{\s*"[^"]+",[^}]+\}', memory):
        fields = [field.strip() for field in row[1:-1].split(",")]
        start, size = (int(field, 0) for field in fields[1:3])
        if start < base + length and base < start + size:
            entries.append((fields[0], start, size, fields[3:]))
    assert entries == [(f'"PCIE_0_WRAPPER_{name}"', base, length,
                        ["AddDev", "MMAP_IO", "UNCACHEABLE", "MmIO", "NS_DEVICE"])], entries
print("PASS intact RC0 AHB and AXI windows and PMIC register tables")

boot = (root / "Silicon/Silicium/SiliciumPkg/Library/BootManagerLib/BootManager.c").read_text()
observer = boot[boot.index("STATIC\nUINT32\nReadSpmiBytes"):boot.index("STATIC\nEFI_STATUS\nReadUsbPartner")]
radio = boot[boot.index("STATIC\nUINT32\nRadioSupplyRead"):boot.index("STATIC\nVOID\nEFIAPI\nLogUsbDevices")]
stub = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>
#include <string.h>
#define STATIC static
#define CONST const
#define IN
#define OUT
#define VOID void
#define BIT0 1U
#define BIT7 128U
#define BIT27 (1U<<27)
#define FALSE 0
#define MAX_UINT32 UINT32_MAX
#define ARRAY_SIZE(array) (sizeof(array)/sizeof(array[0]))
#define FixedPcdGet32(name) 0xc400000U
typedef uint32_t UINT32;
typedef uint16_t UINT16;
typedef uint8_t UINT8, BOOLEAN;
typedef size_t UINTN;
typedef wchar_t CHAR16;
static unsigned count=896, version=7, channel, offset, waits, messages, map[896], requests[896];
static unsigned error, failAt, fault, data=940, level=128, type=0xa1c, duplicate;
static const unsigned peripherals[]={0x19b,0x19e,0x1a1,0x4a1,0x4c4,0x1c7,0x1c5,0x1c3,0x1c4};
static void stall(unsigned delay) {assert(delay==1); ++waits;}
static struct {void (*Stall)(unsigned);} services={stall}, *gBS=&services;
static void MuBootLogWrite(const wchar_t *line) {assert(*line && wcslen(line)<192); ++messages;}
static size_t UnicodeSPrint(wchar_t *text, size_t size, const wchar_t *format, ...) {
    va_list args;
    va_start(args,format);
    if (!wcscmp(format,L"Radio %s PMIC")) format=L"Radio %ls PMIC";
    int result=vswprintf(text,size/sizeof(wchar_t),format,args);
    va_end(args);
    assert(result>=0 && (size_t)result<size/sizeof(wchar_t));
    return (size_t)result;
}
static unsigned MmioRead32(size_t address) {
    if (address==0xc400000) return version<<28;
    if (address==0xc400004) return count;
    if (address>=0xc402000 && address<0xc402e00) return map[(address-0xc402000)/4]<<8;
    if (address>=0xc42d000 && address<0xc42de00) return 3;
    if (address==0xc440008+32*channel)
        return requests[channel]==failAt ? error : 1;
    assert(address==0xc440018+32*channel);
    if (channel>=20) return 0x1234ab;
    if (offset==4) return channel<4 ? type : 0x3004;
    if (offset==8) return requests[channel]==fault ? 0 : level;
    return requests[channel]==fault ? data+1 : data;
}
static void MmioWrite32(size_t address, unsigned value) {
    assert(address>=0xc440000 && address<0xc447000 && !(address&31));
    channel=(address-0xc440000)/32;
    offset=(value>>4)&255;
    if (channel>=20) {
        assert(channel==441 || channel==444 || channel==473);
        assert((value&~0xff0U)==BIT27);
    } else {
        assert(channel<9 && map[channel]==peripherals[channel]);
        assert(!duplicate || channel!=0);
        assert(offset==4 || offset==8 || offset==0x42);
        assert(value==(BIT27|(offset<<4)|(offset!=8)));
    }
    ++requests[channel];
}
'''
checks = r'''
int main(void) {
    unsigned identity,status;
    for (unsigned index=0;index<9;index++) map[index]=peripherals[index];
    map[441]=map[597]=0x727; map[444]=0x72b; map[473]=0x7fd;
    LogUsbPmic();
    assert(messages==3 && requests[441]==4 && requests[444]==4 && requests[473]==4);
    version=6; LogRadioSupplies(L"Menu"); version=7;
    count=0; LogRadioSupplies(L"Menu"); count=897; LogRadioSupplies(L"Menu"); count=896;
    assert(messages==3);
    LogRadioSupplies(L"Menu");
    assert(messages==6);
    for (unsigned index=0;index<9;index++) assert(requests[index]==6);
    duplicate=1; map[895]=map[0]; map[1]=0;
    LogRadioSupplies(L"Ready");
    assert(messages==9 && requests[0]==6 && requests[1]==6);
    duplicate=0; map[895]=0; map[1]=peripherals[1];
    #define SAMPLE() RadioSupplySetting(0xc400000,896,0,0x19b,&identity,&status)
    assert(SAMPLE()==940 && status==128 && identity==0xa1c);
    for (failAt=1;failAt<=6;failAt++) {
        for (error=0;error<16;error++) {
            if (error==1) continue;
            waits=requests[0]=0;
            assert(SAMPLE()==MAX_UINT32 && requests[0]==failAt);
            assert(waits==(error ? 0 : 100));
        }
    }
    failAt=0;
    for (fault=3;fault<=6;fault++) {
        requests[0]=0;
        assert(SAMPLE()==MAX_UINT32-1);
    }
    requests[0]=0; fault=5; LogRadioSupplies(L"Menu"); fault=0; LogRadioSupplies(L"Ready");
    assert(requests[0]==11);
    fault=0; level=0; requests[0]=0; assert(SAMPLE()==0 && requests[0]==2);
    level=255; assert(SAMPLE()==MAX_UINT32);
    level=128; data=0; assert(SAMPLE()==MAX_UINT32);
    data=65535; assert(SAMPLE()==MAX_UINT32);
    data=940; type=4; requests[0]=0; assert(SAMPLE()==MAX_UINT32 && requests[0]==1);
    type=0xa1c; count=895; requests[0]=0; assert(SAMPLE()==MAX_UINT32 && !requests[0]);
    count=896; map[0]=0x19e; assert(SAMPLE()==MAX_UINT32 && !requests[0]);
    map[0]=0x19b; failAt=1; error=0;
    LogRadioSupplies(L"Menu"); failAt=0; LogRadioSupplies(L"Ready");
    assert(requests[0]==1 && requests[1]==30);
    puts("PASS USB single-byte reads, nine radio rails, unstable data, remapping, duplicates and 90 I/O failures");
}
'''
with tempfile.TemporaryDirectory() as directory:
    program = Path(directory) / "radio.exe"
    subprocess.run([args.zig, "cc", "-std=c11", "-O2", "-UNDEBUG", "-x", "c", "-", "-o", program],
                   input=(stub + observer + radio + checks).encode(), check=True)
    subprocess.run([program], check=True)
