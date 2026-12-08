/* runtime/core/list.h: the list natives and shared index faults. */
#ifndef MS_RUNTIME_CORE_LIST_H
#define MS_RUNTIME_CORE_LIST_H

#include "abi/status.h"
#include "base/desc.h"
#include "base/map.h"
#include "base/safe.h"

/* Compares two elements: negative when `a` sorts first. `env` is the comparator closure. It is program code,
 * so it can fault or park; the sorts below are not leaf functions. */
typedef int64_t (*MsCompareFn)(uint8_t *env, const uint8_t *a, const uint8_t *b);

/* ms-sig: msrt_list_copy(v: *const VecVal, d: ElemDesc, out: *mut VecVal) @method=List.clone */
void msrt_list_copy(const MsList *v, const MsTypeDesc *d, MsList *out);
/* ms-sig: msrt_list_shadow(v: *const VecVal, d: ElemDesc, out: *mut VecVal) @end */
void msrt_list_shadow(const MsList *v, const MsTypeDesc *d, MsList *out);
/* ms-sig: msrt_list_free_raw(v: *mut VecVal) @end */
void msrt_list_free_raw(MsList *v);
/* ms-sig: msrt_list_sort_commit(v: *mut VecVal, items: *mut VecVal, d: ElemDesc) @end */
void msrt_list_sort_commit(MsList *v, MsList *items, const MsTypeDesc *d);
/* ms-sig: msrt_list_length(v: *const VecVal) -> i64 @end */
/* ms-op: msrt_list_length list_len */
int64_t msrt_list_length(const MsList *v);
/* ms-sig: msrt_list_is_empty(v: *const VecVal) -> u8 @end */
/* ms-op: msrt_list_is_empty list_is_empty */
uint8_t msrt_list_is_empty(const MsList *v);
/* ms-sig: msrt_list_append(v: *mut VecVal, d: ElemDesc, e: *const u8) @op=list.push
 * @inline=list_append */
void msrt_list_append(MsList *v, const MsTypeDesc *d, const uint8_t *e);
void msrt_list_prepend(MsList *v, const MsTypeDesc *d, const uint8_t *e);
/* ms-sig: msrt_list_insert(v: *mut VecVal, d: ElemDesc, index: i64, e: *const u8) @keeps @checks=msrt_list_check_insert @end */
void msrt_list_insert(MsList *v, const MsTypeDesc *d, int64_t index, const uint8_t *e);
/* ms-sig: msrt_list_pop(v: *mut VecVal, d: ElemDesc, out: *mut u8) -> u8 @inline=list_pop @end */
uint8_t msrt_list_pop(MsList *v, const MsTypeDesc *d, uint8_t *out);
/* ms-sig: msrt_list_set(v: *mut VecVal, d: ElemDesc, index: i64, e: *const u8) @keeps @checks=msrt_list_check_set @inline=list_set */
void msrt_list_set(MsList *v, const MsTypeDesc *d, int64_t index, const uint8_t *e);
/* ms-sig: msrt_list_replace(v: *mut VecVal, d: ElemDesc, index: i64, e: *mut u8, out: *mut u8)
 * @keeps @checks=msrt_list_check_replace @inline=list_set @end */
void msrt_list_replace(MsList *v, const MsTypeDesc *d, int64_t index, uint8_t *e, uint8_t *out);
/* ms-sig: msrt_list_remove_take(v: *mut VecVal, d: ElemDesc, index: i64, out: *mut VecVal) @keeps */
void msrt_list_remove_take(MsList *v, const MsTypeDesc *d, int64_t index, MsList *taken);
/* ms-sig: msrt_list_swap(v: *mut VecVal, d: ElemDesc, i: i64, j: i64) @keeps @inline=list_swap @end */
void msrt_list_swap(MsList *v, const MsTypeDesc *d, int64_t i, int64_t j);
void msrt_list_remove(MsList *v, const MsTypeDesc *d, int64_t index);
void msrt_list_reverse(MsList *v, const MsTypeDesc *d);
/* ms-sig: msrt_list_splice(v: *mut VecVal, d: ElemDesc, start: i64, count: i64, replacement: *mut VecVal)
 * @keeps @checks=msrt_list_check_splice @end */
void msrt_list_splice(MsList *v, const MsTypeDesc *d, int64_t start, int64_t count, MsList *replacement);
/* ms-sig: msrt_list_splice_take(v: *mut VecVal, d: ElemDesc, start: i64, count: i64, replacement: *mut VecVal,
 * out: *mut VecVal) @keeps @checks=msrt_list_check_splice */
