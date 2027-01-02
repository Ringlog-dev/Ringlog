/* tests/test_batch.c: the batch codec against bytes written by hand from docs/formats.md.
 *
 * Who wrote what: the harness and the case list were drafted by Claude. The two
 * golden byte arrays are written by hand by Saatwik from the format table, not
 * produced by running the code: that is the independent check. The CRC cannot be
 * done by hand, so it is checked against crc32c_extend (already verified against
 * the CPU CRC32C instruction in the CRC32C review).
 *
 * Until the arrays are filled in, this test fails on purpose: PH (0xEE) marks a
 * byte still to fill, and no real byte in either case is 0xEE.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "codec/batch.h"
#include "codec/crc32c.h"

#define PH 0xEE

static int failures;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
            failures++;                                                          \
        }                                                                        \
    } while (0)

/* Case A inputs: base_offset 0x1112131415161718, timestamp_ms -2, producer_id 0,
 * sequence 0, last_offset_delta 0, record_count 1.
 * One record: offset_delta 0, key "k" (0x6B), value "v" (0x76).
 * Total 62 bytes. Fill bytes 4..61 below, in order, from the table. */
static const uint8_t golden_a[58] = {
    /*  4..7  length */ 0x0E, 0x00, 0x00, 0x00,
    /*  8..8  magic */ 0x01,
    /*  9..9  attributes */ 0x00,
    /* 10..11 reserved */ 0x00, 0x00,
    /* 12..15 record_count */ 0x01, 0x00, 0x00, 0x00,
    /* 16..23 base_offset */ 0x18, 0x17, 0x16, 0x15, 0x14, 0x13, 0x12, 0x11,
    /* 24..31 timestamp_ms */ 0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    /* 32..39 producer_id */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    /* 40..43 sequence */ 0x00, 0x00, 0x00, 0x00,
    /* 44..47 last_offset_delta */ 0x00, 0x00, 0x00, 0x00,
    /* 48..51 record0 offset_delta */ 0x00, 0x00, 0x00, 0x00,
    /* 52..55 record0 key_len */ 0x01, 0x00, 0x00, 0x00,
    /* 56..59 record0 value_len */ 0x01, 0x00, 0x00, 0x00,
    /* 60..60 record0 key bytes */ 0x6B,
    /* 61..61 record0 value bytes */ 0x76,
};

/* Case B inputs: base_offset 256, timestamp_ms 0x0807060504030201, producer_id 0,
 * sequence 0, last_offset_delta 1, record_count 2.
 * Record 0: offset_delta 0, key "ab" (0x61 0x62), value "cde" (0x63 0x64 0x65).
 * Record 1: offset_delta 1, no key (key_len -1), no value (value_len -1).
 * Total 77 bytes. Fill bytes 4..76 below, in order, from the table. */
static const uint8_t golden_b[73] = {
    /*  4..7  length */ 0x1D, 0x00, 0x00, 0x00,
    /*  8..8  magic */ 0x01,
    /*  9..9  attributes */ 0x00,
    /* 10..11 reserved */ 0x00, 0x00,
    /* 12..15 record_count */ 0x02, 0x00, 0x00, 0x00,
    /* 16..23 base_offset */ 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    /* 24..31 timestamp_ms */ 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
    /* 32..39 producer_id */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    /* 40..43 sequence */ 0x00, 0x00, 0x00, 0x00,
    /* 44..47 last_offset_delta */ 0x01, 0x00, 0x00, 0x00,
    /* 48..51 rec0 offset_delta */ 0x00, 0x00, 0x00, 0x00,
    /* 52..55 rec0 key_len */ 0x02, 0x00, 0x00, 0x00,
    /* 56..59 rec0 value_len */ 0x03, 0x00, 0x00, 0x00,
    /* 60..61 rec0 key bytes */ 0x61, 0x62,
    /* 62..64 rec0 value bytes */ 0x63, 0x64, 0x65,
    /* 65..68 rec1 offset_delta */ 0x01, 0x00, 0x00, 0x00,
    /* 69..72 rec1 key_len */ 0xFF, 0xFF, 0xFF, 0xFF,
    /* 73..76 rec1 value_len */ 0xFF, 0xFF, 0xFF, 0xFF,
};

