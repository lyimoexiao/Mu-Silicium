#include "discovery.h"
#include "uke_ssc_proto.h"
#include <stdio.h>
#include <string.h>
#include <wchar.h>

static const char *const types[] = {"accel", "gyro", "ambient_light", "ambient_light_back", "mag"};
static const char *const phases[] = {"lookup", "attributes", "stream", "discovered"};
static const UKE_SSC_SUID lookup = {UKE_SSC_SUID_LOOKUP_LO, UKE_SSC_SUID_LOOKUP_HI};

typedef enum { Lookup, Attributes, Stream, Done } Phase;

typedef struct {
    const char *type;
    BOOL light, acknowledged, event, streaming;
    UKE_SSC_SUID id;
    UKE_SSC_ATTRS attrs;
    Phase phase;
    uint16_t txn;
    uint64_t retry, eventClient;
    unsigned samples;
} Sensor;

typedef struct {
    Transport *transport;
    UKE_ADSP_QRTR_LOOKUP_RSP endpoint;
    Sensor sensors[ARRAYSIZE(types)];
    unsigned count, ignored;
    uint16_t next;
    BOOL clientKnown;
    uint64_t client;
} Session;

BOOL KnownType(const char *name)
{
    for (size_t index = 0; index < ARRAYSIZE(types); ++index)
        if (!strcmp(name, types[index])) return TRUE;
    return FALSE;
}

BOOL ValidActivePath(PCWSTR path)
{
    if (wcsncmp(path, L"\\\\.\\", 4) || !path[4] || !_wcsicmp(path, MUYU_ADSP_LINK)) return FALSE;
    return wcscspn(path + 4, L"\\/: .") == wcslen(path + 4);
}

int PrintObservation(const AdspReport *report, DWORD bytes)
{
    if (bytes != sizeof(*report) || report->Version != MUYU_ADSP_ABI || report->State > AdspObserved)
        return SSC_ABI;
    printf("observer abi=%u state=%u observed=%u present=0x%x slave=0x%x master=0x%x\n",
           report->Version, report->State, (unsigned)AdspObserved, report->Present, report->Slave, report->Master);
    printf("passive rx_channels=0x%x tx_channels=0x%x rx_qrtr=%u rx_ssc400=%u issues=0x%x\n",
           report->Rx.Channels, report->Tx.Channels, report->Rx.Qrtr, report->Rx.SscAnnouncements,
           report->Tx.Issues | report->Rx.Issues);
    puts("Snapshot only. No active service lookup or SUID request performed.");
    return report->State == AdspObserved && !(report->Tx.Issues | report->Rx.Issues) ? SSC_OK : SSC_DATA;
}

static int Control(Transport *transport, DWORD code, void *input, DWORD size, void *output, DWORD capacity)
{
    DWORD bytes = 0;
    if (!transport->control(transport->device, code, input, size, output, capacity, &bytes, NULL)) {
        DWORD error = GetLastError();
        if (code == IOCTL_UKE_ADSP_QRTR_RECV && (error == ERROR_SEM_TIMEOUT || error == ERROR_TIMEOUT))
            return SSC_TIMEOUT;
        printf("ioctl=0x%lx win32=%lu\n", code, error);
        return SSC_IO;
    }
    if (bytes != capacity) {
        printf("ioctl=0x%lx returned=%lu expected=%lu\n", code, bytes, capacity);
        return SSC_ABI;
    }
    return SSC_OK;
}

int ReadTransportStatus(Transport *transport)
{
    UKE_ADSP_STATUS status = {0};
    int result = Control(transport, IOCTL_UKE_ADSP_GET_STATUS, NULL, 0, &status, sizeof(status));
    if (result) return result;
    if (status.QrtrRemoteSvcCount > UKE_ADSP_MAX_REMOTE_SVCS) return SSC_ABI;
    printf("adsp stage=%u last_error=0x%x glink=%u channels=0x%x hello=%u node=%u services=%u\n",
           status.Stage, status.LastError, status.GlinkVersionAgreed, status.ChannelUpMask,
           status.QrtrHelloRx, status.QrtrRemoteNode, status.QrtrRemoteSvcCount);
    return SSC_OK;
}

