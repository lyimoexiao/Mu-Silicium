#include "test_touch_host.h"

static FT5X_CONTROLLER_CONTEXT controller;
static const char *const paths[] = {"no hook", "strict hook", "observer"};

static void store16(unsigned offset, unsigned value)
{
    assert(offset + 1 < sizeof(wire));
    wire[offset] = (uint8_t)value;
    wire[offset + 1] = (uint8_t)(value >> 8);
}

static void seal(unsigned header, unsigned words)
{
    unsigned sum = 0;
    assert(278 + words * 4 <= 5434);
    for (unsigned offset = 278; offset < 278 + words * 4; offset += 2)
        sum += wire[offset] + 256u * wire[offset + 1];
    store16(header + 4, 0u - sum);
    store16(header + 8, words);
    store16(header + 10, 0);
    for (unsigned index = 4; index < 12; ++index)
        wire[header + index + 8] = (uint8_t)~wire[header + index];
}

static void startFrame(uint8_t subtype)
{
    memset(wire, 0, sizeof(wire));
    wire[0] = 0x5a;
    wire[1] = 0x77;
    wire[2] = 0x81;
    wire[258] = 0xa5;
    wire[259] = 0x61;
    wire[282] = 2;
    wire[306] = 60;
    wire[307] = 40;
    wire[314] = subtype;
    wire[5434] = 0x9b;
}

static void stylus(unsigned words, unsigned level)
{
    startFrame(0x1d);
    store16(322, 0x1234);
    store16(324, 7);
    store16(326, 0x1fff);
    wire[333] = 1;
    store16(358 + 2 * (10 * 12 + 1), level);
    store16(1318 + 2 * (2 * 60 + 9), level);
    store16(2278 + 2 * (11 * 12 + 1), level);
    store16(3238 + 2 * (2 * 60 + 8), level);
    seal(258, words);
}

static void finger(int column, int row)
{
    startFrame(3);
    for (unsigned offset = 322; offset < 5122; offset += 2)
        store16(offset, 10000);
    if (column >= 0)
        store16(322 + 2u * (unsigned)(column + 60 * ((row + 20) % 40)), 11000);
    seal(258, 0x4bf);
}

static void reset(int filtered)
{
    memset(&controller, 0, sizeof(controller));
    memset(&device, 0, sizeof(device));
    memset(&latest, 0, sizeof(latest));
    memset(&routed, 0, sizeof(routed));
    memset(eventGuard, 0x6d, sizeof(eventGuard));
    controller.EventBuffer = eventGuard + 1;
    device.TouchContext = &controller;
    device.I2CContext.SpbLock = 1;
    device.PollEnabled = 1;
    blocked = sent = loadCalibration = 0;
    reads = opens = 0;
    busStatus = pageStatus = STATUS_SUCCESS;
    transferred = sizeof(wire);
    nowUs = 1000;
    pen = NULL;
    filterReads = filtered;
}

static NTSTATUS service(void)
{
    NTSTATUS status = Ft5xServiceInterrupts(&controller, &device.I2CContext, &device.ReportContext);
    assert(!locks && eventGuard[0] == 0x6d && eventGuard[5434] == 0x6d);
    if (NT_SUCCESS(pageStatus) && NT_SUCCESS(busStatus) && transferred == sizeof(wire))
        assert(memcmp(controller.EventBuffer, wire + 2, 5433) == 0);
    return status;
}

static void expectNoReport(MuyuPenRead read)
{
    const MuyuPenReport empty = {0};
    assert(!read.touch && read.result != MUYU_PEN_OK);
    assert(!memcmp(&read.report, &empty, sizeof(empty)));
}

