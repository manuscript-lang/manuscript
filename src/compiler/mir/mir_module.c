/* compiler/mir/mir_module.c: MIR modules, functions, types, shared pass helpers, and backend queries. */
#include "compiler/mir/mir_internal.h"
#include <math.h>
#include "base/fatal.h"
#include "base/hash.h"
#include "base/alloc.h"
#include "base/strbuild.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_pass.h"

const MirOpInfo mir_op_info[MOP_COUNT] = {
#define MIR_OP(id, name, res, fx) [MOP_##id] = {name, res, fx},
#include "compiler/mir/mir_ops.def"
#undef MIR_OP
};

#define MIR_KIND_TABLE(name, list) static const char *const name[] = { list(MIR_KNAME) };
#define MIR_KNAME(id, s) s,
MIR_KIND_TABLE(unary_names, MIR_UNARY_LIST)
MIR_KIND_TABLE(cast_names, MIR_CAST_LIST)
MIR_KIND_TABLE(leaf_names, MIR_WORD_LIST)
MIR_KIND_TABLE(bin_names, MIR_BIN_LIST)     MIR_KIND_TABLE(ichk_names, MIR_ICHK_LIST)
MIR_KIND_TABLE(vec_names, MIR_VEC_LIST)
#undef MIR_KNAME
#undef MIR_KIND_TABLE

static const struct { const char *const *names; uint32_t count; } kind_table[MOP_COUNT] = {
    [MOP_Unary] = {unary_names, MU_COUNT},
    [MOP_Conv] = {cast_names, MCA_COUNT}, [MOP_Leaf] = {leaf_names, MWD_COUNT},
    [MOP_Bin] = {bin_names, MB_COUNT}, [MOP_Chk] = {ichk_names, MIC_COUNT},
    [MOP_Vec] = {vec_names, MV_COUNT},
};

uint32_t mir_vec_shuffle_source(MirVec kind, int64_t amount, uint32_t lanes, uint32_t i) {
  const uint32_t half = lanes / 2;
  switch (kind) {
  case MV_ROT: return (uint32_t)(((int64_t)i + amount) % (int64_t)lanes);
  case MV_ZIP_LO: return (i & 1) != 0 ? lanes + i / 2 : i / 2;
  case MV_ZIP_HI: return (i & 1) != 0 ? lanes + half + i / 2 : half + i / 2;
  case MV_EVEN: return 2 * i;
  case MV_ODD: return 2 * i + 1;
  case MV_REVERSE: return lanes - 1 - i;
  default: break;
  }
  return i;
}

const char *mir_kind_name(MirOp op, uint32_t kind) { return op < MOP_COUNT && kind < kind_table[op].count ? kind_table[op].names[kind] : "?"; }

static const MirTyKind builtin_kinds[MIR_BUILTIN_TYPES] = {
    MK_VOID, MK_BOOL, MK_INT, MK_FLOAT, MK_STR, MK_PTR, MK_INT8,
    MK_INT16, MK_INT32, MK_FLOAT32, MK_UINT8, MK_UINT16, MK_UINT32, MK_UINT64};

int64_t mir_cmp_id_span(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env; MirIdSpan left, right; __builtin_memcpy(&left, a, sizeof left); __builtin_memcpy(&right, b, sizeof right);
  const int64_t c = ms_span_compare(left.name, right.name);
  return c != 0 ? c : (left.id < right.id ? -1 : (left.id > right.id ? 1 : 0));
}

void mir_module_init(MirModule *module) {
  *module = (MirModule){.arena = ms_arena_new(), .entry = MIR_NONE};
  ms_names_init(&module->names); ms_names_init(&module->strings); ms_names_init(&module->types.keys); ms_names_init(&module->opt_keys);
  module->name = mir_name(module, ms_span_of_text("main"));
  for (size_t i = 0; i < MIR_BUILTIN_TYPES; i++) (void)mir_ty_intern(module, &(MirTyData){.kind = (uint8_t)builtin_kinds[i]});
}

void mir_module_free(MirModule *module) {
  for (size_t i = 0; i < module->funcs.len; i++) mir_func_release(&module->funcs.ptr[i]);
  mir_func_list_free(&module->funcs); mir_type_def_list_free(&module->type_defs); mir_alt_def_list_free(&module->alts);
  mir_obj_hook_list_free(&module->obj_hooks); mir_iface_def_list_free(&module->ifaces); mir_vtable_list_free(&module->vtables);
  mir_desc_glue_list_free(&module->desc_glue); ms_span_list_free(&module->files); ms_span_list_free(&module->blobs);
  mir_list_const_list_free(&module->list_consts); mir_idlist_free(&module->field_masks);
  mir_extern_list_free(&module->externs); mir_idlist_free(&module->by_func); mir_idlist_free(&module->by_type);
  mir_idlist_free(&module->by_extern); mir_idlist_free(&module->opt_alts); ms_names_free(&module->opt_keys);
  mir_tydata_list_free(&module->types.kinds); ms_names_free(&module->types.keys); ms_names_free(&module->names);
  ms_names_free(&module->strings); ms_arena_free(&module->arena);
  *module = (MirModule){0};
}

bool mir_type_mask_has(const MirModule *module, const MirImm *imm, uint32_t field) {
  if (imm->c == 0) return field < 32 && ((imm->b >> field) & 1u) != 0;
  const uint32_t word = field / 32;
  return word < imm->c && (size_t)imm->b + word < module->field_masks.len && ((module->field_masks.ptr[imm->b + word] >> (field % 32)) & 1u) != 0;
}

MirImm mir_type_mask_make(MirModule *module, uint32_t type, const uint32_t *words, uint32_t nwords) {
  while (nwords > 0 && words[nwords - 1] == 0) nwords--;
  if (nwords <= 1) return (MirImm){.tag = MI_TYPEMASK, .a = type, .b = nwords == 1 ? words[0] : 0, .c = 0};
  const uint32_t start = (uint32_t)module->field_masks.len;
  for (uint32_t w = 0; w < nwords; w++) mir_idlist_push(&module->field_masks, words[w]);
  return (MirImm){.tag = MI_TYPEMASK, .a = type, .b = start, .c = nwords};
}

MsName mir_name(MirModule *module, MsSpan text) { return ms_names_intern(&module->names, text); }
uint32_t mir_add_string(MirModule *module, MsSpan text) { return ms_names_intern(&module->strings, text); }
uint32_t mir_add_file(MirModule *module, MsSpan path) { ms_span_list_push(&module->files, ms_arena_copy(&module->arena, path)); return (uint32_t)(module->files.len - 1); }

static uint32_t index_get(const MirIdList *index, MsName name) { return name < index->len ? index->ptr[name] : MIR_NONE; }
static void index_add(MirIdList *index, MsName name, uint32_t id) { while (index->len <= name) mir_idlist_push(index, MIR_NONE); if (index->ptr[name] == MIR_NONE) index->ptr[name] = id; }

uint32_t mir_func_by_name(const MirModule *module, MsName name) { return index_get(&module->by_func, name); }
uint32_t mir_type_by_name(const MirModule *module, MsName name) { return index_get(&module->by_type, name); }
uint32_t mir_extern_by_name(const MirModule *module, MsName name) { return index_get(&module->by_extern, name); }

uint32_t mir_add_func(MirModule *module, const MirFunc *func) {
  mir_func_list_push(&module->funcs, *func); const uint32_t id = (uint32_t)(module->funcs.len - 1);
  index_add(&module->by_func, func->name, id); return id;
}
void mir_funcs_reindex(MirModule *module) { mir_idlist_clear(&module->by_func); for (size_t i = 0; i < module->funcs.len; i++) index_add(&module->by_func, module->funcs.ptr[i].name, (uint32_t)i); }

static MsSpan opt_key(const MirTy *elem) { return ms_span_of((const uint8_t *)elem, sizeof *elem); }
static void mir_opt_index(MirModule *module, MirTy elem, uint32_t alt) {
  const MsName key = ms_names_intern(&module->opt_keys, opt_key(&elem));
  while (module->opt_alts.len <= key) mir_idlist_push(&module->opt_alts, MIR_NONE);
  module->opt_alts.ptr[key] = alt;
}