void msrt_list_splice_take(MsList *v, const MsTypeDesc *d, int64_t start, int64_t count, MsList *replacement,
                           MsList *taken);
void msrt_list_drain(MsList *v, const MsTypeDesc *d, int64_t start, int64_t end, MsList *out);
void msrt_list_truncate(MsList *v, const MsTypeDesc *d, int64_t length);
/* ms-sig: msrt_list_fill(v: *mut VecVal, d: ElemDesc, value: *mut u8, start: i64, end: i64)
 * @keeps @checks=msrt_list_check_fill @end */
void msrt_list_fill(MsList *v, const MsTypeDesc *d, uint8_t *value, int64_t start, int64_t end);

void msrt_list_check_set(int64_t length, int64_t index);
void msrt_list_check_replace(int64_t length, int64_t index);
void msrt_list_check_insert(int64_t length, int64_t index);
void msrt_list_check_fill(int64_t length, int64_t start, int64_t end);
void msrt_list_check_splice(int64_t length, int64_t start, int64_t count);

void msrt_list_copy_within(MsList *v, const MsTypeDesc *d, int64_t target, int64_t start, int64_t end);
/* ms-sig: msrt_list_slice(v: *const VecVal, d: ElemDesc, start: i64, end: i64, out: *mut VecVal, err:
 * ErrSlot) -> u8 @end */
uint8_t msrt_list_slice(const MsList *v, const MsTypeDesc *d, int64_t start, int64_t end, MsList *out,
                        MsString *err);
/* ms-sig: msrt_list_slice_view(v: *const VecVal, d: ElemDesc, start: i64, end: i64, out: *mut VecVal, err:
 * ErrSlot) -> u8 @borrows @end */
uint8_t msrt_list_slice_view(const MsList *v, const MsTypeDesc *d, int64_t start, int64_t end, MsList *out,
                             MsString *err);
void msrt_list_concat(const MsList *a, const MsTypeDesc *d, const MsList *b, MsList *out);
void msrt_list_repeated(const MsList *v, const MsTypeDesc *d, int64_t count, MsList *out);
void msrt_list_extend(MsList *v, const MsTypeDesc *d, const MsList *other);
/* ms-sig: msrt_list_distinct(v: *const VecVal, d: ElemDesc, out: *mut VecVal) @end */
void msrt_list_distinct(const MsList *v, const MsTypeDesc *d, MsList *out);
/* ms-sig: msrt_list_join_fast(v: *const VecVal, d: ElemDesc, sep: *const StrVal, out: *mut StrVal) -> u8
 * */
uint8_t msrt_list_join_fast(const MsList *v, const MsTypeDesc *d, const MsString *sep, MsString *out);
/* ms-sig: msrt_list_sort_in_place(v: *mut VecVal, d: ElemDesc, cmp: CmpFn, env: *mut u8) @method=List.sort */
void msrt_list_sort_in_place(MsList *v, const MsTypeDesc *d, MsCompareFn cmp, uint8_t *env);
/* ms-sig: msrt_list_sort_ints(v: *mut VecVal, desc: i64) @end */
void msrt_list_sort_ints(MsList *v, int64_t desc);
/* ms-sig: msrt_list_sorted(v: *const VecVal, d: ElemDesc, cmp: CmpFn, env: *mut u8, out: *mut VecVal)
 * */
void msrt_list_sorted(const MsList *v, const MsTypeDesc *d, MsCompareFn cmp, uint8_t *env, MsList *out);
/* ms-sig: msrt_list_sorted_by_difference(v: *const VecVal, d: ElemDesc, cmp: CmpFn, env: *mut u8, desc: i64,
 * out: *mut VecVal) */
void msrt_list_sorted_by_difference(const MsList *v, const MsTypeDesc *d, MsCompareFn cmp, uint8_t *env,
                                    int64_t desc, MsList *out);

/* ms-sig: msrt_post_destructure(names: i64, elements: i64) -> void @end */
void msrt_post_destructure(int64_t names, int64_t elements);

void msrt_post_index(int64_t index, int64_t length);
void msrt_post_list_index(int64_t operation, int64_t index, int64_t length);
void msrt_post_collection_index(const char *operation, int64_t length, int64_t index);

#endif
