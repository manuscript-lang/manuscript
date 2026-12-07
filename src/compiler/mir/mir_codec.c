/* compiler/mir/mir_codec.c: see mir_codec.h.
 *
 * One routine per structure serves both directions: `Codec.writing` says whether a field is written from, or read
 * into, the variable it names, so the two directions cannot drift apart. Integers are LEB128 (signed ones zigzag).
 * A count read from the bytes is bounded by the bytes left (every element takes at least one), so cut or hostile
 * input fails instead of allocating without bound. */
#include "compiler/mir/mir_codec.h"

#include "base/alloc.h"

enum { CODEC_VERSION = 1 };

typedef struct Codec {
  MirModule *module;
  bool writing;
  bool bad;
  const char *why;
  MsStrBuild *out;
  MsSpan in;
  size_t at;
} Codec;

static void fail(Codec *c, const char *why) {
  if (!c->bad) {
    c->bad = true;
    c->why = why;
  }
}

/* ---- primitives ---- */

static void c_u64(Codec *c, uint64_t *value) {
  if (c->writing) {
    uint64_t rest = *value;
    while (rest >= 0x80) {
      ms_strbuild_append_byte(c->out, (uint8_t)(rest | 0x80));
      rest >>= 7;
    }
    ms_strbuild_append_byte(c->out, (uint8_t)rest);
    return;
  }
  uint64_t result = 0;
  for (uint32_t shift = 0; shift < 70; shift += 7) {
    if (c->bad || c->at >= c->in.len) {
      fail(c, "the bytes end inside a number");
      *value = 0;
      return;
    }
    const uint8_t byte = c->in.ptr[c->at++];
    if (shift == 63 && byte > 1) {
      fail(c, "a number does not fit 64 bits");
      *value = 0;
      return;
    }
    result |= (uint64_t)(byte & 0x7f) << shift;
    if ((byte & 0x80) == 0) {
      *value = result;
      return;
    }
  }
  fail(c, "a number is too long");
  *value = 0;
}

static void c_u32(Codec *c, uint32_t *value) {
  uint64_t wide = *value;
  c_u64(c, &wide);
  if (!c->writing) {
    if (wide > UINT32_MAX) {
      fail(c, "a number does not fit 32 bits");
      wide = 0;
    }
    *value = (uint32_t)wide;
  }
}

static void c_i64(Codec *c, int64_t *value) {
  uint64_t zigzag = c->writing ? ((uint64_t)*value << 1) ^ (uint64_t)(*value >> 63) : 0;
  c_u64(c, &zigzag);
  if (!c->writing) {
    *value = (int64_t)(zigzag >> 1) ^ -(int64_t)(zigzag & 1);
  }
}

static void c_u8(Codec *c, uint8_t *value) {
  uint32_t wide = *value;
  c_u32(c, &wide);
  if (!c->writing) {
    if (wide > UINT8_MAX) {
      fail(c, "a byte is out of range");
      wide = 0;
    }
    *value = (uint8_t)wide;
  }
}

static void c_bool(Codec *c, bool *value) {
  uint8_t byte = *value ? 1 : 0;
  c_u8(c, &byte);
  *value = byte != 0;
}

/* A count of elements: read counts are bounded by the bytes left. */
static void c_count(Codec *c, uint32_t *count) {
  c_u32(c, count);
  if (!c->writing && *count > c->in.len - c->at) {
    fail(c, "a count is larger than the bytes left");
    *count = 0;
  }
}

/* An array in the module arena: written from `*array`, read into a fresh one. */
#define C_ARRAY(c, array, count, T)                                                                          \
  do {                                                                                                       \
    c_count((c), &(count));                                                                                  \
    if (!(c)->writing) {                                                                                     \
      (array) = (count) != 0 ? MS_ARENA_NEW_ARRAY(&(c)->module->arena, T, (count)) : NULL;                   \
    }                                                                                                        \
  } while (0)

/* A heap list: elements are coded one by one and pushed on read. */
#define C_LIST(c, list, T, push, code)                                                                       \
  do {                                                                                                       \
    uint32_t n_ = (uint32_t)(list).len;                                                                      \
    c_count((c), &n_);                                                                                       \
    for (uint32_t i_ = 0; i_ < n_ && !(c)->bad; i_++) {                                                      \
      T item_ = (c)->writing ? (list).ptr[i_] : (T){0};                                                      \
      code((c), &item_);                                                                                     \
      if (!(c)->writing) { /* pushed even after a failure, so the module's free releases what it holds */    \
        push(&(list), item_);                                                                                \
      }                                                                                                      \
    }                                                                                                        \
  } while (0)

