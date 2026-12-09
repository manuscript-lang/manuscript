/* cli/cache_keys.c: see cache_keys.h. */
#include "cli/cache_keys.h"

#include "base/alloc.h"
#include "base/sha256.h"

/* Little-endian fixed-width helpers and length-prefixed spans prevent concatenation ambiguity. */
static void hash_u8(MsSha256 *ctx, uint8_t value) {
  ms_sha256_update(ctx, ms_span_of(&value, 1));
}

static void hash_bool(MsSha256 *ctx, bool value) {
  hash_u8(ctx, value ? 1 : 0);
}

static void hash_u32(MsSha256 *ctx, uint32_t value) {
  uint8_t buf[4];
  for (unsigned i = 0; i < 4; i++) {
    buf[i] = (uint8_t)(value >> (8 * i));
  }
  ms_sha256_update(ctx, ms_span_of(buf, sizeof buf));
}

static void hash_u64(MsSha256 *ctx, uint64_t value) {
  uint8_t buf[8];
  for (unsigned i = 0; i < 8; i++) {
    buf[i] = (uint8_t)(value >> (8 * i));
  }
  ms_sha256_update(ctx, ms_span_of(buf, sizeof buf));
}

static void hash_span(MsSha256 *ctx, MsSpan span) {
  hash_u64(ctx, (uint64_t)span.len);
  ms_sha256_update(ctx, span);
}

static void hash_text(MsSha256 *ctx, const char *text) {
  hash_span(ctx, ms_span_of_text(text));
}

static void hash_name(MsSha256 *ctx, const MsNames *names, MsName name) {
  hash_span(ctx, ms_names_span(names, name));
}

static void finish_key(MsSha256 *ctx, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(ctx, full);
  __builtin_memcpy(out_key, full, MS_CACHE_KEY_LEN);
}

/* Caches a shared library's 16-hex build ID across invocations in one process (main thread only). */
typedef struct CachedBinaryId {
  MsString path;
  uint8_t id[MS_CACHE_ID_LEN];
  bool valid;
} CachedBinaryId;

static MsSpan cached_binary_id(CachedBinaryId *slot, MsSpan path) {
  if (slot->valid && ms_span_equal(ms_string_span(&slot->path), path)) {
    return ms_span_of(slot->id, MS_CACHE_ID_LEN);
  }
  uint8_t id[MS_CACHE_ID_LEN];
  if (!ms_cache_binary_id(path, id)) {
    uint8_t full[MS_SHA256_HEX_LEN];
    ms_sha256_hex(path, full);
    __builtin_memcpy(id, full, MS_CACHE_ID_LEN);
  }
  ms_string_release(&slot->path);
  slot->path = ms_string_from_span(path);
  __builtin_memcpy(slot->id, id, MS_CACHE_ID_LEN);
  slot->valid = true;
  return ms_span_of(slot->id, MS_CACHE_ID_LEN);
}

static CachedBinaryId llvm_id_cache = {0};
static CachedBinaryId cl_id_cache = {0};

MsSpan ms_cli_backend_binary_id(bool is_cranelift, MsSpan path) {
  return cached_binary_id(is_cranelift ? &cl_id_cache : &llvm_id_cache, path);
}

void ms_cli_canon_scratch_free(MsCanonKeyScratch *sc) {
  if (!sc->ready) return;
  ms_free(sc->ty_stamp);
  ms_free(sc->ty_local);
  ms_free(sc->type_def_stamp);
  ms_free(sc->type_def_local);
  ms_free(sc->alt_stamp);
  ms_free(sc->alt_local);
  ms_free(sc->iface_stamp);
  ms_free(sc->iface_local);
  *sc = (MsCanonKeyScratch){0};
}

static void canon_scratch_ensure(MsCanonKeyScratch *sc, const MirModule *module) {
  if (sc->ready) return;
  const size_t nty = module->types.kinds.len;
  const size_t ntd = module->type_defs.len;
  const size_t nalt = module->alts.len;
  const size_t niface = module->ifaces.len;
  sc->ty_stamp = ms_alloc_zeroed((nty + 1) * sizeof *sc->ty_stamp);
  sc->ty_local = ms_alloc((nty + 1) * sizeof *sc->ty_local);
  sc->type_def_stamp = ms_alloc_zeroed((ntd + 1) * sizeof *sc->type_def_stamp);
  sc->type_def_local = ms_alloc((ntd + 1) * sizeof *sc->type_def_local);
  sc->alt_stamp = ms_alloc_zeroed((nalt + 1) * sizeof *sc->alt_stamp);
  sc->alt_local = ms_alloc((nalt + 1) * sizeof *sc->alt_local);
  sc->iface_stamp = ms_alloc_zeroed((niface + 1) * sizeof *sc->iface_stamp);
  sc->iface_local = ms_alloc((niface + 1) * sizeof *sc->iface_local);
  sc->ready = true;
}

