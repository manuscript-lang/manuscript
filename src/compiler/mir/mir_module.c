/* compiler/mir/mir_module.c: MIR modules, functions, types, shared pass helpers, and backend queries. */
#include "compiler/mir/mir_internal.h"

#include <math.h>

#include "base/fatal.h"
#include "base/hash.h"

const MirOpInfo mir_op_info[MOP_COUNT] = {
#define MIR_OP(id, name, res, fx) [MOP_##id] = {name, res, fx},
#include "compiler/mir/mir_ops.def"
#undef MIR_OP
};

static const char *const fbin_names[] = {
#define X(id, name) name,
    MIR_FBIN_LIST(X)
#undef X
};
static const char *const fun_names[] = {
#define X(id, name) name,
    MIR_FUN_LIST(X)
#undef X
};
static const char *const shift_names[] = {
#define X(id, name) name,
    MIR_SHIFT_LIST(X)
#undef X
};
static const char *const cast_names[] = {
#define X(id, name) name,
    MIR_CAST_LIST(X)
#undef X
};
static const char *const bitcount_names[] = {
#define X(id, name) name,
    MIR_BITCOUNT_LIST(X)
#undef X
};

static const char *const leaf_names[] = {
#define X(id, name) name,
    MIR_WORD_LIST(X)
#undef X
};

static const char *const ibin_names[] = {
#define X(id, name) name,
    MIR_IBIN_LIST(X)
#undef X
};
static const char *const ichk_names[] = {
#define X(id, name) name,
    MIR_ICHK_LIST(X)
#undef X
};

static const char *const vbin_names[] = {
#define X(id, name) name,
    MIR_VBIN_LIST(X)
#undef X
};
static const char *const vshuf_names[] = {
#define X(id, name) name,
    MIR_VSHUF_LIST(X)
#undef X
};
static const char *const vred_names[] = {
#define X(id, name) name,
    MIR_VRED_LIST(X)
#undef X
};

static uint32_t kind_count(MirOp op) {
  if (op == MOP_VecBin) return MVB_COUNT;
  if (op == MOP_VecReduce) return MVR_COUNT;
  if (op == MOP_VecShuffle) return MVS_COUNT;
  return op == MOP_FBin ? MFB_COUNT : op == MOP_FUn ? MFU_COUNT : op == MOP_Shift ? MSH_COUNT : op == MOP_Cast ? MCA_COUNT : op == MOP_BitCount ? MBC_COUNT : op == MOP_Leaf ? MWD_COUNT : op == MOP_IBin ? MIB_COUNT : op == MOP_IBinChk ? MIC_COUNT : 0;
}

uint32_t mir_vec_shuffle_source(MirVShuf kind, int64_t amount, uint32_t lanes, uint32_t i) {
  const uint32_t half = lanes / 2;
  switch (kind) {
  case MVS_ROT: return (uint32_t)(((int64_t)i + amount) % (int64_t)lanes);
  case MVS_ZIP_LO: return (i & 1) != 0 ? lanes + i / 2 : i / 2;
  case MVS_ZIP_HI: return (i & 1) != 0 ? lanes + half + i / 2 : half + i / 2;
  case MVS_EVEN: return 2 * i;
  case MVS_ODD: return 2 * i + 1;
  case MVS_REVERSE: return lanes - 1 - i;
  case MVS_COUNT: break;
  }
  return i;
}

bool mir_kind_valid(MirOp op, uint32_t kind) {
  return kind < kind_count(op);
}

const char *mir_kind_name(MirOp op, uint32_t kind) {
  if (!mir_kind_valid(op, kind)) return "?";
  if (op == MOP_VecBin) return vbin_names[kind];
  if (op == MOP_VecReduce) return vred_names[kind];
  if (op == MOP_VecShuffle) return vshuf_names[kind];
  return op == MOP_FBin ? fbin_names[kind] : op == MOP_FUn ? fun_names[kind] : op == MOP_Shift ? shift_names[kind] : op == MOP_Cast ? cast_names[kind] : op == MOP_Leaf ? leaf_names[kind] : op == MOP_IBin ? ibin_names[kind] : op == MOP_IBinChk ? ichk_names[kind] : bitcount_names[kind];
}