static void testLengths(void)
{
    stylus(0x509, 1200);
    MuyuPenState state;
    assert(MuyuPenInit(&state, MUYU_PEN_TIANMA, MUYU_PEN_M80P) == MUYU_PEN_OK);
    for (unsigned index = 0; index < 2; ++index) {
        const uint8_t *data = wire + 2 * index;
        MuyuPenSource source = index ? MUYU_SOURCE_EVENT : MUYU_SOURCE_WIRE;
        for (unsigned length = 0; length <= 5436; ++length) {
            if (length == 5435 - 2 * index)
                continue;
            MuyuPenRead read = MuyuPenRouteFrame(source, data, length, &state, 10);
            assert(read.route == MUYU_ROUTE_INVALID && read.result == MUYU_PEN_LENGTH);
            expectNoReport(read);
        }
    }
    assert(MuyuPenRouteFrame(MUYU_SOURCE_EVENT, wire, 5433, &state, 10).result == MUYU_PEN_HEADER);
    wire[258] ^= 1;
    assert(MuyuPenRouteFrame(MUYU_SOURCE_WIRE, wire, 5435, &state, 0).result == MUYU_PEN_HEADER);
    wire[258] ^= 1;
    assert(MuyuPenRouteFrame(MUYU_SOURCE_EVENT, wire + 4, 5431, &state, 10).result == MUYU_PEN_LENGTH);
    assert(MuyuPenRouteFrame(MUYU_SOURCE_WIRE, NULL, 5435, &state, 10).result == MUYU_PEN_ARGUMENT);
    assert(MuyuPenRouteFrame((MuyuPenSource)0, wire, 5435, &state, 10).result == MUYU_PEN_ARGUMENT);
    assert(!state.clockUs);
    assert(MuyuPenCheckFrame(wire + 2, 5432) == MUYU_PEN_OK);
    assert(MuyuPenCheckFrame(wire, 5435) == MUYU_PEN_LENGTH);
    assert(MuyuPenCheckFrame(NULL, 5433) == MUYU_PEN_ARGUMENT);
    puts("PASS 10872 wrong lengths, missing prefix, double trim, null and unknown source");
}

static void testHeaders(void)
{
    SpiBuffer spi = {wire};
    stylus(0x509, 1200);
    for (unsigned offset = 0; offset < 278; ++offset) {
        wire[offset] ^= 1;
        int checked = offset == 258 || offset == 259 || offset == 262 || offset == 263 ||
                      (offset >= 266 && offset <= 271) || offset >= 274;
        assert(wireHeader(&spi) == !checked);
        assert(MuyuValidHeader(wire + 2, 5433) == !checked);
        assert(MuyuPenCheckFrame(wire + 2, 5433) == (checked ? MUYU_PEN_HEADER : MUYU_PEN_OK));
        wire[offset] ^= 1;
    }
    puts("PASS 278 prefix and header mutations, original GPIO SPI and THP checks vs router");
}

