#pragma once

#include <stdint.h>

/* CRC7 of an SD command, returned as the final byte: (crc << 1) | end bit */
static inline uint8_t sd_crc7_byte(const uint8_t *d, int n) {
    uint8_t crc = 0;
    for (int i = 0; i < n; ++i) {
        uint8_t b = d[i];
        for (int j = 0; j < 8; ++j) {
            crc <<= 1;
            if ((b ^ crc) & 0x80)
                crc ^= 0x09;
            b <<= 1;
        }
    }
    return (uint8_t)((crc << 1) | 1);
}

/* CRC16-CCITT (poly 0x1021, init 0) of a data block */
static inline uint16_t sd_crc16(const uint8_t *d, int n) {
    uint16_t c = 0;
    for (int i = 0; i < n; ++i) {
        c ^= (uint16_t)(d[i] << 8);
        for (int j = 0; j < 8; ++j)
            c = (uint16_t)((c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1);
    }
    return c;
}