uint32_t mir_add_type(MirModule *module, MsName name) { mir_type_def_list_push(&module->type_defs, (MirTypeDef){.name = name}); const uint32_t id = (uint32_t)(module->type_defs.len - 1); index_add(&module->by_type, name, id); return id; }
uint32_t mir_add_alt(MirModule *module, MsName name) { mir_alt_def_list_push(&module->alts, (MirAltDef){.name = name}); return (uint32_t)(module->alts.len - 1); }
uint32_t mir_add_iface(MirModule *module, MsName name) { mir_iface_def_list_push(&module->ifaces, (MirIfaceDef){.name = name}); return (uint32_t)(module->ifaces.len - 1); }
uint32_t mir_add_vtable(MirModule *module, const MirVtable *vtable) { mir_vtable_list_push(&module->vtables, *vtable); return (uint32_t)(module->vtables.len - 1); }
uint32_t mir_add_extern(MirModule *module, const MirExtern *external) { mir_extern_list_push(&module->externs, *external); const uint32_t id = (uint32_t)(module->externs.len - 1); index_add(&module->by_extern, external->name, id); return id; }
void mir_add_desc_glue(MirModule *module, MirTy type, uint32_t eq, uint32_t hash) { mir_desc_glue_list_push(&module->desc_glue, (MirDescGlue){type, eq, hash}); }

MirValue mir_new_value(MirFunc *func, MirTy type) { mir_tylist_push(&func->values, type); return (MirValue)(func->values.len - 1); }
MirBlockData mir_block_empty(void) { return (MirBlockData){.term = {.kind = MT_UNREACHABLE, .value = MIR_NONE}, .term_loc = MIR_LOC_NONE}; }
MirBlock mir_new_block(MirFunc *func) { mir_block_list_push(&func->blocks, mir_block_empty()); return (MirBlock)(func->blocks.len - 1); }

void mir_func_init(MirModule *module, MirFunc *func, MsName name, const MirParam *params, uint32_t count, MirTy ret) {
  *func = (MirFunc){.name = name, .params = MS_ARENA_NEW_ARRAY(&module->arena, MirParam, count), .nparams = count, .ret = ret, .loc = MIR_LOC_NONE};
  if (count != 0) __builtin_memcpy(func->params, params, sizeof(MirParam) * count);
  const MirBlock entry = mir_new_block(func);
  for (uint32_t i = 0; i < count; i++) mir_block_param_list_push(&func->blocks.ptr[entry].params, (MirBlockParam){mir_new_value(func, params[i].ty), params[i].mode});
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
  key[0] = data->kind; key[1] = data->obj_class; key[2] = data->ret_borrowed ? 1 : 0; key[3] = 0;
  put32(key + 4, data->id); put32(key + 8, data->elem); put32(key + 12, data->name);
  put32(key + 16, (uint32_t)data->owned); put32(key + 20, (uint32_t)(data->owned >> 32)); put32(key + 24, data->nargs);
  for (uint32_t i = 0; i < data->nargs; i++) put32(key + KEY_HEADER_BYTES + (size_t)i * 4, data->args[i]);
  return KEY_HEADER_BYTES + (size_t)data->nargs * 4;
}

static uint8_t initial_drop_cache(uint8_t kind) {
  switch ((MirTyKind)kind) {
  case MK_VOID: case MK_BOOL: case MK_INT: case MK_INT8: case MK_INT16: case MK_INT32: case MK_UINT8:
  case MK_UINT16: case MK_UINT32: case MK_UINT64: case MK_FLOAT: case MK_FLOAT32: case MK_PTR: case MK_REF: case MK_VEC: return 1;
  case MK_STR: case MK_OBJ: case MK_FN: case MK_IFACE: return 2;
  case MK_TYPE: case MK_ALTERNATIVE: case MK_ARRAY: return 0;
  default: return 2;
  }
}

static MsSpan make_ty_key(const MirTyData *data, uint8_t *inline_buf, MsList *heap) {
  uint8_t *buf = data->nargs > KEY_INLINE_ARGS ? ms_list_extend(heap, 1, KEY_HEADER_BYTES + (size_t)data->nargs * 4) : inline_buf;
  return ms_span_of(buf, pack_key(data, buf));
}

MirTy mir_ty_intern(MirModule *module, const MirTyData *data) {
  uint8_t inline_key[KEY_HEADER_BYTES + KEY_INLINE_ARGS * 4]; MsList heap = {0};
  const MsSpan key = make_ty_key(data, inline_key, &heap);
  MirTyTable *table = &module->types; const MsName id = ms_names_intern(&table->keys, key);
  if (heap.ptr != NULL) ms_list_free(&heap);
  if (id == table->kinds.len) {
    MirTyData *copy = MS_ARENA_NEW(&module->arena, MirTyData); *copy = *data;
    atomic_init(&copy->drop_cache, initial_drop_cache(copy->kind));
    if (copy->nargs != 0) {
      MirTy *args = MS_ARENA_NEW_ARRAY(&module->arena, MirTy, copy->nargs);
      __builtin_memcpy(args, copy->args, sizeof(MirTy) * copy->nargs); copy->args = args;
    }
    mir_tydata_list_push(&table->kinds, copy);
  }
  return id;
}

bool mir_ty_find(const MirModule *module, const MirTyData *data, MirTy *out) {
  uint8_t inline_key[KEY_HEADER_BYTES + KEY_INLINE_ARGS * 4]; MsList heap = {0};
  const MsSpan key = make_ty_key(data, inline_key, &heap);
  MsName id = 0; const bool found = ms_names_find(&module->types.keys, key, &id);
  if (heap.ptr != NULL) ms_list_free(&heap);
  if (found) *out = id;
  return found;
}

static bool holds_ref_in(const MirModule *module, MirTy ty, bool include_borrow, bool at_root, MirTyList *path) {
  ty = mir_ty_unscoped(ty);
  if (include_borrow && at_root && ty == MIR_PTR) return true;
  for (size_t i = 0; i < path->len; i++) if (path->ptr[i] == ty) return false;
  const MirTyData *data = mir_ty_data(module, ty); bool found = false;
  if (include_borrow && at_root && data->is_opt && data->elem == MIR_PTR) return true;
  mir_tylist_push(path, ty);
  switch ((MirTyKind)data->kind) {
  case MK_REF: found = true; break;
  case MK_ARRAY: found = holds_ref_in(module, data->elem, include_borrow, false, path); break;
  case MK_OBJ: for (uint32_t i = 0; i < data->nargs && !found; i++) found = holds_ref_in(module, data->args[i], include_borrow, false, path); break;
  case MK_TYPE: {
    const MirTypeDef *def = &module->type_defs.ptr[data->id];
    if (def->seq_elem1 != 0) found = holds_ref_in(module, def->seq_elem1 - 1, include_borrow, false, path);
    if (!found && def->map_key1 != 0) found = holds_ref_in(module, def->map_key1 - 1, include_borrow, false, path);
    if (!found && def->map_val1 != 0) found = holds_ref_in(module, def->map_val1 - 1, include_borrow, false, path);
    for (uint32_t i = 0; i < def->nfields && !found; i++)
      found = (include_borrow && def->fields[i].borrowed) || holds_ref_in(module, def->fields[i].ty, include_borrow, false, path);
    break;
  }
  case MK_ALTERNATIVE: {
    const MirAltDef *ad = &module->alts.ptr[data->id];
    if (include_borrow && ad->borrowed != 0) { found = true; break; }
    for (uint32_t c = 0; c < ad->ncases && !found; c++)
      for (uint32_t f = 0; f < ad->cases[c].nfields && !found; f++)
        found = (include_borrow && ad->cases[c].fields[f].borrowed) || holds_ref_in(module, ad->cases[c].fields[f].ty, include_borrow, false, path);
    break;
  }
  default: break;
  }
  mir_tylist_truncate(path, path->len - 1);
  return found;
}

bool mir_ty_holds_ref(const MirModule *module, MirTy ty) { MirTyList path = {0}; const bool found = holds_ref_in(module, ty, false, true, &path); mir_tylist_free(&path); return found; }
bool mir_ty_holds_borrow_or_ref(const MirModule *module, MirTy ty) { MirTyList path = {0}; const bool found = holds_ref_in(module, ty, true, true, &path); mir_tylist_free(&path); return found; }
MirTy mir_ty_ref(MirModule *module, MirTy elem) { return mir_ty_intern(module, &(MirTyData){.kind = MK_REF, .elem = elem}); }
MirTy mir_ty_vec(MirModule *module, MirTy elem, uint32_t lanes) { return mir_ty_intern(module, &(MirTyData){.kind = MK_VEC, .elem = elem, .id = lanes}); }
MirTy mir_ty_array(MirModule *module, MirTy elem, uint32_t len) { return mir_ty_intern(module, &(MirTyData){.kind = MK_ARRAY, .elem = elem, .id = len}); }