static void testOffsets(unsigned words, const char *filename)
{
    reset(1);
    stylus(words, 1200);
    FILE *output = NULL;
    assert(!fopen_s(&output, filename, "wb"));
    assert(fwrite(wire, 1, sizeof(wire), output) == sizeof(wire));
    MuyuPenState direct, clipped;
    assert(MuyuPenInit(&direct, MUYU_PEN_CSOT, MUYU_PEN_P81C) == MUYU_PEN_OK);
    assert(MuyuPenInit(&clipped, MUYU_PEN_CSOT, MUYU_PEN_P81C) == MUYU_PEN_OK);
    pen = &clipped;
    MuyuPenRead reference = MuyuPenRouteFrame(MUYU_SOURCE_WIRE, wire, 5435, &direct, nowUs);
    assert(reference.route == MUYU_ROUTE_PEN && reference.result == MUYU_PEN_OK);
    assert(service() == STATUS_NO_DATA_DETECTED && !sent && reads == 1);
    assert(routed.route == MUYU_ROUTE_PEN && !routed.touch && routed.result == MUYU_PEN_OK);
    assert(!memcmp(&reference.report, &routed.report, sizeof(routed.report)));
    assert(!memcmp(&direct.sample, &clipped.sample, sizeof(direct.sample)));
    assert(clipped.sample.number == 0x1234 && clipped.sample.dropped == 7 && clipped.sample.marker == 0x1fff);
    assert(clipped.sample.present && clipped.sample.ring && clipped.sample.slice == 1 && !clipped.sample.hover);
    assert(routed.report.bytes[1] == MUYU_PEN_IN_RANGE && !routed.report.bytes[6] && !routed.report.bytes[7]);
    assert(controller.EventBuffer[0] == 0x81 && controller.EventBuffer[5432] == 0x9b);
    assert(controller.EventBuffer[256] == 0xa5 && controller.EventBuffer[257] == 0x61);
    assert(controller.EventBuffer[312] == 0x1d && controller.EventBuffer[320] == 0x34);
    unsigned end = words == 0x509 ? 5434 : 5138;
    for (unsigned offset = 278; offset < end; ++offset) {
        wire[offset] ^= 1;
        MuyuPenRead damaged = MuyuPenRouteFrame(MUYU_SOURCE_WIRE, wire, 5435, pen, nowUs + 1);
        assert(damaged.result == MUYU_PEN_CHECKSUM);
        expectNoReport(damaged);
        wire[offset] ^= 1;
    }
    assert(clipped.clockUs == nowUs);
    wire[0] ^= 1;
    wire[1] ^= 1;
    wire[end] ^= 1;
    wire[5434] ^= 2;
    ++nowUs;
    assert(service() == STATUS_NO_DATA_DETECTED && routed.result == MUYU_PEN_OK);
    assert(!memcmp(&reference.report, &routed.report, sizeof(routed.report)));
    wire[338] = 1;
    seal(258, words);
    ++nowUs;
    assert(service() == STATUS_NO_DATA_DETECTED && clipped.sample.hover);
    seal(4198, 980);
    seal(258, words);
    assert(MuyuPenCheckFrame(wire + 2, 5433) == MUYU_PEN_OK);
    wire[358] ^= 1;
    seal(258, words);
    ++nowUs;
    assert(service() == STATUS_NO_DATA_DETECTED && routed.result == MUYU_PEN_CHECKSUM);
    expectNoReport(routed);
    assert(!controller.BadFrames && !sent && !opens);
    finger(21, 22);
    for (unsigned offset = 5126; offset < 5137; ++offset)
        wire[offset] = (uint8_t)offset;
    seal(258, words);
    ++nowUs;
    assert(service() == STATUS_SUCCESS && routed.route == MUYU_ROUTE_TOUCH && sent == 1);
    assert(fwrite(wire, 1, sizeof(wire), output) == sizeof(wire));
    assert(!fclose(output));
    printf("PASS 0x%x wire -> SPB -> EventBuffer -> pen, %u checksum byte mutations, inner checksum\n",
           words, end - 278);
}

static void testTouchParity(void)
{
    for (int row = 0; row < 40; ++row) {
        for (int column = 0; column < 60; ++column) {
            reset(0);
            loadCalibration = 1;
            finger(column, row);
            assert(service() == STATUS_SUCCESS && sent == 1);
            HID_INPUT_REPORT original = latest;
            MUYU_MATRIX matrix = controller.Matrix;
            reset(1);
            loadCalibration = 1;
            MuyuPenState unknown = {0};
            pen = &unknown;
            MuyuPenRead raw = MuyuPenRouteFrame(MUYU_SOURCE_WIRE, wire, 5435, pen, 0);
            assert(raw.route == MUYU_ROUTE_TOUCH && raw.touch == wire + 2);
            assert(service() == STATUS_SUCCESS && sent == 1);
            assert(routed.route == MUYU_ROUTE_TOUCH && routed.touch == controller.EventBuffer);
            assert(opens == 1 && controller.Matrix.calibration.version == 2);
            assert(!memcmp(&matrix, &controller.Matrix, sizeof(matrix)));
            assert(!memcmp(&original, &latest, sizeof(original)));
            assert(latest.TouchReport.Contacts[0].Y == 2136 - (2 * row + 1) * 2136 / 80);
        }
    }
    puts("PASS 2400 finger positions, original vs filtered THP matrix, calibration reload and HID fields");
}