double mir_fbin_eval(MirFBin kind, double a, double b) {
  switch (kind) {
  case MFB_ADD: return a + b;
  case MFB_SUB: return a - b;
  case MFB_MUL: return a * b;
  case MFB_DIV: return a / b;
  default: return 0;
  }
}

double mir_fun_eval(MirFUn kind, double a) {
  switch (kind) {
  case MFU_NEG: return -a;
  case MFU_SQRT: return sqrt(a);
  case MFU_ABS: return fabs(a);
  case MFU_FLOOR: return floor(a);
  case MFU_CEIL: return ceil(a);
  case MFU_TRUNC: return trunc(a);
  default: return 0;
  }
}

static const MirTyKind builtin_kinds[MIR_BUILTIN_TYPES] = {
    MK_VOID,  MK_BOOL,   MK_INT,    MK_FLOAT,  MK_STR,    MK_BYTES,  MK_PTR,   MK_INT8,
    MK_INT16, MK_INT32,  MK_FLOAT32, MK_UINT8, MK_UINT16, MK_UINT32, MK_UINT64};

int64_t mir_cmp_id_span(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  MirIdSpan left, right;
  __builtin_memcpy(&left, a, sizeof left);
  __builtin_memcpy(&right, b, sizeof right);
  const int64_t c = ms_span_compare(left.name, right.name);
  return c != 0 ? c : (left.id < right.id ? -1 : (left.id > right.id ? 1 : 0));
}

void mir_module_init(MirModule *module) {
  *module = (MirModule){0};
  module->arena = ms_arena_new();
  ms_names_init(&module->names);
  ms_names_init(&module->strings);
  ms_names_init(&module->types.keys);
  ms_names_init(&module->opt_keys);
  module->entry = MIR_NONE;
  module->name = mir_name(module, ms_span_of_text("main"));
  for (size_t index = 0; index < MIR_BUILTIN_TYPES; index++) {
    const MirTyData data = {.kind = (uint8_t)builtin_kinds[index]};
    (void)mir_ty_intern(module, &data);
  }
}

void mir_module_free(MirModule *module) {
  for (size_t index = 0; index < module->funcs.len; index++) mir_func_release(&module->funcs.ptr[index]);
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
  mir_idlist_free(&module->opt_alts);
  ms_names_free(&module->opt_keys);
  mir_tydata_list_free(&module->types.kinds);
  ms_names_free(&module->types.keys);
  ms_names_free(&module->names);
  ms_names_free(&module->strings);
  ms_arena_free(&module->arena);
  *module = (MirModule){0};
}

bool mir_type_mask_has(const MirModule *module, const MirImm *imm, uint32_t field) {
  if (imm->c == 0) return field < 32 && ((imm->b >> field) & 1u) != 0;
  const uint32_t word = field / 32;
  if (word >= imm->c || (size_t)imm->b + word >= module->field_masks.len) return false;
  return ((module->field_masks.ptr[imm->b + word] >> (field % 32)) & 1u) != 0;
}

MirImm mir_type_mask_make(MirModule *module, uint32_t type, const uint32_t *words, uint32_t nwords) {
  while (nwords > 0 && words[nwords - 1] == 0) nwords--;
  if (nwords <= 1) return (MirImm){.tag = MI_TYPEMASK, .a = type, .b = nwords == 1 ? words[0] : 0, .c = 0};
  const uint32_t start = (uint32_t)module->field_masks.len;
  for (uint32_t w = 0; w < nwords; w++) mir_idlist_push(&module->field_masks, words[w]);
  return (MirImm){.tag = MI_TYPEMASK, .a = type, .b = start, .c = nwords};
}

