#pragma once

#include <windows.h>
#include <winioctl.h>
#include <uke/adsp_ioctl.h>
#include "observer.h"

enum { SSC_OK, SSC_USAGE, SSC_OPEN, SSC_ABI, SSC_NO_SERVICE, SSC_IO, SSC_QMI, SSC_TIMEOUT, SSC_DATA, SSC_CANCELLED };
enum { SSC_STATUS, SSC_DISCOVER, SSC_SAMPLE };
enum { SSC_PORT = 0x3142 };

typedef struct {
    HANDLE device;
    BOOL (WINAPI *control)(HANDLE, DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
    ULONGLONG (WINAPI *clock)(void);
    void (WINAPI *delay)(DWORD);
    volatile LONG *cancelled;
} Transport;

BOOL KnownType(const char *name);
BOOL ValidActivePath(PCWSTR path);
int PrintObservation(const AdspReport *report, DWORD bytes);
int ReadTransportStatus(Transport *transport);
int Discover(Transport *transport, int mode, const char *type, DWORD seconds);