static int FindService(Session *session)
{
    UKE_ADSP_QRTR_LOOKUP_REQ request = {UKE_SSC_QMI_SERVICE_ID, UINT32_MAX};
    UKE_ADSP_QRTR_LOOKUP_RSP *reply = &session->endpoint;
    int result = Control(session->transport, IOCTL_UKE_ADSP_QRTR_LOOKUP, &request, sizeof(request), reply, sizeof(*reply));
    if (result) return result;
    if (!reply->Found) return SSC_NO_SERVICE;
    if (reply->Found != 1 || reply->Service != UKE_SSC_QMI_SERVICE_ID || reply->Node == UINT32_MAX ||
        !reply->Port || reply->Port == UINT32_MAX) return SSC_ABI;
    printf("qrtr service=400 instance=%u node=%u port=%u\n", reply->Instance, reply->Node, reply->Port);
    return SSC_OK;
}

static int Send(Session *session, const uint8_t *data, uint32_t length, uint16_t *txn)
{
    UKE_ADSP_QRTR_PACKET_IO packet = {0};
    packet.LocalPort = SSC_PORT;
    packet.RemoteNode = session->endpoint.Node;
    packet.RemotePort = session->endpoint.Port;
    packet.TimeoutMs = 1000;
    if (!++session->next) ++session->next;
    packet.Length = UkeSscWrapQmiReq(session->next, data, length, 1, packet.Data, sizeof(packet.Data));
    if (!packet.Length) return SSC_QMI;
    if (txn) *txn = session->next;
    return Control(session->transport, IOCTL_UKE_ADSP_QRTR_SEND, &packet, sizeof(packet), NULL, 0);
}

static int Request(Session *session, Sensor *sensor, uint64_t now)
{
    uint8_t payload[UKE_SSC_MAX_PB_REQ];
    uint32_t length;
    if (sensor->phase == Lookup)
        length = UkeSscEncodeLookupReq(sensor->type, payload, sizeof(payload));
    else if (sensor->phase == Attributes)
        length = UkeSscEncodeAttrReq(sensor->id, payload, sizeof(payload));
    else if (sensor->light)
        length = UkeSscEncodeOnChangeReq(sensor->id, payload, sizeof(payload));
    else
        length = UkeSscEncodeStreamReq(sensor->id, 25.0f, payload, sizeof(payload));
    sensor->retry = now + 3000;
    sensor->acknowledged = FALSE;
    sensor->event = FALSE;
    if (sensor->phase == Stream) sensor->streaming = TRUE;
    return Send(session, payload, length, &sensor->txn);
}

static BOOL Same(UKE_SSC_SUID left, UKE_SSC_SUID right)
{
    return left.Low == right.Low && left.High == right.High;
}

static int Response(Session *session, const UKE_SSC_QMI_RSP *reply)
{
    for (unsigned index = 0; index < session->count; ++index) {
        Sensor *sensor = &session->sensors[index];
        if (!sensor->txn || sensor->txn != reply->TxnId || sensor->acknowledged) continue;
        if (reply->ResultCode || reply->ErrorCode || reply->SscErr) {
            printf("qmi rejected type=%s txn=%u result=%u error=%u ssc_error=%u\n", sensor->type,
                   reply->TxnId, reply->ResultCode, reply->ErrorCode, reply->SscErr);
            return SSC_QMI;
        }
        if (reply->HasClientId) {
            if (session->clientKnown && session->client != reply->ClientId) return SSC_QMI;
            session->clientKnown = TRUE;
            session->client = reply->ClientId;
        }
        sensor->acknowledged = TRUE;
        return SSC_OK;
    }
    ++session->ignored;
    return SSC_OK;
}

