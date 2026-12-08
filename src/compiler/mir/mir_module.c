/* compiler/mir/mir_module.c: MIR modules, functions, declarations, types, and opcode tables. */
#include "compiler/mir/mir.h"
#include "compiler/mir/mir_analysis.h"

#include "base/fatal.h"
#include "base/hash.h"

const MirOpInfo mir_op_info[MOP_COUNT] = {
#define MIR_OP(id, name, imm, res, fx) [MOP_##id] = {name, imm, res, fx},
#include "compiler/mir/mir_ops.def"
#undef MIR_OP
};

static const MirTyKind builtin_kinds[MIR_BUILTIN_TYPES] = {
    MK_VOID,  MK_BOOL,   MK_INT,    MK_FLOAT,  MK_STR,    MK_BYTES,  MK_PTR,   MK_INT8,
    MK_INT16, MK_INT32,  MK_FLOAT32, MK_UINT8, MK_UINT16, MK_UINT32, MK_UINT64};

void mir_module_init(MirModule *module) {
  *module = (MirModule){0};
  module->arena = ms_arena_new();
  ms_names_init(&module->names);
  ms_names_init(&module->strings);
  ms_names_init(&module->types.keys);
  module->entry = MIR_NONE;
  module->name = mir_name(module, ms_span_of_text("main"));
  for (size_t index = 0; index < MIR_BUILTIN_TYPES; index++) {
    const MirTyData data = {.kind = (uint8_t)builtin_kinds[index]};
    (void)mir_ty_intern(module, &data);
  }
}

void mir_module_free(MirModule *module) {
  for (size_t index = 0; index < module->funcs.len; index++) {
    mir_func_release(&module->funcs.ptr[index]);
  }
  mir_func_list_free(&module->funcs);
  mir_type_def_list_free(&module->type_defs);
  mir_alt_def_list_free(&module->alts);
  mir_obj_hook_list_free(&module->obj_hooks);
  mir_iface_def_list_free(&module->ifaces);
  mir_vtable_list_free(&module->vtables);
  mir_desc_glue_list_free(&module->desc_glue);
  ms_span_list_free(&module->files);
  ms_span_list_free(&module->blobs);
  mir_list_const_list_free(&module->list_consts);
  mir_int64list_free(&module->list_const_values);
  mir_idlist_free(&module->field_masks);
  mir_extern_list_free(&module->externs);
  mir_idlist_free(&module->by_func);
  mir_idlist_free(&module->by_type);
  mir_idlist_free(&module->by_extern);
  mir_tydata_list_free(&module->types.kinds);
  ms_names_free(&module->types.keys);
  ms_names_free(&module->names);
  ms_names_free(&module->strings);
  ms_arena_free(&module->arena);
  *module = (MirModule){0};
}

bool mir_type_mask_has(const MirModule *module, const MirImm *imm, uint32_t field) {
  if (imm->c == 0) {
    return field < 32 && ((imm->b >> field) & 1u) != 0;
  }
  const uint32_t word = field / 32;
  if (word >= imm->c || (size_t)imm->b + word >= module->field_masks.len) {
    return false;
  }
  return ((module->field_masks.ptr[imm->b + word] >> (field % 32)) & 1u) != 0;
}

MirImm mir_type_mask_make(MirModule *module, uint32_t type, const uint32_t *words, uint32_t nwords) {
  while (nwords > 0 && words[nwords - 1] == 0) nwords--;
  if (nwords <= 1) {
    return (MirImm){.tag = MI_TYPEMASK, .a = type, .b = nwords == 1 ? words[0] : 0, .c = 0};
  }
  const uint32_t start = (uint32_t)module->field_masks.len;
  for (uint32_t w = 0; w < nwords; w++) mir_idlist_push(&module->field_masks, words[w]);
  return (MirImm){.tag = MI_TYPEMASK, .a = type, .b = start, .c = nwords};
}

MirImm mir_type_mask_one(MirModule *module, uint32_t type, uint32_t low_mask, uint32_t field) {
  if (field < 32) {
    return (MirImm){.tag = MI_TYPEMASK, .a = type, .b = low_mask | (UINT32_C(1) << field), .c = 0};
  }
  const uint32_t nwords = field / 32 + 1;
  const uint32_t start = (uint32_t)module->field_masks.len;
  mir_idlist_push(&module->field_masks, low_mask);
  for (uint32_t w = 1; w < nwords; w++) {
    mir_idlist_push(&module->field_masks, w == field / 32 ? UINT32_C(1) << (field % 32) : 0);
  }
  return (MirImm){.tag = MI_TYPEMASK, .a = type, .b = start, .c = nwords};
}