static void c_span(Codec *c, MsSpan *span) {
  uint32_t length = (uint32_t)span->len;
  c_count(c, &length);
  if (c->writing) {
    ms_strbuild_append(c->out, *span);
    return;
  }
  if (c->bad || length > c->in.len - c->at) {
    fail(c, "a text is cut short");
    *span = (MsSpan){0};
    return;
  }
  *span = ms_arena_copy(&c->module->arena, ms_span_of(c->in.ptr + c->at, length));
  c->at += length;
}

/* ---- instructions and blocks ---- */

static void c_loc(Codec *c, MirLoc *loc) {
  c_u32(c, &loc->file);
  c_u32(c, &loc->line);
  c_u32(c, &loc->col);
  c_u32(c, &loc->scope);
}

static void c_imm(Codec *c, MirImm *imm) {
  c_u8(c, &imm->tag);
  c_u32(c, &imm->a);
  c_u32(c, &imm->b);
  c_u32(c, &imm->c);
  c_i64(c, &imm->i);
}

static void c_values(Codec *c, MirValue **values, uint32_t *count) {
  C_ARRAY(c, *values, *count, MirValue);
  for (uint32_t i = 0; i < *count && !c->bad; i++) {
    c_u32(c, &(*values)[i]);
  }
}

static void c_inst(Codec *c, MirInst *inst) {
  c_u8(c, &inst->op);
  c_u32(c, &inst->res);
  c_imm(c, &inst->imm);
  c_loc(c, &inst->loc);
  c_values(c, &inst->args, &inst->nargs);
}

static void c_target(Codec *c, MirTarget *target) {
  c_u32(c, &target->block);
  c_values(c, &target->args, &target->nargs);
}

static void c_term(Codec *c, MirTerm *term) {
  c_u8(c, &term->kind);
  c_u32(c, &term->value);
  c_target(c, &term->a);
  c_target(c, &term->b);
  C_ARRAY(c, term->cases, term->ncases, MirCase);
  for (uint32_t i = 0; i < term->ncases && !c->bad; i++) {
    c_i64(c, &term->cases[i].value);
    c_target(c, &term->cases[i].target);
  }
  c_u8(c, &term->fault);
}

static void c_block_param(Codec *c, MirBlockParam *param) {
  c_u32(c, &param->value);
  c_u8(c, &param->mode);
}

static void c_block(Codec *c, MirBlockData *block) {
  C_LIST(c, block->params, MirBlockParam, mir_block_param_list_push, c_block_param);
  C_LIST(c, block->insts, MirInst, mir_inst_list_push, c_inst);
  c_term(c, &block->term);
  c_loc(c, &block->term_loc);
  c_bool(c, &block->cold);
}

/* ---- functions ---- */

static void c_param(Codec *c, MirParam *param) {
  c_u32(c, &param->ty);
  c_u8(c, &param->mode);
}

static void c_scope(Codec *c, MirScope *scope) {
  c_u32(c, &scope->name);
  c_u32(c, &scope->file);
  c_u32(c, &scope->parent);
  c_u32(c, &scope->call_line);
}

static void c_named_value(Codec *c, MirNamedValue *named) {
  c_u32(c, &named->value);
  c_u32(c, &named->name);
  c_bool(c, &named->param);
  c_u32(c, &named->scope);
}

static void c_ty_slot(Codec *c, MirTy *type) {
  c_u32(c, type);
}

static void c_func_flags(Codec *c, MirFunc *f) {
  c_bool(c, &f->ret_borrowed);
  c_bool(c, &f->ret_view);
  c_bool(c, &f->raw_scratch);
  c_bool(c, &f->closer);
  c_bool(c, &f->has_slot_result);
  c_u32(c, &f->slot_result);
  c_bool(c, &f->has_close_exit);
  c_u32(c, &f->close_exit[0]);
  c_u32(c, &f->close_exit[1]);
  c_bool(c, &f->has_slot_close);
  c_u32(c, &f->slot_close);
  c_bool(c, &f->scoped);
  c_bool(c, &f->keeps_scoped);
  c_bool(c, &f->runs_once);
  c_bool(c, &f->glue);
  c_u8(c, &f->linkage);
  c_u8(c, &f->kind);
  c_u8(c, &f->inline_hint);
  c_u8(c, &f->sort);
}

