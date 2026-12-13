#include "muyu_pen_router.h"

typedef struct {
    uint16_t horizontal[40], vertical[60];
} Calibration;

static const Calibration tianma = {
    {27,81,135,189,243,297,351,405,459,513,567,621,675,729,783,837,891,945,999,1053,
     1107,1161,1215,1269,1323,1377,1431,1485,1537,1589,1641,1693,1745,1797,1849,1901,1953,2005,2057,2109},
    {26,78,130,182,234,288,342,396,450,504,558,612,666,720,774,828,882,936,990,1044,
     1098,1152,1206,1260,1314,1366,1418,1470,1522,1574,1626,1678,1730,1782,1834,1888,1942,1996,2050,2104,
     2158,2212,2266,2320,2374,2428,2482,2536,2590,2644,2698,2752,2806,2860,2914,2966,3018,3070,3122,3174}
};

static const Calibration csot = {
    {27,81,135,189,243,297,351,405,458,511,564,617,670,723,776,829,882,935,988,1041,
     1094,1147,1200,1253,1306,1359,1412,1465,1518,1571,1624,1677,1731,1785,1839,1893,1947,2001,2055,2109},
    {27,81,135,189,243,297,351,405,459,513,566,619,672,725,778,831,884,937,990,1043,
     1096,1149,1202,1255,1308,1361,1414,1467,1520,1573,1626,1679,1732,1785,1838,1891,1944,1997,2050,2103,
     2156,2209,2262,2315,2368,2421,2474,2527,2580,2633,2687,2741,2795,2849,2903,2957,3011,3065,3119,3173}
};

typedef struct {
    int channel, band, sum, coordinate;
} Projection;

static unsigned le16(const uint8_t *data)
{
    return data[0] | ((unsigned)data[1] << 8);
}

static uint32_t le32(const uint8_t *data)
{
    return le16(data) | (le16(data + 2) << 16);
}

static int complementary(const uint8_t *header)
{
    return (le16(header + 4) ^ le16(header + 12)) == 0xffffu &&
           (le32(header + 8) ^ le32(header + 16)) == 0xffffffffu;
}

static int checksum(const uint8_t *body, const uint8_t *header, unsigned words)
{
    unsigned sum = le16(header + 4);
    for (unsigned offset = 0; offset < words * 4; offset += 2)
        sum += le16(body + offset);
    return (sum & 0xffffu) == 0;
}

static MuyuPenResult validate(const uint8_t *frame, unsigned length, int penOnly)
{
    if (length != MUYU_PEN_FRAME_BYTES && length != MUYU_PEN_EVENT_BYTES)
        return MUYU_PEN_LENGTH;
    const uint8_t *header = frame + MUYU_PEN_HEADER_OFFSET;
    if (header[0] != 0xa5 || header[1] != 0x61 || !complementary(header))
        return MUYU_PEN_HEADER;
    int isPen = frame[MUYU_PEN_SUBTYPE_OFFSET] == MUYU_SUBTYPE_PEN;
    if (penOnly && !isPen)
        return MUYU_PEN_NONE;
    unsigned words = le32(header + 8);
    if (words != 0x509 && words != 0x4bf)
        return MUYU_PEN_LENGTH;
    if (!checksum(header + 20, header, words))
        return MUYU_PEN_CHECKSUM;
    if (!isPen)
        return MUYU_PEN_OK;
    const uint8_t *trailer = header + 3940;
    unsigned inner = le32(trailer + 8);
    if (inner && inner <= 980 && complementary(trailer) && !checksum(header + 20, trailer, inner))
        return MUYU_PEN_CHECKSUM;
    return MUYU_PEN_OK;
}

MuyuPenResult MuyuPenCheckFrame(const uint8_t *frame, unsigned length)
{
    return frame ? validate(frame, length, 0) : MUYU_PEN_ARGUMENT;
}