static uint32_t local_file(const MirModule *module, const MirCgu *cgu, uint32_t file) {
  if (file >= module->files.len) {
    return MIR_NONE;
  }
  return cgu->file_map[file];
}

static void hash_cgu_loc(MsSha256 *ctx, const MirModule *module, const MirCgu *cgu, MirLoc loc) {
  hash_u32(ctx, local_file(module, cgu, loc.file));
  hash_u32(ctx, loc.line);
  hash_u32(ctx, loc.col);
  hash_u32(ctx, loc.scope);
}

/* Hashes unit-local fault-table inputs read by `link_asm_tables_cgu` and `clx_define_tables`. */
static void hash_cgu_table_inputs(MsSha256 *ctx, const MirModule *module, const MirCgu *cgu,
                                  const MirTableInfo *tables) {
  hash_bool(ctx, tables != NULL && module != NULL);
  if (tables == NULL || module == NULL) {
    return;
  }
  hash_u32(ctx, cgu->nfiles);
  for (uint32_t i = 0; i < cgu->nfiles; i++) {
    hash_span(ctx, cgu->files[i]);
  }
  hash_u32(ctx, cgu->nfuncs);
  for (uint32_t li = 0; li < cgu->nfuncs; li++) {
    const MirFunc *fn = &module->funcs.ptr[cgu->funcs[li]];
    hash_name(ctx, &module->names, fn->name);
    hash_u32(ctx, local_file(module, cgu, fn->loc.file));
    hash_u32(ctx, fn->loc.line);
    hash_span(ctx, tables->display[li]);
  }
  hash_u32(ctx, tables->nscopes);
  for (uint32_t i = 0; i < tables->nscopes; i++) {
    const MirScope *scope = &tables->scopes[i];
    hash_name(ctx, &module->names, scope->name);
    hash_u32(ctx, scope->file);
    hash_u32(ctx, scope->parent);
    hash_u32(ctx, scope->call_line);
  }
}