static void testInterleaving(void)
{
    reset(1);
    finger(8, 19);
    assert(service() == STATUS_SUCCESS);
    assert(controller.ContactDown && controller.CalSamples == 1 && controller.CalTarget == 2);
    MuyuPenState state = {0};
    for (int variant = 0; variant < 8; ++variant) {
        MUYU_MATRIX previous = controller.Matrix;
        previous.hidSlots = 1;
        OBJECT_CACHE cache = device.ReportContext.Cache;
        ULONG samples = controller.CalSamples;
        nowUs += 1000;
        stylus(0x509, 16000);
        if (variant == 1)
            pen = &state;
        if (variant == 2) {
            assert(MuyuPenInit(&state, MUYU_PEN_TIANMA, MUYU_PEN_M80P) == MUYU_PEN_OK);
            stylus(0x509, 0);
        }
        if (variant == 3)
            state.clockUs = nowUs + 1;
        if (variant == 4)
            wire[900] ^= 1;
        if (variant == 5)
            seal(258, 1);
        if (variant >= 6) {
            wire[314] = variant == 6 ? 0x11 : 0x7f;
            seal(258, 0x509);
        }
        const MuyuPenResult results[] = {MUYU_PEN_NONE, MUYU_PEN_ARGUMENT, MUYU_PEN_NONE, MUYU_PEN_TIME,
                                        MUYU_PEN_CHECKSUM, MUYU_PEN_LENGTH, MUYU_PEN_NONE, MUYU_PEN_NONE};
        assert(service() == STATUS_NO_DATA_DETECTED && routed.result == results[variant]);
        assert(routed.route == (variant < 6 ? MUYU_ROUTE_PEN : MUYU_ROUTE_OTHER));
        expectNoReport(routed);
        assert(!memcmp(&controller.Matrix, &previous, sizeof(previous)));
        assert(!memcmp(&device.ReportContext.Cache, &cache, sizeof(cache)));
        assert(controller.ContactDown && controller.CalSamples == samples && controller.CalTarget == 2);
        assert(controller.InvalidFrames == 1 && !controller.BadFrames && !controller.ReportErrors && sent == variant + 1);
        finger(8, 19);
        wire[282] = 4;
        seal(258, 0x509);
        ++nowUs;
        assert(service() == STATUS_SUCCESS && !controller.InvalidFrames && sent == variant + 2);
        assert(latest.TouchReport.Contacts[0].ContactID == 0 && latest.TouchReport.Contacts[0].TipSwitch);
    }
    assert(controller.CalSamples == 8);
    assert(MuyuPenPoll(&state, nowUs, &routed.report) == MUYU_PEN_NONE);
    puts("PASS pen off, unknown model, no presence, clock error, bad pen, auxiliary frames, touch continuity");
}

static void testReadErrors(void)
{
    reset(1);
    MuyuPenState state;
    assert(MuyuPenInit(&state, MUYU_PEN_CSOT, MUYU_PEN_M80P) == MUYU_PEN_OK);
    pen = &state;
    stylus(0x509, 1300);
    assert(service() == STATUS_NO_DATA_DETECTED && routed.result == MUYU_PEN_OK);
    uint8_t old[5433];
    memcpy(old, controller.EventBuffer, sizeof(old));
    finger(12, 30);
    for (transferred = 0; transferred <= 5436; ++transferred) {
        if (transferred == 5435)
            continue;
        ++nowUs;
        assert(service() == STATUS_DEVICE_DATA_ERROR);
        expectNoReport(routed);
        assert(!memcmp(old, controller.EventBuffer, sizeof(old)));
    }
    transferred = 5435;
    busStatus = STATUS_IO_TIMEOUT;
    assert(service() == STATUS_IO_TIMEOUT);
    busStatus = STATUS_SUCCESS;
    pageStatus = STATUS_DEVICE_NOT_READY;
    unsigned before = reads;
    assert(service() == STATUS_DEVICE_NOT_READY && reads == before);
    pageStatus = STATUS_SUCCESS;
    assert(controller.InvalidFrames == 3 && controller.BadFrames == 5438);
    assert(state.frameUs == 1000 && !sent);
    assert(service() == STATUS_SUCCESS && sent == 1 && !controller.InvalidFrames);
    assert(MuyuPenPoll(pen, 51001, &routed.report) == MUYU_PEN_OK && !routed.report.bytes[1]);
    puts("PASS all 5435 short reads, overlong completion, page and bus errors, stale buffer and pen timeout");
}

