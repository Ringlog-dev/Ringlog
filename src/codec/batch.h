/* src/codec/batch.h: the batch header and record codec for the on-disk log.
 *
 * Layout: docs/formats.md ("Batch header" and "Record"). All integers are
 * little-endian, written field by field through codec/endian.h.
 *
 * Drafted by Claude. Read docs/notes first: the two functions in the block
 * marked "YOU DECIDE" are yours to rework.
 *
 * Invariants this file exists to protect:
 *   I1  A batch is valid only if its CRC matches AND its records parse exactly
 *       to the end of its body. Nothing is trusted before the CRC is checked,
 *       except the fields needed to find where the CRC ends (magic, length).
 *   I2  The length field is checked against the 1 MiB limit before it is used
 *       for anything, so a corrupt length can never make us read past the
 *       bytes we actually have.
 *   I3  Zero-filled bytes are never a valid batch (magic is 1, not 0).
 *   I4  The validator never reads beyond `avail` bytes, whatever the bytes say.
 *
 * Assumes a 64-bit size_t (record sizes add two 31-bit lengths).
 */
#ifndef RINGLOG_CODEC_BATCH_H
#define RINGLOG_CODEC_BATCH_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "codec/crc32c.h"
#include "codec/endian.h"

enum {
    RL_BATCH_HEADER_SIZE = 48,
    RL_BATCH_MAX_BODY = 1 << 20, /* 1 MiB: limit on `length` */
    RL_BATCH_MAGIC = 1,
    RL_RECORD_HEADER_SIZE = 12
};

/* Byte offsets from the table in docs/formats.md. */
enum {
    RL_OFF_CRC = 0,
    RL_OFF_LENGTH = 4,
    RL_OFF_MAGIC = 8,
    RL_OFF_ATTRIBUTES = 9,
    RL_OFF_RESERVED = 10,
    RL_OFF_RECORD_COUNT = 12,
    RL_OFF_BASE_OFFSET = 16,
    RL_OFF_TIMESTAMP_MS = 24,
    RL_OFF_PRODUCER_ID = 32,
    RL_OFF_SEQUENCE = 40,
    RL_OFF_LAST_OFFSET_DELTA = 44
};

/* What recovery and fetch need to tell apart:
 *   SHORT       not enough bytes yet. At the end of a file this is a torn write.
 *   BAD_MAGIC   not a batch (includes zero-filled space).
 *   BAD_LENGTH  length over the 1 MiB limit.
 *   BAD_CRC     bytes are there but damaged.
 *   BAD_HEADER  CRC fine but a header field breaks the format.
 *   BAD_RECORDS CRC fine but the records do not parse or agree with the header. */
enum rl_batch_status {
    RL_BATCH_OK = 0,
    RL_BATCH_SHORT,
    RL_BATCH_BAD_MAGIC,
    RL_BATCH_BAD_LENGTH,
    RL_BATCH_BAD_CRC,
    RL_BATCH_BAD_HEADER,
    RL_BATCH_BAD_RECORDS
};

typedef struct {
    uint32_t crc32c;
    uint32_t length;
    uint8_t magic;
    uint8_t attributes;
    uint16_t reserved;
    uint32_t record_count;
    uint64_t base_offset;
    int64_t timestamp_ms;
    uint64_t producer_id;
    uint32_t sequence;
    uint32_t last_offset_delta;
} rl_batch_header;

/* Writes all 48 bytes exactly as given, including the crc32c and length fields.
 * Normally you then append records and call rl_batch_seal. */
