/* cli/link_manifest.c: see link_manifest.h. */
#include "cli/link_manifest.h"

#include "base/alloc.h"

#define MANIFEST_MAGIC "MSLK1 "

void ms_link_manifest_format(const MsObjectKey *keys, uint32_t count, MsStrBuild *out) {
  ms_strbuild_append_text(out, MANIFEST_MAGIC);
  ms_strbuild_printf(out, "%u\n", (unsigned)count);
  for (uint32_t i = 0; i < count; i++) {
    ms_strbuild_append(out, ms_span_of(keys[i], MS_CACHE_KEY_LEN));
    ms_strbuild_append_byte(out, '\n');
  }
}

static bool is_hex(uint8_t byte) {
  return (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f');
}

bool ms_link_manifest_parse(MsSpan text, MsObjectKey **keys, uint32_t *count) {
  const size_t magic = sizeof MANIFEST_MAGIC - 1;
  if (text.len <= magic || !ms_span_starts_with_text(text, MANIFEST_MAGIC)) {
    return false;
  }
  size_t at = magic;
  uint64_t declared = 0;
  while (at < text.len && text.ptr[at] >= '0' && text.ptr[at] <= '9' && declared < UINT32_MAX) {
    declared = declared * 10 + (uint64_t)(text.ptr[at++] - '0');
  }
  const size_t line = (size_t)MS_CACHE_KEY_LEN + 1;
  if (declared == 0 || declared >= UINT32_MAX || at >= text.len || text.ptr[at] != '\n' ||
      text.len - (at + 1) != declared * line) {
    return false;
  }
  at++;
  MsObjectKey *found = ms_alloc((size_t)declared * sizeof *found);
  for (uint64_t i = 0; i < declared; i++, at += line) {
    for (size_t j = 0; j < MS_CACHE_KEY_LEN; j++) {
      if (!is_hex(text.ptr[at + j])) {
        ms_free(found);
        return false;
      }
    }
    if (text.ptr[at + MS_CACHE_KEY_LEN] != '\n') {
      ms_free(found);
      return false;
    }
    __builtin_memcpy(found[i], text.ptr + at, MS_CACHE_KEY_LEN);
  }
  *keys = found;
  *count = (uint32_t)declared;
  return true;
}
