/* compiler/mir/mir_types.c: the MIR type table and the opcode table.
 *
 * A type is identified by its fields (kind, id, element, name, owned bits, arguments). They are packed into
 * a byte key and interned in an MsNames, so equal types are equal ids and the table needs no hash code of its
 * own. The void type is the empty key and so is id 0. Argument arrays are copied into the module arena. */
#include "compiler/mir/mir.h"

#include "base/hash.h"

const MirOpInfo mir_op_info[MOP_COUNT] = {
#define MIR_OP(id, name, imm, res, fx) [MOP_##id] = {name, imm, res, fx},
#include "compiler/mir/mir_ops.def"
#undef MIR_OP
};

enum { KEY_HEADER_BYTES = 28, KEY_INLINE_ARGS = 16 };

static void put32(uint8_t *at, uint32_t value) {
  __builtin_memcpy(at, &value, sizeof value);
}

/* Packs `data` into `key` (KEY_HEADER_BYTES plus four bytes per argument) and returns its length. */
static size_t pack_key(const MirTyData *data, uint8_t *key) {
  if (data->kind == MK_VOID) {
    return 0;
  }
  key[0] = data->kind;
  key[1] = data->obj_class;
  key[2] = data->ret_borrowed ? 1 : 0;
  key[3] = 0;
  put32(key + 4, data->id);
  put32(key + 8, data->elem);
  put32(key + 12, data->name);
  put32(key + 16, (uint32_t)data->owned);
  put32(key + 20, (uint32_t)(data->owned >> 32));
  put32(key + 24, data->nargs);
  for (uint32_t index = 0; index < data->nargs; index++) {
    put32(key + KEY_HEADER_BYTES + (size_t)index * 4, data->args[index]);
  }
  return KEY_HEADER_BYTES + (size_t)data->nargs * 4;
}

typedef bool (*KeyVisit)(void *state, MsSpan key);

/* Packs `data` into a stack buffer, or a heap one when it has many arguments, and hands the key to `visit`. */
static bool with_key(const MirTyData *data, KeyVisit visit, void *state) {
  uint8_t inline_key[KEY_HEADER_BYTES + KEY_INLINE_ARGS * 4];
  if (data->nargs <= KEY_INLINE_ARGS) {
    return visit(state, ms_span_of(inline_key, pack_key(data, inline_key)));
  }
  MsList heap = {0};
  uint8_t *key = ms_list_extend(&heap, 1, KEY_HEADER_BYTES + (size_t)data->nargs * 4);
  const bool result = visit(state, ms_span_of(key, pack_key(data, key)));
  ms_list_free(&heap);
  return result;
}

typedef struct InternState {
  MirModule *module;
  const MirTyData *data;
  MirTy result;
} InternState;

static uint8_t initial_drop_cache(uint8_t kind) {
  switch ((MirTyKind)kind) {
  case MK_VOID: case MK_BOOL: case MK_INT: case MK_INT8: case MK_INT16: case MK_INT32:
  case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64: case MK_FLOAT: case MK_FLOAT32:
  case MK_PTR:
    return 1;
  case MK_STR: case MK_BYTES: case MK_LIST: case MK_OBJ: case MK_FN: case MK_IFACE:
    return 2;
  case MK_OPT: case MK_TYPE: case MK_ALT:
    return 0;
  }
  return 2;
}

static bool intern_visit(void *state, MsSpan key) {
  InternState *intern = state;
  MirTyTable *table = &intern->module->types;
  const MsName id = ms_names_intern(&table->keys, key);
  if (id == table->kinds.len) {
    MirTyData *copy = MS_ARENA_NEW(&intern->module->arena, MirTyData);
    *copy = *intern->data;
    atomic_init(&copy->drop_cache, initial_drop_cache(copy->kind));
    if (copy->nargs != 0) {
      MirTy *args = MS_ARENA_NEW_ARRAY(&intern->module->arena, MirTy, copy->nargs);
      __builtin_memcpy(args, copy->args, sizeof(MirTy) * copy->nargs);
      copy->args = args;
    }
    mir_tydata_list_push(&table->kinds, copy);
  }
  intern->result = id;
  return true;
}

MirTy mir_ty_intern(MirModule *module, const MirTyData *data) {
  InternState state = {.module = module, .data = data, .result = 0};
  (void)with_key(data, intern_visit, &state);
  return state.result;
}

typedef struct FindState {
  const MirModule *module;
  MirTy result;
} FindState;

static bool find_visit(void *state, MsSpan key) {
  FindState *find = state;
  MsName id = 0;
  if (!ms_names_find(&find->module->types.keys, key, &id)) {
    return false;
  }
  find->result = id;
  return true;
}

bool mir_ty_find(const MirModule *module, const MirTyData *data, MirTy *out) {
  FindState state = {.module = module, .result = 0};
  if (!with_key(data, find_visit, &state)) {
    return false;
  }
  *out = state.result;
  return true;
}

MirTy mir_ty_list(MirModule *module, MirTy elem) {
  const MirTyData data = {.kind = MK_LIST, .elem = elem};
  return mir_ty_intern(module, &data);
}

MirTy mir_ty_opt(MirModule *module, MirTy elem) {
  const MirTyData data = {.kind = MK_OPT, .elem = elem};
  return mir_ty_intern(module, &data);
}