static size_t build_a(uint8_t *out, size_t cap) {
    rl_batch_header h;
    memset(&h, 0, sizeof h);
    h.magic = RL_BATCH_MAGIC;
    h.record_count = 1;
    h.base_offset = 0x1112131415161718ULL;
    h.timestamp_ms = -2;
    h.last_offset_delta = 0;
    rl_batch_header_put(out, &h);
    size_t n = RL_BATCH_HEADER_SIZE;
    n += rl_record_put(out + n, cap - n, 0, (const uint8_t *)"k", 1, (const uint8_t *)"v", 1);
    CHECK(rl_batch_seal(out, n) == RL_BATCH_OK);
    return n;
}

static size_t build_b(uint8_t *out, size_t cap) {
    rl_batch_header h;
    memset(&h, 0, sizeof h);
    h.magic = RL_BATCH_MAGIC;
    h.record_count = 2;
    h.base_offset = 256;
    h.timestamp_ms = 0x0807060504030201LL;
    h.last_offset_delta = 1;
    rl_batch_header_put(out, &h);
    size_t n = RL_BATCH_HEADER_SIZE;
    n += rl_record_put(out + n, cap - n, 0, (const uint8_t *)"ab", 2, (const uint8_t *)"cde", 3);
    n += rl_record_put(out + n, cap - n, 1, NULL, -1, NULL, -1);
    CHECK(rl_batch_seal(out, n) == RL_BATCH_OK);
    return n;
}

static int has_placeholder(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (p[i] == PH) {
            return 1;
        }
    }
    return 0;
}

static int validate(const uint8_t *b, size_t avail) {
    size_t len = 0;
    return rl_batch_validate(b, avail, &len);
}

static void golden_case(const char *name, const uint8_t *golden, size_t golden_len,
                        const uint8_t *built, size_t built_len) {
    if (has_placeholder(golden, golden_len)) {
        printf("FAIL %s: still has 0xEE placeholders. Fill them in from docs/formats.md\n", name);
        failures++;
        return;
    }
    CHECK(built_len == golden_len + 4);
    CHECK(memcmp(built + 4, golden, golden_len) == 0);
    CHECK(get_u32le(built) == crc32c_extend(0, golden, golden_len));
}

static void test_golden(void) {
    uint8_t a[256], b[256];
    size_t na = build_a(a, sizeof a), nb = build_b(b, sizeof b);
    golden_case("golden_a", golden_a, sizeof golden_a, a, na);
    golden_case("golden_b", golden_b, sizeof golden_b, b, nb);
}

static void test_accepts_and_roundtrips(void) {
    uint8_t a[256], b[256];
    size_t na = build_a(a, sizeof a), nb = build_b(b, sizeof b);
    size_t len = 0;
    CHECK(rl_batch_validate(a, na, &len) == RL_BATCH_OK && len == na);
    CHECK(rl_batch_validate(b, nb, &len) == RL_BATCH_OK && len == nb);

    rl_batch_header h;
    rl_batch_header_get(a, &h);
    CHECK(h.magic == RL_BATCH_MAGIC && h.record_count == 1 && h.length == na - 48);
    CHECK(h.base_offset == 0x1112131415161718ULL && h.timestamp_ms == -2);
    rl_batch_header_get(b, &h);
    CHECK(h.base_offset == 256 && h.timestamp_ms == 0x0807060504030201LL && h.last_offset_delta == 1);

    /* Bytes after the batch are fine: they are the next batch. */
    uint8_t two[512];
    memcpy(two, a, na);
    memcpy(two + na, b, nb);
    CHECK(rl_batch_validate(two, na + nb, &len) == RL_BATCH_OK && len == na);
    CHECK(rl_batch_validate(two + na, nb, &len) == RL_BATCH_OK && len == nb);

    /* The broker sets base_offset and re-seals: still valid. */
    put_u64le(a + RL_OFF_BASE_OFFSET, 99);
    CHECK(rl_batch_seal(a, na) == RL_BATCH_OK);
    CHECK(validate(a, na) == RL_BATCH_OK);
}

