/* tests/test_endian.c: put/get for u16le, u32le and u64le against fixed bytes. */
#include <stddef.h>
#include <stdio.h>

#include "codec/endian.h"

static int failures;

#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAIL line %d: %s\n", __LINE__, #cond);                   \
      failures++;                                                      \
    }                                                                  \
  } while (0)

int main(void) {
  uint8_t buf[4];

  /* 0x01020304 must be stored as 04 03 02 01. */
  put_u32le(buf, 0x01020304u);
  CHECK(buf[0] == 0x04 && buf[1] == 0x03 && buf[2] == 0x02 && buf[3] == 0x01);

  /* Top bit set: catches a signed-shift mistake. */
  put_u32le(buf, 0xFFEEDDCCu);
  CHECK(buf[0] == 0xCC && buf[1] == 0xDD && buf[2] == 0xEE && buf[3] == 0xFF);

  put_u32le(buf, 0u);
  CHECK(buf[0] == 0 && buf[1] == 0 && buf[2] == 0 && buf[3] == 0);

  /* Reading fixed bytes. */
  const uint8_t in[4] = {0x78, 0x56, 0x34, 0x12};
  CHECK(get_u32le(in) == 0x12345678u);

  const uint8_t hi[4] = {0xFF, 0xFF, 0xFF, 0xFF};
  CHECK(get_u32le(hi) == 0xFFFFFFFFu);

  /* Round trip, including values with the top bit set. */
  const uint32_t vals[] = {0u, 1u, 255u, 256u, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu};
  for (size_t i = 0; i < sizeof vals / sizeof vals[0]; i++) {
    put_u32le(buf, vals[i]);
    CHECK(get_u32le(buf) == vals[i]);
  }

    /* u16 */
  uint8_t b2[2];
  put_u16le(b2, 0x0102);
  CHECK(b2[0] == 0x02 && b2[1] == 0x01);
  CHECK(get_u16le(b2) == 0x0102);
  const uint8_t h2[2] = {0xFF, 0xFF};
  CHECK(get_u16le(h2) == 0xFFFFu);

  /* u64 */
  uint8_t b8[8];
  put_u64le(b8, 0x0102030405060708ull);
  CHECK(b8[0] == 0x08 && b8[1] == 0x07 && b8[2] == 0x06 && b8[3] == 0x05 &&
        b8[4] == 0x04 && b8[5] == 0x03 && b8[6] == 0x02 && b8[7] == 0x01);
  CHECK(get_u64le(b8) == 0x0102030405060708ull);
  put_u64le(b8, 0xFFEEDDCCBBAA9988ull);
  CHECK(get_u64le(b8) == 0xFFEEDDCCBBAA9988ull);
  
  if (failures == 0) printf("endian: all tests passed\n");
  return failures != 0;
}
