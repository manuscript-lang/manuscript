/* base/sort.h: a stable merge sort of fixed-size elements by a comparator with an environment. */
#ifndef MS_BASE_SORT_H
#define MS_BASE_SORT_H

#include "base/safe.h"

/* Slices at most this long are insertion sorted by the merge sort, here and in the merge sort `sortgen` generates.
 * Measured on random Int and 24-byte records at 8 to 100000 elements: 8 to 24 are within noise of
 * each other; 4 is up to 35% slower on 8 elements and 32 up to 25% slower on 1000. */
enum { MS_SORT_INSERTION_MAX = 12 };

/* Compares two elements: negative when `a` sorts first. `env` is the caller's context. */
typedef int64_t (*MsSortCompare)(uint8_t *env, const uint8_t *a, const uint8_t *b);
/* Checked after each comparison when non-NULL; returning true stops the sort early while keeping every element
 * in `items` exactly once. */
typedef bool (*MsSortStop)(void);

/* Sorts `count` elements of `size` bytes at `items`, keeping equal elements in order. Uses `count * size`
 * bytes of scratch from the allocator. A comparator that is not a total order only gives a poor order; every
 * element is kept exactly once. */
void ms_sort(uint8_t *items, size_t count, size_t size, MsSortCompare compare, uint8_t *env);
/* Like `ms_sort`, stopping promptly when `stop` returns true and restoring every element to `items` exactly once. */
void ms_sort_checked(uint8_t *items, size_t count, size_t size, MsSortCompare compare, uint8_t *env, MsSortStop stop);

/* A comparator for elements that are MsSpan, in byte order. */
int64_t ms_sort_compare_spans(uint8_t *env, const uint8_t *a, const uint8_t *b);

#endif
