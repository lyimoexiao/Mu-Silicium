#pragma once

#include <stdlib.h>

typedef struct {
    int horizontal;
    int vertical;
} TouchSample;

typedef struct {
    int version;
    int swap_halves;
    int horizontal[3];
    int vertical[3];
} TouchMapping;

static const TouchSample targets[5] = {
    {400, 267}, {2800, 267}, {2800, 1869}, {400, 1869}, {1200, 1335}
};

static int fixed_coefficient(double value)
{
    return (int)(value * 65536 + (value < 0 ? -0.5 : 0.5));
}

static int project_sample(const int axis[3], TouchSample sample)
{
    long long value = (long long)axis[0] * sample.horizontal +
        (long long)axis[1] * sample.vertical + axis[2];
    return (int)((value + 32768) / 65536);
}

static int fit_mapping(const TouchSample samples[5], int swap_halves, TouchMapping *mapping)
{
    TouchSample raw[5];
    for (int index = 0; index < 5; ++index) {
        raw[index] = samples[index];
        if ((unsigned)raw[index].horizontal > 3200 || (unsigned)raw[index].vertical > 2136)
            return 0;
        if (swap_halves)
            raw[index].vertical = (raw[index].vertical + 1068) % 2136;
    }
    double center_x = 0, center_y = 0, right_x = 0, right_y = 0, down_x = 0, down_y = 0;
    for (int index = 0; index < 4; ++index) {
        int right = index == 1 || index == 2 ? 1 : -1;
        int down = index >= 2 ? 1 : -1;
        center_x += raw[index].horizontal / 4.0;
        center_y += raw[index].vertical / 4.0;
        right_x += right * raw[index].horizontal / 2.0;
        right_y += right * raw[index].vertical / 2.0;
        down_x += down * raw[index].horizontal / 2.0;
        down_y += down * raw[index].vertical / 2.0;
    }
    double determinant = right_x * down_y - right_y * down_x;
    if (determinant > -2000000 && determinant < 2000000)
        return 0;
    double xx = 2400 * down_y / determinant, xy = -2400 * down_x / determinant;
    double yx = -1602 * right_y / determinant, yy = 1602 * right_x / determinant;
    if (xx * xx + xy * xy > 4 || yx * yx + yy * yy > 4)
        return 0;
    TouchMapping fit = {1, swap_halves,
        {fixed_coefficient(xx), fixed_coefficient(xy), fixed_coefficient(1600 - xx * center_x - xy * center_y)},
        {fixed_coefficient(yx), fixed_coefficient(yy), fixed_coefficient(1068 - yx * center_x - yy * center_y)}};
    for (int index = 0; index < 5; ++index) {
        if (abs(project_sample(fit.horizontal, raw[index]) - targets[index].horizontal) > 85 ||
            abs(project_sample(fit.vertical, raw[index]) - targets[index].vertical) > 70)
            return 0;
    }
    *mapping = fit;
    return 1;
}
