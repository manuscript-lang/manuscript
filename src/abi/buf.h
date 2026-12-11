/* abi/buf.h: a buffer a native hands to Manuscript. The memory comes from ms_alloc, so Manuscript adopts it as the
 * storage of a `Bytes` (`msrt_bytes_adopt`) without a copy; the native keeps no claim on it afterwards. */
#ifndef MS_ABI_BUF_H
#define MS_ABI_BUF_H

#include <stdint.h>

typedef struct MsBuf {
  uint8_t *ptr;
  uint64_t len, cap;
} MsBuf;

#endif
