#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "nt36xxx/muyu_thp.h"

static MUYU_MATRIX matrix;
static unsigned char raw[MUYU_FRAME_BYTES];

static void sample(int column, int row, unsigned level)
{
    assert(column >= 0 && column < MUYU_COLUMNS && row >= 0 && row < MUYU_ROWS);
    int sensor = (row + MUYU_ROWS / 2) % MUYU_ROWS;
    int offset = 320 + 2 * (sensor * MUYU_COLUMNS + column);
    raw[offset] = (unsigned char)level;
    raw[offset + 1] = (unsigned char)(level >> 8);
}

static void sample_sensor(int column, int sensorRow, unsigned level)
{
    assert(column >= 0 && column < MUYU_COLUMNS && sensorRow >= 0 && sensorRow < MUYU_ROWS);
    int offset = 320 + 2 * (sensorRow * MUYU_COLUMNS + column);
    raw[offset] = (unsigned char)level;
    raw[offset + 1] = (unsigned char)(level >> 8);
}

static void fill_baseline(void)
{
    for (int row = 0; row < MUYU_ROWS; ++row)
        for (int column = 0; column < MUYU_COLUMNS; ++column)
            sample(column, row, 10000);
}

static void set_header(unsigned words, unsigned char subtype)
{
    raw[256] = 0xa5;
    raw[257] = 0x61;
    raw[268] = raw[269] = 255;
    for (unsigned index = 0; index < 4; ++index) {
        raw[264 + index] = (unsigned char)(words >> (index * 8));
        raw[272 + index] = (unsigned char)~raw[264 + index];
    }
    raw[312] = subtype;
}

static void check_headers(void)
{
    const unsigned invalid[] = {0, 1, 0x4be, 0x4c0, 0x508, 0x50a, 0x104bf, 0x1000509, 0x400004bf, 0xffffffffU};
    assert(!MuyuValidHeader(NULL, MUYU_FRAME_BYTES));
    sample(59, 19, 11000);
    for (unsigned index = 0; index < sizeof(invalid) / sizeof(invalid[0]); ++index) {
        set_header(invalid[index], 3);
        assert(!MuyuValidHeader(raw, MUYU_FRAME_BYTES) && !MuyuValidHeader(raw, MUYU_SHORT_BYTES));
        assert(!MuyuDecode(&matrix, raw, MUYU_FRAME_BYTES) && !matrix.slots[0].active);
    }
    for (unsigned format = 0; format < 2; ++format) {
        unsigned words = format ? 0x509U : 0x4bfU;
        set_header(words, 3);
        for (unsigned length = 0; length <= MUYU_FRAME_BYTES + 1; ++length)
            assert(MuyuValidHeader(raw, length) ==
                (length == MUYU_FRAME_BYTES || (!format && length == MUYU_SHORT_BYTES)));
        assert(!MuyuValidHeader(raw, 0xffffffffU));
        assert(MuyuDecode(&matrix, raw, MUYU_FRAME_BYTES) && matrix.slots[0].active);
        if (!format)
            assert(MuyuDecode(&matrix, raw, MUYU_SHORT_BYTES));
        MUYU_MATRIX prior = matrix;
        set_header(0, 3);
        assert(!MuyuDecode(&matrix, raw, MUYU_FRAME_BYTES));
        set_header(words, 0x1d);
        assert(MuyuValidHeader(raw, MUYU_FRAME_BYTES) && !MuyuValidHeader(raw, MUYU_SHORT_BYTES));
        assert(!MuyuDecode(&matrix, raw, MUYU_FRAME_BYTES));
        assert(!memcmp(&matrix, &prior, sizeof(matrix)));
        set_header(words, 3);
        raw[274] ^= 1;
        assert(!MuyuValidHeader(raw, MUYU_FRAME_BYTES));
    }
    sample(59, 19, 10000);
    set_header(0x4bf, 3);
    memset(&matrix, 0, sizeof(matrix));
    puts("PASS THP18.1 length whitelist, physical bounds, valid full/short and pen isolation");
}

static void poll_point(int column, int row, unsigned level, unsigned elapsed, unsigned dropped)
{
    if (column >= 0)
        sample(column, row, level);
    matrix.elapsedUs = elapsed;
    MuyuDecodeValid(&matrix, raw, dropped);
    if (column >= 0)
        sample(column, row, 10000);
}

static void check_point(int column, int row)
{
    assert(matrix.slots[0].active && !matrix.slots[0].missed && !matrix.replacements);
    assert(matrix.slots[0].horizontal == (2 * column + 1) * MUYU_WIDTH / (2 * MUYU_COLUMNS));
    assert(matrix.slots[0].vertical == MUYU_HEIGHT - (2 * row + 1) * MUYU_HEIGHT / (2 * MUYU_ROWS));
    for (unsigned slot = 1; slot < MUYU_CONTACTS; ++slot)
        assert(!matrix.slots[slot].active);
}