static void testInvalidTouch(void)
{
    reset(1);
    finger(13, 16);
    assert(service() == STATUS_SUCCESS);
    wire[258] ^= 1;
    assert(service() == STATUS_DEVICE_PROTOCOL_ERROR && controller.InvalidFrames == 1);
    finger(13, 16);
    wire[270] ^= 1;
    assert(service() == STATUS_DEVICE_PROTOCOL_ERROR && controller.InvalidFrames == 2);
    stylus(0x509, 14000);
    wire[314] = 3;
    blocked = 1;
    assert(service() == STATUS_DEVICE_BUSY && routed.result == MUYU_PEN_CHECKSUM);
    assert(controller.InvalidFrames == 3 && !controller.ContactDown && sent == 1);
    assert(controller.ReportErrors == 1 && device.ReportContext.Cache.SlotValid == 1);
    blocked = 0;
    assert(service() == STATUS_SUCCESS && sent == 2 && !latest.TouchReport.Contacts[0].TipSwitch);
    finger(15, 20);
    seal(258, 0);
    assert(service() == STATUS_DEVICE_PROTOCOL_ERROR && routed.result == MUYU_PEN_LENGTH);
    finger(15, 20);
    assert(service() == STATUS_SUCCESS && sent == 3 && !controller.InvalidFrames);
    assert(latest.TouchReport.Contacts[0].TipSwitch);
    puts("PASS signature, complement, damaged subtype, invalid count, third failure lift, retry and recovery");
}

static void testHold(int filtered)
{
    reset(filtered);
    finger(22, 18);
    MuyuPollTouch(1);
    int lastX = latest.TouchReport.Contacts[0].X;
    assert(sent == 1 && waitMs == 1);
    stylus(0x509, 16000);
    for (unsigned skipped = 1; skipped <= 2; ++skipped) {
        nowUs += 46000;
        MuyuPollTouch(1);
        assert(sent == 1 && controller.ContactDown && waitMs == 1);
        assert(controller.InvalidFrames == skipped && !controller.BadFrames);
    }
    blocked = 1;
    nowUs += 46000;
    MuyuPollTouch(1);
    assert(!controller.ContactDown && !controller.CalTarget && controller.ReportErrors == 1);
    assert(sent == 1 && device.ReportContext.Cache.SlotValid == 1 && waitMs == 80);
    blocked = 0;
    ++nowUs;
    MuyuPollTouch(1);
    assert(sent == 2 && !latest.TouchReport.Contacts[0].TipSwitch && latest.TouchReport.Contacts[0].X == lastX);
    assert(controller.InvalidFrames == 3 && !controller.BadFrames && !device.ReportContext.Cache.SlotValid);
    ++nowUs;
    MuyuPollTouch(1);
    assert(sent == 2 && waitMs == 80);
    finger(32, 21);
    ++nowUs;
    MuyuPollTouch(1);
    assert(sent == 3 && latest.TouchReport.Contacts[0].TipSwitch && !locks && !controller.InvalidFrames);
    printf("PASS %s: poll loop, third skipped frame, blocked lift, retry and retouch\n", paths[filtered]);
}