MirImm mir_type_mask_one(MirModule *module, uint32_t type, uint32_t low_mask, uint32_t field) {
  if (field < 32) return (MirImm){.tag = MI_TYPEMASK, .a = type, .b = low_mask | (UINT32_C(1) << field), .c = 0};
  const uint32_t nwords = field / 32 + 1, start = (uint32_t)module->field_masks.len;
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
  for (size_t i = 0; i < module->funcs.len; i++) index_add(&module->by_func, module->funcs.ptr[i].name, (uint32_t)i);
}

static MsSpan opt_key(const MirTy *elem) { return ms_span_of((const uint8_t *)elem, sizeof *elem); }

static void mir_opt_index(MirModule *module, MirTy elem, uint32_t alt) {
  const MsName key = ms_names_intern(&module->opt_keys, opt_key(&elem));
  while (module->opt_alts.len <= key) mir_idlist_push(&module->opt_alts, MIR_NONE);
  module->opt_alts.ptr[key] = alt;
}

void mir_decls_reindex(MirModule *module) {
  mir_funcs_reindex(module);
  mir_idlist_clear(&module->by_type);
  for (size_t i = 0; i < module->type_defs.len; i++) index_add(&module->by_type, module->type_defs.ptr[i].name, (uint32_t)i);
  mir_idlist_clear(&module->by_extern);
  for (size_t i = 0; i < module->externs.len; i++) index_add(&module->by_extern, module->externs.ptr[i].name, (uint32_t)i);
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
  for (uint32_t i = 0; i < data->nargs; i++) put32(key + KEY_HEADER_BYTES + (size_t)i * 4, data->args[i]);
  return KEY_HEADER_BYTES + (size_t)data->nargs * 4;
}

static uint8_t initial_drop_cache(uint8_t kind) {
  switch ((MirTyKind)kind) {
  case MK_VOID: case MK_BOOL: case MK_INT: case MK_INT8: case MK_INT16: case MK_INT32:
  case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64: case MK_FLOAT: case MK_FLOAT32:
  case MK_PTR: case MK_REF: case MK_VEC: return 1;
  case MK_STR: case MK_BYTES: case MK_LIST: case MK_OBJ: case MK_FN: case MK_IFACE: return 2;
  case MK_TYPE: case MK_ALT: case MK_ARRAY: return 0;
  }
  return 2;
}

static MsSpan make_ty_key(const MirTyData *data, uint8_t *inline_buf, MsList *heap) {
  uint8_t *buf = data->nargs > KEY_INLINE_ARGS
                     ? ms_list_extend(heap, 1, KEY_HEADER_BYTES + (size_t)data->nargs * 4)
                     : inline_buf;
  return ms_span_of(buf, pack_key(data, buf));
}

MirTy mir_ty_intern(MirModule *module, const MirTyData *data) {
  uint8_t inline_key[KEY_HEADER_BYTES + KEY_INLINE_ARGS * 4];
  MsList heap = {0};
  const MsSpan key = make_ty_key(data, inline_key, &heap);
  MirTyTable *table = &module->types;
  const MsName id = ms_names_intern(&table->keys, key);
  if (heap.ptr != NULL) ms_list_free(&heap);
  if (id == table->kinds.len) {
    MirTyData *copy = MS_ARENA_NEW(&module->arena, MirTyData);
    *copy = *data;
    atomic_init(&copy->drop_cache, initial_drop_cache(copy->kind));
    if (copy->nargs != 0) {
      MirTy *args = MS_ARENA_NEW_ARRAY(&module->arena, MirTy, copy->nargs);
      __builtin_memcpy(args, copy->args, sizeof(MirTy) * copy->nargs);
      copy->args = args;
    }
    mir_tydata_list_push(&table->kinds, copy);
  }
  return id;
}

bool mir_ty_find(const MirModule *module, const MirTyData *data, MirTy *out) {
  uint8_t inline_key[KEY_HEADER_BYTES + KEY_INLINE_ARGS * 4];
  MsList heap = {0};
  const MsSpan key = make_ty_key(data, inline_key, &heap);
  MsName id = 0;
  const bool found = ms_names_find(&module->types.keys, key, &id);
  if (heap.ptr != NULL) ms_list_free(&heap);
  if (found) *out = id;
  return found;
}

