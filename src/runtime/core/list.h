/* runtime/core/list.h: shared index faults and Bytes natives. */
#ifndef MS_RUNTIME_CORE_LIST_H
#define MS_RUNTIME_CORE_LIST_H

#include "abi/status.h"
#include "base/bytes.h"
#include "base/desc.h"
#include "base/map.h"
#include "base/safe.h"
#include "base/string.h"

void msrt_post_destructure(int64_t names, int64_t elements);
void msrt_post_index(int64_t index, int64_t length);

void msrt_bytes_copy(const MsList *b, MsList *out);
/* A view of all of `b`: it owns nothing, and `b` must outlive it. */
void msrt_bytes_borrow(const MsList *b, MsList *out);
int64_t msrt_bytes_hash(const MsList *b);
uint8_t msrt_bytes_index_of_byte(const MsList *b, int64_t value, int64_t start, int64_t *out);
void msrt_bytes_concat(const MsList *a, const MsList *b, MsList *out);
void msrt_bytes_concat_grow(MsList *a, const MsList *b, MsList *out);
void msrt_bytes_from_ints(const MsList *values, MsList *out);
uint8_t msrt_bytes_read_word(const MsList *b, int64_t at, int64_t width, uint8_t little, int64_t *out);
uint8_t msrt_bytes_decode_utf8_take(MsList *b, MsString *out);

#endif