static void c_func_arrays(Codec *c, MirFunc *f) {
  C_ARRAY(c, f->params, f->nparams, MirParam);
  for (uint32_t i = 0; i < f->nparams && !c->bad; i++) {
    c_param(c, &f->params[i]);
  }
  C_ARRAY(c, f->capture_closers, f->ncapture_closers, MirCaptureCloser);
  for (uint32_t i = 0; i < f->ncapture_closers && !c->bad; i++) {
    c_u32(c, &f->capture_closers[i].capture);
    c_u32(c, &f->capture_closers[i].func);
  }
  C_ARRAY(c, f->exact, f->nexact, uint64_t);
  for (uint32_t i = 0; i < f->nexact && !c->bad; i++) {
    c_u64(c, &f->exact[i]);
  }
  /* Two words (lo, hi) per parameter and capture. */
  c_count(c, &f->nentry);
  if (!c->writing) {
    f->entry = f->nentry != 0 ? MS_ARENA_NEW_ARRAY(&c->module->arena, int64_t, (size_t)f->nentry * 2) : NULL;
  }
  for (uint32_t i = 0; i < f->nentry * 2u && !c->bad; i++) {
    c_i64(c, &f->entry[i]);
  }
  C_ARRAY(c, f->facts, f->nfacts, MirFact);
  for (uint32_t i = 0; i < f->nfacts && !c->bad; i++) {
    c_u32(c, &f->facts[i].value);
    c_i64(c, &f->facts[i].lo);
    c_i64(c, &f->facts[i].hi);
  }
  C_ARRAY(c, f->captures, f->ncaptures, MirTy);
  for (uint32_t i = 0; i < f->ncaptures && !c->bad; i++) {
    c_u32(c, &f->captures[i]);
  }
}

static void c_func(Codec *c, MirFunc *f) {
  c_u32(c, &f->name);
  c_u32(c, &f->display);
  c_u32(c, &f->ret);
  c_func_flags(c, f);
  c_func_arrays(c, f);
  c_loc(c, &f->loc);
  C_LIST(c, f->scopes, MirScope, mir_scope_list_push, c_scope);
  C_LIST(c, f->names, MirNamedValue, mir_named_value_list_push, c_named_value);
  C_LIST(c, f->values, MirTy, mir_tylist_push, c_ty_slot);
  C_LIST(c, f->blocks, MirBlockData, mir_block_list_push, c_block);
}

/* ---- declarations ---- */

static void c_field(Codec *c, MirField *field) {
  c_u32(c, &field->name);
  c_u32(c, &field->ty);
  c_u32(c, &field->default_fn1);
  c_bool(c, &field->borrowed);
}

static void c_fields(Codec *c, MirField **fields, uint32_t *count) {
  C_ARRAY(c, *fields, *count, MirField);
  for (uint32_t i = 0; i < *count && !c->bad; i++) {
    c_field(c, &(*fields)[i]);
  }
}

static void c_type_def(Codec *c, MirTypeDef *def) {
  c_u32(c, &def->name);
  c_fields(c, &def->fields, &def->nfields);
  c_bool(c, &def->indirect);
  c_bool(c, &def->opaque);
  c_bool(c, &def->native);
  c_bool(c, &def->decimal);
  c_bool(c, &def->c_struct);
  c_bool(c, &def->c_packed);
  c_bool(c, &def->c_union);
  c_u32(c, &def->text_fn1);
  c_u32(c, &def->json_fn1);
}

static void c_alt_def(Codec *c, MirAltDef *alt) {
  c_u32(c, &alt->name);
  c_u8(c, &alt->std);
  C_ARRAY(c, alt->cases, alt->ncases, MirCaseDef);
  for (uint32_t i = 0; i < alt->ncases && !c->bad; i++) {
    c_u32(c, &alt->cases[i].name);
    c_fields(c, &alt->cases[i].fields, &alt->cases[i].nfields);
  }
  c_u64(c, &alt->borrowed);
  c_bool(c, &alt->opaque);
  c_u32(c, &alt->text_fn1);
  c_u32(c, &alt->json_fn1);
  c_u32(c, &alt->tree_fn1);
}

static void c_obj_hook(Codec *c, MirObjHook *hook) {
  c_u32(c, &hook->ty);
  c_u32(c, &hook->text_fn1);
  c_u32(c, &hook->json_fn1);
}