MirTy mir_ty_list(MirModule *module, MirTy elem) { return mir_ty_intern(module, &(MirTyData){.kind = MK_LIST, .elem = elem}); }
static bool holds_ref_in(const MirModule *module, MirTy ty, MirTyList *path) {
  ty = mir_ty_unscoped(ty);
  for (size_t i = 0; i < path->len; i++) if (path->ptr[i] == ty) return false;
  const MirTyData *data = mir_ty_data(module, ty);
  bool found = false;
  mir_tylist_push(path, ty);
  switch ((MirTyKind)data->kind) {
  case MK_REF: found = true; break;
  case MK_LIST: case MK_ARRAY: found = holds_ref_in(module, data->elem, path); break;
  case MK_OBJ: for (uint32_t i = 0; i < data->nargs && !found; i++) found = holds_ref_in(module, data->args[i], path); break;
  case MK_TYPE: {
    const MirTypeDef *def = &module->type_defs.ptr[data->id];
    for (uint32_t i = 0; i < def->nfields && !found; i++) found = holds_ref_in(module, def->fields[i].ty, path);
    break;
  }
  case MK_ALT: {
    const MirAltDef *def = &module->alts.ptr[data->id];
    for (uint32_t c = 0; c < def->ncases && !found; c++) {
      for (uint32_t f = 0; f < def->cases[c].nfields && !found; f++) found = holds_ref_in(module, def->cases[c].fields[f].ty, path);
    }
    break;
  }
  default: break;
  }
  mir_tylist_truncate(path, path->len - 1);
  return found;
}

bool mir_ty_holds_ref(const MirModule *module, MirTy ty) {
  MirTyList path = {0};
  const bool found = holds_ref_in(module, ty, &path);
  mir_tylist_free(&path);
  return found;
}

MirTy mir_ty_ref(MirModule *module, MirTy elem) { return mir_ty_intern(module, &(MirTyData){.kind = MK_REF, .elem = elem}); }
MirTy mir_ty_vec(MirModule *module, MirTy elem, uint32_t lanes) {
  return mir_ty_intern(module, &(MirTyData){.kind = MK_VEC, .elem = elem, .id = lanes});
}
MirTy mir_ty_array(MirModule *module, MirTy elem, uint32_t len) {
  return mir_ty_intern(module, &(MirTyData){.kind = MK_ARRAY, .elem = elem, .id = len});
}
bool mir_ty_opt_find(const MirModule *module, MirTy elem, MirTy *out) {
  MsName key = 0;
  if (!ms_names_find(&module->opt_keys, opt_key(&elem), &key)) return false;
  const MirTyData data = mir_ty_alt_key(module, module->opt_alts.ptr[key]);
  return mir_ty_find(module, &data, out);
}

