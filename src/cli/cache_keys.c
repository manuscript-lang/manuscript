/* cli/cache_keys.c: see cache_keys.h. */
#include "cli/cache_keys.h"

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

/* Caches a shared library's 16-hex build ID across invocations in one process. */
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

static void hash_loc(MsSha256 *ctx, MirLoc loc) {
  hash_u32(ctx, loc.file);
  hash_u32(ctx, loc.line);
  hash_u32(ctx, loc.col);
  hash_u32(ctx, loc.scope);
}

/* Hashes every field read by `link_asm_tables`, `asm_scan`, `mir_fault_tables`, and `clx_define_tables`. */
static void hash_table_inputs(MsSha256 *ctx, const MirModule *module, const MirTableInfo *tables) {
  hash_bool(ctx, tables != NULL && module != NULL);
  if (tables == NULL || module == NULL) {
    return;
  }
  hash_u64(ctx, (uint64_t)module->files.len);
  for (size_t i = 0; i < module->files.len; i++) {
    hash_span(ctx, module->files.ptr[i]);
  }
  hash_u64(ctx, (uint64_t)module->funcs.len);
  for (size_t i = 0; i < module->funcs.len; i++) {
    const MirFunc *fn = &module->funcs.ptr[i];
    hash_name(ctx, &module->names, fn->name);
    hash_u32(ctx, fn->loc.file);
    hash_u32(ctx, fn->loc.line);
    hash_span(ctx, tables->display[i]);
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

static void finish_key(MsSha256 *ctx, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(ctx, full);
  __builtin_memcpy(out_key, full, MS_CACHE_KEY_LEN);
}

void ms_cli_llvm_unit_key(MsSpan compiler_id, MsSpan llvm_path, MsSpan triple,
                          const ObjectOptions *options, MsSpan ir,
                          uint8_t out_key[MS_CACHE_KEY_LEN]) {
  static CachedBinaryId llvm_cache = {0};
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-llvm-obj-v1");
  hash_span(&ctx, compiler_id);
  hash_span(&ctx, cached_binary_id(&llvm_cache, llvm_path));
  hash_span(&ctx, triple);
  hash_bool(&ctx, options->speed);
  hash_bool(&ctx, options->debug);
  hash_bool(&ctx, options->vectorize);
  hash_bool(&ctx, options->verify);
  hash_u32(&ctx, options->unit);
  hash_u32(&ctx, options->units);
  hash_table_inputs(&ctx, options->module, options->tables);
  hash_span(&ctx, ir);
  finish_key(&ctx, out_key);
}

static void hash_target(MsSha256 *ctx, const MirTarget *target) {
  hash_u32(ctx, target->block);
  hash_u32(ctx, target->nargs);
  for (uint32_t i = 0; i < target->nargs; i++) {
    hash_u32(ctx, target->args[i]);
  }
}

static void hash_mir_fields(MsSha256 *ctx, const MirModule *module, const MirField *fields, uint32_t count) {
  hash_u32(ctx, count);
  for (uint32_t i = 0; i < count; i++) {
    hash_name(ctx, &module->names, fields[i].name);
    hash_u32(ctx, fields[i].ty);
    hash_u32(ctx, fields[i].default_fn1);
    hash_bool(ctx, fields[i].borrowed);
  }
}

static void hash_mir_ref(MsSha256 *ctx, const MirRef *ref) {
  hash_u32(ctx, (uint32_t)ref->kind);
  hash_u32(ctx, ref->index);
  hash_span(ctx, ref->runtime);
}

static void hash_desc_map(MsSha256 *ctx, const MirDescMap *map) {
  hash_u64(ctx, (uint64_t)map->table.len);
  size_t cursor = 0;
  MirTy key = 0;
  MirRef *val = NULL;
  while (mir_desc_map_next(map, &cursor, &key, &val)) {
    hash_u32(ctx, key);
    hash_mir_ref(ctx, val);
  }
}

static void hash_mir_types_and_decls(MsSha256 *ctx, const MirModule *module) {
  hash_u32(ctx, module->entry);
  hash_u32(ctx, module->close);

  hash_u64(ctx, (uint64_t)module->files.len);
  for (size_t i = 0; i < module->files.len; i++) {
    hash_span(ctx, module->files.ptr[i]);
  }
  const size_t nstrings = ms_names_count(&module->strings);
  hash_u64(ctx, (uint64_t)nstrings);
  for (size_t i = 0; i < nstrings; i++) {
    hash_span(ctx, ms_names_span(&module->strings, (MsName)i));
  }
  hash_u64(ctx, (uint64_t)module->types.kinds.len);
  for (size_t i = 0; i < module->types.kinds.len; i++) {
    const MirTyData *td = module->types.kinds.ptr[i];
    hash_u8(ctx, td->kind);
    hash_u8(ctx, td->obj_class);
    hash_bool(ctx, td->ret_borrowed);
    hash_u32(ctx, td->id);
    hash_u32(ctx, td->elem);
    hash_name(ctx, &module->names, td->name);
    hash_u64(ctx, td->owned);
    hash_u32(ctx, td->nargs);
    for (uint32_t j = 0; j < td->nargs; j++) {
      hash_u32(ctx, td->args[j]);
    }
  }
  hash_u64(ctx, (uint64_t)module->type_defs.len);
  for (size_t i = 0; i < module->type_defs.len; i++) {
    const MirTypeDef *td = &module->type_defs.ptr[i];
    hash_name(ctx, &module->names, td->name);
    hash_bool(ctx, td->indirect);
    hash_bool(ctx, td->opaque);
    hash_bool(ctx, td->native);
    hash_bool(ctx, td->decimal);
    hash_u32(ctx, td->text_fn1);
    hash_u32(ctx, td->json_fn1);
    hash_mir_fields(ctx, module, td->fields, td->nfields);
  }
  hash_u64(ctx, (uint64_t)module->alts.len);
  for (size_t i = 0; i < module->alts.len; i++) {
    const MirAltDef *alt = &module->alts.ptr[i];
    hash_name(ctx, &module->names, alt->name);
    hash_u8(ctx, alt->std);
    hash_u64(ctx, alt->borrowed);
    hash_bool(ctx, alt->opaque);
    hash_u32(ctx, alt->text_fn1);
    hash_u32(ctx, alt->json_fn1);
    hash_u32(ctx, alt->tree_fn1);
    hash_u32(ctx, alt->ncases);
    for (uint32_t j = 0; j < alt->ncases; j++) {
      hash_name(ctx, &module->names, alt->cases[j].name);
      hash_mir_fields(ctx, module, alt->cases[j].fields, alt->cases[j].nfields);
    }
  }
  hash_u64(ctx, (uint64_t)module->ifaces.len);
  for (size_t i = 0; i < module->ifaces.len; i++) {
    const MirIfaceDef *iface = &module->ifaces.ptr[i];
    hash_name(ctx, &module->names, iface->name);
    hash_u8(ctx, iface->std);
    hash_u32(ctx, iface->nmethods);
    for (uint32_t j = 0; j < iface->nmethods; j++) {
      const MirMethodSig *sig = &iface->methods[j];
      hash_name(ctx, &module->names, sig->name);
      hash_u64(ctx, sig->owned);
      hash_bool(ctx, sig->consumes);
      hash_bool(ctx, sig->ret_borrowed);
      hash_u32(ctx, sig->ret);
      hash_u32(ctx, sig->nparams);
      for (uint32_t k = 0; k < sig->nparams; k++) {
        hash_u32(ctx, sig->params[k]);
      }
    }
  }
  hash_u64(ctx, (uint64_t)module->vtables.len);
  for (size_t i = 0; i < module->vtables.len; i++) {
    const MirVtable *vt = &module->vtables.ptr[i];
    hash_name(ctx, &module->names, vt->name);
    hash_u32(ctx, vt->iface);
    hash_u32(ctx, vt->data_ty);
    hash_u32(ctx, vt->close_drop);
    hash_u32(ctx, vt->nmethods);
    for (uint32_t j = 0; j < vt->nmethods; j++) {
      hash_u32(ctx, vt->methods[j]);
    }
  }
  hash_u64(ctx, (uint64_t)module->blobs.len);
  for (size_t i = 0; i < module->blobs.len; i++) {
    hash_span(ctx, module->blobs.ptr[i]);
  }
  hash_u64(ctx, (uint64_t)module->list_consts.len);
  for (size_t i = 0; i < module->list_consts.len; i++) {
    hash_u32(ctx, module->list_consts.ptr[i].start);
    hash_u32(ctx, module->list_consts.ptr[i].count);
  }
  hash_u64(ctx, (uint64_t)module->list_const_values.len);
  for (size_t i = 0; i < module->list_const_values.len; i++) {
    hash_u64(ctx, (uint64_t)module->list_const_values.ptr[i]);
  }
  hash_u64(ctx, (uint64_t)module->externs.len);
  for (size_t i = 0; i < module->externs.len; i++) {
    const MirExtern *ext = &module->externs.ptr[i];
    hash_name(ctx, &module->names, ext->name);
    hash_u32(ctx, ext->ret);
    hash_bool(ctx, ext->noreturn);
    hash_bool(ctx, ext->pure);
    hash_bool(ctx, ext->fresh);
    hash_bool(ctx, ext->leaf);
    hash_bool(ctx, ext->reads);
    hash_bool(ctx, ext->views);
    hash_u8(ctx, ext->role);
    hash_u8(ctx, ext->twin);
    hash_u32(ctx, ext->nparams);
    for (uint32_t j = 0; j < ext->nparams; j++) {
      hash_u32(ctx, ext->params[j].ty);
      hash_u8(ctx, ext->params[j].mode);
    }
  }
}

static void hash_mir_func(MsSha256 *ctx, const MirModule *module, const MirFunc *fn) {
  hash_name(ctx, &module->names, fn->name);
  hash_name(ctx, &module->names, fn->display);
  hash_u32(ctx, fn->nparams);
  for (uint32_t i = 0; i < fn->nparams; i++) {
    hash_u32(ctx, fn->params[i].ty);
    hash_u8(ctx, fn->params[i].mode);
  }
  hash_u32(ctx, fn->ret);
  hash_bool(ctx, fn->ret_borrowed);
  hash_bool(ctx, fn->ret_view);
  hash_bool(ctx, fn->raw_scratch);
  hash_bool(ctx, fn->closer);
  hash_bool(ctx, fn->has_slot_result);
  hash_u32(ctx, fn->slot_result);
  hash_bool(ctx, fn->has_close_exit);
  hash_u32(ctx, fn->close_exit[0]);
  hash_u32(ctx, fn->close_exit[1]);
  hash_u32(ctx, fn->ncapture_closers);
  for (uint32_t i = 0; i < fn->ncapture_closers; i++) {
    hash_u32(ctx, fn->capture_closers[i].capture);
    hash_u32(ctx, fn->capture_closers[i].func);
  }
  hash_bool(ctx, fn->has_slot_close);
  hash_u32(ctx, fn->slot_close);
  hash_bool(ctx, fn->scoped);
  hash_bool(ctx, fn->keeps_scoped);
  hash_bool(ctx, fn->runs_once);
  hash_bool(ctx, fn->glue);
  hash_u8(ctx, fn->linkage);
  hash_u8(ctx, fn->kind);
  hash_u8(ctx, fn->inline_hint);
  hash_u8(ctx, fn->sort);
  hash_u32(ctx, fn->ncaptures);
  for (uint32_t i = 0; i < fn->ncaptures; i++) {
    hash_u32(ctx, fn->captures[i]);
  }
  hash_loc(ctx, fn->loc);
  hash_u64(ctx, (uint64_t)fn->scopes.len);
  for (size_t i = 0; i < fn->scopes.len; i++) {
    hash_name(ctx, &module->names, fn->scopes.ptr[i].name);
    hash_u32(ctx, fn->scopes.ptr[i].file);
    hash_u32(ctx, fn->scopes.ptr[i].parent);
    hash_u32(ctx, fn->scopes.ptr[i].call_line);
  }
  hash_u64(ctx, (uint64_t)fn->names.len);
  for (size_t i = 0; i < fn->names.len; i++) {
    hash_u32(ctx, fn->names.ptr[i].value);
    hash_name(ctx, &module->names, fn->names.ptr[i].name);
    hash_bool(ctx, fn->names.ptr[i].param);
    hash_u32(ctx, fn->names.ptr[i].scope);
  }
  hash_u64(ctx, (uint64_t)fn->values.len);
  for (size_t i = 0; i < fn->values.len; i++) {
    hash_u32(ctx, fn->values.ptr[i]);
  }
  hash_u64(ctx, (uint64_t)fn->blocks.len);
  for (size_t b = 0; b < fn->blocks.len; b++) {
    const MirBlockData *blk = &fn->blocks.ptr[b];
    hash_bool(ctx, blk->cold);
    hash_loc(ctx, blk->term_loc);
    hash_u64(ctx, (uint64_t)blk->params.len);
    for (size_t i = 0; i < blk->params.len; i++) {
      hash_u32(ctx, blk->params.ptr[i].value);
      hash_u8(ctx, blk->params.ptr[i].mode);
    }
    hash_u64(ctx, (uint64_t)blk->insts.len);
    for (size_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      hash_u8(ctx, inst->op);
      hash_u32(ctx, inst->res);
      hash_loc(ctx, inst->loc);
      hash_u8(ctx, inst->imm.tag);
      hash_u32(ctx, inst->imm.a);
      hash_u32(ctx, inst->imm.b);
      hash_u32(ctx, inst->imm.c);
      hash_u64(ctx, (uint64_t)inst->imm.i);
      hash_u32(ctx, inst->nargs);
      for (uint32_t j = 0; j < inst->nargs; j++) {
        hash_u32(ctx, inst->args[j]);
      }
    }
    hash_u8(ctx, blk->term.kind);
    hash_u32(ctx, blk->term.value);
    hash_u8(ctx, blk->term.fault);
    hash_target(ctx, &blk->term.a);
    hash_target(ctx, &blk->term.b);
    hash_u32(ctx, blk->term.ncases);
    for (uint32_t i = 0; i < blk->term.ncases; i++) {
      hash_u64(ctx, (uint64_t)blk->term.cases[i].value);
      hash_target(ctx, &blk->term.cases[i].target);
    }
  }
}

static void hash_mir_data(MsSha256 *ctx, const MirData *data) {
  hash_u64(ctx, (uint64_t)data->syms.len);
  for (size_t i = 0; i < data->syms.len; i++) {
    const MirDataSym *sym = &data->syms.ptr[i];
    hash_span(ctx, sym->name);
    hash_u32(ctx, sym->size);
    hash_u32(ctx, sym->align);
    hash_bool(ctx, sym->writable);
    hash_span(ctx, sym->bytes);
    hash_u32(ctx, sym->nrelocs);
    for (uint32_t j = 0; j < sym->nrelocs; j++) {
      hash_u32(ctx, sym->relocs[j].offset);
      hash_mir_ref(ctx, &sym->relocs[j].to);
    }
  }
  hash_u64(ctx, (uint64_t)data->vtables.len);
  for (size_t i = 0; i < data->vtables.len; i++) hash_u32(ctx, data->vtables.ptr[i]);
  hash_u64(ctx, (uint64_t)data->units.len);
  for (size_t i = 0; i < data->units.len; i++) {
    hash_u32(ctx, data->units.ptr[i].alt);
    hash_u32(ctx, data->units.ptr[i].case_index);
    hash_u32(ctx, data->units.ptr[i].sym);
  }
  hash_u64(ctx, (uint64_t)data->blobs.len);
  for (size_t i = 0; i < data->blobs.len; i++) hash_u32(ctx, data->blobs.ptr[i]);
  hash_u64(ctx, (uint64_t)data->list_consts.len);
  for (size_t i = 0; i < data->list_consts.len; i++) hash_u32(ctx, data->list_consts.ptr[i]);
  hash_u64(ctx, (uint64_t)data->strings.len);
  for (size_t i = 0; i < data->strings.len; i++) hash_u32(ctx, data->strings.ptr[i]);
  hash_desc_map(ctx, &data->descs);
  hash_desc_map(ctx, &data->shapes);
}

static void hash_mir_glue(MsSha256 *ctx, const MirGlue *glue) {
  hash_u64(ctx, (uint64_t)glue->entries.len);
  for (size_t i = 0; i < glue->entries.len; i++) {
    const MirGlueEntry *entry = &glue->entries.ptr[i];
    hash_u8(ctx, entry->kind);
    hash_u32(ctx, entry->a);
    hash_u32(ctx, entry->b);
    hash_u32(ctx, entry->ty);
    hash_u32(ctx, entry->func);
  }
  hash_u64(ctx, (uint64_t)glue->bodies.len);
  for (size_t i = 0; i < glue->bodies.len; i++) {
    hash_u32(ctx, glue->bodies.ptr[i]);
  }
}

void ms_cli_cl_module_key(MsSpan compiler_id, MsSpan cranelift_path, MsSpan triple,
                          const MirModule *module, const MirData *data, const MirGlue *glue,
                          const ClOptions *options, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  static CachedBinaryId cl_cache = {0};
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-cl-obj-v1");
  hash_span(&ctx, compiler_id);
  hash_span(&ctx, cached_binary_id(&cl_cache, cranelift_path));
  hash_span(&ctx, triple);
  hash_bool(&ctx, options->export_all);
  hash_bool(&ctx, options->places);
  hash_table_inputs(&ctx, module, options->tables);
  hash_mir_types_and_decls(&ctx, module);
  hash_u64(&ctx, (uint64_t)module->funcs.len);
  for (size_t i = 0; i < module->funcs.len; i++) {
    hash_mir_func(&ctx, module, &module->funcs.ptr[i]);
  }
  hash_mir_data(&ctx, data);
  hash_mir_glue(&ctx, glue);
  finish_key(&ctx, out_key);
}