static void c_iface_def(Codec *c, MirIfaceDef *iface) {
  c_u32(c, &iface->name);
  c_u8(c, &iface->std);
  C_ARRAY(c, iface->methods, iface->nmethods, MirMethodSig);
  for (uint32_t i = 0; i < iface->nmethods && !c->bad; i++) {
    MirMethodSig *method = &iface->methods[i];
    c_u32(c, &method->name);
    C_ARRAY(c, method->params, method->nparams, MirTy);
    for (uint32_t k = 0; k < method->nparams && !c->bad; k++) {
      c_u32(c, &method->params[k]);
    }
    c_u64(c, &method->owned);
    c_bool(c, &method->consumes);
    c_bool(c, &method->ret_borrowed);
    c_u32(c, &method->ret);
  }
}

static void c_vtable(Codec *c, MirVtable *vtable) {
  c_u32(c, &vtable->name);
  c_u32(c, &vtable->iface);
  C_ARRAY(c, vtable->methods, vtable->nmethods, uint32_t);
  for (uint32_t i = 0; i < vtable->nmethods && !c->bad; i++) {
    c_u32(c, &vtable->methods[i]);
  }
  c_u32(c, &vtable->data_ty);
  c_u32(c, &vtable->close_drop);
}

static void c_desc_glue(Codec *c, MirDescGlue *glue) {
  c_u32(c, &glue->ty);
  c_u32(c, &glue->eq);
  c_u32(c, &glue->hash);
}

static void c_list_const(Codec *c, MirListConst *list) {
  c_u32(c, &list->start);
  c_u32(c, &list->count);
}

static void c_extern(Codec *c, MirExtern *ext) {
  c_u32(c, &ext->name);
  C_ARRAY(c, ext->params, ext->nparams, MirParam);
  for (uint32_t i = 0; i < ext->nparams && !c->bad; i++) {
    c_param(c, &ext->params[i]);
  }
  c_u32(c, &ext->ret);
  c_bool(c, &ext->noreturn);
  c_bool(c, &ext->pure);
  c_bool(c, &ext->fresh);
  c_bool(c, &ext->leaf);
  c_bool(c, &ext->reads);
  c_bool(c, &ext->views);
  c_bool(c, &ext->variadic);
  c_u32(c, &ext->nfixed);
  c_bool(c, &ext->indirect);
  c_bool(c, &ext->c_abi);
  c_u8(c, &ext->role);
  c_u8(c, &ext->twin);
}

/* ---- the module ---- */

/* Interned text: written by id, read back into a fresh table, whose ids must come out the same. */
static void c_names(Codec *c, MsNames *names) {
  uint32_t count = (uint32_t)(names->base_len + names->spans.len);
  c_count(c, &count);
  for (uint32_t id = 1; id < count && !c->bad; id++) {
    MsSpan text = c->writing ? ms_names_span(names, id) : (MsSpan){0};
    c_span(c, &text);
    if (!c->writing && !c->bad && ms_names_intern(names, text) != id) {
      fail(c, "a name is interned twice");
    }
  }
}

/* The type table: the builtin types exist already in a fresh module; the rest are interned in id order. */
static void c_types(Codec *c, MirModule *module) {
  uint32_t count = (uint32_t)module->types.kinds.len;
  c_count(c, &count);
  if (!c->writing && count < MIR_BUILTIN_TYPES) {
    fail(c, "the type table is missing the builtin types");
  }
  for (uint32_t id = MIR_BUILTIN_TYPES; id < count && !c->bad; id++) {
    MirTyData data = c->writing ? *module->types.kinds.ptr[id] : (MirTyData){0};
    c_u8(c, &data.kind);
    c_u8(c, &data.obj_class);
    c_bool(c, &data.ret_borrowed);
    c_u32(c, &data.id);
    c_u32(c, &data.elem);
    c_u32(c, &data.name);
    MirTy *args = NULL;
    C_ARRAY(c, args, data.nargs, MirTy);
    for (uint32_t i = 0; i < data.nargs && !c->bad; i++) {
      MirTy arg = c->writing ? data.args[i] : 0;
      c_u32(c, &arg);
      if (!c->writing) {
        args[i] = arg;
      }
    }
    data.args = args;
    c_u64(c, &data.owned);
    if (!c->writing && !c->bad && mir_ty_intern(module, &data) != id) {
      fail(c, "a type is interned twice");
    }
  }
}

