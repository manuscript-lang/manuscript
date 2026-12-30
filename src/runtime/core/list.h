/* runtime/core/list.h: shared index faults and Bytes natives. */
#ifndef MS_RUNTIME_CORE_LIST_H
#define MS_RUNTIME_CORE_LIST_H

#include "abi/status.h"
#include "base/bytes.h"
#include "base/desc.h"
#include "base/map.h"
#include "base/safe.h"
#include "base/string.h"

void msrt_post_index(int64_t index, int64_t length);

void msrt_slot_drop(const MsTypeDesc *d, uint8_t *slot);
void msrt_slot_copy(const MsTypeDesc *d, const uint8_t *src, uint8_t *dst);
uint8_t msrt_slot_eq(const MsTypeDesc *d, const uint8_t *a, const uint8_t *b);
int64_t msrt_slot_hash(const MsTypeDesc *d, const uint8_t *slot);
int64_t msrt_hash_combine(int64_t a, int64_t b);

void msrt_bytes_copy(const MsList *b, MsList *out);
/* A view of all of `b`: it owns nothing, and `b` must outlive it. */
void msrt_bytes_borrow(const MsList *b, MsList *out);
int64_t msrt_bytes_hash(const MsList *b);
uint8_t msrt_bytes_index_of_byte(const MsList *b, int64_t value, int64_t start, int64_t *out);
void msrt_bytes_concat(const MsList *a, const MsList *b, MsList *out);
void msrt_bytes_concat_grow(MsList *a, const MsList *b, MsList *out);
void msrt_bytes_from_ints(const MsList *values, MsList *out);
uint8_t msrt_bytes_decode_utf8_take(MsList *b, MsString *out);

#endif
