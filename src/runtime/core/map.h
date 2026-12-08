/* runtime/core/map.h: the map and set natives. Every function takes the address of the map value, the
 * descriptor of its key type and (for a map) of its value type; a set passes NULL for the value type. A map
 * keeps the key descriptor of the module that created it (`MsMap.desc`), so `kd` only serves a map that was
 * made without one. A function that stores a key or value takes ownership of the slot it is given; a name
 * ending in `_borrowed` borrows the key. The table itself is base/map.h. */
#ifndef MS_RUNTIME_CORE_MAP_H
#define MS_RUNTIME_CORE_MAP_H

#include "base/map.h"

/* ms-repr: Map collection */
/* ms-repr: Set collection */

void msrt_map_new(MsMap *out);
void msrt_map_stamp(MsMap *m, const MsTypeDesc *kd);
void msrt_map_drop(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd);
void msrt_map_reserve(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, int64_t n);
void msrt_map_clear(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd);
int64_t msrt_map_length(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd);
int64_t msrt_map_slot_count(const MsMap *m);
uint8_t msrt_map_entry_ptrs(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, int64_t i,
                            const uint8_t **key_out, const uint8_t **val_out);

void msrt_map_add(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, uint8_t *key, uint8_t *val);
void msrt_map_add_default(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, uint8_t *key, uint8_t *val);
/* Replaces the value in a map slot: the generated `update.step` thunk of an `update` call, run with the closure. */
typedef void (*MsUpdateFn)(uint8_t *env, uint8_t *slot);
/* ms-sig: msrt_map_update(m: *mut MapVal, kd: KeyDesc, vd: ValDesc, key: *const u8, initial: *mut u8, step: CmpFn, env: *mut u8) @method=Map.update */
void msrt_map_update(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key, uint8_t *initial,
                     MsUpdateFn step, uint8_t *env);
void msrt_map_remove(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key);
void msrt_map_remove_take(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key, MsList *taken);
void msrt_map_add_take(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, uint8_t *key, uint8_t *val,
                       MsList *taken);
void msrt_map_clear_take(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, MsList *taken);
void msrt_map_merge(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const MsMap *other);

uint8_t msrt_map_contains(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key);
const uint8_t *msrt_map_get_ptr(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd,
                                const uint8_t *key);
uint8_t msrt_map_get(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key,
                     uint8_t *out);

void msrt_map_keys(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, MsList *out);
void msrt_map_values(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, MsList *out);

void msrt_set_add(MsMap *m, const MsTypeDesc *kd, uint8_t *key);
int64_t msrt_set_length(const MsMap *m, const MsTypeDesc *kd);
uint8_t msrt_set_contains(const MsMap *m, const MsTypeDesc *kd, const uint8_t *key);
void msrt_set_remove(MsMap *m, const MsTypeDesc *kd, const uint8_t *key);
void msrt_set_clear(MsMap *m, const MsTypeDesc *kd);
void msrt_set_reserve(MsMap *m, const MsTypeDesc *kd, int64_t n);
void msrt_set_values(const MsMap *m, const MsTypeDesc *kd, MsList *out);
void msrt_set_add_copy(MsMap *m, const MsTypeDesc *kd, const uint8_t *key);
void msrt_set_union(const MsMap *a, const MsTypeDesc *kd, const MsMap *b, MsMap *out);
void msrt_set_intersection(const MsMap *a, const MsTypeDesc *kd, const MsMap *b, MsMap *out);
void msrt_set_difference(const MsMap *a, const MsTypeDesc *kd, const MsMap *b, MsMap *out);
void msrt_set_symmetric_difference(const MsMap *a, const MsTypeDesc *kd, const MsMap *b, MsMap *out);
uint8_t msrt_set_is_subset_of(const MsMap *a, const MsTypeDesc *kd, const MsMap *b);
uint8_t msrt_set_is_superset_of(const MsMap *a, const MsTypeDesc *kd, const MsMap *b);
uint8_t msrt_set_is_disjoint_from(const MsMap *a, const MsTypeDesc *kd, const MsMap *b);

#endif