bool mir_ty_opt_find(const MirModule *module, MirTy elem, MirTy *out) {
  MsName key = 0;
  if (!ms_names_find(&module->opt_keys, opt_key(&elem), &key)) return false;
  const MirTyData data = mir_ty_alt_key(module, module->opt_alts.ptr[key]);
  return mir_ty_find(module, &data, out);
}

MirTy mir_ty_opt(MirModule *module, MirTy elem) {
  MirTy found = 0;
  if (mir_ty_opt_find(module, elem, &found)) return found;
  MsStrBuild text = ms_strbuild_new(); ms_strbuild_append_text(&text, "opt<"); mir_print_ty(module, elem, &text); ms_strbuild_append_byte(&text, '>');
  const uint32_t alt = mir_add_alt(module, mir_name(module, ms_strbuild_span(&text))); ms_strbuild_free(&text);
  MirCaseDef *cases = MS_ARENA_NEW_ARRAY(&module->arena, MirCaseDef, 2);
  MirField *field = MS_ARENA_NEW(&module->arena, MirField);
  *field = (MirField){.name = mir_name(module, ms_span_of_text("value")), .ty = elem};
  cases[0] = (MirCaseDef){.name = mir_name(module, ms_span_of_text("none"))};
  cases[1] = (MirCaseDef){.name = mir_name(module, ms_span_of_text("some")), .fields = field, .nfields = 1};
  module->alts.ptr[alt].cases = cases; module->alts.ptr[alt].ncases = 2; module->alts.ptr[alt].std = MSTD_OPTION;
  mir_opt_index(module, elem, alt);
  return mir_ty_alt(module, alt);
}

MirTy mir_ty_type(MirModule *module, uint32_t id) { return mir_ty_intern(module, &(MirTyData){.kind = MK_TYPE, .id = id}); }
MirTyData mir_ty_alt_key(const MirModule *module, uint32_t id) {
  const MirAltDef *def = &module->alts.ptr[id]; const bool opt = def->std == MSTD_OPTION;
  return (MirTyData){.kind = MK_ALTERNATIVE, .id = id, .is_opt = opt, .elem = opt ? def->cases[1].fields[0].ty : 0};
}
MirTy mir_ty_alt(MirModule *module, uint32_t id) { const MirTyData key = mir_ty_alt_key(module, id); return mir_ty_intern(module, &key); }
MirTy mir_ty_iface(MirModule *module, uint32_t id) { return mir_ty_intern(module, &(MirTyData){.kind = MK_IFACE, .id = id}); }
MirTy mir_ty_obj(MirModule *module, MirObjClass obj_class, MsName name, const MirTy *args, uint32_t nargs) {
  return mir_ty_intern(module, &(MirTyData){.kind = MK_OBJ, .obj_class = (uint8_t)obj_class, .name = name, .args = args, .nargs = nargs});
}
MirTy mir_ty_fn(MirModule *module, const MirTy *params, uint32_t count, MirTy ret, uint64_t owned, bool ret_borrowed) {
  return mir_ty_intern(module, &(MirTyData){.kind = MK_FN, .ret_borrowed = ret_borrowed, .elem = ret, .args = params, .nargs = count, .owned = owned});
}

typedef struct DropSeen { MirTy inline_buf[DROP_SEEN_INLINE]; MirTyList spill; size_t len; } DropSeen;

static bool seen_contains(const DropSeen *seen, MirTy type) {
  const size_t inline_len = seen->len < DROP_SEEN_INLINE ? seen->len : DROP_SEEN_INLINE;
  for (size_t i = 0; i < inline_len; i++) if (seen->inline_buf[i] == type) return true;
  for (size_t i = 0; i < seen->spill.len; i++) if (seen->spill.ptr[i] == type) return true;
  return false;
}

static bool needs_drop_in(const MirModule *module, MirTy type, DropSeen *seen);

static bool fields_need_drop(const MirModule *module, const MirField *fields, uint32_t count, DropSeen *seen) {
  for (uint32_t i = 0; i < count; i++) {
    const MirTyKind fk = (MirTyKind)module->types.kinds.ptr[mir_ty_unscoped(fields[i].ty)]->kind;
    if ((fields[i].borrowed && fk == MK_IFACE) ||
        (!fields[i].borrowed && (fk == MK_ARRAY || needs_drop_in(module, fields[i].ty, seen))))
      return true;
  }
  return false;
}

static bool needs_drop_in(const MirModule *module, MirTy type, DropSeen *seen) {
  type = mir_ty_unscoped(type); MirTyData *data = module->types.kinds.ptr[type];
  const uint8_t cached = atomic_load_explicit(&data->drop_cache, memory_order_relaxed);
  if (cached != 0) return cached == 2;
  bool result = false;
  if (data->kind == MK_ARRAY) result = true;
  else if (seen_contains(seen, type)) return true;
  else {
    if (seen->len < DROP_SEEN_INLINE) seen->inline_buf[seen->len++] = type; else { mir_tylist_push(&seen->spill, type); seen->len++; }
    if (data->kind == MK_TYPE) {
      const MirTypeDef *td = &module->type_defs.ptr[data->id];
      result = td->drop_fn1 != 0 || fields_need_drop(module, td->fields, td->nfields, seen);
    } else {
      const MirAltDef *alt = &module->alts.ptr[data->id];
      for (uint32_t i = 0; i < alt->ncases && !result; i++) if (!mir_owns(alt->borrowed, i)) result = fields_need_drop(module, alt->cases[i].fields, alt->cases[i].nfields, seen);
    }
    if (--seen->len >= DROP_SEEN_INLINE) mir_tylist_truncate(&seen->spill, seen->spill.len - 1);
  }
  if (module->drops_cached) atomic_store_explicit(&data->drop_cache, result ? 2 : 1, memory_order_relaxed);
  return result;
}

bool mir_needs_drop(const MirModule *module, MirTy type) {
  if (type == MIR_NONE) return false;
  MirTyData *data = module->types.kinds.ptr[mir_ty_unscoped(type)];
  const uint8_t cached = atomic_load_explicit(&data->drop_cache, memory_order_relaxed);
  if (cached != 0) return cached == 2;
  DropSeen seen = {0}; const bool result = needs_drop_in(module, type, &seen);
  if (seen.spill.ptr != NULL) mir_tylist_free(&seen.spill);
  return result;
}

static void seen_push(DropSeen *seen, MirTy type) {
  if (seen->len < DROP_SEEN_INLINE) seen->inline_buf[seen->len++] = type;
  else { mir_tylist_push(&seen->spill, type); seen->len++; }
}
static void seen_pop(DropSeen *seen) {
  if (--seen->len >= DROP_SEEN_INLINE) mir_tylist_truncate(&seen->spill, seen->spill.len - 1);
}

static bool needs_clone_in(const MirModule *module, MirTy type, DropSeen *seen);

static bool fields_need_clone(const MirModule *module, const MirField *fields, uint32_t count, DropSeen *seen) {
  for (uint32_t i = 0; i < count; i++) {
    if (!fields[i].borrowed && needs_clone_in(module, fields[i].ty, seen)) return true;
  }
  return false;
}

static bool needs_clone_in(const MirModule *module, MirTy type, DropSeen *seen) {
  if (type == MIR_NONE) return false;
  type = mir_ty_unscoped(type);
  if (mir_needs_drop(module, type)) return true;
  const MirTyData *data = module->types.kinds.ptr[type];
  if (data->kind != MK_TYPE && data->kind != MK_ALTERNATIVE) return false;
  if (seen_contains(seen, type)) return false;
  seen_push(seen, type);
  bool result = false;
  if (data->kind == MK_TYPE) {
    const MirTypeDef *td = &module->type_defs.ptr[data->id];
    result = td->clone_fn1 != 0 || fields_need_clone(module, td->fields, td->nfields, seen);
  } else {
    const MirAltDef *alt = &module->alts.ptr[data->id];
    result = alt->clone_fn1 != 0;
    for (uint32_t i = 0; i < alt->ncases && !result; i++) {
      if (!mir_owns(alt->borrowed, i)) result = fields_need_clone(module, alt->cases[i].fields, alt->cases[i].nfields, seen);
    }
  }
  seen_pop(seen);
  return result;
}

