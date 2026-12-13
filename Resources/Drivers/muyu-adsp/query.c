#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "observer.h"

static const char *const states[] = {
    "unstable", "bad-source", "bad-toc", "no-partition", "bad-partition", "bad-entry",
    "duplicate", "cached", "bad-smp2p", "no-slave", "not-ready", "fault", "stopping",
    "no-glink", "bad-fifo", "observed"
};

static void Text(const char *text)
{
    DWORD length = 0, written;
    while (text[length])
        ++length;
    if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, length, &written, NULL) || written != length)
        ExitProcess(2);
}

static void Value(const char *key, AdspWord value)
{
    static char digits[] = "0x00000000";
    for (unsigned index = 0; index < 8; ++index) {
        digits[9 - index] = "0123456789ABCDEF"[value & 15];
        value >>= 4;
    }
    Text(key);
    Text(digits);
}

static void Pipe(const char *name, const AdspPipe *pipe)
{
    Text(name);
    Value(" size=", pipe->Size);
    Value(" tail=", pipe->Tail);
    Value(" head=", pipe->Head);
    Value(" pending=", pipe->Pending);
    Value(" frames=", pipe->Frames);
    Value(" opens=", pipe->Channels);
    Value(" qrtr=", pipe->Qrtr);
    Value(" ssc400=", pipe->SscAnnouncements);
    Value(" issues=", pipe->Issues);
    Text("\r\n");
}

static __declspec(noinline) void QueryDevice(void)
{
    HANDLE device = CreateFileW(MUYU_ADSP_LINK, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (device == INVALID_HANDLE_VALUE) {
        Value("Open failed, error=", GetLastError());
        Text("\r\n");
        ExitProcess(1);
    }
    AdspReport report;
    for (unsigned sample = 0; sample < 4; ++sample) {
        DWORD bytes = 0;
        if (sample)
            Sleep(500);
        if (!ReadFile(device, &report, sizeof(report), &bytes, NULL)) {
            Value("Read failed, error=", GetLastError());
            Text("\r\n");
            ExitProcess(1);
        }
        if (bytes != sizeof(report) || report.Version != MUYU_ADSP_ABI || report.State > AdspObserved) {
            Text("Unexpected report version or size\r\n");
            ExitProcess(2);
        }
        Text("muyu ADSP state=");
        Text(states[report.State]);
        Value(" attempts=", report.Attempts);
        Value(" present=", report.Present);
        Value(" slave=", report.Slave);
        Value(" master=", report.Master);
        Value(" flags-in=", report.InFlags);
        Value(" flags-out=", report.OutFlags);
        Text("\r\n");
        if (report.State == AdspSlaveMissing) {
            Text((report.Present & AdspIn) ? "SMP2P 443 present, no published slave-kernel match" :
                                             "SMP2P 443 missing");
            Text((report.Present & AdspOut) ? ", 429 present" : ", 429 missing");
            Text(", FIFO frames not inspected\r\n");
        }
        Pipe("TX", &report.Tx);
        Pipe("RX", &report.Rx);
    }
    CloseHandle(device);
    ExitProcess(report.State == AdspObserved && !(report.Tx.Issues | report.Rx.Issues) ? 0 : 3);
}

void __cdecl __security_init_cookie(void);

void QueryAdsp(void)
{
    __security_init_cookie();
    QueryDevice();
}