MsName mir_name(MirModule *module, MsSpan text) { return ms_names_intern(&module->names, text); }
bool mir_name_is(const MirModule *module, MsName name, const char *text) {
  return ms_span_is_text(ms_names_span(&module->names, name), text);
}
uint32_t mir_add_string(MirModule *module, MsSpan text) { return ms_names_intern(&module->strings, text); }

uint32_t mir_add_file(MirModule *module, MsSpan path) {
  ms_span_list_push(&module->files, ms_arena_copy(&module->arena, path));
  return (uint32_t)(module->files.len - 1);
}

static uint32_t index_get(const MirIdList *index, MsName name) {
  return name < index->len ? index->ptr[name] : MIR_NONE;
}

static void index_add(MirIdList *index, MsName name, uint32_t id) {
  while (index->len <= name) mir_idlist_push(index, MIR_NONE);
  if (index->ptr[name] == MIR_NONE) index->ptr[name] = id;
}

uint32_t mir_func_by_name(const MirModule *module, MsName name) { return index_get(&module->by_func, name); }
uint32_t mir_type_by_name(const MirModule *module, MsName name) { return index_get(&module->by_type, name); }
uint32_t mir_extern_by_name(const MirModule *module, MsName name) { return index_get(&module->by_extern, name); }

uint32_t mir_add_func(MirModule *module, const MirFunc *func) {
  mir_func_list_push(&module->funcs, *func);
  const uint32_t id = (uint32_t)(module->funcs.len - 1);
  index_add(&module->by_func, func->name, id);
  return id;
}

void mir_funcs_reindex(MirModule *module) {
  mir_idlist_clear(&module->by_func);
  for (size_t index = 0; index < module->funcs.len; index++) {
    index_add(&module->by_func, module->funcs.ptr[index].name, (uint32_t)index);
  }
}

void mir_decls_reindex(MirModule *module) {
  mir_funcs_reindex(module);
  mir_idlist_clear(&module->by_type);
  for (size_t index = 0; index < module->type_defs.len; index++) {
    index_add(&module->by_type, module->type_defs.ptr[index].name, (uint32_t)index);
  }
  mir_idlist_clear(&module->by_extern);
  for (size_t index = 0; index < module->externs.len; index++) {
    index_add(&module->by_extern, module->externs.ptr[index].name, (uint32_t)index);
  }
}

uint32_t mir_add_type(MirModule *module, MsName name) {
  mir_type_def_list_push(&module->type_defs, (MirTypeDef){.name = name});
  const uint32_t id = (uint32_t)(module->type_defs.len - 1);
  index_add(&module->by_type, name, id);
  return id;
}

uint32_t mir_add_alt(MirModule *module, MsName name) {
  mir_alt_def_list_push(&module->alts, (MirAltDef){.name = name});
  return (uint32_t)(module->alts.len - 1);
}

uint32_t mir_add_iface(MirModule *module, MsName name) {
  mir_iface_def_list_push(&module->ifaces, (MirIfaceDef){.name = name});
  return (uint32_t)(module->ifaces.len - 1);
}

uint32_t mir_add_vtable(MirModule *module, const MirVtable *vtable) {
  mir_vtable_list_push(&module->vtables, *vtable);
  return (uint32_t)(module->vtables.len - 1);
}

uint32_t mir_add_extern(MirModule *module, const MirExtern *external) {
  mir_extern_list_push(&module->externs, *external);
  const uint32_t id = (uint32_t)(module->externs.len - 1);
  index_add(&module->by_extern, external->name, id);
  return id;
}

void mir_add_desc_glue(MirModule *module, MirTy type, uint32_t eq, uint32_t hash) {
  mir_desc_glue_list_push(&module->desc_glue, (MirDescGlue){type, eq, hash});
}

MirValue mir_new_value(MirFunc *func, MirTy type) {
  mir_tylist_push(&func->values, type);
  return (MirValue)(func->values.len - 1);
}

MirBlockData mir_block_empty(void) {
  return (MirBlockData){.term = {.kind = MT_UNREACHABLE, .value = MIR_NONE}, .term_loc = MIR_LOC_NONE};
}

MirBlock mir_new_block(MirFunc *func) {
  mir_block_list_push(&func->blocks, mir_block_empty());
  return (MirBlock)(func->blocks.len - 1);
}