/* I4 and the torn-write case: every strict prefix of a valid batch is SHORT. */
static void test_every_prefix_is_short(void) {
    uint8_t a[256], b[256];
    size_t na = build_a(a, sizeof a), nb = build_b(b, sizeof b);
    for (size_t n = 0; n < na; n++) {
        CHECK(validate(a, n) == RL_BATCH_SHORT);
    }
    for (size_t n = 0; n < nb; n++) {
        CHECK(validate(b, n) == RL_BATCH_SHORT);
    }
}

/* I1: flipping any single bit anywhere, including in the CRC field, is never accepted. */
static void test_every_bit_flip_is_rejected(void) {
    uint8_t a[256], b[256];
    size_t na = build_a(a, sizeof a), nb = build_b(b, sizeof b);
    for (size_t bit = 0; bit < na * 8; bit++) {
        a[bit / 8] ^= (uint8_t)(1u << (bit % 8));
        CHECK(validate(a, na) != RL_BATCH_OK);
        a[bit / 8] ^= (uint8_t)(1u << (bit % 8));
    }
    for (size_t bit = 0; bit < nb * 8; bit++) {
        b[bit / 8] ^= (uint8_t)(1u << (bit % 8));
        CHECK(validate(b, nb) != RL_BATCH_OK);
        b[bit / 8] ^= (uint8_t)(1u << (bit % 8));
    }
}

static void test_zeros_and_limits(void) {
    uint8_t zeros[200];
    memset(zeros, 0, sizeof zeros);
    CHECK(validate(zeros, sizeof zeros) == RL_BATCH_BAD_MAGIC); /* I3 */

    uint8_t a[256];
    size_t na = build_a(a, sizeof a);
    /* I2: a length over the limit is BAD_LENGTH, not SHORT, even though we have far fewer bytes. */
    put_u32le(a + RL_OFF_LENGTH, RL_BATCH_MAX_BODY + 1);
    CHECK(validate(a, na) == RL_BATCH_BAD_LENGTH);
    put_u32le(a + RL_OFF_LENGTH, 0xFFFFFFFFu);
    CHECK(validate(a, na) == RL_BATCH_BAD_LENGTH);
    /* Exactly at the limit is allowed by the check, and we do not have that many bytes. */
    put_u32le(a + RL_OFF_LENGTH, RL_BATCH_MAX_BODY);
    CHECK(validate(a, na) == RL_BATCH_SHORT);
}

