/* tests/test_crc32c.c: CRC32C against published test values. */
#include <stdio.h>
#include <string.h>

#include "codec/crc32c.h"

static int failures;

#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAIL line %d: %s\n", __LINE__, #cond);                   \
      failures++;                                                      \
    }                                                                  \
  } while (0)

int main(void) {
  /* The standard check value for CRC32C. */
  const char *s = "123456789";
  CHECK(crc32c_extend(0, (const uint8_t *)s, strlen(s)) == 0xE3069283u);

  /* Empty input gives 0. */
  CHECK(crc32c_extend(0, (const uint8_t *)"", 0) == 0u);

  /* Test values from RFC 3720 (iSCSI), appendix B.4, 32 bytes each. */
  uint8_t buf[32];
  memset(buf, 0x00, sizeof buf);
  CHECK(crc32c_extend(0, buf, sizeof buf) == 0x8A9136AAu);

  memset(buf, 0xFF, sizeof buf);
  CHECK(crc32c_extend(0, buf, sizeof buf) == 0x62A8AB43u);

  for (int i = 0; i < 32; i++) buf[i] = (uint8_t)i;
  CHECK(crc32c_extend(0, buf, sizeof buf) == 0x46DD794Eu);

  for (int i = 0; i < 32; i++) buf[i] = (uint8_t)(31 - i);
  CHECK(crc32c_extend(0, buf, sizeof buf) == 0x113FDB5Cu);

  /* Chaining: two pieces in turn equal one CRC over both, at every split. */
  const uint8_t *d = (const uint8_t *)s;
  uint32_t whole = crc32c_extend(0, d, 9);
  for (size_t k = 0; k <= 9; k++) {
    uint32_t part = crc32c_extend(0, d, k);
    part = crc32c_extend(part, d + k, 9 - k);
    CHECK(part == whole);
  }

  if (failures == 0) printf("crc32c: all tests passed\n");
  return failures != 0;
}
