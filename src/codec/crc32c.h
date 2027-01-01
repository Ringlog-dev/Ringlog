/* src/codec/crc32c.h: CRC32C (Castagnoli), bit by bit.
 *
 * Every CRC in Ringlog is CRC32C (spec section 5). This is the simple version:
 * one bit at a time, no lookup table. It is slow but easy to check. A faster
 * version comes later and must give the same answers on the same test file.
 *
 * Parameters (the standard ones):
 *   polynomial (reflected)  0x82F63B78
 *   start value             0xFFFFFFFF
 *   final step              invert all bits
 *   bytes are processed least significant bit first
 *
 * crc32c_extend(crc, p, n) continues a CRC over more bytes. crc is the CRC of
 * everything before (0 at the start). So crc32c_extend(0, p, n) is the CRC of
 * p[0..n-1], and extending over two pieces in turn equals one CRC over both.
 */

#ifndef RINGLOG_CODEC_CRC32C_H
#define RINGLOG_CODEC_CRC32C_H

#include <stddef.h>
#include <stdint.h>

static inline uint32_t crc32c_extend(uint32_t crc, const uint8_t *p, size_t n) {
    uint32_t c = ~crc;

    for (size_t i = 0; i < n; i++) {
        c ^= p[i];

        for (int j = 0; j < 8; j++) {
            if (c & 1u) {
                c = (c >> 1) ^ 0x82F63B78u;
            } else {
                c = c >> 1;
            }
        }
    }

    return ~c;
}

#endif /* RINGLOG_CODEC_CRC32C_H */