bool mir_needs_clone(const MirModule *module, MirTy type) {
  if (type == MIR_NONE) return false;
  if (mir_needs_drop(module, type)) return true;
  DropSeen seen = {0}; const bool result = needs_clone_in(module, type, &seen);
  if (seen.spill.ptr != NULL) mir_tylist_free(&seen.spill);
  return result;
}

static bool clone_is_pure_in(const MirModule *module, MirTy type, DropSeen *seen) {
  if (type == MIR_NONE) return true;
  type = mir_ty_unscoped(type);
  const MirTyData *data = module->types.kinds.ptr[type];
  switch ((MirTyKind)data->kind) {
  case MK_IFACE: case MK_FN: return false;
  case MK_OBJ: {
    if (data->obj_class != MIR_OBJ_COLLECTION) return true;
    if (data->nargs == 0) return false;
    if (seen_contains(seen, type)) return true;
    seen_push(seen, type);
    bool pure = true;
    for (uint32_t i = 0; i < data->nargs && pure; i++) pure = clone_is_pure_in(module, data->args[i], seen);
    seen_pop(seen);
    return pure;
  }
  case MK_ARRAY: return clone_is_pure_in(module, data->elem, seen);
  case MK_TYPE: {
    if (seen_contains(seen, type)) return true;
    seen_push(seen, type);
    const MirTypeDef *td = &module->type_defs.ptr[data->id];
    bool pure = true;
    if (td->bytes || td->shared_elem1 != 0 || td->decimal) pure = true;
    else if (td->seq_elem1 != 0) pure = clone_is_pure_in(module, td->seq_elem1 - 1, seen);
    else if (td->map_key1 != 0) {
      pure = clone_is_pure_in(module, td->map_key1 - 1, seen) &&
             (td->map_val1 == 0 || clone_is_pure_in(module, td->map_val1 - 1, seen));
    } else if (td->clone_fn1 != 0 || td->drop_fn1 != 0) pure = false;
    else {
      for (uint32_t i = 0; i < td->nfields && pure; i++)
        if (!td->fields[i].borrowed) pure = clone_is_pure_in(module, td->fields[i].ty, seen);
    }
    seen_pop(seen);
    return pure;
  }
  case MK_ALTERNATIVE: {
    if (seen_contains(seen, type)) return true;
    seen_push(seen, type);
    const MirAltDef *alt = &module->alts.ptr[data->id];
    bool pure = alt->clone_fn1 == 0;
    for (uint32_t c = 0; c < alt->ncases && pure; c++) {
      if (mir_owns(alt->borrowed, c)) continue;
      for (uint32_t f = 0; f < alt->cases[c].nfields && pure; f++)
        if (!alt->cases[c].fields[f].borrowed) pure = clone_is_pure_in(module, alt->cases[c].fields[f].ty, seen);
    }
    seen_pop(seen);
    return pure;
  }
  default: return true;
  }
}

bool mir_clone_is_pure(const MirModule *module, MirTy type) {
  if (type == MIR_NONE) return true;
  DropSeen seen = {0}; const bool result = clone_is_pure_in(module, type, &seen);
  if (seen.spill.ptr != NULL) mir_tylist_free(&seen.spill);
  return result;
}

bool mir_clone_can_unwind(const MirModule *module, MirTy type) { return !mir_clone_is_pure(module, type); }

/* ---- shared pass helpers ---- */

uint32_t mir_extern_get(MirModule *module, MsSpan name, const MirTy *params, uint32_t nparams, MirTy ret, bool leaf, MirRole role) {
  const MsName symbol = mir_name(module, name);
  const uint32_t found = mir_extern_by_name(module, symbol);
  if (found != MIR_NONE) return found;
  MirExtern external = {.name = symbol, .params = MS_ARENA_NEW_ARRAY(&module->arena, MirParam, nparams), .nparams = nparams, .ret = ret, .leaf = leaf, .role = (uint8_t)role};
  for (uint32_t i = 0; i < nparams; i++) external.params[i] = (MirParam){params[i], MM_BORROW};
  return mir_add_extern(module, &external);
}

static bool plain_in(const MirModule *module, MirTy ty, MirTyList *path, bool allow_ptr);

static bool plain_items(const MirModule *module, MirTy ty, const void *base, size_t offset, size_t stride, uint32_t count, MirTyList *path, bool allow_ptr) {
  mir_tylist_push(path, ty); bool plain = true;
  for (uint32_t i = 0; i < count && plain; i++) {
    MirTy item = 0; __builtin_memcpy(&item, (const uint8_t *)base + offset + (size_t)i * stride, sizeof item);
    plain = plain_in(module, item, path, allow_ptr);
  }
  mir_tylist_truncate(path, path->len - 1);
  return plain;
}

static bool plain_in(const MirModule *module, MirTy ty, MirTyList *path, bool allow_ptr) {
  for (size_t i = 0; i < path->len; i++) if (path->ptr[i] == ty) return true;
  const MirTyData *data = mir_ty_data(module, ty);
  switch ((MirTyKind)data->kind) {
  case MK_FN: case MK_IFACE: case MK_ARRAY: return false;
  case MK_PTR: case MK_REF: return allow_ptr;
  case MK_OBJ: return data->obj_class != MIR_OBJ_HANDLE && plain_items(module, ty, data->args, 0, sizeof(MirTy), data->nargs, path, allow_ptr);
  case MK_VEC: return true;
  case MK_TYPE: {
    const MirTypeDef *def = &module->type_defs.ptr[data->id];
    if (def->bytes) return true;
    if (def->seq_elem1 != 0) {
      const MirTy elem = def->seq_elem1 - 1;
      return plain_items(module, ty, &elem, 0, sizeof(MirTy), 1, path, allow_ptr);
    }
    if (def->map_key1 != 0) {
      const MirTy args[2] = {def->map_key1 - 1, def->map_val1 != 0 ? def->map_val1 - 1 : MIR_NONE};
      return plain_items(module, ty, args, 0, sizeof(MirTy), def->map_val1 != 0 ? 2 : 1, path, allow_ptr);
    }
    if (def->c_union) {
      return def->drop_fn1 == 0 && plain_items(module, ty, def->union_members, offsetof(MirField, ty), sizeof(MirField), def->nunion_members, path, allow_ptr);
    }
    return def->drop_fn1 == 0 && plain_items(module, ty, def->fields, offsetof(MirField, ty), sizeof(MirField), def->nfields, path, allow_ptr);
  }
  case MK_ALTERNATIVE:
    for (uint32_t i = 0; i < module->alts.ptr[data->id].ncases; i++)
      if (!plain_items(module, ty, module->alts.ptr[data->id].cases[i].fields, offsetof(MirField, ty), sizeof(MirField), module->alts.ptr[data->id].cases[i].nfields, path, allow_ptr)) return false;
    return true;
  default: return true;
  }
}

bool mir_is_plain_memory(const MirModule *module, MirTy ty, bool allow_ptr) { MirTyList path = {0}; const bool plain = plain_in(module, ty, &path, allow_ptr); mir_tylist_free(&path); return plain; }

MirValue *mir_args_copy(MirModule *module, const MirValue *args, uint32_t count) {
  MirValue *copy = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, count);
  if (count != 0) __builtin_memcpy(copy, args, sizeof(MirValue) * count);
  return copy;
}

MirInst mir_inst(MirOp op, MirImm imm, MirValue res, MirLoc loc, MirValue *args, uint32_t count) {
  MirInst inst = {.res = res, .loc = loc, .args = args, .nargs = count};
  mir_set_op(&inst, op, imm); return inst;
}

static bool drop_fields_park(const MirModule *module, const MirField *fields, uint32_t n, const bool *known, DropSeen *seen);