static inline void rl_batch_header_put(uint8_t *out, const rl_batch_header *h) {
    put_u32le(out + RL_OFF_CRC, h->crc32c);
    put_u32le(out + RL_OFF_LENGTH, h->length);
    out[RL_OFF_MAGIC] = h->magic;
    out[RL_OFF_ATTRIBUTES] = h->attributes;
    put_u16le(out + RL_OFF_RESERVED, h->reserved);
    put_u32le(out + RL_OFF_RECORD_COUNT, h->record_count);
    put_u64le(out + RL_OFF_BASE_OFFSET, h->base_offset);
    put_u64le(out + RL_OFF_TIMESTAMP_MS, (uint64_t)h->timestamp_ms);
    put_u64le(out + RL_OFF_PRODUCER_ID, h->producer_id);
    put_u32le(out + RL_OFF_SEQUENCE, h->sequence);
    put_u32le(out + RL_OFF_LAST_OFFSET_DELTA, h->last_offset_delta);
}

/* Reads 48 bytes into a struct. Checks nothing: use rl_batch_validate for that. */
static inline void rl_batch_header_get(const uint8_t *in, rl_batch_header *h) {
    h->crc32c = get_u32le(in + RL_OFF_CRC);
    h->length = get_u32le(in + RL_OFF_LENGTH);
    h->magic = in[RL_OFF_MAGIC];
    h->attributes = in[RL_OFF_ATTRIBUTES];
    h->reserved = get_u16le(in + RL_OFF_RESERVED);
    h->record_count = get_u32le(in + RL_OFF_RECORD_COUNT);
    h->base_offset = get_u64le(in + RL_OFF_BASE_OFFSET);
    h->timestamp_ms = (int64_t)get_u64le(in + RL_OFF_TIMESTAMP_MS);
    h->producer_id = get_u64le(in + RL_OFF_PRODUCER_ID);
    h->sequence = get_u32le(in + RL_OFF_SEQUENCE);
    h->last_offset_delta = get_u32le(in + RL_OFF_LAST_OFFSET_DELTA);
}

/* CRC over everything after the crc32c field: bytes 4 .. total-1. Needs total >= 4. */
static inline uint32_t rl_batch_crc(const uint8_t *batch, size_t total) {
    return crc32c_extend(0, batch + RL_OFF_LENGTH, total - RL_OFF_LENGTH);
}

/* Sets `length` from the total size and then the CRC. Call it again after changing
 * any field, for example base_offset: the broker sets base_offset and re-seals. */
static inline int rl_batch_seal(uint8_t *batch, size_t total) {
    if (total < RL_BATCH_HEADER_SIZE || total - RL_BATCH_HEADER_SIZE > RL_BATCH_MAX_BODY) {
        return RL_BATCH_BAD_LENGTH;
    }
    put_u32le(batch + RL_OFF_LENGTH, (uint32_t)(total - RL_BATCH_HEADER_SIZE));
    put_u32le(batch + RL_OFF_CRC, rl_batch_crc(batch, total));
    return RL_BATCH_OK;
}

/* Bytes one record takes. A length of -1 means absent and takes no bytes. */
static inline size_t rl_record_size(int32_t key_len, int32_t value_len) {
    return RL_RECORD_HEADER_SIZE + (key_len > 0 ? (size_t)key_len : 0) +
           (value_len > 0 ? (size_t)value_len : 0);
}

/* Writes one record. Returns bytes written, or 0 if a length is below -1 or the
 * record does not fit in `cap`. key/value may be NULL when their length is -1 or 0. */
static inline size_t rl_record_put(uint8_t *out, size_t cap, uint32_t offset_delta,
                                   const uint8_t *key, int32_t key_len,
                                   const uint8_t *value, int32_t value_len) {
    if (key_len < -1 || value_len < -1) {
        return 0;
    }
    size_t n = rl_record_size(key_len, value_len);
    if (n > cap) {
        return 0;
    }
    put_u32le(out, offset_delta);
    put_u32le(out + 4, (uint32_t)key_len);
    put_u32le(out + 8, (uint32_t)value_len);
    size_t at = RL_RECORD_HEADER_SIZE;
    if (key_len > 0) {
        memcpy(out + at, key, (size_t)key_len);
        at += (size_t)key_len;
    }
    if (value_len > 0) {
        memcpy(out + at, value, (size_t)value_len);
    }
    return n;
}