void mir_func_init(MirModule *module, MirFunc *func, MsName name, const MirParam *params, uint32_t count,
                   MirTy ret) {
  *func = (MirFunc){0};
  func->name = name;
  func->params = MS_ARENA_NEW_ARRAY(&module->arena, MirParam, count);
  if (count != 0) __builtin_memcpy(func->params, params, sizeof(MirParam) * count);
  func->nparams = count;
  func->ret = ret;
  func->loc = MIR_LOC_NONE;
  const MirBlock entry = mir_new_block(func);
  for (uint32_t index = 0; index < count; index++) {
    mir_block_param_list_push(&func->blocks.ptr[entry].params,
                              (MirBlockParam){mir_new_value(func, params[index].ty), params[index].mode});
  }
}

MirTarget *mir_term_target(MirTerm *term, uint32_t index) {
  switch ((MirTermKind)term->kind) {
  case MT_BR: return &term->a;
  case MT_CONDBR: return index == 0 ? &term->a : &term->b;
  case MT_SWITCH: return index < term->ncases ? &term->cases[index].target : &term->b;
  case MT_RET: case MT_FAULT: case MT_UNREACHABLE: break;
  }
  ms_fatal(MS_FATAL_INVARIANT, "mir_term_target: terminator has no targets");
}

/* ---- interned type table & drop cache ---- */

enum { KEY_HEADER_BYTES = 28, KEY_INLINE_ARGS = 16, DROP_SEEN_INLINE = 32 };

static void put32(uint8_t *at, uint32_t value) { __builtin_memcpy(at, &value, sizeof value); }