static void check_swipe(int left, int down)
{
    const int path[][2] = {{3, 3}, {18, 3}, {35, 8}, {55, 16}};
    memset(&matrix, 0, sizeof(matrix));
    for (unsigned index = 0; index < sizeof(path) / sizeof(path[0]); ++index) {
        int column = left ? 59 - path[index][0] : path[index][0];
        int row = down ? 39 - path[index][1] : path[index][1];
        poll_point(column, row, 11000, 46507, 0);
        check_point(column, row);
    }
    assert(matrix.fastMatches == 3);
    poll_point(-1, 0, 0, 46507, 0);
    assert(matrix.slots[0].active && matrix.slots[0].missed);
    poll_point(-1, 0, 0, 93014, 0);
    assert(!matrix.slots[0].active && matrix.emptyLifts == 1);
}

static void check_half_swap(void)
{
    const int sensorRows[] = {0, 19, 20, 39};
    fill_baseline();
    for (unsigned index = 0; index < sizeof(sensorRows) / sizeof(sensorRows[0]); ++index) {
        int sensorRow = sensorRows[index];
        int row = (sensorRow + MUYU_ROWS / 2) % MUYU_ROWS;
        memset(&matrix, 0, sizeof(matrix));
        sample_sensor(31, sensorRow, 11000);
        MuyuDecodeValid(&matrix, raw, 0);
        sample_sensor(31, sensorRow, 10000);
        assert(matrix.slots[0].active && !matrix.slots[0].weak);
        assert(matrix.slots[0].horizontal == (2 * 31 + 1) * MUYU_WIDTH / (2 * MUYU_COLUMNS));
        assert(matrix.slots[0].vertical ==
            MUYU_HEIGHT - (2 * row + 1) * MUYU_HEIGHT / (2 * MUYU_ROWS));
    }
    puts("PASS raw sensor half swap: 0->20, 19->39, 20->0, 39->19 before HID");
}

static void check_gap(int stepX, int stepY, unsigned invalid)
{
    MUYU_POINT next = {.horizontal = 1786, .vertical = 1172, .active = 1};
    memset(&matrix, 0, sizeof(matrix));
    matrix.slots[0] = (MUYU_POINT){.horizontal = 1000, .vertical = 1000, .active = 1,
        .stable = stepX || stepY, .stepX = stepX, .stepY = stepY};
    if (!invalid) {
        matrix.elapsedUs = 46200;
        MuyuTrack(&matrix, &next, 0, 0);
        assert(matrix.slots[0].active && matrix.slots[0].missed);
    }
    matrix.elapsedUs = 92397;
    assert(MuyuDistanceSquared(786, 172) == 647380);
    MuyuTrack(&matrix, &next, 1, invalid);
    assert(matrix.slots[0].active && matrix.slots[0].horizontal == 1786 && matrix.slots[0].vertical == 1172);
    assert(!matrix.slots[1].active && !matrix.replacements && matrix.gapMatches == 1);
    assert(matrix.onsetRecoveries == (!stepX && !stepY));
}

static void check_weak_gap(unsigned invalid)
{
    MUYU_POINT point = {.horizontal = 1732, .vertical = 1334, .active = 1, .weak = 1};
    memset(&matrix, 0, sizeof(matrix));
    matrix.slots[0] = (MUYU_POINT){.horizontal = 1000, .vertical = 1000, .active = 1,
        .stable = 1, .stepX = 366, .stepY = 167};
    if (!invalid) {
        matrix.elapsedUs = 46198;
        MuyuTrack(&matrix, &point, 0, 0);
    }
    matrix.elapsedUs = 92397;
    MuyuTrack(&matrix, &point, 1, invalid);
    assert(matrix.slots[0].active && !matrix.slots[0].missed);
    assert(matrix.slots[0].horizontal == 1732 && matrix.slots[0].vertical == 1334);
    assert(matrix.continued == 1 && matrix.gapMatches == 1 && !matrix.replacements);
    point = (MUYU_POINT){.horizontal = 1000, .vertical = 1000, .active = 1, .weak = 1};
    matrix.elapsedUs = 46198;
    MuyuTrack(&matrix, &point, 1, 0);
    assert(matrix.slots[0].missed && matrix.continued == 1);
}