static bool drop_ty_parks(const MirModule *module, MirTy ty, const bool *known, DropSeen *seen) {
  if (ty == MIR_NONE) return false;
  ty = mir_ty_unscoped(ty);
  const MirTyData *data = module->types.kinds.ptr[ty];
  switch ((MirTyKind)data->kind) {
  case MK_IFACE:
  case MK_FN:
  case MK_OBJ: return true;
  case MK_ARRAY: return drop_ty_parks(module, data->elem, known, seen);
  case MK_TYPE:
  case MK_ALTERNATIVE: {
    if (seen_contains(seen, ty)) return false;
    if (seen->len < DROP_SEEN_INLINE) seen->inline_buf[seen->len++] = ty;
    else { mir_tylist_push(&seen->spill, ty); seen->len++; }
    bool res = false;
    if (data->kind == MK_TYPE) {
      const MirTypeDef *td = &module->type_defs.ptr[data->id];
      if (td->drop_fn1 != 0) res = known != NULL && known[td->drop_fn1 - 1];
      else res = drop_fields_park(module, td->fields, td->nfields, known, seen);
    } else {
      const MirAltDef *alt = &module->alts.ptr[data->id];
      for (uint32_t i = 0; i < alt->ncases && !res; i++)
        if (!mir_owns(alt->borrowed, i)) res = drop_fields_park(module, alt->cases[i].fields, alt->cases[i].nfields, known, seen);
    }
    if (--seen->len >= DROP_SEEN_INLINE) mir_tylist_truncate(&seen->spill, seen->spill.len - 1);
    return res;
  }
  default: return false;
  }
}

static bool field_drops(const MirModule *m, MirField f) { return !f.borrowed || m->types.kinds.ptr[mir_ty_unscoped(f.ty)]->kind == MK_IFACE; }
static bool drop_fields_park(const MirModule *module, const MirField *fields, uint32_t n, const bool *known, DropSeen *seen) {
  for (uint32_t i = 0; i < n; i++)
    if (field_drops(module, fields[i]) && drop_ty_parks(module, fields[i].ty, known, seen)) return true;
  return false;
}

static bool clone_ty_parks(const MirModule *module, MirTy ty, const bool *known, DropSeen *seen) {
  if (ty == MIR_NONE) return false;
  ty = mir_ty_unscoped(ty);
  const MirTyData *data = module->types.kinds.ptr[ty];
  switch ((MirTyKind)data->kind) {
  case MK_IFACE:
  case MK_FN:
  case MK_OBJ: return true;
  case MK_ARRAY: return clone_ty_parks(module, data->elem, known, seen);
  case MK_TYPE:
  case MK_ALTERNATIVE: {
    if (seen_contains(seen, ty)) return false;
    if (seen->len < DROP_SEEN_INLINE) seen->inline_buf[seen->len++] = ty;
    else { mir_tylist_push(&seen->spill, ty); seen->len++; }
    bool res = false;
    if (data->kind == MK_TYPE) {
      const MirTypeDef *td = &module->type_defs.ptr[data->id];
      if (td->clone_fn1 != 0) res = known != NULL && known[td->clone_fn1 - 1];
      else {
        for (uint32_t i = 0; i < td->nfields && !res; i++)
          res = clone_ty_parks(module, td->fields[i].ty, known, seen);
      }
    } else {
      const MirAltDef *alt = &module->alts.ptr[data->id];
      if (alt->clone_fn1 != 0) res = known != NULL && known[alt->clone_fn1 - 1];
      else {
        for (uint32_t i = 0; i < alt->ncases && !res; i++)
          for (uint32_t f = 0; f < alt->cases[i].nfields && !res; f++)
            res = clone_ty_parks(module, alt->cases[i].fields[f].ty, known, seen);
      }
    }
    if (--seen->len >= DROP_SEEN_INLINE) mir_tylist_truncate(&seen->spill, seen->spill.len - 1);
    return res;
  }
  default: return false;
  }
}

static bool rc_inst_parks(const MirModule *module, const MirFunc *func, const bool *known, const MirInst *inst) {
  if (inst->op != MOP_Drop && inst->op != MOP_Clone && inst->op != MOP_Release) return false;
  if (inst->op == MOP_Release && !mir_release_alt(inst) && inst->imm.tag != MI_TYPEMASK) return false;
  DropSeen seen = {0}; bool res = false;
  if (inst->op == MOP_Drop) {
    const uint32_t idx = inst->nargs > 1 ? 1u : 0u;
    if (func != NULL && idx < inst->nargs && inst->args[idx] < func->values.len) res = drop_ty_parks(module, func->values.ptr[inst->args[idx]], known, &seen);
  } else if (inst->op == MOP_Clone) {
    if (func != NULL && inst->nargs > 0 && inst->args[0] < func->values.len) res = clone_ty_parks(module, func->values.ptr[inst->args[0]], known, &seen);
  } else if (mir_release_alt(inst)) {
    const MirAltDef *alt = &module->alts.ptr[inst->imm.a];
    if (!mir_owns(alt->borrowed, inst->imm.b)) {
      const MirCaseDef *def = &alt->cases[inst->imm.b];
      for (uint32_t f = 0; f < def->nfields && !res; f++)
        if (!(f < 32 && ((inst->imm.c >> f) & 1) != 0) && field_drops(module, def->fields[f])) res = drop_ty_parks(module, def->fields[f].ty, known, &seen);
    }
  } else {
    const MirTypeDef *def = &module->type_defs.ptr[inst->imm.a];
    for (uint32_t f = 0; f < def->nfields && !res; f++)
      if (!mir_type_mask_has(module, &inst->imm, f) && field_drops(module, def->fields[f])) res = drop_ty_parks(module, def->fields[f].ty, known, &seen);
  }
  mir_tylist_free(&seen.spill);
  return res;
}

static bool parks_non_rc(const MirModule *module, const MirInst *inst) {
  return mir_call_ind(inst) || mir_call_method(inst) || inst->op == MOP_FaultSite || mir_release_is_iface_destroy(inst) ||
         (mir_call_ext(inst) && !module->externs.ptr[inst->imm.a].noreturn && !module->externs.ptr[inst->imm.a].leaf &&
          module->externs.ptr[inst->imm.a].role != MR_SHIELD_ENTER);
}
static bool parks_directly(const MirModule *m, const MirFunc *f, const MirInst *i) { return parks_non_rc(m, i) || rc_inst_parks(m, f, NULL, i); }
bool mir_inst_parks(const MirModule *m, const MirFunc *f, const bool *p, const MirInst *i) { return parks_non_rc(m, i) || (mir_call_fn(i) && p[i->imm.a]) || rc_inst_parks(m, f, p, i); }

static bool func_parks(const MirModule *module, const MirFunc *func, const bool *known) {
  if (known == NULL && func->depth_check) return true;
  for (size_t b = 0; b < func->blocks.len; b++)
    for (size_t i = 0; i < func->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &func->blocks.ptr[b].insts.ptr[i];
      if (known != NULL ? ((mir_call_fn(in) && known[in->imm.a]) || rc_inst_parks(module, func, known, in)) : parks_directly(module, func, in))
        return true;
    }
  return false;
}

bool *mir_parking_funcs(MsArena *arena, const MirModule *module) {
  bool *parks = MS_ARENA_NEW_ARRAY(arena, bool, module->funcs.len + 1);
  for (size_t f = 0; f < module->funcs.len; f++) parks[f] = module->funcs.ptr[f].linkage == ML_IMPORT || func_parks(module, &module->funcs.ptr[f], NULL);
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t f = 0; f < module->funcs.len; f++) if (!parks[f] && func_parks(module, &module->funcs.ptr[f], parks)) { parks[f] = true; changed = true; }
  }
  return parks;
}

bool mir_unwind_step(const MirModule *module, const MirFunc *func, const bool *parks, const MirInst *inst, MirUnwindState *state) {
  const uint8_t r = mir_call_ext(inst) ? module->externs.ptr[inst->imm.a].role : (uint8_t)MR_NONE;
  if (r == MR_UNWINDING || r == MR_SHIELD_ENTER) { *state = (MirUnwindState){.site = MIR_NONE}; return r == MR_UNWINDING; }
  if (inst->op == MOP_FaultSite) *state = (MirUnwindState){.pending = state->pending, .faulted = true, .site = inst->res};
  else if (mir_inst_parks(module, func, parks, inst)) state->pending = true;
  return false;
}