static void c_module_tables(Codec *c, MirModule *m) {
  c_u32(c, &m->name);
  C_LIST(c, m->files, MsSpan, ms_span_list_push, c_span);
  C_LIST(c, m->type_defs, MirTypeDef, mir_type_def_list_push, c_type_def);
  C_LIST(c, m->alts, MirAltDef, mir_alt_def_list_push, c_alt_def);
  C_LIST(c, m->obj_hooks, MirObjHook, mir_obj_hook_list_push, c_obj_hook);
  C_LIST(c, m->ifaces, MirIfaceDef, mir_iface_def_list_push, c_iface_def);
  C_LIST(c, m->vtables, MirVtable, mir_vtable_list_push, c_vtable);
  C_LIST(c, m->desc_glue, MirDescGlue, mir_desc_glue_list_push, c_desc_glue);
  C_LIST(c, m->blobs, MsSpan, ms_span_list_push, c_span);
  C_LIST(c, m->list_consts, MirListConst, mir_list_const_list_push, c_list_const);
  uint32_t nvalues = (uint32_t)m->list_const_values.len;
  c_count(c, &nvalues);
  for (uint32_t i = 0; i < nvalues && !c->bad; i++) {
    int64_t value = c->writing ? m->list_const_values.ptr[i] : 0;
    c_i64(c, &value);
    if (!c->writing) {
      mir_int64list_push(&m->list_const_values, value);
    }
  }
  uint32_t nmasks = (uint32_t)m->field_masks.len;
  c_count(c, &nmasks);
  for (uint32_t i = 0; i < nmasks && !c->bad; i++) {
    uint32_t word = c->writing ? m->field_masks.ptr[i] : 0;
    c_u32(c, &word);
    if (!c->writing) {
      mir_idlist_push(&m->field_masks, word);
    }
  }
  C_LIST(c, m->externs, MirExtern, mir_extern_list_push, c_extern);
  C_LIST(c, m->funcs, MirFunc, mir_func_list_push, c_func);
  c_u32(c, &m->entry);
  c_u32(c, &m->inline_base);
  c_u32(c, &m->close);
  c_bool(c, &m->drops_cached);
}

/* The sizes of the structures this file copies field by field: a build that changes one decodes nothing. */
static void c_header(Codec *c) {
  uint32_t version = CODEC_VERSION;
  uint32_t shape[] = {(uint32_t)sizeof(MirFunc), (uint32_t)sizeof(MirInst), (uint32_t)sizeof(MirTerm),
                      (uint32_t)sizeof(MirExtern), (uint32_t)sizeof(MirTyData), (uint32_t)sizeof(MirTypeDef),
                      (uint32_t)sizeof(MirAltDef), (uint32_t)sizeof(MirIfaceDef), (uint32_t)sizeof(MirVtable),
                      (uint32_t)sizeof(MirModule)};
  uint32_t seen = version;
  c_u32(c, &seen);
  if (seen != version) {
    fail(c, "the bytes are of another codec version");
  }
  for (size_t i = 0; i < sizeof shape / sizeof shape[0]; i++) {
    uint32_t value = shape[i];
    c_u32(c, &value);
    if (value != shape[i]) {
      fail(c, "the bytes were written by a build with other structure sizes");
    }
  }
}

static void run(Codec *c) {
  c_header(c);
  if (c->bad) {
    return;
  }
  c_names(c, &c->module->names);
  c_names(c, &c->module->strings);
  c_types(c, c->module);
  c_module_tables(c, c->module);
}

void mir_encode(const MirModule *module, MsStrBuild *out) {
  Codec c = {.module = (MirModule *)(uintptr_t)module, .writing = true, .out = out};
  run(&c);
}

/* The by-name indexes are sized by the largest declared name, so a name id from hostile bytes must be checked first. */
static bool names_in_range(const MirModule *m) {
  const size_t count = ms_names_count(&m->names);
  for (size_t i = 0; i < m->funcs.len; i++) {
    if (m->funcs.ptr[i].name >= count) return false;
  }
  for (size_t i = 0; i < m->type_defs.len; i++) {
    if (m->type_defs.ptr[i].name >= count) return false;
  }
  for (size_t i = 0; i < m->externs.len; i++) {
    if (m->externs.ptr[i].name >= count) return false;
  }
  return true;
}

bool mir_decode(MsSpan bytes, MirModule *module, MsStrBuild *why) {
  mir_module_init(module);
  Codec c = {.module = module, .in = bytes};
  run(&c);
  if (!c.bad && c.at != bytes.len) {
    fail(&c, "bytes remain after the module");
  }
  if (c.bad) {
    ms_strbuild_append_text(why, c.why);
    mir_module_free(module);
    return false;
  }
  if (!names_in_range(module)) {
    ms_strbuild_append_text(why, "a declaration names an id outside the name table");
    mir_module_free(module);
    return false;
  }
  mir_decls_reindex(module);
  return true;
}