void ms_cli_tables_set_key(MsSpan compiler_id, MsSpan backend_id, MsSpan triple,
                           const char *backend_tag, const MsSpan *table_symbols, uint32_t count,
                           uint8_t out_key[MS_CACHE_KEY_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-tables-set-v1");
  hash_text(&ctx, backend_tag);
  hash_span(&ctx, compiler_id);
  hash_span(&ctx, backend_id);
  hash_span(&ctx, triple);
  hash_u32(&ctx, count);
  for (uint32_t i = 0; i < count; i++) {
    hash_span(&ctx, table_symbols[i]);
  }
  finish_key(&ctx, out_key);
}

/* ---- canonicalized MIR hashing for per-file CGUs ---- */

typedef struct CanonHash {
  MsSha256 *ctx;
  const MirModule *module;
  const MirData *data;
  const MirCgu *cgu;
  bool multi;
  MsCanonKeyScratch *sc;
  uint32_t gen;
  uint32_t next_ty;
  uint32_t next_type_def;
  uint32_t next_alt;
  uint32_t next_iface;
} CanonHash;

static void hash_ty_canon(CanonHash *h, MirTy ty);

static void hash_func_id_canon(CanonHash *h, uint32_t func_id) {
  if (func_id < h->module->funcs.len) {
    hash_u8(h->ctx, 1);
    hash_name(h->ctx, &h->module->names, h->module->funcs.ptr[func_id].name);
  } else {
    hash_u8(h->ctx, 0);
    hash_u32(h->ctx, func_id);
  }
}

static void hash_data_sym_id_canon(CanonHash *h, uint32_t sym_id) {
  if (h->data != NULL && sym_id < h->data->syms.len) {
    hash_u8(h->ctx, 1);
    hash_span(h->ctx, h->data->syms.ptr[sym_id].name);
  } else {
    hash_u8(h->ctx, 0);
    hash_u32(h->ctx, sym_id);
  }
}

static void hash_mir_ref_canon(CanonHash *h, MirRef ref) {
  hash_u32(h->ctx, (uint32_t)ref.kind);
  switch (ref.kind) {
  case MREF_DATA:
    hash_data_sym_id_canon(h, ref.index);
    break;
  case MREF_FUNC:
    hash_func_id_canon(h, ref.index);
    break;
  default:
    hash_span(h->ctx, ref.runtime);
    break;
  }
}

static void hash_fields_canon(CanonHash *h, const MirField *fields, uint32_t count) {
  hash_u32(h->ctx, count);
  for (uint32_t i = 0; i < count; i++) {
    hash_name(h->ctx, &h->module->names, fields[i].name);
    hash_ty_canon(h, fields[i].ty);
    hash_bool(h->ctx, fields[i].borrowed);
  }
}

static void hash_type_def_canon(CanonHash *h, uint32_t id) {
  if (id >= h->module->type_defs.len) {
    hash_u8(h->ctx, 0);
    hash_u32(h->ctx, id);
    return;
  }
  if (h->sc->type_def_stamp[id] == h->gen) {
    hash_u8(h->ctx, 1);
    hash_u32(h->ctx, h->sc->type_def_local[id]);
    return;
  }
  h->sc->type_def_stamp[id] = h->gen;
  h->sc->type_def_local[id] = h->next_type_def++;
  const MirTypeDef *td = &h->module->type_defs.ptr[id];
  hash_u8(h->ctx, 2);
  hash_name(h->ctx, &h->module->names, td->name);
  hash_bool(h->ctx, td->indirect);
  hash_bool(h->ctx, td->opaque);
  hash_bool(h->ctx, td->native);
  hash_bool(h->ctx, td->decimal);
  hash_bool(h->ctx, td->c_struct);
  hash_bool(h->ctx, td->c_packed);
  hash_bool(h->ctx, td->c_union);
  hash_fields_canon(h, td->fields, td->nfields);
}

static void hash_alt_def_canon(CanonHash *h, uint32_t id) {
  if (id >= h->module->alts.len) {
    hash_u8(h->ctx, 0);
    hash_u32(h->ctx, id);
    return;
  }
  if (h->sc->alt_stamp[id] == h->gen) {
    hash_u8(h->ctx, 1);
    hash_u32(h->ctx, h->sc->alt_local[id]);
    return;
  }
  h->sc->alt_stamp[id] = h->gen;
  h->sc->alt_local[id] = h->next_alt++;
  const MirAltDef *alt = &h->module->alts.ptr[id];
  hash_u8(h->ctx, 2);
  hash_name(h->ctx, &h->module->names, alt->name);
  hash_u8(h->ctx, alt->std);
  hash_u64(h->ctx, alt->borrowed);
  hash_bool(h->ctx, alt->opaque);
  hash_u32(h->ctx, alt->ncases);
  for (uint32_t j = 0; j < alt->ncases; j++) {
    hash_name(h->ctx, &h->module->names, alt->cases[j].name);
    hash_fields_canon(h, alt->cases[j].fields, alt->cases[j].nfields);
  }
}

static void hash_iface_def_canon(CanonHash *h, uint32_t id) {
  if (id >= h->module->ifaces.len) {
    hash_u8(h->ctx, 0);
    hash_u32(h->ctx, id);
    return;
  }
  if (h->sc->iface_stamp[id] == h->gen) {
    hash_u8(h->ctx, 1);
    hash_u32(h->ctx, h->sc->iface_local[id]);
    return;
  }
  h->sc->iface_stamp[id] = h->gen;
  h->sc->iface_local[id] = h->next_iface++;
  const MirIfaceDef *iface = &h->module->ifaces.ptr[id];
  hash_u8(h->ctx, 2);
  hash_name(h->ctx, &h->module->names, iface->name);
  hash_u8(h->ctx, iface->std);
  hash_u32(h->ctx, iface->nmethods);
  for (uint32_t j = 0; j < iface->nmethods; j++) {
    const MirMethodSig *sig = &iface->methods[j];
    hash_name(h->ctx, &h->module->names, sig->name);
    hash_u64(h->ctx, sig->owned);
    hash_bool(h->ctx, sig->consumes);
    hash_bool(h->ctx, sig->ret_borrowed);
    hash_ty_canon(h, sig->ret);
    hash_u32(h->ctx, sig->nparams);
    for (uint32_t k = 0; k < sig->nparams; k++) {
      hash_ty_canon(h, sig->params[k]);
    }
  }
}

static void hash_ty_canon(CanonHash *h, MirTy ty) {
  hash_u32(h->ctx, mir_ty_scope(ty));
  const MirTy base = mir_ty_unscoped(ty);
  if (base >= h->module->types.kinds.len) {
    hash_u8(h->ctx, 0);
    hash_u32(h->ctx, base);
    return;
  }
  if (h->sc->ty_stamp[base] == h->gen) {
    hash_u8(h->ctx, 1);
    hash_u32(h->ctx, h->sc->ty_local[base]);
    return;
  }
  h->sc->ty_stamp[base] = h->gen;
  h->sc->ty_local[base] = h->next_ty++;
  const MirTyData *td = h->module->types.kinds.ptr[base];
  hash_u8(h->ctx, 2);
  hash_u8(h->ctx, td->kind);
  hash_u8(h->ctx, td->obj_class);
  hash_bool(h->ctx, td->ret_borrowed);
  hash_name(h->ctx, &h->module->names, td->name);
  hash_u64(h->ctx, td->owned);
  switch ((MirTyKind)td->kind) {
  case MK_TYPE:
    hash_type_def_canon(h, td->id);
    break;
  case MK_ALT:
    hash_alt_def_canon(h, td->id);
    break;
  case MK_IFACE:
    hash_iface_def_canon(h, td->id);
    break;
  case MK_LIST:
  case MK_OPT:
    hash_ty_canon(h, td->elem);
    break;
  case MK_ARRAY:
    hash_ty_canon(h, td->elem);
    hash_u32(h->ctx, td->id);
    break;
  case MK_FN:
    hash_ty_canon(h, td->elem);
    hash_u32(h->ctx, td->nargs);
    for (uint32_t j = 0; j < td->nargs; j++) {
      hash_ty_canon(h, td->args[j]);
    }
    break;
  case MK_OBJ:
    hash_u32(h->ctx, td->nargs);
    for (uint32_t j = 0; j < td->nargs; j++) {
      hash_ty_canon(h, td->args[j]);
    }
    break;
  default:
    break;
  }
}

static void hash_extern_fields(CanonHash *h, const MirExtern *ext) {
  hash_name(h->ctx, &h->module->names, ext->name);
  hash_ty_canon(h, ext->ret);
  hash_bool(h->ctx, ext->noreturn);
  hash_bool(h->ctx, ext->pure);
  hash_bool(h->ctx, ext->fresh);
  hash_bool(h->ctx, ext->leaf);
  hash_bool(h->ctx, ext->reads);
  hash_bool(h->ctx, ext->views);
  hash_bool(h->ctx, ext->variadic);
  hash_u32(h->ctx, ext->nfixed);
  hash_bool(h->ctx, ext->indirect);
  hash_bool(h->ctx, ext->c_abi);
  hash_u8(h->ctx, ext->role);
  hash_u32(h->ctx, ext->nparams);
  for (uint32_t j = 0; j < ext->nparams; j++) {
    hash_ty_canon(h, ext->params[j].ty);
    hash_u8(h->ctx, ext->params[j].mode);
  }
}

/* Hashes both the call-site extern entry (read directly by cl_call/mir_frames/mir_analysis) and the
 * deduplicated declaration entry (matching clx_extern_func's CGU-scoped or single-unit lookup). */
static void hash_extern_canon(CanonHash *h, uint32_t ext_id) {
  if (ext_id >= h->module->externs.len) {
    hash_u8(h->ctx, 0);
    hash_u32(h->ctx, ext_id);
    return;
  }
  hash_u8(h->ctx, 1);
  hash_extern_fields(h, &h->module->externs.ptr[ext_id]);
  uint32_t resolved = ext_id;
  const MsName target_name = h->module->externs.ptr[ext_id].name;
  if (h->multi) {
    for (uint32_t i = 0; i < h->cgu->nref_externs; i++) {
      const uint32_t candidate = h->cgu->ref_externs[i];
      if (candidate == ext_id) break;
      if (h->module->externs.ptr[candidate].name == target_name) {
        resolved = candidate;
        break;
      }
    }
  } else {
    for (uint32_t earlier = 0; earlier < ext_id; earlier++) {
      if (h->module->externs.ptr[earlier].name == target_name) {
        resolved = earlier;
        break;
      }
    }
  }
  hash_bool(h->ctx, resolved != ext_id);
  if (resolved != ext_id) {
    hash_extern_fields(h, &h->module->externs.ptr[resolved]);
  }
}

static void hash_target(MsSha256 *ctx, const MirTarget *target) {
  hash_u32(ctx, target->block);
  hash_u32(ctx, target->nargs);
  for (uint32_t i = 0; i < target->nargs; i++) {
    hash_u32(ctx, target->args[i]);
  }
}

static void hash_inst_canon(CanonHash *h, const MirInst *inst) {
  hash_u8(h->ctx, inst->op);
  hash_u32(h->ctx, inst->res);
  hash_cgu_loc(h->ctx, h->module, h->cgu, inst->loc);
  hash_u8(h->ctx, inst->imm.tag);
  hash_u32(h->ctx, inst->nargs);
  for (uint32_t j = 0; j < inst->nargs; j++) {
    hash_u32(h->ctx, inst->args[j]);
  }
  /* Canonicalize op-specific global indices (data symbols, glue targets, blobs, strings). */
  switch ((MirOp)inst->op) {
  case MOP_BytesLit: {
    const uint32_t id = (uint32_t)inst->imm.i;
    if (id < h->module->blobs.len) {
      hash_span(h->ctx, h->module->blobs.ptr[id]);
    }
    if (h->data != NULL && id < h->data->blobs.len) {
      hash_data_sym_id_canon(h, h->data->blobs.ptr[id]);
    }
    return;
  }
  case MOP_ConstView: {
    const uint32_t id = (uint32_t)inst->imm.i;
    if (h->data != NULL && id < h->data->list_consts.len && h->data->list_consts.ptr[id] < h->data->syms.len) {
      /* The image's name is a hash of its bytes and what they point at, strings included: the recipe's own words
       * hold string ids, which mean different text in another module. */
      hash_data_sym_id_canon(h, h->data->list_consts.ptr[id]);
      return;
    }
    if (id < h->module->list_consts.len) {
      const uint32_t start = h->module->list_consts.ptr[id].start;
      const uint32_t words = h->module->list_consts.ptr[id].words;
      hash_u32(h->ctx, words);
      for (uint32_t k = 0; k < words && (size_t)start + k < h->module->list_const_values.len; k++) {
        hash_u64(h->ctx, (uint64_t)h->module->list_const_values.ptr[start + k]);
      }
    }
    return;
  }
  case MOP_TypeDesc:
    hash_ty_canon(h, (MirTy)inst->imm.a);
    if (h->data != NULL) {
      hash_mir_ref_canon(h, mir_data_desc(h->data, (MirTy)inst->imm.a));
    }
    return;
  case MOP_Shape:
    hash_ty_canon(h, (MirTy)inst->imm.a);
    if (h->data != NULL) {
      hash_mir_ref_canon(h, mir_data_shape(h->data, (MirTy)inst->imm.a));
    }
    return;
  case MOP_StrLit: {
    const uint32_t id = inst->imm.a;
    hash_span(h->ctx, ms_names_span(&h->module->strings, id));
    if (h->data != NULL && id < h->data->strings.len) {
      hash_data_sym_id_canon(h, h->data->strings.ptr[id]);
    }
    return;
  }
  default:
    break;
  }
  /* Canonicalize remaining immediates by tag. */
  switch ((MirImmTag)inst->imm.tag) {
  case MI_NONE:
    break;
  case MI_STR:
    hash_span(h->ctx, ms_names_span(&h->module->strings, inst->imm.a));
    break;
  case MI_FUNC:
    hash_func_id_canon(h, inst->imm.a);
    break;
  case MI_EXT:
    hash_extern_canon(h, inst->imm.a);
    break;
  case MI_TY:
    hash_ty_canon(h, (MirTy)inst->imm.a);
    break;
  case MI_TYPE:
  case MI_FIELD:
    hash_type_def_canon(h, inst->imm.a);
    hash_u32(h->ctx, inst->imm.b);
    hash_u32(h->ctx, inst->imm.c);
    break;
  case MI_TYPEMASK:
    hash_type_def_canon(h, inst->imm.a);
    hash_u32(h->ctx, inst->imm.c);
    if (inst->imm.c == 0) {
      hash_u32(h->ctx, inst->imm.b);
    } else {
      for (uint32_t w = 0; w < inst->imm.c && (size_t)inst->imm.b + w < h->module->field_masks.len; w++) {
        hash_u64(h->ctx, h->module->field_masks.ptr[inst->imm.b + w]);
      }
    }
    break;
  case MI_CASE:
  case MI_ALTFIELD:
  case MI_ALTMASK:
    hash_alt_def_canon(h, inst->imm.a);
    hash_u32(h->ctx, inst->imm.b);
    hash_u32(h->ctx, inst->imm.c);
    if ((inst->op == MOP_AltNew || inst->op == MOP_AltView) && h->data != NULL) {
      hash_data_sym_id_canon(h, mir_data_unit(h->data, inst->imm.a, inst->imm.b));
    }
    break;
  case MI_VTABLE:
    if (h->data != NULL && inst->imm.a < h->data->vtables.len) {
      hash_data_sym_id_canon(h, h->data->vtables.ptr[inst->imm.a]);
    }
    break;
  case MI_METHOD:
    hash_iface_def_canon(h, inst->imm.a);
    hash_u32(h->ctx, inst->imm.b);
    break;
  default:
    hash_u32(h->ctx, inst->imm.a);
    hash_u32(h->ctx, inst->imm.b);
    hash_u32(h->ctx, inst->imm.c);
    hash_u64(h->ctx, (uint64_t)inst->imm.i);
    break;
  }
}

static void hash_func_canon(CanonHash *h, const MirFunc *fn) {
  hash_name(h->ctx, &h->module->names, fn->name);
  hash_name(h->ctx, &h->module->names, fn->display);
  hash_u32(h->ctx, fn->nparams);
  for (uint32_t i = 0; i < fn->nparams; i++) {
    hash_ty_canon(h, fn->params[i].ty);
    hash_u8(h->ctx, fn->params[i].mode);
  }
  hash_ty_canon(h, fn->ret);
  hash_bool(h->ctx, fn->ret_borrowed);
  hash_bool(h->ctx, fn->ret_view);
  hash_bool(h->ctx, fn->raw_scratch);
  hash_bool(h->ctx, fn->closer);
  hash_bool(h->ctx, fn->has_slot_result);
  if (fn->has_slot_result) hash_func_id_canon(h, fn->slot_result);
  hash_bool(h->ctx, fn->has_close_exit);
  if (fn->has_close_exit) {
    hash_func_id_canon(h, fn->close_exit[0]);
    hash_func_id_canon(h, fn->close_exit[1]);
  }
  hash_u32(h->ctx, fn->ncapture_closers);
  for (uint32_t i = 0; i < fn->ncapture_closers; i++) {
    hash_u32(h->ctx, fn->capture_closers[i].capture);
    hash_func_id_canon(h, fn->capture_closers[i].func);
  }
  hash_bool(h->ctx, fn->has_slot_close);
  if (fn->has_slot_close) hash_ty_canon(h, fn->slot_close);
  hash_bool(h->ctx, fn->scoped);
  hash_bool(h->ctx, fn->keeps_scoped);
  hash_bool(h->ctx, fn->runs_once);
  hash_bool(h->ctx, fn->glue);
  hash_u32(h->ctx, fn->nentry);
  for (uint32_t i = 0; fn->entry != NULL && i < fn->nentry * 2u; i++) {
    hash_u64(h->ctx, (uint64_t)fn->entry[i]);
  }
  hash_u32(h->ctx, fn->nfacts);
  for (uint32_t i = 0; fn->facts != NULL && i < fn->nfacts; i++) {
    hash_u32(h->ctx, fn->facts[i].value);
    hash_u64(h->ctx, (uint64_t)fn->facts[i].lo);
    hash_u64(h->ctx, (uint64_t)fn->facts[i].hi);
  }
  hash_u8(h->ctx, fn->linkage);
  hash_u8(h->ctx, fn->kind);
  hash_u8(h->ctx, fn->inline_hint);
  hash_u8(h->ctx, fn->sort);
  hash_u32(h->ctx, fn->ncaptures);
  for (uint32_t i = 0; i < fn->ncaptures; i++) {
    hash_ty_canon(h, fn->captures[i]);
  }
  hash_cgu_loc(h->ctx, h->module, h->cgu, fn->loc);
  hash_u64(h->ctx, (uint64_t)fn->scopes.len);
  for (size_t i = 0; i < fn->scopes.len; i++) {
    hash_name(h->ctx, &h->module->names, fn->scopes.ptr[i].name);
    hash_u32(h->ctx, local_file(h->module, h->cgu, fn->scopes.ptr[i].file));
    hash_u32(h->ctx, fn->scopes.ptr[i].parent);
    hash_u32(h->ctx, fn->scopes.ptr[i].call_line);
  }
  hash_u64(h->ctx, (uint64_t)fn->names.len);
  for (size_t i = 0; i < fn->names.len; i++) {
    hash_u32(h->ctx, fn->names.ptr[i].value);
    hash_name(h->ctx, &h->module->names, fn->names.ptr[i].name);
    hash_bool(h->ctx, fn->names.ptr[i].param);
    hash_u32(h->ctx, fn->names.ptr[i].scope);
  }
  hash_u64(h->ctx, (uint64_t)fn->values.len);
  for (size_t i = 0; i < fn->values.len; i++) {
    hash_ty_canon(h, fn->values.ptr[i]);
  }
  hash_u64(h->ctx, (uint64_t)fn->blocks.len);
  for (size_t b = 0; b < fn->blocks.len; b++) {
    const MirBlockData *blk = &fn->blocks.ptr[b];
    hash_bool(h->ctx, blk->cold);
    hash_cgu_loc(h->ctx, h->module, h->cgu, blk->term_loc);
    hash_u64(h->ctx, (uint64_t)blk->params.len);
    for (size_t i = 0; i < blk->params.len; i++) {
      hash_u32(h->ctx, blk->params.ptr[i].value);
      hash_u8(h->ctx, blk->params.ptr[i].mode);
    }
    hash_u64(h->ctx, (uint64_t)blk->insts.len);
    for (size_t i = 0; i < blk->insts.len; i++) {
      hash_inst_canon(h, &blk->insts.ptr[i]);
    }
    hash_u8(h->ctx, blk->term.kind);
    hash_u32(h->ctx, blk->term.value);
    hash_u8(h->ctx, blk->term.fault);
    hash_target(h->ctx, &blk->term.a);
    hash_target(h->ctx, &blk->term.b);
    hash_u32(h->ctx, blk->term.ncases);
    for (uint32_t i = 0; i < blk->term.ncases; i++) {
      hash_u64(h->ctx, (uint64_t)blk->term.cases[i].value);
      hash_target(h->ctx, &blk->term.cases[i].target);
    }
  }
}

static void hash_mir_cgu_canon(MsSha256 *ctx, const MirModule *module, const MirData *data, const MirCgu *cgu,
                               bool multi, const uint8_t *func_pure, MsCanonKeyScratch *sc) {
  canon_scratch_ensure(sc, module);
  const uint32_t gen = ++sc->gen;
  CanonHash h = {.ctx = ctx, .module = module, .data = data, .cgu = cgu, .multi = multi, .sc = sc, .gen = gen};

  if (cgu->defines_main) {
    hash_bool(ctx, module->entry < module->funcs.len);
    if (module->entry < module->funcs.len) {
      hash_func_id_canon(&h, module->entry);
    }
  }
  hash_u32(ctx, cgu->nfuncs);
  for (uint32_t li = 0; li < cgu->nfuncs; li++) {
    const uint32_t gfi = cgu->funcs[li];
    if (func_pure != NULL) {
      hash_bool(ctx, func_pure[gfi] != 0);
      hash_bool(ctx, module->entry == gfi);
    }
    hash_func_canon(&h, &module->funcs.ptr[gfi]);
  }
  hash_u32(ctx, cgu->navail_funcs);
  for (uint32_t ai = 0; ai < cgu->navail_funcs; ai++) {
    const uint32_t gfi = cgu->avail_funcs[ai];
    if (func_pure != NULL) {
      hash_bool(ctx, func_pure[gfi] != 0);
      hash_bool(ctx, module->entry == gfi);
    }
    hash_func_canon(&h, &module->funcs.ptr[gfi]);
  }
  hash_u32(ctx, cgu->nref_funcs);
  for (uint32_t ri = 0; ri < cgu->nref_funcs; ri++) {
    const uint32_t gfi = cgu->ref_funcs[ri];
    const MirFunc *fn = &module->funcs.ptr[gfi];
    hash_name(ctx, &module->names, fn->name);
    if (func_pure != NULL) {
      hash_bool(ctx, func_pure[gfi] != 0);
      hash_u8(ctx, fn->linkage);
      hash_bool(ctx, module->entry == gfi);
    }
    hash_ty_canon(&h, fn->ret);
    hash_bool(ctx, fn->ret_borrowed);
    hash_bool(ctx, fn->ret_view);
    hash_u8(ctx, fn->kind);
    hash_u32(ctx, fn->ncapture_closers);
    hash_u32(ctx, fn->nparams);
    for (uint32_t p = 0; p < fn->nparams; p++) {
      hash_ty_canon(&h, fn->params[p].ty);
      hash_u8(ctx, fn->params[p].mode);
    }
    hash_u32(ctx, fn->ncaptures);
    for (uint32_t c = 0; c < fn->ncaptures; c++) {
      hash_ty_canon(&h, fn->captures[c]);
    }
  }
  if (multi) {
    hash_u32(ctx, cgu->nref_externs);
    for (uint32_t ei = 0; ei < cgu->nref_externs; ei++) {
      hash_extern_canon(&h, cgu->ref_externs[ei]);
    }
  } else {
    hash_u64(ctx, (uint64_t)module->externs.len);
    for (size_t ei = 0; ei < module->externs.len; ei++) {
      hash_extern_canon(&h, (uint32_t)ei);
    }
  }
  if (cgu->defines_data) {
    hash_u64(ctx, (uint64_t)data->syms.len);
    for (size_t i = 0; i < data->syms.len; i++) {
      const MirDataSym *sym = &data->syms.ptr[i];
      hash_span(ctx, sym->name);
      hash_u32(ctx, sym->size);
      hash_u32(ctx, sym->align);
      hash_bool(ctx, sym->writable);
      hash_span(ctx, sym->bytes);
      hash_u32(ctx, sym->nrelocs);
      for (uint32_t r = 0; r < sym->nrelocs; r++) {
        hash_u32(ctx, sym->relocs[r].offset);
        hash_mir_ref_canon(&h, sym->relocs[r].to);
      }
    }
  } else {
    hash_u32(ctx, cgu->nref_data);
    for (uint32_t di = 0; di < cgu->nref_data; di++) {
      const MirDataSym *sym = &data->syms.ptr[cgu->ref_data[di]];
      hash_span(ctx, sym->name);
      hash_u32(ctx, sym->size);
      hash_u32(ctx, sym->align);
      hash_bool(ctx, sym->writable);
      if (func_pure != NULL && !sym->writable && sym->nrelocs > 0) {
        bool only_funcs = true;
        for (uint32_t r = 0; only_funcs && r < sym->nrelocs; r++) {
          only_funcs = sym->relocs[r].to.kind == MREF_FUNC;
        }
        if (only_funcs) {
          hash_span(ctx, sym->bytes);
          hash_u32(ctx, sym->nrelocs);
          for (uint32_t r = 0; r < sym->nrelocs; r++) {
            hash_u32(ctx, sym->relocs[r].offset);
            hash_mir_ref_canon(&h, sym->relocs[r].to);
          }
        }
      }
    }
  }
}

void ms_cli_cl_cgu_key(MsSpan compiler_id, MsSpan cranelift_id, MsSpan triple,
                       const MirModule *module, const MirData *data, const MirCgu *cgu, bool multi,
                       const ClOptions *options, MsCanonKeyScratch *scratch, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-cl-cgu-v1");
  hash_span(&ctx, compiler_id);
  hash_span(&ctx, cranelift_id);
  hash_span(&ctx, triple);
  hash_bool(&ctx, multi);
  hash_bool(&ctx, options->export_all);
  hash_bool(&ctx, options->places);
  hash_u32(&ctx, options->wide_leaves);
  hash_span(&ctx, cgu->table_symbol);
  hash_bool(&ctx, cgu->defines_data);
  hash_bool(&ctx, cgu->defines_main);
  hash_cgu_table_inputs(&ctx, module, cgu, options->tables != NULL ? &cgu->tables : NULL);
  hash_mir_cgu_canon(&ctx, module, data, cgu, multi, NULL, scratch);
  finish_key(&ctx, out_key);
}

void ms_cli_llvm_mir_cgu_key(MsSpan compiler_id, MsSpan llvm_id, MsSpan triple,
                             const MirModule *module, const MirData *data, const MirCgu *cgu, bool multi,
                             const EmitOptions *emit_opts, bool opt_speed, bool opt_vectorize, bool opt_verify,
                             const uint8_t *func_pure, MsSpan module_source_name,
                             MsCanonKeyScratch *scratch, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-llvm-mir-cgu-v1");
  hash_span(&ctx, compiler_id);
  hash_span(&ctx, llvm_id);
  hash_span(&ctx, triple);
  hash_bool(&ctx, emit_host_windows());
  hash_bool(&ctx, multi);
  hash_bool(&ctx, emit_opts->places);
  hash_u32(&ctx, emit_opts->wide_leaves);
  hash_bool(&ctx, emit_opts->poison_slots);
  hash_bool(&ctx, opt_speed);
  hash_bool(&ctx, opt_vectorize);
  hash_bool(&ctx, opt_verify);
  hash_span(&ctx, cgu->table_symbol);
  hash_span(&ctx, cgu->tag);
  if (!multi) {
    hash_span(&ctx, module_source_name);
  }
  hash_bool(&ctx, cgu->defines_data);
  hash_bool(&ctx, cgu->defines_main);
  hash_cgu_table_inputs(&ctx, module, cgu, &cgu->tables);
  hash_mir_cgu_canon(&ctx, module, data, cgu, multi, func_pure, scratch);
  finish_key(&ctx, out_key);
}
