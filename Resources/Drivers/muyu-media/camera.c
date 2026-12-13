#include "muyu_media.h"
#include "camera_generated.h"

static const MUYU_CAMERA_PLAN *FindPlan(MUYU_SENSOR sensor, uint32_t width, uint32_t height)
{
    for (size_t index = 0; index < sizeof(CameraPlans) / sizeof(CameraPlans[0]); ++index) {
        const MUYU_MODE *mode = &CameraPlans[index].mode;
        if (mode->sensor == sensor && mode->width == width && mode->height == height)
            return &CameraPlans[index];
    }
    return NULL;
}

const MUYU_CAMERA_PLAN *MuyuCameraPlan(MUYU_MEDIA_BUS bus, uint8_t address, uint16_t chipId,
                                       uint32_t clockHz, uint32_t width, uint32_t height)
{
    const MUYU_ID_READ *request = MuyuIdentity(bus, address);
    if (!request || request->expectedId != chipId || (bus != MuyuCci0Master1 && bus != MuyuI2C8))
        return NULL;
    const MUYU_CAMERA_PLAN *plan = FindPlan(bus == MuyuI2C8 ? MuyuOv32d40 : MuyuS5kjn1, width, height);
    if (!plan || plan->clockHz != clockHz || plan->address != address || plan->bus != bus)
        return NULL;
    return plan;
}

int MuyuCameraSupplyMatch(MUYU_SENSOR sensor, const uint32_t *ldoMicrovolts, size_t count)
{
    if (!ldoMicrovolts || count != 7 || (sensor != MuyuS5kjn1 && sensor != MuyuOv32d40))
        return 0;
    for (size_t index = 0; index < count; ++index) {
        uint32_t target = CameraLdo[sensor][index];
        if (target && ldoMicrovolts[index] != target)
            return 0;
    }
    return 1;
}

static void EncodeControl(MUYU_CCI_TRANSFER *transfer, MUYU_CONTROL_REGISTER reg, uint32_t value)
{
    transfer->data[0] = (uint8_t)(reg.address >> 8);
    transfer->data[1] = (uint8_t)reg.address;
    transfer->data[4] = 0;
    transfer->length = (uint8_t)(2 + reg.bits / 8);
    for (unsigned index = transfer->length; index > 2; --index) {
        transfer->data[index - 1] = (uint8_t)value;
        value >>= 8;
    }
}

int MuyuCameraControls(const MUYU_CAMERA_PLAN *plan, uint32_t frameLines, uint32_t exposureLines,
                       uint32_t gain, MUYU_CCI_TRANSFER *commands, size_t capacity)
{
    if (!plan || !commands || capacity < 3)
        return 0;
    for (size_t index = 0; index < sizeof(CameraPlans) / sizeof(CameraPlans[0]); ++index) {
        if (plan != &CameraPlans[index])
            continue;
        const MUYU_CONTROL_LIMITS *limits = &plan->limits;
        if (frameLines < limits->frameMin || frameLines > UINT16_MAX ||
            exposureLines < limits->exposureMin || exposureLines > frameLines - limits->exposureMargin ||
            gain < limits->gainMin || gain > limits->gainMax)
            return 0;
        EncodeControl(commands, plan->frame, frameLines);
        EncodeControl(commands + 1, plan->exposure, exposureLines);
        EncodeControl(commands + 2, plan->gain, gain);
        return 1;
    }
    return 0;
}

static int Raw10(const uint8_t *group, unsigned index)
{
    return (group[index] << 2) | ((group[4] >> (index * 2)) & 3);
}

int MuyuPreview(MUYU_SENSOR sensor, uint32_t width, uint32_t height, const uint8_t *raw,
                size_t rawBytes, size_t stride, uint8_t *nv12, size_t capacity)
{
    if (!raw || !nv12 || !FindPlan(sensor, width, height))
        return 0;
    size_t rowBytes = width / 4 * 5;
    size_t pitch = width / 2;
    size_t area = pitch * (height / 2);
    size_t outputBytes = area + area / 2;
    if (stride < rowBytes || rawBytes < rowBytes || (rawBytes - rowBytes) / (height - 1) < stride ||
        capacity < outputBytes)
        return 0;
    size_t inputBytes = (height - 1) * stride + rowBytes;
    uintptr_t source = (uintptr_t)raw, dest = (uintptr_t)nv12;
    if (inputBytes > UINTPTR_MAX - source || outputBytes > UINTPTR_MAX - dest ||
        (source < dest + outputBytes && dest < source + inputBytes))
        return 0;
    for (unsigned row = 0; row < height; row += 4) {
        uint8_t *luma = nv12 + row / 2 * pitch;
        uint8_t *chroma = nv12 + area + row / 4 * pitch;
        for (unsigned column = 0; column < width; column += 4) {
            int blueDiff = 0, redDiff = 0;
            for (unsigned line = 0; line < 2; ++line) {
                const uint8_t *first = raw + (row + 2 * line) * stride + column / 4 * 5;
                const uint8_t *second = first + stride;
                for (unsigned lane = 0; lane < 4; lane += 2) {
                    int left = Raw10(first, lane), right = Raw10(first, lane + 1);
                    int lowerLeft = Raw10(second, lane), lowerRight = Raw10(second, lane + 1);
                    int red = sensor == MuyuS5kjn1 ? right : lowerRight;
                    int blue = sensor == MuyuS5kjn1 ? lowerLeft : left;
                    int green = sensor == MuyuS5kjn1 ? left + lowerRight : right + lowerLeft;
                    int value = (66 * red + 129 * ((green + 1) / 2) + 25 * blue + 512) / 1024;
                    luma[line * pitch + (column + lane) / 2] = (uint8_t)(16 + (value > 219 ? 219 : value));
                    blueDiff += 112 * blue - 38 * red - 37 * green;
                    redDiff += 112 * red - 47 * green - 18 * blue;
                }
            }
            chroma[column / 2] = (uint8_t)(128 + blueDiff / 4096);
            chroma[column / 2 + 1] = (uint8_t)(128 + redDiff / 4096);
        }
    }
    return 1;
}
