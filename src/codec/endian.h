/* src/codec/endian.h: little-endian field encode and decode.
 *
 * Every integer on disk and on the wire is little-endian (spec section 5).
 * Fields are written and read one byte at a time. Never cast a struct or a
 * wider pointer onto the buffer: that depends on the host byte order and on
 * alignment.
 */

#ifndef RINGLOG_CODEC_ENDIAN_H
#define RINGLOG_CODEC_ENDIAN_H

#include <stdint.h>

/* u16: 16-bit encoding */
static inline void put_u16le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

/* u16: 16-bit decoding */
static inline uint16_t get_u16le(const uint8_t *p) {
    return (uint16_t)(
        (uint16_t)p[0] |
        ((uint16_t)p[1] << 8)
    );
}

/* u32: 32-bit encoding */
static inline void put_u32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* u32: 32-bit decoding */
static inline uint32_t get_u32le(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* u64: 64-bit encoding */
static inline void put_u64le(uint8_t *p, uint64_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
    p[4] = (uint8_t)(v >> 32);
    p[5] = (uint8_t)(v >> 40);
    p[6] = (uint8_t)(v >> 48);
    p[7] = (uint8_t)(v >> 56);
}

/* u64: 64-bit decoding */
static inline uint64_t get_u64le(const uint8_t *p) {
    return (uint64_t)p[0] |
           ((uint64_t)p[1] << 8) |
           ((uint64_t)p[2] << 16) |
           ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) |
           ((uint64_t)p[5] << 40) |
           ((uint64_t)p[6] << 48) |
           ((uint64_t)p[7] << 56);
}

#endif /* RINGLOG_CODEC_ENDIAN_H */
