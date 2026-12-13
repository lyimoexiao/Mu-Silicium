#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <bcrypt.h>
#include <stdio.h>
#include <string.h>
#include <uke/adsp_ioctl.h>
#include "uke_fastrpc.h"
#include "uke_tftp.h"
#include "paths.h"
#include "bridge.h"

#define UKE_TFTP_LOCAL_QRTR_PORT 0x1000U

typedef struct {
    HANDLE StopEvent, TftpThread, FastRpcThread, TftpAdspHandle, FastRpcAdspHandle;
    UINT32 FastRpcStage, FastRpcAttached, FastRpcSmmuOk, FastRpcLastErr;
    UKE_TFTP_SERVER TftpSrv;
    UKE_FRPC_SERVER FrpcSrv;
} UKE_DEV_CTX, *PUKE_DEV_CTX;

static UKE_DEV_CTX bridge;
static PCWSTR transportPath;
static BOOLEAN g_DebugFileLogs;

static void UpdateFastRpcTelemetry(PUKE_DEV_CTX context)
{
    UKE_FRPC_SERVER *server = &context->FrpcSrv;
    if (context->FastRpcLastErr || !server->ReqCount || !(server->ReqCount % 100))
        printf("fastrpc stage=%u smmu=%u attached=%u error=0x%x calls=%u opens=%u failed=%u read=%u\n",
               context->FastRpcStage, context->FastRpcSmmuOk, context->FastRpcAttached, context->FastRpcLastErr,
               server->ReqCount, server->OpenOkCount, server->OpenErrCount, server->ReadBytes);
}

static void UpdateTftpTelemetry(PUKE_DEV_CTX context)
{
    UKE_TFTP_SERVER *server = &context->TftpSrv;
    if (!(server->RrqCount % 20) || server->ErrCount)
        printf("tftp reads=%u writes=%u errors=%u sent=%u received=%u\n",
               server->RrqCount, server->WrqCount, server->ErrCount, server->BytesSent, server->BytesRecvd);
}

#include "workers.inc"

typedef struct {
    const char *name;
    uint32_t size;
    uint8_t digest[32];
} Input;

static const Input expected[] = {
#include "config_files.inc"
};

static BOOL CheckFile(const char *name, const Input *entry)
{
    uint32_t size = 0;
    void *file = TftpOpenRead(NULL, name, &size);
    if (!file || size != entry->size) {
        if (file) CloseHandle(file);
        return FALSE;
    }
    CloseHandle(file);
    file = FrpcOpenFile(NULL, NULL, name, "r");
    if (!file) return FALSE;
    uint8_t digest[32];
    uint8_t *data = HeapAlloc(GetProcessHeap(), 0, size);
    BOOL valid = data && FrpcFileLen(NULL, file) == size &&
                 FrpcReadFile(NULL, file, data, size) == (int32_t)size &&
                 BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0, data, size, digest, sizeof(digest)) == 0 &&
                 !memcmp(entry->digest, digest, sizeof(digest));
    if (data) HeapFree(GetProcessHeap(), 0, data);
    FrpcCloseFile(NULL, file);
    return valid;
}

BOOL CheckRegistry(PCWSTR base)
{
    if (!MuyuInitPaths(base)) return FALSE;
    void *directory = FrpcOpenFile(NULL, NULL, "/odm/etc/sensors/config/DIR", "r");
    if (!directory) return FALSE;
    FrpcCloseFile(NULL, directory);
    if (FrpcOpenFile(NULL, NULL, "/vendor/etc/sensors/sns_reg_config/DIR", "r") ||
        FrpcOpenFile(NULL, NULL, "/odm/etc/sensors/../config/DIR", "r")) return FALSE;
    if (!CheckFile("/vendor/etc/sensors/sns_reg_config", &expected[0]) ||
        !CheckFile("/odm/etc/sensors/config/json.lst", &expected[1]) || !CheckFile("json.lst", &expected[1]))
        return FALSE;
    void *list = FrpcOpenFile(NULL, NULL, "json.lst", "r");
    if (!list) return FALSE;
    char content[8192];
    int32_t count = FrpcReadFile(NULL, list, (uint8_t *)content, sizeof(content) - 1);
    FrpcCloseFile(NULL, list);
    if (count <= 0 || count >= (int32_t)sizeof(content) - 1 || memchr(content, 0, count)) return FALSE;
    content[count] = 0;
    char *cursor = NULL;
    size_t files = 0;
    for (char *name = strtok_s(content, "\r\n", &cursor); name; name = strtok_s(NULL, "\r\n", &cursor)) {
        if (files >= ARRAYSIZE(expected) - 4 || strcmp(name, expected[files + 2].name) ||
            !CheckFile(name, &expected[files + 2])) {
            printf("registry invalid entry=%zu\n", files);
            return FALSE;
        }
        ++files;
    }
    if (files != ARRAYSIZE(expected) - 4) return FALSE;
    for (size_t index = files + 2; index < ARRAYSIZE(expected); ++index) {
        if (!CheckFile(expected[index].name, &expected[index])) {
            printf("invalid DSP module %s\n", expected[index].name);
            return FALSE;
        }
    }
    printf("FastRPC/TFTP paths, DIR checks and SHA256 passed, JSONs=%zu DSP modules=2 soc_profile=642/MTP\n", files);
    return TRUE;
}

void StopBridge(void)
{
    if (!bridge.StopEvent) return;
    SetEvent(bridge.StopEvent);
    JoinWorker(&bridge.FastRpcThread);
    JoinWorker(&bridge.TftpThread);
    CloseHandle(bridge.StopEvent);
    bridge.StopEvent = NULL;
    printf("bridge final stage=%u error=0x%x rpc_calls=%u rpc_read_bytes=%u tftp_read_bytes=%u\n",
           bridge.FastRpcStage, bridge.FastRpcLastErr, bridge.FrpcSrv.ReqCount,
           bridge.FrpcSrv.ReadBytes, bridge.TftpSrv.BytesSent);
}

BOOL StartBridge(PCWSTR device)
{
    if (!MuyuPrepareRegistry()) return FALSE;
    void *probe = FrpcOpenFile(NULL, NULL, "/mnt/vendor/persist/sensors/registry/registry/DIR", "r");
    if (!probe) return FALSE;
    FrpcCloseFile(NULL, probe);
    transportPath = device;
    bridge.StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!bridge.StopEvent) return FALSE;
    bridge.TftpThread = CreateThread(NULL, 0, TftpWorkerThread, &bridge, 0, NULL);
    bridge.FastRpcThread = CreateThread(NULL, 0, FastRpcWorkerThread, &bridge, 0, NULL);
    if (!bridge.TftpThread || !bridge.FastRpcThread) {
        StopBridge();
        return FALSE;
    }
    return TRUE;
}