static size_t pack_key(const MirTyData *data, uint8_t *key) {
  if (data->kind == MK_VOID) return 0;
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

static bool with_key(const MirTyData *data, KeyVisit visit, void *state) {
  uint8_t inline_key[KEY_HEADER_BYTES + KEY_INLINE_ARGS * 4];
  if (data->nargs <= KEY_INLINE_ARGS) return visit(state, ms_span_of(inline_key, pack_key(data, inline_key)));
  MsList heap = {0};
  uint8_t *key = ms_list_extend(&heap, 1, KEY_HEADER_BYTES + (size_t)data->nargs * 4);
  const bool result = visit(state, ms_span_of(key, pack_key(data, key)));
  ms_list_free(&heap);
  return result;
}

typedef struct TyLookupState {
  MirModule *module;
  const MirModule *cmodule;
  const MirTyData *data;
  MirTy result;
} TyLookupState;

static uint8_t initial_drop_cache(uint8_t kind) {
  switch ((MirTyKind)kind) {
  case MK_VOID: case MK_BOOL: case MK_INT: case MK_INT8: case MK_INT16: case MK_INT32:
  case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64: case MK_FLOAT: case MK_FLOAT32:
  case MK_PTR: return 1;
  case MK_STR: case MK_BYTES: case MK_LIST: case MK_OBJ: case MK_FN: case MK_IFACE: return 2;
  case MK_OPT: case MK_TYPE: case MK_ALT: return 0;
  }
  return 2;
}

static bool intern_visit(void *state, MsSpan key) {
  TyLookupState *s = state;
  MirTyTable *table = &s->module->types;
  const MsName id = ms_names_intern(&table->keys, key);
  if (id == table->kinds.len) {
    MirTyData *copy = MS_ARENA_NEW(&s->module->arena, MirTyData);
    *copy = *s->data;
    atomic_init(&copy->drop_cache, initial_drop_cache(copy->kind));
    if (copy->nargs != 0) {
      MirTy *args = MS_ARENA_NEW_ARRAY(&s->module->arena, MirTy, copy->nargs);
      __builtin_memcpy(args, copy->args, sizeof(MirTy) * copy->nargs);
      copy->args = args;
    }
    mir_tydata_list_push(&table->kinds, copy);
  }
  s->result = id;
  return true;
}

MirTy mir_ty_intern(MirModule *module, const MirTyData *data) {
  TyLookupState state = {.module = module, .data = data};
  (void)with_key(data, intern_visit, &state);
  return state.result;
}

static bool find_visit(void *state, MsSpan key) {
  TyLookupState *s = state;
  MsName id = 0;
  if (!ms_names_find(&s->cmodule->types.keys, key, &id)) return false;
  s->result = id;
  return true;
}

bool mir_ty_find(const MirModule *module, const MirTyData *data, MirTy *out) {
  TyLookupState state = {.cmodule = module};
  if (!with_key(data, find_visit, &state)) return false;
  *out = state.result;
  return true;
}

MirTy mir_ty_list(MirModule *module, MirTy elem) { return mir_ty_intern(module, &(MirTyData){.kind = MK_LIST, .elem = elem}); }
MirTy mir_ty_opt(MirModule *module, MirTy elem) { return mir_ty_intern(module, &(MirTyData){.kind = MK_OPT, .elem = elem}); }
MirTy mir_ty_type(MirModule *module, uint32_t id) { return mir_ty_intern(module, &(MirTyData){.kind = MK_TYPE, .id = id}); }
MirTy mir_ty_alt(MirModule *module, uint32_t id) { return mir_ty_intern(module, &(MirTyData){.kind = MK_ALT, .id = id}); }
MirTy mir_ty_iface(MirModule *module, uint32_t id) { return mir_ty_intern(module, &(MirTyData){.kind = MK_IFACE, .id = id}); }
MirTy mir_ty_obj(MirModule *module, MirObjClass obj_class, MsName name, const MirTy *args, uint32_t nargs) {
  return mir_ty_intern(module, &(MirTyData){.kind = MK_OBJ, .obj_class = (uint8_t)obj_class, .name = name, .args = args, .nargs = nargs});
}
MirTy mir_ty_fn(MirModule *module, const MirTy *params, uint32_t count, MirTy ret, uint64_t owned, bool ret_borrowed) {
  return mir_ty_intern(module, &(MirTyData){.kind = MK_FN, .ret_borrowed = ret_borrowed, .elem = ret, .args = params,
                                            .nargs = count, .owned = owned});
}

typedef struct DropSeen {
  MirTy inline_buf[DROP_SEEN_INLINE];
  MirTyList spill;
  size_t len;
} DropSeen;

static bool seen_contains(const DropSeen *seen, MirTy type) {
  const size_t inline_len = seen->len < DROP_SEEN_INLINE ? seen->len : DROP_SEEN_INLINE;
  for (size_t i = 0; i < inline_len; i++) if (seen->inline_buf[i] == type) return true;
  for (size_t i = 0; i < seen->spill.len; i++) if (seen->spill.ptr[i] == type) return true;
  return false;
}

static bool needs_drop_in(const MirModule *module, MirTy type, DropSeen *seen);

static bool fields_need_drop(const MirModule *module, const MirField *fields, uint32_t count, DropSeen *seen) {
  for (uint32_t index = 0; index < count; index++) {
    if (!fields[index].borrowed && needs_drop_in(module, fields[index].ty, seen)) return true;
  }
  return false;
}

static bool needs_drop_in(const MirModule *module, MirTy type, DropSeen *seen) {
  type = mir_ty_unscoped(type);
  MirTyData *data = module->types.kinds.ptr[type];
  const uint8_t cached = atomic_load_explicit(&data->drop_cache, memory_order_relaxed);
  if (cached != 0) return cached == 2;
  bool result = false;
  if (data->kind == MK_OPT) {
    result = needs_drop_in(module, data->elem, seen);
  } else if (seen_contains(seen, type)) {
    return true;
  } else {
    if (seen->len < DROP_SEEN_INLINE) {
      seen->inline_buf[seen->len++] = type;
    } else {
      mir_tylist_push(&seen->spill, type);
      seen->len++;
    }
    if (data->kind == MK_TYPE) {
      result = fields_need_drop(module, module->type_defs.ptr[data->id].fields,
                                module->type_defs.ptr[data->id].nfields, seen);
    } else {
      const MirAltDef *alt = &module->alts.ptr[data->id];
      for (uint32_t index = 0; index < alt->ncases && !result; index++) {
        if (!mir_owns(alt->borrowed, index)) {
          result = fields_need_drop(module, alt->cases[index].fields, alt->cases[index].nfields, seen);
        }
      }
    }
    seen->len--;
    if (seen->len >= DROP_SEEN_INLINE) mir_tylist_truncate(&seen->spill, seen->spill.len - 1);
  }
  if (module->drops_cached) atomic_store_explicit(&data->drop_cache, result ? 2 : 1, memory_order_relaxed);
  return result;
}

bool mir_needs_drop(const MirModule *module, MirTy type) {
  MirTyData *data = module->types.kinds.ptr[mir_ty_unscoped(type)];
  const uint8_t cached = atomic_load_explicit(&data->drop_cache, memory_order_relaxed);
  if (cached != 0) return cached == 2;
  DropSeen seen = {0};
  const bool result = needs_drop_in(module, type, &seen);
  if (seen.spill.ptr != NULL) mir_tylist_free(&seen.spill);
  return result;
}