static int testPenExclusion(int filtered)
{
    const char *path = paths[filtered];
    for (int variant = 0; variant < 4; ++variant) {
        reset(filtered);
        stylus(variant & 1 ? 0x4bf : 0x509, 16000);
        if (variant & 2)
            wire[5130] ^= 1;
        MUYU_MATRIX unsafe = {0};
        MuyuDecodeValid(&unsafe, wire + 2, 0);
        assert(unsafe.slots[0].active);
        NTSTATUS status = service();
        if (NT_SUCCESS(status) || sent || controller.ContactDown || opens || device.ReportContext.Cache.SlotValid) {
            fprintf(stderr, "FAIL %s: 0x1D variant %d reached fingers, status=%08lx sent=%d\n",
                    path, variant, (ULONG)status, sent);
            return 0;
        }
        if (filtered) {
            assert(routed.route == MUYU_ROUTE_PEN && !routed.touch);
            assert(routed.result == (variant & 2 ? MUYU_PEN_CHECKSUM : MUYU_PEN_NONE));
        }
        MUYU_MATRIX guarded = {0};
        assert(!MuyuDecode(&guarded, wire + 2, 5433) && !guarded.slots[0].active);
        assert(status == STATUS_NO_DATA_DETECTED && controller.InvalidFrames == 1 && !controller.BadFrames);
        ++nowUs;
        finger(21, 20);
        assert(service() == STATUS_SUCCESS && sent == 1 && controller.ContactDown);
        assert(latest.TouchReport.ContactCount == 1 && latest.TouchReport.Contacts[0].TipSwitch);
        HID_INPUT_REPORT previous = latest;
        ++nowUs;
        stylus(0x509, 16000);
        assert(!NT_SUCCESS(service()) && sent == 1 && controller.ContactDown);
        assert(!memcmp(&latest, &previous, sizeof(latest)) && controller.CalSamples == 1);
        ++nowUs;
        finger(22, 20);
        assert(service() == STATUS_SUCCESS && sent == 2 && !controller.InvalidFrames);
        assert(latest.TouchReport.ContactCount == 1 && latest.TouchReport.Contacts[0].ContactID == 0);
    }
    printf("PASS %s: 0x1D with false touch peaks, both lengths, damaged payload, finger before/after\n", path);
    return 1;
}

static void testLegacyHeaders(void)
{
    for (int mode = 0; mode < 3; ++mode) {
        for (int type = 0; type <= 3; type += 3) {
            reset(mode);
            finger(18, 22);
            wire[314] = (uint8_t)type;
            seal(258, 0);
            if (mode == 1) {
                assert(!NT_SUCCESS(service()) && !sent && !controller.ContactDown);
                assert(routed.result == MUYU_PEN_LENGTH && !routed.touch);
            } else {
                assert(service() == STATUS_SUCCESS && sent == 1 && controller.ContactDown);
                if (mode == 2)
                    assert(routed.route == MUYU_ROUTE_BYPASS && !routed.touch);
            }
            wire[314] = 0x1d;
            assert(service() == STATUS_NO_DATA_DETECTED);
            if (mode)
                assert(routed.route == MUYU_ROUTE_PEN && routed.result == MUYU_PEN_LENGTH);
            finger(19, 22);
            assert(service() == STATUS_SUCCESS && !controller.InvalidFrames);
            assert(latest.TouchReport.ContactCount == 1 && latest.TouchReport.Contacts[0].TipSwitch);
        }
    }
    puts("PASS header-only legacy fixtures, passive bypass vs strict rejection and recovery");
}

