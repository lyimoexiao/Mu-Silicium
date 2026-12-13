#pragma once

#include "glink.h"

static inline uint32_t GlLoad16(const uint8_t *bytes)
{
    return bytes[0] | ((uint32_t)bytes[1] << 8);
}

static inline uint32_t GlLoad(const uint8_t *bytes)
{
    return GlLoad16(bytes) | (GlLoad16(bytes + 2) << 16);
}

static inline void GlStore(uint8_t *bytes, uint32_t value)
{
    for (uint32_t index = 0; index < 4; ++index)
        bytes[index] = (uint8_t)(value >> (index * 8));
}

GlResult GlPrepare(GlChannel *lane, uint32_t channel, const uint8_t *data, uint32_t length);
void GlDispatch(GlChannel *lane, uint32_t channel);