MirTy mir_ty_opt(MirModule *module, MirTy elem) {
  MirTy found = 0;
  if (mir_ty_opt_find(module, elem, &found)) return found;
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "opt<");
  mir_print_ty(module, elem, &text);
  ms_strbuild_append_byte(&text, '>');
  const uint32_t alt = mir_add_alt(module, mir_name(module, ms_strbuild_span(&text)));
  ms_strbuild_free(&text);
  MirCaseDef *cases = MS_ARENA_NEW_ARRAY(&module->arena, MirCaseDef, 2);
  MirField *field = MS_ARENA_NEW(&module->arena, MirField);
  *field = (MirField){.name = mir_name(module, ms_span_of_text("value")), .ty = elem};
  cases[0] = (MirCaseDef){.name = mir_name(module, ms_span_of_text("none"))};
  cases[1] = (MirCaseDef){.name = mir_name(module, ms_span_of_text("some")), .fields = field, .nfields = 1};
  module->alts.ptr[alt].cases = cases;
  module->alts.ptr[alt].ncases = 2;
  module->alts.ptr[alt].std = MSTD_OPTION;
  mir_opt_index(module, elem, alt);
  return mir_ty_alt(module, alt);
}
MirTy mir_ty_type(MirModule *module, uint32_t id) { return mir_ty_intern(module, &(MirTyData){.kind = MK_TYPE, .id = id}); }
MirTyData mir_ty_alt_key(const MirModule *module, uint32_t id) {
  const MirAltDef *def = &module->alts.ptr[id];
  const bool opt = def->std == MSTD_OPTION;
  return (MirTyData){.kind = MK_ALT, .id = id, .is_opt = opt, .elem = opt ? def->cases[1].fields[0].ty : 0};
}
MirTy mir_ty_alt(MirModule *module, uint32_t id) {
  const MirTyData key = mir_ty_alt_key(module, id);
  return mir_ty_intern(module, &key);
}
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
  for (uint32_t i = 0; i < count; i++) {
    /* An array field is a heap block the record owns, so the record frees it even when no element needs a drop. */
    if (fields[i].borrowed) continue;
    if (module->types.kinds.ptr[mir_ty_unscoped(fields[i].ty)]->kind == MK_ARRAY || needs_drop_in(module, fields[i].ty, seen)) return true;
  }
  return false;
}

