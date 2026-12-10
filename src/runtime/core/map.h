/* runtime/core/map.h: the map, set, and slot natives. */
#ifndef MS_RUNTIME_CORE_MAP_H
#define MS_RUNTIME_CORE_MAP_H

#include "base/desc.h"
#include "base/map.h"

void msrt_slot_drop(const MsTypeDesc *d, uint8_t *slot);
void msrt_slot_copy(const MsTypeDesc *d, const uint8_t *src, uint8_t *dst);
uint8_t msrt_slot_eq(const MsTypeDesc *d, const uint8_t *a, const uint8_t *b);
int64_t msrt_slot_hash(const MsTypeDesc *d, const uint8_t *slot);
int64_t msrt_hash_combine(int64_t a, int64_t b);

void msrt_map_new(MsMap *out);
void msrt_map_stamp(MsMap *m, const MsTypeDesc *kd);
void msrt_map_drop(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd);
void msrt_map_reserve(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, int64_t n);
void msrt_map_clear(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd);
int64_t msrt_map_slot_count(const MsMap *m);
uint8_t msrt_map_entry_ptrs(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, int64_t i,
                            const uint8_t **key_out, const uint8_t **val_out);

void msrt_map_add(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, uint8_t *key, uint8_t *val);
typedef void (*MsUpdateFn)(uint8_t *env, uint8_t *slot);
void msrt_map_update(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key, uint8_t *initial,
                     MsUpdateFn step, uint8_t *env);
void msrt_map_remove(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key);

uint8_t msrt_map_contains(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key);
const uint8_t *msrt_map_get_ptr(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key);
uint8_t msrt_map_get(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key, uint8_t *out);

uint64_t msrt_map_slots(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd);
/* The address of the key or value of the entry in `slot`, through `out`: 0 when that entry was removed. */
uint8_t msrt_map_key_at(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, uint64_t slot, const uint8_t **out);
uint8_t msrt_map_value_at(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, uint64_t slot, const uint8_t **out);
void msrt_map_keys(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, MsList *out);

uint8_t msrt_set_contains(const MsMap *m, const MsTypeDesc *kd, const uint8_t *key);
void msrt_set_add_copy(MsMap *m, const MsTypeDesc *kd, const uint8_t *key);

#endif