/* Fields that break the format while the CRC is correct: reseal after each change. */
static void test_resealed_mutations(void) {
    uint8_t a[256], b[256], m[256];
    size_t na = build_a(a, sizeof a), nb = build_b(b, sizeof b);

    memcpy(m, a, na); m[RL_OFF_MAGIC] = 2;           rl_batch_seal(m, na); CHECK(validate(m, na) == RL_BATCH_BAD_MAGIC);
    memcpy(m, a, na); m[RL_OFF_ATTRIBUTES] = 1;      rl_batch_seal(m, na); CHECK(validate(m, na) == RL_BATCH_BAD_HEADER);
    memcpy(m, a, na); m[RL_OFF_RESERVED] = 1;        rl_batch_seal(m, na); CHECK(validate(m, na) == RL_BATCH_BAD_HEADER);
    memcpy(m, a, na); put_u32le(m + RL_OFF_RECORD_COUNT, 0); rl_batch_seal(m, na); CHECK(validate(m, na) == RL_BATCH_BAD_HEADER);
    memcpy(m, a, na); put_u32le(m + RL_OFF_RECORD_COUNT, 2); rl_batch_seal(m, na); CHECK(validate(m, na) == RL_BATCH_BAD_RECORDS);
    memcpy(m, a, na); put_u32le(m + RL_OFF_LAST_OFFSET_DELTA, 5); rl_batch_seal(m, na); CHECK(validate(m, na) == RL_BATCH_BAD_RECORDS);
    memcpy(m, a, na); put_u32le(m + 48 + 4, 0xFFFFFFFEu); rl_batch_seal(m, na); CHECK(validate(m, na) == RL_BATCH_BAD_RECORDS); /* key_len -2 */
    memcpy(m, a, na); put_u32le(m + 48 + 8, 0x7FFFFFFFu); rl_batch_seal(m, na); CHECK(validate(m, na) == RL_BATCH_BAD_RECORDS); /* value_len huge */
    memcpy(m, a, na); m[na] = 0x55; rl_batch_seal(m, na + 1); CHECK(validate(m, na + 1) == RL_BATCH_BAD_RECORDS);  /* extra byte in body */
    memcpy(m, a, na); put_u32le(m + 48, 1); put_u32le(m + RL_OFF_LAST_OFFSET_DELTA, 1); rl_batch_seal(m, na); CHECK(validate(m, na) == RL_BATCH_BAD_RECORDS); /* first delta not 0 */

    /* A huge length in record 0 of a two-record batch: without the bound check the parser
     * would jump far outside the buffer to read record 1 (I4). ASan or a crash catches that. */
    memcpy(m, b, nb); put_u32le(m + 48 + 8, 0x7FFFFFFFu); rl_batch_seal(m, nb); CHECK(validate(m, nb) == RL_BATCH_BAD_RECORDS);
    memcpy(m, b, nb); put_u32le(m + 48 + 4, 0x7FFFFFFFu); rl_batch_seal(m, nb); CHECK(validate(m, nb) == RL_BATCH_BAD_RECORDS);

    /* Case B has two records: deltas 0 and 1 at byte 48 and 48+17. */
    memcpy(m, b, nb); put_u32le(m + 48 + 17, 0); put_u32le(m + RL_OFF_LAST_OFFSET_DELTA, 0); rl_batch_seal(m, nb); CHECK(validate(m, nb) == RL_BATCH_BAD_RECORDS); /* equal deltas */
    memcpy(m, b, nb); put_u32le(m + 48 + 17, 7); put_u32le(m + RL_OFF_LAST_OFFSET_DELTA, 7); rl_batch_seal(m, nb); CHECK(validate(m, nb) == RL_BATCH_OK);      /* gaps are fine */

    /* Three records with strictly increasing, non-consecutive deltas. */
    rl_batch_header h;
    memset(&h, 0, sizeof h);
    h.magic = RL_BATCH_MAGIC;
    h.record_count = 3;
    h.last_offset_delta = 9;
    rl_batch_header_put(m, &h);
    size_t n = RL_BATCH_HEADER_SIZE;
    n += rl_record_put(m + n, sizeof m - n, 0, NULL, -1, NULL, -1);
    n += rl_record_put(m + n, sizeof m - n, 5, NULL, -1, NULL, -1);
    n += rl_record_put(m + n, sizeof m - n, 9, NULL, -1, NULL, -1);
    CHECK(n == RL_BATCH_HEADER_SIZE + 3 * RL_RECORD_HEADER_SIZE);
    CHECK(rl_batch_seal(m, n) == RL_BATCH_OK);
    CHECK(validate(m, n) == RL_BATCH_OK);

    /* Reject a last_offset_delta that disagrees with the final record. */
    put_u32le(m + RL_OFF_LAST_OFFSET_DELTA, 8);
    CHECK(rl_batch_seal(m, n) == RL_BATCH_OK);
    CHECK(validate(m, n) == RL_BATCH_BAD_RECORDS);
}

static void test_record_put_limits(void) {
    uint8_t out[64];
    CHECK(rl_record_size(-1, -1) == 12);
    CHECK(rl_record_size(0, 0) == 12);
    CHECK(rl_record_size(3, -1) == 15);
    CHECK(rl_record_put(out, sizeof out, 0, NULL, -2, NULL, -1) == 0);
    CHECK(rl_record_put(out, 14, 0, (const uint8_t *)"k", 1, (const uint8_t *)"v", 1) == 14); /* needs 14, has 14 */
    CHECK(rl_record_put(out, 13, 0, (const uint8_t *)"k", 1, (const uint8_t *)"v", 1) == 0);  /* one byte short */
}

int main(void) {
    test_golden();
    test_accepts_and_roundtrips();
    test_every_prefix_is_short();
    test_every_bit_flip_is_rejected();
    test_zeros_and_limits();
    test_resealed_mutations();
    test_record_put_limits();
    if (failures != 0) {
        printf("%d check(s) failed\n", failures);
        return 1;
    }
    return 0;
}