static bool needs_drop_in(const MirModule *module, MirTy type, DropSeen *seen) {
  type = mir_ty_unscoped(type);
  MirTyData *data = module->types.kinds.ptr[type];
  const uint8_t cached = atomic_load_explicit(&data->drop_cache, memory_order_relaxed);
  if (cached != 0) return cached == 2;
  bool result = false;
  if (data->kind == MK_ARRAY) {
    result = needs_drop_in(module, data->elem, seen);
  } else if (seen_contains(seen, type)) {
    return true;
  } else {
    if (seen->len < DROP_SEEN_INLINE) seen->inline_buf[seen->len++] = type;
    else { mir_tylist_push(&seen->spill, type); seen->len++; }
    if (data->kind == MK_TYPE) {
      result = module->type_defs.ptr[data->id].drop_fn1 != 0 ||
               fields_need_drop(module, module->type_defs.ptr[data->id].fields,
                                module->type_defs.ptr[data->id].nfields, seen);
    } else {
      const MirAltDef *alt = &module->alts.ptr[data->id];
      for (uint32_t i = 0; i < alt->ncases && !result; i++) {
        if (!mir_owns(alt->borrowed, i)) {
          result = fields_need_drop(module, alt->cases[i].fields, alt->cases[i].nfields, seen);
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

/* ---- shared pass helpers (merged from mir_pass.c) ---- */

uint32_t mir_extern_get(MirModule *module, MsSpan name, const MirTy *params, uint32_t nparams, MirTy ret,
                        bool leaf, MirRole role) {
  const MsName symbol = mir_name(module, name);
  const uint32_t found = mir_extern_by_name(module, symbol);
  if (found != MIR_NONE) return found;
  MirExtern external = {.name = symbol,
                        .params = MS_ARENA_NEW_ARRAY(&module->arena, MirParam, nparams),
                        .nparams = nparams, .ret = ret, .leaf = leaf, .role = (uint8_t)role};
  for (uint32_t i = 0; i < nparams; i++) external.params[i] = (MirParam){params[i], MM_BORROW};
  return mir_add_extern(module, &external);
}

static bool plain_in(const MirModule *module, MirTy ty, MirTyList *path, bool allow_ptr);

static bool plain_all(const MirModule *module, MirTy ty, const MirTy *types, uint32_t count, MirTyList *path,
                      bool allow_ptr) {
  mir_tylist_push(path, ty);
  bool plain = true;
  for (uint32_t i = 0; i < count && plain; i++) plain = plain_in(module, types[i], path, allow_ptr);
  mir_tylist_truncate(path, path->len - 1);
  return plain;
}

static bool plain_fields(const MirModule *module, MirTy ty, const MirField *fields, uint32_t count,
                         MirTyList *path, bool allow_ptr) {
  mir_tylist_push(path, ty);
  bool plain = true;
  for (uint32_t i = 0; i < count && plain; i++) plain = plain_in(module, fields[i].ty, path, allow_ptr);
  mir_tylist_truncate(path, path->len - 1);
  return plain;
}

static bool plain_in(const MirModule *module, MirTy ty, MirTyList *path, bool allow_ptr) {
  for (size_t i = 0; i < path->len; i++) if (path->ptr[i] == ty) return true;
  const MirTyData *data = mir_ty_data(module, ty);
  switch ((MirTyKind)data->kind) {
  case MK_FN: case MK_IFACE: return false;
  case MK_PTR: case MK_REF: return allow_ptr;
  case MK_OBJ: return data->obj_class != MIR_OBJ_HANDLE && plain_all(module, ty, data->args, data->nargs, path, allow_ptr);
  case MK_ARRAY: return false; /* frame or heap storage the value only points to */
  case MK_VEC: return true;
  case MK_LIST: return plain_all(module, ty, &data->elem, 1, path, allow_ptr);
  case MK_TYPE:
    return module->type_defs.ptr[data->id].drop_fn1 == 0 &&
           plain_fields(module, ty, module->type_defs.ptr[data->id].fields,
                        module->type_defs.ptr[data->id].nfields, path, allow_ptr);
  case MK_ALT: {
    const MirAltDef *def = &module->alts.ptr[data->id];
    for (uint32_t i = 0; i < def->ncases; i++) {
      if (!plain_fields(module, ty, def->cases[i].fields, def->cases[i].nfields, path, allow_ptr)) return false;
    }
    return true;
  }
  default: return true;
  }
}

bool mir_is_plain_memory(const MirModule *module, MirTy ty, bool allow_ptr) {
  MirTyList path = {0};
  const bool plain = plain_in(module, ty, &path, allow_ptr);
  mir_tylist_free(&path);
  return plain;
}

bool mir_drops_plain_memory(const MirModule *module, MirTy ty) { return mir_is_plain_memory(module, ty, true); }

MirValue *mir_args_copy(MirModule *module, const MirValue *args, uint32_t count) {
  MirValue *copy = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, count);
  if (count != 0) __builtin_memcpy(copy, args, sizeof(MirValue) * count);
  return copy;
}

MirInst mir_inst(MirOp op, MirImm imm, MirValue res, MirLoc loc, MirValue *args, uint32_t count) {
  MirInst inst = {.res = res, .loc = loc, .args = args, .nargs = count};
  mir_set_op(&inst, op, imm);
  return inst;
}

MirFunc mir_func_stand_in(MirModule *module, const MirFunc *func) {
  MirFunc stand_in;
  mir_func_init(module, &stand_in, MS_NAME_EMPTY, func->params, func->nparams, func->ret);
  stand_in.ret_borrowed = func->ret_borrowed;
  stand_in.ret_view = func->ret_view;
  return stand_in;
}

static bool parks_directly(const MirModule *module, const MirInst *inst) {
  if (mir_call_ind(inst) || mir_call_method(inst) || inst->op == MOP_FaultSite) return true;
  return mir_call_ext(inst) &&
         !module->externs.ptr[inst->imm.a].noreturn && !module->externs.ptr[inst->imm.a].leaf;
}

bool mir_inst_parks(const MirModule *module, const bool *parks, const MirInst *inst) {
  return parks_directly(module, inst) ||
         (mir_call_fn(inst) && parks[inst->imm.a]);
}

static bool func_parks(const MirModule *module, const MirFunc *func, const bool *known) {
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      const MirInst *in = &insts->ptr[i];
      if (known != NULL ? (mir_call_fn(in) && known[in->imm.a])
                        : parks_directly(module, in)) {
        return true;
      }
    }
  }
  return false;
}

bool *mir_parking_funcs(MsArena *arena, const MirModule *module) {
  bool *parks = MS_ARENA_NEW_ARRAY(arena, bool, module->funcs.len + 1);
  for (size_t f = 0; f < module->funcs.len; f++) {
    parks[f] = module->funcs.ptr[f].linkage == ML_IMPORT || func_parks(module, &module->funcs.ptr[f], NULL);
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t f = 0; f < module->funcs.len; f++) {
      if (!parks[f] && func_parks(module, &module->funcs.ptr[f], parks)) { parks[f] = true; changed = true; }
    }
  }
  return parks;
}

bool mir_unwind_step(const MirModule *module, const bool *parks, const MirInst *inst, MirUnwindState *state) {
  if (mir_call_ext(inst) && module->externs.ptr[inst->imm.a].role == MR_UNWINDING) {
    *state = (MirUnwindState){.site = MIR_NONE};
    return true;
  }
  if (inst->op == MOP_FaultSite) *state = (MirUnwindState){.pending = state->pending, .faulted = true, .site = inst->res};
  else if (mir_inst_parks(module, parks, inst)) state->pending = true;
  return false;
}

/* The index of the parameter of `block` its conditional branch tests, when the block does nothing else: the
 * join after an expanded checked operation, which the fault path enters passing true. */
static bool fault_join(const MirBlockData *block, uint32_t *param) {
  if (block->term.kind != MT_CONDBR || block->insts.len != 0) return false;
  for (uint32_t i = 0; i < block->params.len; i++) {
    if (block->params.ptr[i].value == block->term.value) { *param = i; return true; }
  }
  return false;
}

bool *mir_unwind_entries(MsArena *arena, const MirModule *module, const bool *parks, const MirFunc *func) {
  const size_t n = func->blocks.len;
  bool *entry = MS_ARENA_NEW_ARRAY(arena, bool, n + 1);
  bool *is_true = MS_ARENA_NEW_ARRAY(arena, bool, func->values.len + 1);
  for (size_t b = 0; b < n; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      if (mir_const_bool(&insts->ptr[i]) && insts->ptr[i].res != MIR_NONE) is_true[insts->ptr[i].res] = insts->ptr[i].imm.a != 0;
    }
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t b = 0; b < n; b++) {
      const MirBlockData *block = &func->blocks.ptr[b];
      MirUnwindState state = {.pending = entry[b], .site = MIR_NONE};
      MirValue test = MIR_NONE;
      for (size_t i = 0; i < block->insts.len; i++) {
        if (mir_unwind_step(module, parks, &block->insts.ptr[i], &state)) test = block->insts.ptr[i].res;
      }
      const MirTerm *term = &block->term;
      const bool branches = term->kind == MT_CONDBR, on_site = branches && state.site != MIR_NONE && term->value == state.site;
      const bool tested = test != MIR_NONE && term->value == test;
      for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
        const bool clear_edge = branches && k == 1;
        const bool set = (branches && tested && k == 0) || state.pending || (state.faulted && !(clear_edge && on_site));
        const MirTarget *target = mir_term_target_const(term, k);
        uint32_t param = 0;
        /* A fault path into a join that tests it: the flag is set only where the join leaves for its exit. */
        const MirBlockData *join = &func->blocks.ptr[target->block];
        const bool posted = fault_join(join, &param) && param < target->nargs && is_true[target->args[param]];
        const MirBlock to = posted ? mir_term_target_const(&join->term, 0)->block : target->block;
        if (set && !entry[to]) entry[to] = changed = true;
      }
    }
  }
  return entry;
}

