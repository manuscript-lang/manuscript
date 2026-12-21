/* compiler/project/effects.c: canonical standard-library effect vocabulary and pattern validation/matching. */
#include "compiler/project/effects.h"

#include <stddef.h>

#include "base/chars.h"

static const char *const CANONICAL_STD_EFFECTS[] = {
    "std.clock.read",
    "std.clock.sleep",
    "std.console.info",
    "std.console.read",
    "std.console.write",
    "std.env.read",
    "std.env.write",
    "std.fs.delete",
    "std.fs.read",
    "std.fs.write",
    "std.net.connect",
    "std.net.dns",
    "std.net.listen",
    "std.process.read",
    "std.process.run",
    "std.process.signal",
    "std.process.write",
    "std.random.read",
    "std.system.read",
};

static bool is_segment_byte(uint8_t c) { return ms_ascii_is_alnum(c) || c == '_' || c == '-'; }

static bool valid_segment(MsSpan seg) {
  if (seg.len == 0) return false;
  for (size_t i = 0; i < seg.len; i++) {
    if (!is_segment_byte((uint8_t)seg.ptr[i])) return false;
  }
  return true;
}

bool ms_effect_valid_name(MsSpan name) {
  if (name.len == 0) return false;
  size_t start = 0;
  for (size_t i = 0; i <= name.len; i++) {
    if (i == name.len || name.ptr[i] == '.') {
      if (!valid_segment(ms_span_of(name.ptr + start, i - start))) return false;
      start = i + 1;
    }
  }
  return true;
}

bool ms_effect_valid_pattern(MsSpan pattern) {
  if (ms_span_is_text(pattern, "*")) return true;
  if (ms_span_ends_with_text(pattern, ".*")) {
    return ms_effect_valid_name(ms_span_of(pattern.ptr, pattern.len - 2));
  }
  if (ms_span_starts_with_text(pattern, "*.")) {
    return valid_segment(ms_span_of(pattern.ptr + 2, pattern.len - 2));
  }
  return ms_effect_valid_name(pattern);
}

bool ms_effect_matches(MsSpan pattern, MsSpan effect) {
  if (ms_span_is_text(pattern, "*")) return true;
  if (ms_span_ends_with_text(pattern, ".*")) {
    const MsSpan prefix = ms_span_of(pattern.ptr, pattern.len - 2);
    return ms_span_starts_with(effect, prefix) && effect.len > prefix.len && effect.ptr[prefix.len] == '.';
  }
  if (ms_span_starts_with_text(pattern, "*.")) {
    const MsSpan suffix = ms_span_of(pattern.ptr + 2, pattern.len - 2);
    size_t dot = effect.len;
    while (dot > 0 && effect.ptr[dot - 1] != '.') dot--;
    return dot > 0 && ms_span_equal(ms_span_of(effect.ptr + dot, effect.len - dot), suffix);
  }
  return ms_span_equal(pattern, effect);
}

bool ms_effect_pattern_covers(MsSpan broad, MsSpan narrow) {
  if (ms_span_is_text(broad, "*") || ms_span_equal(broad, narrow)) return true;
  if (ms_span_ends_with_text(broad, ".*")) {
    const MsSpan prefix = ms_span_of(broad.ptr, broad.len - 2);
    return ms_span_starts_with(narrow, prefix) && narrow.len > prefix.len && narrow.ptr[prefix.len] == '.';
  }
  return ms_span_starts_with_text(broad, "*.") && !ms_span_has_byte(narrow, '*') && ms_effect_matches(broad, narrow);
}

bool ms_effect_is_canonical(MsSpan effect) {
  if (ms_span_is_text(effect, "ffi")) return true;
  for (size_t i = 0; i < sizeof CANONICAL_STD_EFFECTS / sizeof CANONICAL_STD_EFFECTS[0]; i++) {
    if (ms_span_is_text(effect, CANONICAL_STD_EFFECTS[i])) return true;
  }
  return false;
}

bool ms_effect_std_pattern_known(MsSpan pattern) {
  if (!ms_span_starts_with_text(pattern, "std.")) return true;
  for (size_t i = 0; i < sizeof CANONICAL_STD_EFFECTS / sizeof CANONICAL_STD_EFFECTS[0]; i++) {
    if (ms_effect_matches(pattern, ms_span_of_text(CANONICAL_STD_EFFECTS[i]))) return true;
  }
  return false;
}