static bool fault_join(const MirBlockData *block, uint32_t *param) {
  if (block->term.kind != MT_CONDBR || block->insts.len != 0) return false;
  for (uint32_t i = 0; i < block->params.len; i++) if (block->params.ptr[i].value == block->term.value) { *param = i; return true; }
  return false;
}
static MirBlock unwind_target(const MirFunc *func, const bool *is_true, const MirTarget *target) {
  uint32_t param = 0; const MirBlockData *join = &func->blocks.ptr[target->block];
  return fault_join(join, &param) && param < target->nargs && is_true[target->args[param]] ? mir_term_target_const(&join->term, 0)->block : target->block;
}
bool *mir_unwind_entries(MsArena *arena, const MirModule *module, const bool *parks, const MirFunc *func) {
  const size_t n = func->blocks.len;
  bool *entry = MS_ARENA_NEW_ARRAY(arena, bool, n + 1), *is_true = MS_ARENA_NEW_ARRAY(arena, bool, func->values.len + 1), *reset = MS_ARENA_NEW_ARRAY(arena, bool, n + 1);
  MirBlock *work = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, n + 1); uint32_t head = 0, tail = 0;
  for (size_t b = 0; b < n; b++) for (size_t i = 0; i < func->blocks.ptr[b].insts.len; i++) {
    const MirInst *in = &func->blocks.ptr[b].insts.ptr[i];
    if (mir_const_bool(in) && in->res != MIR_NONE) is_true[in->res] = in->imm.a != 0;
  }
  for (size_t b = 0; b < n; b++) {
    const MirBlockData *block = &func->blocks.ptr[b];
    MirUnwindState state = {.site = MIR_NONE}; MirValue test = MIR_NONE; bool pre_test = false;
    for (size_t i = 0; i < block->insts.len; i++) {
      const MirInst *in = &block->insts.ptr[i]; const MirUnwindState prev = state;
      if (mir_unwind_step(module, func, parks, in, &state)) { test = in->res; pre_test = pre_test || prev.pending || prev.faulted; }
      else if (mir_call_ext(in) && module->externs.ptr[in->imm.a].role == MR_SHIELD_ENTER) { test = MIR_NONE; pre_test = false; }
    }
    const MirTerm *term = &block->term; const bool branches = term->kind == MT_CONDBR, tested = branches && test != MIR_NONE && term->value == test;
    const bool on_site = branches && state.site != MIR_NONE && term->value == state.site;
    if (tested) reset[b] = true; else if (pre_test) state.pending = true;
    for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
      if (!((branches && tested && k == 0) || state.pending || (state.faulted && !(branches && k == 1 && on_site)))) continue;
      const MirBlock to = unwind_target(func, is_true, mir_term_target_const(term, k));
      if (!entry[to]) { entry[to] = true; work[tail++] = to; }
    }
  }
  while (head < tail) {
    const MirBlock b = work[head++]; if (reset[b]) continue;
    for (uint32_t k = 0; k < mir_term_ntargets(&func->blocks.ptr[b].term); k++) {
      const MirBlock to = unwind_target(func, is_true, mir_term_target_const(&func->blocks.ptr[b].term, k));
      if (!entry[to]) { entry[to] = true; work[tail++] = to; }
    }
  }
  return entry;
}

MirValue mir_block_emit(MirModule *module, MirFunc *func, MirBlockData *block, MirOp op, const MirValue *args, uint32_t count, MirImm imm, MirTy ty, MirLoc loc) {
  const MirValue result = ty == MIR_NONE ? MIR_NONE : mir_new_value(func, ty);
  mir_inst_list_push(&block->insts, mir_inst(op, imm, result, loc, mir_args_copy(module, args, count), count));
  return result;
}
void mir_block_set_insts(MirBlockData *block, MirInstList *insts) { mir_inst_list_free(&block->insts); block->insts = *insts; *insts = (MirInstList){0}; }

/* ---- backend queries shared by emit and emit_cl ---- */

bool mir_call_temps_shared(const MirModule *module, const MirFunc *func, const MirInst *inst) {
  MirTy result = MIR_NONE;
  if (mir_call_ext(inst)) {
    const MirExtern *ext = &module->externs.ptr[inst->imm.a];
    if (ext->role != MR_BORROWS_ARGUMENT && ext->role != MR_VIEW_RESULT) return true;
    result = ext->ret;
  } else if (inst->res != MIR_NONE) {
    result = mir_value_ty(func, inst->res);
    if (mir_call_fn(inst) && inst->imm.a < module->funcs.len && !module->funcs.ptr[inst->imm.a].ret_borrowed) return true;
  } else return true;
  return mir_ty_data(module, result)->kind == MK_VOID || mir_is_scalar(module, result);
}

bool mir_extern_is_c(const MirModule *module, const MirExtern *def) {
  const MsSpan name = ms_names_span(&module->names, def->name);
  return !ms_span_starts_with_text(name, "msrt_") && !ms_span_starts_with_text(name, "msstd_");
}

bool mir_fault_exit(const MirModule *module, const MirFunc *func, uint32_t block_id, uint32_t index, uint32_t *exit) {
  const MirBlockData *block = &func->blocks.ptr[block_id];
  if (index >= block->insts.len) return false;
  const MirValue result = block->insts.ptr[index].res;
  if (result == MIR_NONE || block->term.kind != MT_CONDBR || block->term.a.nargs != 0) return false;
  bool has_site = false;
  for (size_t at = index + 1; at < block->insts.len; at++) {
    const MirInst *inst = &block->insts.ptr[at];
    if (inst->op == MOP_FaultSite && inst->args[0] == result) {
      if (inst->res == block->term.value) { *exit = block->term.a.block; return true; }
      has_site = true;
    } else if (has_site && module != NULL && mir_call_ext(inst) &&
               module->externs.ptr[inst->imm.a].role == MR_UNWINDING && inst->res == block->term.value) {
      *exit = block->term.a.block;
      return true;
    }
  }
  return false;
}

uint32_t mir_func_body_line(const MirFunc *func) {
  for (uint32_t b = 0; b < func->blocks.len; b++)
    for (uint32_t i = 0; i < func->blocks.ptr[b].insts.len; i++) {
      const MirLoc at = func->blocks.ptr[b].insts.ptr[i].loc;
      if (!mir_loc_none(at) && at.line != 0 && at.scope == 0) return at.line;
    }
  return func->loc.line;
}

void mir_glue_free(MirGlue *glue) { mir_glue_entry_list_free(&glue->entries); }
uint32_t mir_glue_find(const MirGlue *glue, MirGlueKind kind, MirTy ty, uint32_t a) {
  for (size_t i = 0; i < glue->entries.len; i++) if (glue->entries.ptr[i].kind == kind && glue->entries.ptr[i].ty == ty && glue->entries.ptr[i].a == a) return glue->entries.ptr[i].func;
  return MIR_NONE;
}

/* ---- MIR function builder (formerly mir_builder.c) ---- */

enum { MAX_READ_DEPTH = 100000 };

static MirBlockLinks *links_of(MirBuilder *builder, MirBlock block) { while (builder->links.len <= block) mir_block_links_list_push(&builder->links, (MirBlockLinks){0}); return &builder->links.ptr[block]; }
static void set_forward(MirBuilder *builder, MirValue from, MirValue to) { while (builder->forward.len <= from) mir_idlist_push(&builder->forward, MIR_NONE); builder->forward.ptr[from] = to; }
static MirValue resolve(MirBuilder *builder, MirValue value) {
  MirValue end = value;
  while (end < builder->forward.len && builder->forward.ptr[end] != MIR_NONE) end = builder->forward.ptr[end];
  if (end != value) builder->forward.ptr[value] = end;
  return end;
}

void mir_b_init(MirBuilder *builder, MirModule *module, MsName name, const MirParam *params, uint32_t count, MirTy ret) {
  *builder = (MirBuilder){.module = module, .loc = MIR_LOC_NONE};
  mir_func_init(module, &builder->func, name, params, count, ret);
  links_of(builder, 0)->sealed = true;
}

void mir_b_params(const MirBuilder *builder, MirValue *out, uint32_t count) {
  const MirBlockParamList *entry = &builder->func.blocks.ptr[0].params;
  for (uint32_t i = 0; i < count; i++) out[i] = i < entry->len ? entry->ptr[i].value : MIR_NONE;
}

MirBlock mir_b_new_block(MirBuilder *builder) { const MirBlock block = mir_new_block(&builder->func); links_of(builder, block)->sealed = false; return block; }
MirValue mir_b_add_block_param(MirBuilder *builder, MirBlock block, MirTy ty, MirMode mode) {
  const MirValue value = mir_new_value(&builder->func, ty);
  mir_block_param_list_push(&builder->func.blocks.ptr[block].params, (MirBlockParam){value, (uint8_t)mode}); return value;
}