static BOOL SelectId(Session *session, const UKE_SSC_EVENT_ITEM *event, Sensor *sensor)
{
    UKE_SSC_SUID_LIST list;
    UKE_SSC_SUID bound[ARRAYSIZE(types)];
    unsigned count = 0;
    if (!UkeSscDecodeSuidEvent(event->Payload, event->PayloadLen, &list) ||
        strcmp(sensor->type, list.DataType)) return FALSE;
    for (unsigned index = 0; index < session->count; ++index) {
        Sensor *other = &session->sensors[index];
        if (other != sensor && (other->phase != Lookup || other->event)) bound[count++] = other->id;
    }
    return UkeSscPickUnboundSuid(&list, bound, count, &sensor->id);
}

static BOOL Sample(Sensor *sensor, const UKE_SSC_EVENT_ITEM *event)
{
    UKE_SSC_SAMPLE sample;
    if (!UkeSscDecodeStdSample(event->Payload, event->PayloadLen, &sample) ||
        sample.Count < (sensor->light ? 1u : 3u) || (sensor->light && sample.Values[0] < 0)) return FALSE;
    if (sensor->samples++ < 5) {
        printf("raw type=%s ticks=%llu status=%u values=%.6g", sensor->type, event->Ticks,
               sample.Status, sample.Values[0]);
        if (!sensor->light) printf(",%.6g,%.6g", sample.Values[1], sample.Values[2]);
        printf("\n");
    }
    return TRUE;
}

static int Receive(Session *session)
{
    UKE_ADSP_QRTR_PACKET_IO request = {0}, packet = {0};
    request.LocalPort = SSC_PORT;
    request.TimeoutMs = 100;
    int result = Control(session->transport, IOCTL_UKE_ADSP_QRTR_RECV, &request, sizeof(request), &packet, sizeof(packet));
    if (result == SSC_TIMEOUT) return SSC_OK;
    if (result) return result;
    if (packet.Length > sizeof(packet.Data)) return SSC_ABI;
    if (packet.LocalPort != SSC_PORT || packet.RemoteNode != session->endpoint.Node ||
        packet.RemotePort != session->endpoint.Port) {
        ++session->ignored;
        return SSC_OK;
    }
    UKE_SSC_QMI_RSP reply;
    if (UkeSscParseQmiRsp(packet.Data, packet.Length, &reply)) return Response(session, &reply);
    UKE_SSC_QMI_IND indication;
    UKE_SSC_EVENT_LIST events;
    if (!UkeSscParseQmiInd(packet.Data, packet.Length, &indication) ||
        (session->clientKnown && indication.ClientId != session->client) ||
        !UkeSscDecodeEvents(indication.PbPayload, indication.PbPayloadLen, &events)) {
        ++session->ignored;
        return SSC_OK;
    }
    for (unsigned item = 0; item < events.Count; ++item) {
        UKE_SSC_EVENT_ITEM *event = &events.Events[item];
        BOOL accepted = FALSE;
        for (unsigned index = 0; index < session->count; ++index) {
            Sensor *sensor = &session->sensors[index];
            if (!sensor->txn || !event->Payload || sensor->phase == Done) continue;
            if (sensor->phase == Lookup && event->MsgId == UKE_SSC_PB_MSG_SUID_EVT &&
                Same(events.Suid, lookup) && !sensor->event) {
                accepted = SelectId(session, event, sensor);
            } else if (sensor->phase == Attributes && Same(events.Suid, sensor->id) &&
                       event->MsgId == UKE_SSC_PB_MSG_ATTR_EVT) {
                UKE_SSC_ATTRS attrs;
                if (!UkeSscDecodeAttrEvent(event->Payload, event->PayloadLen, &attrs) ||
                    (!attrs.Name[0] && !attrs.DataType[0])) continue;
                if (attrs.DataType[0] && strcmp(attrs.DataType, sensor->type)) return SSC_QMI;
                sensor->attrs = attrs;
                accepted = TRUE;
            } else if (sensor->phase == Stream && Same(events.Suid, sensor->id) &&
                       event->MsgId == UKE_SSC_PB_MSG_STD_SENSOR_EVT) {
                accepted = Sample(sensor, event);
            }
            if (accepted) {
                sensor->event = TRUE;
                sensor->eventClient = indication.ClientId;
                break;
            }
        }
        if (!accepted) ++session->ignored;
    }
    return SSC_OK;
}