/* ---- YOU DECIDE -------------------------------------------------------------
 * The spec says record offsets are relative to base_offset and that the next batch
 * starts at base_offset + last_offset_delta + 1. It does not say what makes the
 * deltas inside one batch valid. These two functions are that rule.
 * Draft: strictly increasing, the first is 0, and the last equals last_offset_delta.
 * Reasoning: recovery can then trust last_offset_delta and never has to guess
 * the next offset. Rework what you think is right, then fix the tests to match.
 * ----------------------------------------------------------------------------*/
static inline int rl_delta_ok(uint32_t index, uint32_t prev, uint32_t cur) {
    return index == 0 ? cur == 0 : cur > prev;
}
static inline int rl_last_delta_ok(uint32_t last_record_delta, uint32_t last_offset_delta) {
    return last_record_delta == last_offset_delta;
}
/* ---- end YOU DECIDE --------------------------------------------------------*/

/* Checks the batch at the start of buf, looking at no more than `avail` bytes.
 * On RL_BATCH_OK, *batch_len is the batch's total size (so the next batch starts
 * there); more bytes after it are fine. On any other result *batch_len is not set. */
static inline int rl_batch_validate(const uint8_t *buf, size_t avail, size_t *batch_len) {
    if (avail < RL_BATCH_HEADER_SIZE) {
        return RL_BATCH_SHORT;
    }
    if (buf[RL_OFF_MAGIC] != RL_BATCH_MAGIC) {
        return RL_BATCH_BAD_MAGIC; /* I3 */
    }
    uint32_t length = get_u32le(buf + RL_OFF_LENGTH);
    if (length > RL_BATCH_MAX_BODY) {
        return RL_BATCH_BAD_LENGTH; /* I2: before length is used for anything */
    }
    size_t total = RL_BATCH_HEADER_SIZE + (size_t)length;
    if (avail < total) {
        return RL_BATCH_SHORT;
    }
    if (get_u32le(buf + RL_OFF_CRC) != rl_batch_crc(buf, total)) {
        return RL_BATCH_BAD_CRC; /* I1 */
    }

    rl_batch_header h;
    rl_batch_header_get(buf, &h);
    if (h.attributes != 0 || h.reserved != 0 || h.record_count < 1) {
        return RL_BATCH_BAD_HEADER;
    }

    const uint8_t *p = buf + RL_BATCH_HEADER_SIZE;
    size_t left = length;
    uint32_t prev = 0;
    for (uint32_t i = 0; i < h.record_count; i++) {
        if (left < RL_RECORD_HEADER_SIZE) {
            return RL_BATCH_BAD_RECORDS;
        }
        uint32_t delta = get_u32le(p);
        int32_t key_len = (int32_t)get_u32le(p + 4);
        int32_t value_len = (int32_t)get_u32le(p + 8);
        if (key_len < -1 || value_len < -1) {
            return RL_BATCH_BAD_RECORDS;
        }
        size_t payload = (key_len > 0 ? (size_t)key_len : 0) + (value_len > 0 ? (size_t)value_len : 0);
        if (payload > left - RL_RECORD_HEADER_SIZE) {
            return RL_BATCH_BAD_RECORDS; /* I4: never step past the body */
        }
        if (!rl_delta_ok(i, prev, delta)) {
            return RL_BATCH_BAD_RECORDS;
        }
        prev = delta;
        p += RL_RECORD_HEADER_SIZE + payload;
        left -= RL_RECORD_HEADER_SIZE + payload;
    }
    if (left != 0 || !rl_last_delta_ok(prev, h.last_offset_delta)) {
        return RL_BATCH_BAD_RECORDS;
    }
    *batch_len = total;
    return RL_BATCH_OK;
}

#endif