MirValue mir_block_emit(MirModule *module, MirFunc *func, MirBlockData *block, MirOp op, const MirValue *args,
                        uint32_t count, MirImm imm, MirTy ty, MirLoc loc) {
  const MirValue result = ty == MIR_NONE ? MIR_NONE : mir_new_value(func, ty);
  mir_inst_list_push(&block->insts, mir_inst(op, imm, result, loc, mir_args_copy(module, args, count), count));
  return result;
}

void mir_block_set_insts(MirBlockData *block, MirInstList *insts) {
  mir_inst_list_free(&block->insts);
  block->insts = *insts;
  *insts = (MirInstList){0};
}

void mir_func_replace_uses(MirFunc *func, MirValue from, MirValue to) {
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirBlockData *blk = &func->blocks.ptr[bi];
    for (size_t ii = 0; ii < blk->insts.len; ii++) {
      for (uint32_t a = 0; a < blk->insts.ptr[ii].nargs; a++) {
        if (blk->insts.ptr[ii].args[a] == from) blk->insts.ptr[ii].args[a] = to;
      }
    }
    MirTerm *t = &blk->term;
    if ((t->kind == MT_CONDBR || t->kind == MT_SWITCH || t->kind == MT_RET) && t->value == from) t->value = to;
    const uint32_t nt = mir_term_ntargets(t);
    for (uint32_t k = 0; k < nt; k++) {
      MirTarget *tg = mir_term_target(t, k);
      for (uint32_t a = 0; a < tg->nargs; a++) if (tg->args[a] == from) tg->args[a] = to;
    }
  }
}