MirValue mir_b_emit(MirBuilder *builder, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy res_ty) {
  const MirValue res = res_ty == MIR_NONE ? MIR_NONE : mir_new_value(&builder->func, res_ty);
  const MirInst inst = mir_inst(op, imm, res, builder->loc, mir_args_copy(builder->module, args, nargs), nargs);
  MirInstList *insts = &builder->func.blocks.ptr[builder->cur].insts; const uint32_t inst_idx = (uint32_t)insts->len;
  mir_inst_list_push(insts, inst);
  if (inst.res != MIR_NONE) {
    while (builder->def_block.len <= inst.res) { mir_idlist_push(&builder->def_block, MIR_NONE); mir_idlist_push(&builder->def_inst, MIR_NONE); }
    builder->def_block.ptr[inst.res] = builder->cur; builder->def_inst.ptr[inst.res] = inst_idx;
  }
  return inst.res;
}

MirValue mir_b_iconst(MirBuilder *builder, int64_t v) { return mir_b_emit(builder, MOP_Const, NULL, 0, (MirImm){.tag = MI_INT, .i = v}, MIR_INT); }
MirValue mir_b_bconst(MirBuilder *builder, bool v) { return mir_b_emit(builder, MOP_Const, NULL, 0, (MirImm){.tag = MI_BOOL, .a = v ? 1u : 0u}, MIR_BOOL); }
MirValue mir_b_unit(MirBuilder *builder) { return mir_b_emit(builder, MOP_Const, NULL, 0, (MirImm){0}, MIR_VOID); }
MirValue mir_b_binary(MirBuilder *b, MirBin kind, MirValue l, MirValue r) { return mir_b_emit2(b, MOP_Bin, l, r, mir_imm_kind(kind), mir_b_ty(b, l)); }
MirValue mir_b_binop(MirBuilder *b, MirOp op, MirValue l, MirValue r) { return mir_b_emit2(b, op, l, r, mir_imm_none(), mir_b_ty(b, l)); }
MirValue mir_b_icmp(MirBuilder *b, MirCc cc, MirValue l, MirValue r) {
  const MirValue args[2] = {l, r}; return mir_b_emit(b, MOP_Cmp, args, 2, mir_imm_cc(mir_b_ty(b, l) == MIR_UINT64 ? mir_cc_unsigned(cc) : cc), MIR_BOOL);
}
MirValue mir_b_select(MirBuilder *b, MirValue c, MirValue y, MirValue n) { const MirValue args[3] = {c, y, n}; return mir_b_emit(b, MOP_Select, args, 3, (MirImm){0}, mir_b_ty(b, y)); }
MirValue mir_b_call_rt(MirBuilder *b, uint32_t ext, const MirValue *args, uint32_t nargs) { return mir_b_emit(b, MOP_Call, args, nargs, (MirImm){.tag = MI_EXT, .a = ext}, b->module->externs.ptr[ext].ret); }

static bool is_variant_of(const MirModule *module, MirTy have, MirTy want) {
  const MirTyData *hd = mir_ty_data(module, have), *wd = mir_ty_data(module, want);
  if (hd->kind != MK_ALTERNATIVE || wd->kind != MK_ALTERNATIVE) return false;
  const MirAltDef *ha = &module->alts.ptr[hd->id], *wa = &module->alts.ptr[wd->id];
  if (ha->borrowed == 0 || wa->borrowed != 0 || ha->name != wa->name || ha->ncases < wa->ncases) return false;
  for (uint32_t i = 0; i < wa->ncases; i++) {
    const MirCaseDef *l = &ha->cases[i], *r = &wa->cases[i];
    if (l->name != r->name || l->nfields != r->nfields) return false;
    for (uint32_t f = 0; f < l->nfields; f++) if (l->fields[f].name != r->fields[f].name || l->fields[f].ty != r->fields[f].ty) return false;
  }
  return true;
}

MirValue mir_b_call(MirBuilder *builder, uint32_t func, const MirValue *args, uint32_t nargs) {
  const MirFunc *callee = &builder->module->funcs.ptr[func]; MirValue stack_args[16], *plain = NULL;
  for (uint32_t i = 0; i < nargs; i++)
    if (i < callee->nparams && callee->params[i].mode == MM_BORROW && is_variant_of(builder->module, mir_b_ty(builder, args[i]), callee->params[i].ty)) {
      if (plain == NULL) { plain = nargs <= 16 ? stack_args : ms_alloc_zeroed(nargs * sizeof *plain); __builtin_memcpy(plain, args, nargs * sizeof *plain); }
      plain[i] = mir_b_emit(builder, MOP_Conv, &args[i], 1, mir_imm_kind(MCA_ALT_PLAIN), callee->params[i].ty);
    }
  const MirValue result = mir_b_emit(builder, MOP_Call, plain != NULL ? plain : args, nargs, (MirImm){.tag = MI_FUNC, .a = func}, callee->ret);
  if (plain != NULL && plain != stack_args) ms_free(plain);
  return result;
}

/* ---- terminators ---- */

static MirTerm *end_term(MirBuilder *b, MirTermKind kind) { MirTerm *t = &b->func.blocks.ptr[b->cur].term; *t = (MirTerm){.kind = (uint8_t)kind, .value = MIR_NONE}; return t; }
static void record_term_edges(MirBuilder *b) {
  MirBlockData *blk = &b->func.blocks.ptr[b->cur]; blk->term_loc = b->loc;
  for (uint32_t i = 0; i < mir_term_ntargets(&blk->term); i++) mir_idlist_push(&links_of(b, mir_term_target(&blk->term, i)->block)->preds, b->cur);
}

void mir_b_br(MirBuilder *b, MirBlock to, const MirValue *args, uint32_t nargs) { end_term(b, MT_BR)->a = (MirTarget){to, mir_args_copy(b->module, args, nargs), nargs}; record_term_edges(b); }
void mir_b_br_if(MirBuilder *b, MirValue cond, MirBlock then, const MirValue *ta, uint32_t nthen, MirBlock otherwise, const MirValue *ea, uint32_t nelse) {
  MirTerm *t = end_term(b, MT_CONDBR); t->value = cond;
  t->a = (MirTarget){then, mir_args_copy(b->module, ta, nthen), nthen}; t->b = (MirTarget){otherwise, mir_args_copy(b->module, ea, nelse), nelse};
  record_term_edges(b);
}
void mir_b_switch(MirBuilder *b, MirValue value, const MirCase *cases, uint32_t ncases, MirBlock fallback) {
  MirTerm *t = end_term(b, MT_SWITCH); t->value = value; t->cases = MS_ARENA_NEW_ARRAY(&b->module->arena, MirCase, (size_t)ncases + 1);
  for (uint32_t i = 0; i < ncases; i++) t->cases[i] = (MirCase){cases[i].value, {cases[i].target.block, NULL, 0}};
  t->ncases = ncases; t->b = (MirTarget){fallback, NULL, 0}; record_term_edges(b);
}
void mir_b_ret(MirBuilder *b, MirValue value) { end_term(b, MT_RET)->value = value; record_term_edges(b); }
void mir_b_fault(MirBuilder *b, MirFault kind) { end_term(b, MT_FAULT)->fault = (uint8_t)kind; record_term_edges(b); }
void mir_b_unreachable(MirBuilder *b) { (void)end_term(b, MT_UNREACHABLE); record_term_edges(b); }

/* ---- variables ---- */

MirVar mir_b_declare_var(MirBuilder *b, MirTy ty, MirMode mode) { mir_var_info_list_push(&b->vars, (MirVarInfo){ty, (uint8_t)mode}); return (MirVar)(b->vars.len - 1); }
static void set_def(MirBuilder *b, MirVar var, MirBlock block, MirValue value) { mir_def_map_put(&b->defs, (MirVarBlock){var, block}, value); }
void mir_b_def_var(MirBuilder *b, MirVar var, MirValue value) { set_def(b, var, b->cur, value); }

static uint32_t param_index(const MirBuilder *b, MirBlock block, MirValue param) {
  const MirBlockParamList *p = &b->func.blocks.ptr[block].params;
  for (uint32_t i = 0; i < p->len; i++) if (p->ptr[i].value == param) return i;
  return (uint32_t)p->len;
}

static MirValue read_var(MirBuilder *builder, MirVar var, MirBlock block);