static int Advance(Session *session, Sensor *sensor, int mode, uint64_t now)
{
    if (sensor->acknowledged && sensor->event && sensor->phase != Done) {
        if (session->clientKnown && sensor->eventClient != session->client) return SSC_QMI;
        if (!session->clientKnown) {
            session->client = sensor->eventClient;
            session->clientKnown = TRUE;
        }
        if (sensor->phase == Lookup) {
            printf("suid type=%s id=%016llx:%016llx\n", sensor->type, sensor->id.High, sensor->id.Low);
            sensor->phase = Attributes;
        } else if (sensor->phase == Attributes) {
            printf("attributes type=%s name=%.63s reported_type=%.63s available=%s\n",
                   sensor->type, sensor->attrs.Name, sensor->attrs.DataType,
                   !sensor->attrs.HasAvailable ? "unknown" : sensor->attrs.Available ? "yes" : "no");
            if (mode == SSC_SAMPLE && sensor->attrs.HasAvailable && !sensor->attrs.Available) {
                sensor->event = FALSE;
                return SSC_OK;
            }
            sensor->phase = mode == SSC_SAMPLE ? Stream : Done;
        } else return SSC_OK;
        sensor->txn = 0;
        sensor->retry = 0;
        sensor->event = sensor->acknowledged = FALSE;
    }
    if (sensor->phase != Done && now >= sensor->retry) return Request(session, sensor, now);
    return SSC_OK;
}

static int Disable(Session *session, UKE_SSC_SUID id)
{
    uint8_t payload[UKE_SSC_MAX_PB_REQ];
    uint32_t length = UkeSscEncodeDisableReq(id, payload, sizeof(payload));
    return Send(session, payload, length, NULL);
}

int Discover(Transport *transport, int mode, const char *type, DWORD seconds)
{
    Session session = {0};
    session.transport = transport;
    uint64_t start = transport->clock();
    uint64_t until = start + 1000ULL * seconds;
    session.next = (uint16_t)start;
    for (unsigned index = 0; index < ARRAYSIZE(types); ++index) {
        if (type && strcmp(type, types[index])) continue;
        Sensor *sensor = &session.sensors[session.count++];
        sensor->type = types[index];
        sensor->light = strncmp(sensor->type, "ambient_light", 13) == 0;
    }
    if (!session.count) return SSC_USAGE;
    int result;
    do {
        if (*transport->cancelled) return SSC_CANCELLED;
        result = FindService(&session);
        if (result != SSC_NO_SERVICE || mode == SSC_STATUS) break;
        transport->delay(200);
    } while (transport->clock() < until);
    if (result == SSC_NO_SERVICE) puts("QRTR service 400 unavailable");
    if (result || mode == SSC_STATUS) return result;
    unsigned complete = 0;
    BOOL requested = FALSE;
    while (transport->clock() < until && !*transport->cancelled) {
        uint64_t now = transport->clock();
        complete = 0;
        for (unsigned index = 0; index < session.count; ++index) {
            Sensor *sensor = &session.sensors[index];
            requested = TRUE;
            result = Advance(&session, sensor, mode, now);
            if (result) break;
            if (sensor->phase == Done || (sensor->phase == Stream && sensor->acknowledged && sensor->event)) ++complete;
        }
        if (result || (mode == SSC_DISCOVER && complete == session.count)) break;
        result = Receive(&session);
        if (result) break;
    }
    if (*transport->cancelled) result = SSC_CANCELLED;
    for (unsigned index = 0; index < session.count; ++index) {
        Sensor *sensor = &session.sensors[index];
        printf("summary type=%s phase=%s ack=%u samples=%u\n", sensor->type, phases[sensor->phase],
               sensor->acknowledged ? 1U : 0U, sensor->samples);
        if (sensor->streaming && Disable(&session, sensor->id) && !result) result = SSC_IO;
    }
    if (requested && Disable(&session, lookup) && !result) result = SSC_IO;
    printf("completed=%u/%u ignored=%u\n", complete, session.count, session.ignored);
    if (!result && complete != session.count) result = SSC_TIMEOUT;
    return result;
}