static void testMixedTrace(void)
{
    typedef struct {
        HID_INPUT_REPORT report;
        OBJECT_CACHE cache;
        ULONG invalid, bad, errors;
        NTSTATUS status;
        int sent;
    } Step;
    static Step reference[300];
    for (int mode = 0; mode < 3; ++mode) {
        reset(mode);
        MuyuPenState state;
        assert(MuyuPenInit(&state, MUYU_PEN_TIANMA, MUYU_PEN_M80P) == MUYU_PEN_OK);
        pen = &state;
        for (int index = 0; index < 300; ++index) {
            int phase = index % 15;
            nowUs += 46000;
            finger(-1, 0);
            if (phase < 12) {
                for (unsigned slot = 0; slot < 10; ++slot)
                    store16(322 + 2 * (2 + slot * 5 + 60 * ((unsigned)index % 40)), 11000);
                seal(258, 0x4bf);
            }
            if (phase == 3 || phase == 7 || phase == 8 || phase == 9) {
                stylus(0x509, 16000);
                if (phase == 7)
                    wire[544] ^= 1;
            }
            blocked = phase == 9;
            busStatus = phase == 5 ? STATUS_IO_TIMEOUT : STATUS_SUCCESS;
            NTSTATUS status = service();
            Step *step = &reference[index];
            if (!mode) {
                step->report = latest;
                step->cache = device.ReportContext.Cache;
                step->invalid = controller.InvalidFrames;
                step->bad = controller.BadFrames;
                step->errors = controller.ReportErrors;
                step->status = status;
                step->sent = sent;
            } else {
                assert(!memcmp(&step->report, &latest, sizeof(latest)));
                assert(!memcmp(&step->cache, &device.ReportContext.Cache, sizeof(step->cache)));
                assert(step->invalid == controller.InvalidFrames && step->bad == controller.BadFrames);
                assert(step->errors == controller.ReportErrors && step->status == status && step->sent == sent);
            }
        }
        assert(controller.ReportErrors == 20 && controller.BadFrames == 20);
        assert((state.frameUs != 0) == (mode == 1));
    }
    puts("PASS identical 300-step ten-finger trace, pen interleaving, I/O errors and blocked lifts in all modes");
}

static void testPressure(void)
{
    reset(1);
    MuyuPenState state;
    assert(MuyuPenInit(&state, MUYU_PEN_TIANMA, MUYU_PEN_M80P) == MUYU_PEN_OK);
    pen = &state;
    const uint8_t pressure[15] = {5, 0xff, 0x1f};
    assert(MuyuPenBle(pen, pressure, sizeof(pressure), nowUs) == MUYU_PEN_OK);
    stylus(0x509, 1200);
    wire[800] ^= 1;
    ++nowUs;
    assert(service() == STATUS_NO_DATA_DETECTED && routed.result == MUYU_PEN_CHECKSUM);
    assert(state.count == 1 && !state.frameUs);
    finger(10, 10);
    ++nowUs;
    assert(service() == STATUS_SUCCESS && state.count == 1);
    stylus(0x509, 1200);
    ++nowUs;
    assert(service() == STATUS_NO_DATA_DETECTED && routed.result == MUYU_PEN_OK);
    assert(routed.report.bytes[1] == (MUYU_PEN_TIP | MUYU_PEN_IN_RANGE) && !state.count);
    assert(routed.report.bytes[6] == 0xff && routed.report.bytes[7] == 0x3f);
    assert(service() == STATUS_NO_DATA_DETECTED && routed.result == MUYU_PEN_TIME);
    expectNoReport(routed);
    assert(MuyuPenPoll(pen, 41001, &routed.report) == MUYU_PEN_OK && routed.report.bytes[1] == MUYU_PEN_IN_RANGE);
    assert(MuyuPenPoll(pen, 51004, &routed.report) == MUYU_PEN_OK && !routed.report.bytes[1]);
    assert(sent == 1 && latest.TouchReport.Contacts[0].TipSwitch);
    puts("PASS pressure FIFO untouched by corrupt pen and normal touch, valid pressure, replay and timeout");
}

int main(void)
{
    testLengths();
    testHeaders();
    testOffsets(0x509, "long.bin");
    testOffsets(0x4bf, "short.bin");
    testTouchParity();
    testInterleaving();
    testReadErrors();
    testInvalidTouch();
    for (int mode = 0; mode < 3; ++mode)
        if (!testPenExclusion(mode))
            return 1;
    for (int mode = 0; mode < 3; ++mode)
        testHold(mode);
    testLegacyHeaders();
    testMixedTrace();
    testPressure();
    assert(!unexpected);
    return 0;
}