static void check_first_gap(int deltaX, int deltaY, unsigned elapsed, int keep)
{
    MUYU_POINT point = {.horizontal = 1500, .vertical = 1068, .active = 1};
    memset(&matrix, 0, sizeof(matrix));
    MuyuTrack(&matrix, &point, 1, 0);
    matrix.elapsedUs = 46161;
    MuyuTrack(&matrix, &point, 0, 0);
    assert(matrix.slots[0].active && matrix.slots[0].missed && !matrix.slots[0].stable);
    point = (MUYU_POINT){.horizontal = 1500 + deltaX, .vertical = 1068 + deltaY, .active = 1};
    matrix.elapsedUs = elapsed;
    MuyuTrack(&matrix, &point, 1, 0);
    const MUYU_POINT *current = &matrix.slots[keep ? 0 : 1];
    assert(current->active && !current->missed && !matrix.slots[keep ? 1 : 0].active);
    assert(current->horizontal == 1500 + deltaX && current->vertical == 1068 + deltaY);
    assert(matrix.gapMatches == (unsigned)keep && matrix.onsetRecoveries == (unsigned)keep);
    assert(matrix.replacements == (unsigned)!keep);
    if (!keep) {
        assert(matrix.lastChangeUs == elapsed && matrix.lastChangeFlags == 4 && !matrix.lastChangeStep2);
        assert(matrix.lastChangeDistance2 == (unsigned)MuyuDistanceSquared(deltaX, deltaY));
    }
}

static void check_isolation(void)
{
    MUYU_POINT previous = {.horizontal = 1500, .vertical = 1068, .active = 1, .missed = 1};
    MUYU_POINT next = {.horizontal = 2406, .vertical = 1496, .active = 1};
    assert(MuyuDistanceSquared(906, 428) == 1004020);
    assert(MuyuSingleMatch(&previous, &next, 0, 92323) != MuyuNoMatch);
    assert(MuyuSingleMatch(&previous, &next, 1, 92323) == MuyuNoMatch);
    previous.stable = 1;
    assert(MuyuSingleMatch(&previous, &next, 0, 92323) == MuyuNoMatch);
    previous.stable = 0;
    next.weak = 1;
    assert(MuyuSingleMatch(&previous, &next, 0, 92323) == MuyuNoMatch);
    memset(&matrix, 0, sizeof(matrix));
    matrix.slots[0] = previous;
    matrix.elapsedUs = 92323;
    MuyuTrack(&matrix, &next, 0, 0);
    assert(!matrix.slots[0].active && matrix.emptyLifts == 1);
}

int main(void)
{
    check_headers();
    check_isolation();
    check_first_gap(906, 428, 92323, 1);
    check_first_gap(-4, -1002, 92323, 1);
    check_first_gap(1024, 0, 92323, 1);
    check_first_gap(1025, 0, 92323, 0);
    check_first_gap(906, 428, 83583, 0);
    check_first_gap(906, 428, 83584, 1);
    check_first_gap(906, 428, 120000, 1);
    check_first_gap(906, 428, 120001, 0);
    puts("PASS THP17 first-gap timing, distance and retap isolation");
    fill_baseline();
    check_half_swap();
    for (int left = 0; left < 2; ++left)
        for (int down = 0; down < 2; ++down)
            check_swipe(left, down);

    for (unsigned dropped = 0; dropped <= 1; ++dropped) {
        check_gap(0, 0, dropped);
        check_gap(0, 450, dropped);
        check_gap(-500, 0, dropped);
        check_weak_gap(dropped);
        memset(&matrix, 0, sizeof(matrix));
        poll_point(24, 4, 11000, 0, 0);
        poll_point(24, 9, 11000, 46507, 0);
        if (!dropped)
            poll_point(-1, 0, 0, 46507, 0);
        poll_point(24, 30, 11000, 93014, dropped);
        check_point(24, 30);
        assert(matrix.bridged == 1 - dropped);
    }

    memset(&matrix, 0, sizeof(matrix));
    poll_point(5, 10, 10200, 0, 0);
    assert(!matrix.slots[0].active);
    poll_point(5, 10, 11000, 46507, 0);
    poll_point(14, 10, 11000, 46507, 0);
    poll_point(23, 10, 10200, 46507, 0);
    check_point(23, 10);
    assert(matrix.continued == 1);
    poll_point(41, 10, 11000, 46507, 0);
    check_point(41, 10);
    poll_point(22, 10, 11000, 46507, 0);
    assert(!matrix.slots[0].active && matrix.slots[1].active && matrix.replacements == 1);
    assert(matrix.lastChangeUs == 46507 && matrix.lastChangeDistance2 >= 1000 * 1000);
    poll_point(23, 10, 11000, 350000, 0);
    assert(matrix.slots[0].active && !matrix.slots[1].active && matrix.replacements == 2);
    poll_point(56, 10, 11000, 46507, 0);
    assert(!matrix.slots[0].active && matrix.slots[1].active && matrix.replacements == 3);
    puts("PASS fast starts, acceleration, weak frames, seam, empty and lost frames, lifts and new taps");
    return 0;
}