/* ---- backend queries shared by emit and emit_cl ---- */

bool mir_call_temps_shared(const MirModule *module, const MirFunc *func, const MirInst *inst) {
  MirTy result = MIR_NONE;
  if (mir_call_ext(inst)) {
    const MirExtern *ext = &module->externs.ptr[inst->imm.a];
    if (ext->role != MR_BORROWS_ARGUMENT && ext->role != MR_VIEW_RESULT) return true;
    result = ext->ret;
  } else if (inst->res != MIR_NONE) {
    result = mir_value_ty(func, inst->res);
    if (mir_call_fn(inst) && inst->imm.a < module->funcs.len &&
        !module->funcs.ptr[inst->imm.a].ret_borrowed) {
      return true;
    }
  } else {
    return true;
  }
  return mir_ty_data(module, result)->kind == MK_VOID || mir_is_scalar(module, result);
}

bool mir_extern_is_c(const MirModule *module, const MirExtern *def) {
  const MsSpan name = ms_names_span(&module->names, def->name);
  return !ms_span_starts_with_text(name, "msrt_") && !ms_span_starts_with_text(name, "msstd_");
}

bool mir_fault_exit(const MirFunc *func, uint32_t block_id, uint32_t index, uint32_t *exit) {
  const MirBlockData *block = &func->blocks.ptr[block_id];
  if (index >= block->insts.len) return false;
  const MirValue result = block->insts.ptr[index].res;
  if (result == MIR_NONE || block->term.kind != MT_CONDBR || block->term.a.nargs != 0) return false;
  for (size_t at = index + 1; at < block->insts.len; at++) {
    const MirInst *test = &block->insts.ptr[at];
    if (test->op == MOP_FaultSite && test->args[0] == result && test->res == block->term.value) {
      *exit = block->term.a.block;
      return true;
    }
  }
  return false;
}

uint32_t mir_func_body_line(const MirFunc *func) {
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (uint32_t i = 0; i < data->insts.len; i++) {
      const MirLoc at = data->insts.ptr[i].loc;
      if (!mir_loc_none(at) && at.line != 0 && at.scope == 0) return at.line;
    }
  }
  return func->loc.line;
}

MirTy mir_list_elem(const MirModule *module, MirTy list_ty) {
  const MirTyData *data = mir_ty_data(module, list_ty);
  return data->kind == MK_BYTES ? MIR_UINT8 : data->elem;
}

void mir_glue_free(MirGlue *glue) { mir_glue_entry_list_free(&glue->entries); }

uint32_t mir_glue_find(const MirGlue *glue, MirGlueKind kind, MirTy ty, uint32_t a) {
  for (size_t i = 0; i < glue->entries.len; i++) {
    const MirGlueEntry *e = &glue->entries.ptr[i];
    if (e->kind == kind && e->ty == ty && e->a == a) { return e->func; }
  }
  return MIR_NONE;
}