static int clamp(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

static int cell(const uint8_t *data, int channels, int channel, int band)
{
    int index = channels == 40 ? channel * 12 + band : band * 60 + channel;
    int bits = (int)le16(data + 2 * index);
    return bits >= 32768 ? bits - 65536 : bits;
}

static int tipOffset(const int *values, int channels, int peak, int weight, int edgeSlope)
{
    const int pitch = 534;
    int center = values[peak];
    if (!peak || peak == channels - 1) {
        int inward = peak ? -1 : 1;
        int adjacent = values[peak + inward];
        if (adjacent < 0)
            adjacent = -adjacent;
        if (!adjacent)
            adjacent = 1;
        int distance = (int)((int64_t)pitch * edgeSlope * (center - adjacent) / (100 * adjacent));
        return inward * (pitch / 2 - clamp(distance, 0, pitch));
    }
    int difference = values[peak - 1] - values[peak + 1];
    int direction = difference > 0 ? -1 : 1;
    int nearValue = values[peak + direction], opposite = values[peak - direction];
    int farIndex = peak + 2 * direction;
    int64_t farValue;
    if (farIndex >= 0 && farIndex < channels) {
        farValue = values[farIndex];
    } else {
        farValue = center ? (int64_t)nearValue * opposite / center : 0;
        if (farValue > nearValue && farValue)
            farValue = (int64_t)nearValue * nearValue / farValue;
    }
    int64_t divisor = ((opposite - center) * weight + (farValue - nearValue) * (16 - weight)) / 8;
    return divisor ? clamp((int)((int64_t)pitch * difference / divisor), -pitch / 2, pitch / 2) : 0;
}

static int ringPosition(const int *values, int channels, int peak, const uint16_t *mapping)
{
    int64_t moment = 0;
    int total = 0;
    for (int channel = peak - 2; channel <= peak + 2; ++channel) {
        if (channel < 0 || channel >= channels || values[channel] <= 100)
            continue;
        moment += (int64_t)mapping[channel] * 10 * values[channel];
        total += values[channel];
    }
    return total ? (int)((moment + total / 2) / total) : -1;
}

static Projection project(const uint8_t *data, int channels, const uint16_t *mapping,
                          const Projection *tip, int weight, int edgeSlope)
{
    Projection result = {0};
    int bands = 480 / channels, maximum = -32769;
    int values[60];
    for (int index = 0; index < 480; ++index) {
        int channel = channels == 40 ? index / 12 : index % 60;
        int band = channels == 40 ? index % 12 : index / 60;
        int value = cell(data, channels, channel, band);
        if (value > maximum) {
            maximum = value;
            result.channel = channel;
            result.band = band;
        }
    }
    if (tip && (result.channel < tip->channel - 2 || result.channel > tip->channel + 2)) {
        result.band = tip->band;
        maximum = -32769;
        for (int channel = 0; channel < channels; ++channel) {
            int value = cell(data, channels, channel, result.band);
            if (value > maximum) {
                result.channel = channel;
                maximum = value;
            }
        }
    }
    int band = result.band, peak = result.channel;
    int left = band ? cell(data, channels, peak, band - 1) : -32769;
    int right = band + 1 < bands ? cell(data, channels, peak, band + 1) : -32769;
    int neighbor = left >= right ? band - 1 : band + 1;
    int blend = maximum > 0 && (left > maximum / 3 || right > maximum / 3);
    int baseline = 0, count = 0;
    for (int channel = 0; channel < channels; ++channel) {
        int value = cell(data, channels, channel, band);
        if (blend) {
            int extra = cell(data, channels, channel, neighbor) - value / 3;
            if (extra > 0)
                value += extra;
        }
        values[channel] = value;
        if (channel < peak - 3 || channel > peak + 3) {
            baseline += value;
            ++count;
        }
    }
    baseline /= count;
    peak = 0;
    for (int channel = 0; channel < channels; ++channel) {
        values[channel] -= baseline;
        if (values[channel] > values[peak])
            peak = channel;
    }
    result.channel = peak;
    for (int channel = peak - 1; channel <= peak + 1; ++channel)
        if (channel >= 0 && channel < channels && values[channel] > 0)
            result.sum += values[channel];
    if (tip)
        result.coordinate = ringPosition(values, channels, peak, mapping);
    else if (result.sum)
        result.coordinate = clamp(mapping[peak] * 10 + tipOffset(values, channels, peak, weight, edgeSlope),
                                  0, channels == 40 ? 21359 : 31999);
    return result;
}

static int16_t tilt(int difference, MuyuPenModel model)
{
    static const int m80p[] = {0,450,740,960,1140,1260};
    static const int p81c[] = {0,240,420,560,660,750};
    static const int angles[] = {0,1500,3000,4500,6000,7000};
    const int *knots = model == MUYU_PEN_P81C ? p81c : m80p;
    int sign = difference < 0 ? -1 : 1, distance = difference * sign;
    for (int index = 1; index < 6; ++index) {
        if (distance <= knots[index]) {
            int span = knots[index] - knots[index - 1];
            int numerator = (distance - knots[index - 1]) * (angles[index] - angles[index - 1]);
            int angle = angles[index - 1] + (numerator + span / 2) / span;
            return (int16_t)(sign * clamp(angle, 0, 6000));
        }
    }
    return (int16_t)(sign * 6000);
}

MuyuPenResult MuyuPenDecode(const MuyuPenState *state, const uint8_t *frame,
                           unsigned length, MuyuPenSample *sample)
{
    if (!sample || !state || !frame ||
        (state->panel != MUYU_PEN_TIANMA && state->panel != MUYU_PEN_CSOT) ||
        (state->model != MUYU_PEN_M80P && state->model != MUYU_PEN_P81C))
        return MUYU_PEN_ARGUMENT;
    MuyuPenResult status = validate(frame, length, 1);
    if (status != MUYU_PEN_OK)
        return status;
    const uint8_t *packet = frame + MUYU_PEN_PACKET_OFFSET;
    const Calibration *mapping = state->panel == MUYU_PEN_TIANMA ? &tianma : &csot;
    int pro = state->model == MUYU_PEN_P81C;
    int threshold = state->sample.present ? 200 : 260;
    MuyuPenSample decoded = {0};
    decoded.number = (uint16_t)le16(packet);
    decoded.dropped = (uint16_t)le16(packet + 2);
    decoded.marker = (uint16_t)le16(packet + 4);
    decoded.slice = packet[11];
    decoded.hover = packet[16] != 0;
    int weight = decoded.hover ? 2 : pro ? 7 : 8;
    Projection tipX = project(frame + 0x164, 40, mapping->horizontal, 0, weight, pro ? 7 : 6);
    Projection tipY = project(frame + 0x524, 60, mapping->vertical, 0, weight, pro ? 7 : 6);
    decoded.signalX = tipX.sum;
    decoded.signalY = tipY.sum;
    if (tipX.sum >= threshold && tipY.sum >= threshold) {
        decoded.present = 1;
        decoded.portraitX = (uint16_t)tipX.coordinate;
        decoded.portraitY = (uint16_t)tipY.coordinate;
        Projection ringX = project(frame + 0x8e4, 40, mapping->horizontal, &tipX, 0, 0);
        Projection ringY = project(frame + 0xca4, 60, mapping->vertical, &tipY, 0, 0);
        if (ringX.sum >= 200 && ringY.sum >= 200 && ringX.coordinate >= 0 && ringY.coordinate >= 0) {
            decoded.ring = 1;
            decoded.tiltX = tilt(ringX.coordinate - tipX.coordinate, state->model);
            decoded.tiltY = tilt(ringY.coordinate - tipY.coordinate, state->model);
        }
    }
    *sample = decoded;
    return MUYU_PEN_OK;
}
