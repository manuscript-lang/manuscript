/* base/index.h: Manuscript's index rules, shared by lists and bytes. An index is a position from 0 up to the
 * length; a negative one is out of range (write `xs[xs.length() - 1]` for the last element). Each resolver is one
 * unsigned comparison and returns false when the result is out of range, leaving its outputs alone. */
#ifndef MS_BASE_INDEX_H
#define MS_BASE_INDEX_H

#include "base/safe.h"

/* Whether `index` names an element of `length`. */
MS_NODISCARD static inline bool ms_index_inside(size_t length, int64_t index) {
  return (uint64_t)index < (uint64_t)length;
}

/* Resolves `index` against `length` to a position below `length`. */
MS_NODISCARD MS_NONNULL static inline bool ms_resolve_index(size_t length, int64_t index, size_t *out) {
  if (!ms_index_inside(length, index)) {
    return false;
  }
  *out = (size_t)index;
  return true;
}

/* Resolves `index` to a position up to and including `length` (the place after the last element). */
MS_NODISCARD MS_NONNULL static inline bool ms_resolve_insert_index(size_t length, int64_t index,
                                                                   size_t *out) {
  if ((uint64_t)index > (uint64_t)length) {
    return false;
  }
  *out = (size_t)index;
  return true;
}

/* Resolves the bounds start..end of a slice against `length`: 0 <= start <= end <= length. */
MS_NODISCARD MS_NONNULL static inline bool ms_resolve_bounds(size_t length, int64_t start, int64_t end,
                                                             size_t *from, size_t *to) {
  if (start < 0 || end < start || (uint64_t)end > (uint64_t)length) {
    return false;
  }
  *from = (size_t)start;
  *to = (size_t)end;
  return true;
}

#endif