static void add_phi_operands(MirBuilder *b, MirVar var, MirBlock block, MirValue param) {
  const uint32_t index = param_index(b, block, param); const size_t npreds = links_of(b, block)->preds.len;
  for (size_t k = 0; k < npreds; k++) {
    bool seen = false;
    for (size_t j = 0; j < k && !seen; j++) seen = links_of(b, block)->preds.ptr[j] == links_of(b, block)->preds.ptr[k];
    if (seen) continue;
    const MirBlock pred = links_of(b, block)->preds.ptr[k]; const MirValue value = read_var(b, var, pred);
    MirTerm *term = &b->func.blocks.ptr[pred].term;
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      MirTarget *target = mir_term_target(term, t);
      if (target->block == block && target->nargs <= index) {
        const uint32_t next = index + 1; MirValue *grown = MS_ARENA_NEW_ARRAY(&b->module->arena, MirValue, next);
        if (target->nargs != 0) __builtin_memcpy(grown, target->args, sizeof(MirValue) * target->nargs);
        for (uint32_t i = target->nargs; i < next; i++) grown[i] = value;
        target->args = grown; target->nargs = next;
      }
    }
  }
}

static bool uniform_operand(MirBuilder *b, MirBlock block, uint32_t index, MirValue param, MirValue *same) {
  uint32_t edges = 0; *same = MIR_NONE; const size_t npreds = links_of(b, block)->preds.len;
  for (size_t k = 0; k < npreds; k++) {
    MirTerm *term = &b->func.blocks.ptr[links_of(b, block)->preds.ptr[k]].term;
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      const MirTarget *target = mir_term_target(term, t);
      if (target->block != block) continue;
      edges++;
      if (index >= target->nargs) return false;
      const MirValue operand = resolve(b, target->args[index]);
      if (operand == param) continue;
      if (*same != MIR_NONE && *same != operand) return false;
      *same = operand;
    }
  }
  return edges > 0 && *same != MIR_NONE;
}

static MirValue without_trivial_param(MirBuilder *b, MirVar var, MirBlock block, MirValue param) {
  const uint32_t index = param_index(b, block, param); MirValue same = MIR_NONE;
  if (!uniform_operand(b, block, index, param, &same)) return param;
  const size_t npreds = links_of(b, block)->preds.len;
  for (size_t k = 0; k < npreds; k++) {
    MirTerm *term = &b->func.blocks.ptr[links_of(b, block)->preds.ptr[k]].term;
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      MirTarget *target = mir_term_target(term, t);
      if (target->block == block && target->nargs > index) {
        for (uint32_t a = index + 1; a < target->nargs; a++) target->args[a - 1] = target->args[a];
        target->nargs--;
      }
    }
  }
  MirBlockParamList *params = &b->func.blocks.ptr[block].params;
  for (size_t at = (size_t)index + 1; at < params->len; at++) params->ptr[at - 1] = params->ptr[at];
  params->len--; set_def(b, var, block, same); set_forward(b, param, same);
  return same;
}

static MirValue read_var_slow(MirBuilder *b, MirVar var, MirBlock block) {
  const MirVarInfo info = b->vars.ptr[var]; const MirBlockLinks *links = links_of(b, block);
  if (!links->sealed) {
    const MirValue value = mir_b_add_block_param(b, block, info.ty, (MirMode)info.mode);
    MirBlockLinks *w = links_of(b, block); mir_var_list_push(&w->waiting_var, var); mir_idlist_push(&w->waiting_param, value);
    return value;
  }
  if (links->preds.len == 1) return read_var(b, var, links->preds.ptr[0]);
  if (links->preds.len == 0) { b->failed = true; return mir_b_iconst(b, 0); }
  const MirValue param = mir_b_add_block_param(b, block, info.ty, (MirMode)info.mode);
  set_def(b, var, block, param); add_phi_operands(b, var, block, param);
  return without_trivial_param(b, var, block, param);
}

static MirValue read_var(MirBuilder *b, MirVar var, MirBlock block) {
  const MirValue *known = mir_def_map_get(&b->defs, (MirVarBlock){var, block});
  if (known != NULL) return resolve(b, *known);
  if (++b->depth > MAX_READ_DEPTH) { b->failed = true; b->depth--; return MIR_NONE; }
  const MirValue value = read_var_slow(b, var, block);
  set_def(b, var, block, value); b->depth--; return value;
}

MirValue mir_b_use_var(MirBuilder *b, MirVar var) { return read_var(b, var, b->cur); }

void mir_b_seal_block(MirBuilder *b, MirBlock block) {
  if (links_of(b, block)->sealed) return;
  links_of(b, block)->sealed = true;
  const size_t count = links_of(b, block)->waiting_var.len;
  for (size_t i = 0; i < count; i++) {
    const MirBlockLinks *links = links_of(b, block);
    const MirVar var = links->waiting_var.ptr[i]; const MirValue param = links->waiting_param.ptr[i];
    add_phi_operands(b, var, block, param); (void)without_trivial_param(b, var, block, param);
  }
}

/* ---- finishing ---- */

bool mir_b_into_func(MirBuilder *b, MirFunc *out) {
  if (b->forward.len != 0) {
    for (size_t blk = 0; blk < b->func.blocks.len; blk++) {
      MirInstList *insts = &b->func.blocks.ptr[blk].insts;
      for (size_t at = 0; at < insts->len; at++) for (uint32_t a = 0; a < insts->ptr[at].nargs; a++) insts->ptr[at].args[a] = resolve(b, insts->ptr[at].args[a]);
      MirTerm *term = &b->func.blocks.ptr[blk].term;
      if ((term->kind == MT_CONDBR || term->kind == MT_SWITCH || term->kind == MT_RET) && term->value != MIR_NONE) term->value = resolve(b, term->value);
      for (uint32_t t = 0; t < mir_term_ntargets(term); t++) { MirTarget *target = mir_term_target(term, t); for (uint32_t a = 0; a < target->nargs; a++) target->args[a] = resolve(b, target->args[a]); }
    }
  }
  for (size_t i = 0; i < b->func.names.len; i++) b->func.names.ptr[i].value = resolve(b, b->func.names.ptr[i].value);
  const bool ok = !b->failed; *out = b->func;
  for (size_t i = 0; i < b->links.len; i++) { mir_idlist_free(&b->links.ptr[i].preds); mir_var_list_free(&b->links.ptr[i].waiting_var); mir_idlist_free(&b->links.ptr[i].waiting_param); }
  mir_block_links_list_free(&b->links); mir_var_info_list_free(&b->vars); mir_def_map_free(&b->defs);
  mir_idlist_free(&b->forward); mir_idlist_free(&b->def_block); mir_idlist_free(&b->def_inst);
  return ok;
}

bool mir_b_finish(MirBuilder *builder, uint32_t *id) {
  MirFunc func = {0}; MirModule *module = builder->module;
  if (!mir_b_into_func(builder, &func)) return false;
  *id = mir_add_func(module, &func); return true;
}

static MirValue array_elem_ptr(MirBuilder *b, MirValue arr, MirValue idx, MirTy elem) {
  MirLayouts l; mir_layouts_init(&l, b->module); const uint32_t stride = mir_type_mem(&l, elem).size; mir_layouts_free(&l);
  return mir_b_emit2(b, MOP_PtrAdd, arr, mir_b_binop(b, MOP_IMul, idx, mir_b_iconst(b, stride)), mir_imm_none(), MIR_PTR);
}
MirValue mir_b_array_get(MirBuilder *b, MirValue arr, MirValue idx, MirTy elem) { return mir_b_load(b, array_elem_ptr(b, arr, idx, elem), elem); }
void mir_b_array_set(MirBuilder *b, MirValue arr, MirValue idx, MirValue val, MirTy elem) {
  const MirValue at = array_elem_ptr(b, arr, idx, elem); const bool owns = mir_needs_drop(b->module, elem);
  const MirValue old = owns ? mir_b_take(b, at, elem) : MIR_NONE;
  mir_b_store_or_put(b, at, val, owns); if (owns) mir_b_drop(b, old);
}

void mir_b_free(MirBuilder *b, MirValue ptr) {
  const MirTy p = MIR_PTR; (void)mir_b_call_rt(b, mir_extern_get(b->module, ms_span_of_text("msrt_free"), &p, 1, MIR_VOID, true, MR_NONE), &ptr, 1);
}
