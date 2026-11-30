/* 2026-11-30 22:43 (+07): xem rail_tmc_frame.h. */
#include "rail_tmc_frame.h"

#define SYNC   0x05
#define MASTER 0xFF
#define REPLY  8

uint8_t tmc_crc(const uint8_t *data, size_t length)
{
    uint8_t crc = 0;
    for (size_t i = 0; i < length; i++) {
        uint8_t byte = data[i];
        for (int bit = 0; bit < 8; bit++) {
            if ((crc >> 7) ^ (byte & 0x01)) {
                crc = (uint8_t)((crc << 1) ^ 0x07);
            } else {
                crc = (uint8_t)(crc << 1);
            }
            byte >>= 1;
        }
    }
    return crc;
}

void tmc_write_frame(uint8_t out[TMC_WRITE_SIZE], uint8_t address, uint8_t reg, uint32_t value)
{
    out[0] = SYNC;
    out[1] = address;
    out[2] = reg | 0x80;
    out[3] = (uint8_t)(value >> 24);
    out[4] = (uint8_t)(value >> 16);
    out[5] = (uint8_t)(value >> 8);
    out[6] = (uint8_t)value;
    out[7] = tmc_crc(out, 7);
}

void tmc_read_frame(uint8_t out[TMC_READ_SIZE], uint8_t address, uint8_t reg)
{
    out[0] = SYNC;
    out[1] = address;
    out[2] = reg & 0x7F;
    out[3] = tmc_crc(out, 3);
}

bool tmc_parse_reply(const uint8_t *data, size_t length, uint8_t reg, uint32_t *value)
{
    for (size_t i = 0; i + REPLY <= length; i++) {
        const uint8_t *f = data + i;
        if (f[0] != SYNC || f[1] != MASTER || f[2] != reg || tmc_crc(f, REPLY - 1) != f[REPLY - 1]) {
            continue;
        }
        *value = ((uint32_t)f[3] << 24) | ((uint32_t)f[4] << 16) | ((uint32_t)f[5] << 8) | f[6];
        return true;
    }
    return false;
}