MirTy mir_ty_type(MirModule *module, uint32_t id) {
  const MirTyData data = {.kind = MK_TYPE, .id = id};
  return mir_ty_intern(module, &data);
}

MirTy mir_ty_alt(MirModule *module, uint32_t id) {
  const MirTyData data = {.kind = MK_ALT, .id = id};
  return mir_ty_intern(module, &data);
}

MirTy mir_ty_iface(MirModule *module, uint32_t id) {
  const MirTyData data = {.kind = MK_IFACE, .id = id};
  return mir_ty_intern(module, &data);
}

MirTy mir_ty_obj(MirModule *module, MirObjClass obj_class, MsName name, const MirTy *args, uint32_t nargs) {
  const MirTyData data = {
      .kind = MK_OBJ, .obj_class = (uint8_t)obj_class, .name = name, .args = args, .nargs = nargs};
  return mir_ty_intern(module, &data);
}

MirTy mir_ty_fn(MirModule *module, const MirTy *params, uint32_t count, MirTy ret, uint64_t owned, bool ret_borrowed) {
  const MirTyData data = {.kind = MK_FN, .ret_borrowed = ret_borrowed, .elem = ret, .args = params,
                          .nargs = count, .owned = owned};
  return mir_ty_intern(module, &data);
}

enum { DROP_SEEN_INLINE = 32 };

typedef struct DropSeen {
  MirTy inline_buf[DROP_SEEN_INLINE];
  MirTyList spill;
  size_t len;
} DropSeen;

static bool seen_contains(const DropSeen *seen, MirTy type) {
  const size_t inline_len = seen->len < DROP_SEEN_INLINE ? seen->len : DROP_SEEN_INLINE;
  for (size_t i = 0; i < inline_len; i++) {
    if (seen->inline_buf[i] == type) {
      return true;
    }
  }
  for (size_t i = 0; i < seen->spill.len; i++) {
    if (seen->spill.ptr[i] == type) {
      return true;
    }
  }
  return false;
}

static void seen_push(DropSeen *seen, MirTy type) {
  if (seen->len < DROP_SEEN_INLINE) {
    seen->inline_buf[seen->len++] = type;
  } else {
    mir_tylist_push(&seen->spill, type);
    seen->len++;
  }
}

static void seen_pop(DropSeen *seen) {
  seen->len--;
  if (seen->len >= DROP_SEEN_INLINE) {
    mir_tylist_truncate(&seen->spill, seen->spill.len - 1);
  }
}

static bool needs_drop_in(const MirModule *module, MirTy type, DropSeen *seen);

static bool fields_need_drop(const MirModule *module, const MirField *fields, uint32_t count, DropSeen *seen) {
  for (uint32_t index = 0; index < count; index++) {
    if (fields[index].borrowed) {
      continue;
    }
    if (needs_drop_in(module, fields[index].ty, seen)) {
      return true;
    }
  }
  return false;
}

static bool alt_needs_drop(const MirModule *module, const MirAltDef *alt, DropSeen *seen) {
  for (uint32_t index = 0; index < alt->ncases; index++) {
    if (mir_owns(alt->borrowed, index)) {
      continue;
    }
    if (fields_need_drop(module, alt->cases[index].fields, alt->cases[index].nfields, seen)) {
      return true;
    }
  }
  return false;
}

/* A declaration met again while walking itself holds a pointer back to itself, which is owned. */
static bool declaration_needs_drop(const MirModule *module, MirTy type, DropSeen *seen) {
  type = mir_ty_unscoped(type);
  if (seen_contains(seen, type)) {
    return true;
  }
  MirTyData *data = module->types.kinds.ptr[type];
  seen_push(seen, type);
  const bool result = data->kind == MK_TYPE
                          ? fields_need_drop(module, module->type_defs.ptr[data->id].fields,
                                             module->type_defs.ptr[data->id].nfields, seen)
                          : alt_needs_drop(module, &module->alts.ptr[data->id], seen);
  seen_pop(seen);
  if (module->drops_cached) {
    atomic_store_explicit(&data->drop_cache, result ? 2 : 1, memory_order_relaxed);
  }
  return result;
}

static bool needs_drop_in(const MirModule *module, MirTy type, DropSeen *seen) {
  MirTyData *data = module->types.kinds.ptr[mir_ty_unscoped(type)];
  const uint8_t cached = atomic_load_explicit(&data->drop_cache, memory_order_relaxed);
  if (cached != 0) {
    return cached == 2;
  }
  if (data->kind == MK_OPT) {
    const bool result = needs_drop_in(module, data->elem, seen);
    if (module->drops_cached) {
      atomic_store_explicit(&data->drop_cache, result ? 2 : 1, memory_order_relaxed);
    }
    return result;
  }
  return declaration_needs_drop(module, type, seen);
}

bool mir_needs_drop(const MirModule *module, MirTy type) {
  MirTyData *data = module->types.kinds.ptr[mir_ty_unscoped(type)];
  const uint8_t cached = atomic_load_explicit(&data->drop_cache, memory_order_relaxed);
  if (cached != 0) {
    return cached == 2;
  }
  DropSeen seen = {0};
  const bool result = needs_drop_in(module, type, &seen);
  if (seen.spill.ptr != NULL) {
    mir_tylist_free(&seen.spill);
  }
  return result;
}
