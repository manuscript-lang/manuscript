/* compiler/check/mod_encode.c: compact uncompressed binary `.msmod` encoder for C checker facts. */
#include "compiler/check/check_internal.h"

#include "base/alloc.h"

/* ---- compact little-endian / ULEB128 writer ---- */

static void put_u8(MsStrBuild *b, uint8_t v) { ms_strbuild_append_byte(b, v); }

static void put_u32(MsStrBuild *b, uint32_t v) {
  const uint8_t raw[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
  ms_strbuild_append(b, ms_span_of(raw, 4));
}

static void put_vu32(MsStrBuild *b, uint32_t v) {
  if (v < 128u) {
    ms_strbuild_append_byte(b, (uint8_t)v);
    return;
  }
  uint8_t tmp[5];
  size_t n = 0;
  while (v >= 128u) {
    tmp[n++] = (uint8_t)((v & 0x7Fu) | 0x80u);
    v >>= 7;
  }
  tmp[n++] = (uint8_t)v;
  ms_strbuild_append(b, ms_span_of(tmp, n));
}

static void put_pos(MsStrBuild *b, MsPos pos) {
  put_vu32(b, pos.line);
  put_vu32(b, pos.column);
  put_vu32(b, pos.offset);
}

/* ---- encoder state: deduplicated string pool + canonical type pool ---- */

typedef struct Encoder {
  const MsModIndex *index;
  const MsCheckProgram *program;
  uint32_t module;
  MsNames pool;          /* interned strings -> 1-based pool id (0 = empty) */
  uint32_t *ty_to_entry; /* [types.rows.len]: 1-based index into ty_buf (0 = not emitted) */
  size_t ty_cap;
  uint32_t ty_count;
  MsStrBuild ty_buf;
  MsStrBuild body;
  bool ok;
} Encoder;

static uint32_t enc_str(Encoder *e, MsSpan span) {
  if (span.len == 0) return 0;
  return (uint32_t)ms_names_intern(&e->pool, span);
}

static uint32_t enc_name(Encoder *e, MsName name) {
  if (name == MS_NAME_EMPTY) return 0;
  return enc_str(e, ms_names_span(e->program->names, name));
}

static uint32_t enc_mod_id(Encoder *e, uint32_t module) {
  if (module >= e->program->modules.len) {
    e->ok = false;
    return 0;
  }
  return enc_name(e, e->program->modules.ptr[module].id);
}

static uint32_t enc_ty(Encoder *e, MsTy ty) {
  if (!e->ok || ty == MS_TY_NONE) return 0;
  if (ty >= e->ty_cap) {
    e->ok = false;
    return 0;
  }
  if (e->ty_to_entry[ty] != 0) return e->ty_to_entry[ty];

  const MsTyTable *types = &e->program->types;
  const MsTyRow *row = ms_ty_row(types, ty);

  /* Encode child types first so the type table is strictly topological. */
  uint32_t arg_buf[16];
  uint32_t *arg_ids = NULL;
  if (row->arg_count > 0) {
    arg_ids = row->arg_count <= 16 ? arg_buf : ms_alloc((size_t)row->arg_count * sizeof *arg_ids);
    const MsTy *args = ms_ty_args(types, ty);
    for (uint32_t i = 0; i < row->arg_count; i++) {
      arg_ids[i] = enc_ty(e, args[i]);
    }
  }
  uint32_t pt_buf[16];
  uint32_t pn_buf[16];
  uint8_t pf_buf[16];
  uint32_t *param_tys = NULL;
  uint32_t *param_names = NULL;
  uint8_t *param_flags = NULL;
  uint32_t result_id = 0;
  if (row->kind == MS_TY_FUNCTION) {
    result_id = enc_ty(e, row->result);
    if (row->param_count > 0) {
      param_tys = row->param_count <= 16 ? pt_buf : ms_alloc((size_t)row->param_count * sizeof *param_tys);
      param_names = row->param_count <= 16 ? pn_buf : ms_alloc((size_t)row->param_count * sizeof *param_names);
      param_flags = row->param_count <= 16 ? pf_buf : ms_alloc((size_t)row->param_count * sizeof *param_flags);
      const MsTyParam *params = ms_ty_params(types, ty);
      for (uint32_t i = 0; i < row->param_count; i++) {
        param_names[i] = enc_name(e, params[i].name);
        param_tys[i] = enc_ty(e, params[i].ty);
        param_flags[i] = params[i].flags;
      }
    }
  }

  MsStrBuild *tb = &e->ty_buf;
  if (e->ok) {
    switch ((MsTyKind)row->kind) {
    case MS_TY_INVALID:
      put_u8(tb, MS_MOD_TY_INVALID);
      break;
    case MS_TY_PRIMITIVE:
      put_u8(tb, MS_MOD_TY_PRIMITIVE);
      put_u8(tb, row->builtin);
      break;
    case MS_TY_VARIABLE:
      if (ty >= e->index->var_addr_len || e->index->var_addrs[ty].origin == MS_VAR_NONE) {
        e->ok = false;
      } else {
        const MsVarAddr *va = &e->index->var_addrs[ty];
        put_u8(tb, MS_MOD_TY_VARIABLE);
        put_u8(tb, va->origin);
        put_vu32(tb, enc_mod_id(e, va->module));
        put_vu32(tb, enc_name(e, va->name));
        put_vu32(tb, va->sub);
        put_vu32(tb, va->var_idx);
      }
      break;
    case MS_TY_FUNCTION:
      put_u8(tb, MS_MOD_TY_FUNCTION);
      put_u8(tb, row->result_ref ? 1 : 0);
      put_vu32(tb, result_id);
      put_vu32(tb, row->param_count);
      for (uint32_t i = 0; i < row->param_count; i++) {
        put_vu32(tb, param_names[i]);
        put_vu32(tb, param_tys[i]);
        put_u8(tb, param_flags[i]);
      }
      break;
    case MS_TY_TYPE:
    case MS_TY_ALTERNATIVE:
    case MS_TY_CONTRACT:
    case MS_TY_NATIVE:
      if (row->def != 0) {
        const MsDef *def = ms_defs_get(&e->program->defs, row->def);
        const MsSymbol *sym = &e->program->symbols.ptr[def->symbol];
        put_u8(tb, MS_MOD_TY_NOMINAL);
        put_vu32(tb, enc_mod_id(e, sym->module));
        put_vu32(tb, enc_name(e, sym->name));
        put_vu32(tb, row->arg_count);
        for (uint32_t i = 0; i < row->arg_count; i++) {
          put_vu32(tb, arg_ids[i]);
        }
      } else {
        put_u8(tb, MS_MOD_TY_STRUCTURAL);
        put_u8(tb, row->kind);
        put_u8(tb, row->builtin);
        put_vu32(tb, enc_name(e, row->name));
        put_vu32(tb, enc_name(e, row->id));
        put_vu32(tb, row->arg_count);
        for (uint32_t i = 0; i < row->arg_count; i++) {
          put_vu32(tb, arg_ids[i]);
        }
      }
      break;
    }
  }

  if (arg_ids != arg_buf) ms_free(arg_ids);
  if (param_tys != pt_buf) ms_free(param_tys);
  if (param_names != pn_buf) ms_free(param_names);
  if (param_flags != pf_buf) ms_free(param_flags);
  if (!e->ok) return 0;

  e->ty_count++;
  e->ty_to_entry[ty] = e->ty_count;
  return e->ty_count;
}

static bool enc_node_target(Encoder *e, uint32_t mod_str, const MsNodeTarget *t) {
  put_u8(&e->body, t->tag);
  put_vu32(&e->body, mod_str);
  switch (t->tag) {
  case MS_MOD_NREF_IFACE_OP:
  case MS_MOD_NREF_DEF_FN_PARAM:
  case MS_MOD_NREF_DEF_TYPE_FIELD:
    put_vu32(&e->body, enc_name(e, t->name));
    put_vu32(&e->body, t->a);
    return true;
  case MS_MOD_NREF_DEF_CASE_FIELD:
  case MS_MOD_NREF_DEF_OP_PARAM:
    put_vu32(&e->body, enc_name(e, t->name));
    put_vu32(&e->body, t->a);
    put_vu32(&e->body, t->b);
    return true;
  case MS_MOD_NREF_DEF_METHOD_PARAM:
    put_vu32(&e->body, t->a);
    put_vu32(&e->body, t->b);
    return true;
  default:
    return false;
  }
}

static void enc_node_ref(Encoder *e, MsNodeRef ref, bool allow_default) {
  if (!e->ok) return;
  if (ref.module == 0 && ref.node == 0) {
    put_u8(&e->body, MS_MOD_NREF_NONE);
    return;
  }
  if (ref.module == e->module) {
    put_u8(&e->body, MS_MOD_NREF_LOCAL_NODE);
    put_vu32(&e->body, ref.node);
    return;
  }
  const MsCheckProgram *program = e->program;
  if (ref.module >= program->modules.len) {
    e->ok = false;
    return;
  }
  const uint32_t mod_str = enc_mod_id(e, ref.module);
  if (ref.node == 0) {
    put_u8(&e->body, MS_MOD_NREF_MODULE_ONLY);
    put_vu32(&e->body, mod_str);
    return;
  }
  if (allow_default) {
    const MsNodeTarget *def_target = ms_mod_find_node_target(e->index, ref.module, ref.node, true);
    if (def_target != NULL && def_target->tag != MS_MOD_NREF_IFACE_OP && enc_node_target(e, mod_str, def_target)) {
      return;
    }
  }
  const MsMethodEntry *method = ms_check_method_at(program, ref.module, ref.node);
  if (method != NULL) {
    const size_t gi = (size_t)(method - program->methods.ptr);
    put_u8(&e->body, MS_MOD_NREF_METHOD);
    put_vu32(&e->body, mod_str);
    put_vu32(&e->body, e->index->method_ordinal[gi]);
    return;
  }
  if (program->decl_base != NULL && ref.module < program->decl_modules_len &&
      ref.node < program->decl_base[ref.module + 1] - program->decl_base[ref.module]) {
    const MsSymbolId sid = program->decl_symbols[program->decl_base[ref.module] + ref.node];
    if (sid != 0 && sid < program->symbols.len) {
      const MsSymbol *sym = &program->symbols.ptr[sid];
      if (sym->module == ref.module && sym->decl != NULL && sym->decl->id == ref.node) {
        put_u8(&e->body, MS_MOD_NREF_SYMBOL);
        put_vu32(&e->body, mod_str);
        put_vu32(&e->body, enc_name(e, sym->name));
        return;
      }
    }
  }
  const MsNodeTarget *op_target = ms_mod_find_node_target(e->index, ref.module, ref.node, false);
  if (op_target != NULL && enc_node_target(e, mod_str, op_target)) {
    return;
  }
  e->ok = false;
}

static void enc_ref(Encoder *e, const MsRef *ref) {
  const bool has_decl = ref->decl.module != 0 || ref->decl.node != 0;
  const bool has_local = ref->local != 0;
  const bool has_index = ref->index != 0;
  const bool has_owner = ref->owner != MS_TY_NONE;
  const uint8_t hdr = (uint8_t)(((uint32_t)ref->kind & MS_MOD_REF_KIND_MASK) |
                                (has_decl ? MS_MOD_REF_HAS_DECL : 0u) | (has_local ? MS_MOD_REF_HAS_LOCAL : 0u) |
                                (has_index ? MS_MOD_REF_HAS_INDEX : 0u) | (has_owner ? MS_MOD_REF_HAS_OWNER : 0u));
  put_u8(&e->body, hdr);
  if (has_decl) enc_node_ref(e, ref->decl, false);
  if (has_local) put_vu32(&e->body, ref->local);
  if (has_index) put_vu32(&e->body, ref->index);
  if (has_owner) put_vu32(&e->body, enc_ty(e, ref->owner));
}

static void enc_diag_slice(Encoder *e, const MsCheckDiagList *list, size_t from) {
  uint32_t count = 0;
  for (size_t i = from; i < list->len; i++) {
    if (list->ptr[i].module == e->module) count++;
  }
  put_vu32(&e->body, count);
  for (size_t i = from; i < list->len; i++) {
    const MsCheckDiag *d = &list->ptr[i];
    if (d->module != e->module) continue;
    put_pos(&e->body, d->pos);
    put_u8(&e->body, (uint8_t)d->phase);
    put_vu32(&e->body, enc_str(e, ms_string_span(&d->message)));
    const uint8_t flags = (uint8_t)((d->has_end ? 1u : 0u) | (d->ends_decl ? 2u : 0u) | (d->has_fix ? 4u : 0u));
    put_u8(&e->body, flags);
    if (d->has_end) put_pos(&e->body, d->end);
    put_u8(&e->body, d->stage);
    put_vu32(&e->body, d->anchor);
    if (d->has_fix) {
      put_pos(&e->body, d->fix_pos);
      put_pos(&e->body, d->fix_end);
      put_vu32(&e->body, enc_str(e, ms_string_span(&d->fix_text)));
    }
  }
}

bool ms_mod_encode(const MsModIndex *index, const MsCheckProgram *program, uint32_t module, size_t bindings_from,
                   size_t type_refs_from, size_t pending_bounds_from, size_t diags_from, size_t ownership_from,
                   MsStrBuild *out) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  const MsFacts *facts = &info->facts;
  Encoder e = {.index = index,
               .program = program,
               .module = module,
               .ty_cap = program->types.rows.len,
               .ty_buf = ms_strbuild_new(),
               .body = ms_strbuild_new(),
               .ok = true};
  ms_names_init(&e.pool);
  e.ty_to_entry = ms_alloc_zeroed((e.ty_cap + 1) * sizeof *e.ty_to_entry);

  /* 1. Sparse node types (delta-encoded sorted node ids). */
  uint32_t n_types = 0;
  for (uint32_t n = 0; n < facts->node_count; n++) {
    if (facts->types[n] != MS_TY_NONE) n_types++;
  }
  put_vu32(&e.body, n_types);
  uint32_t prev = 0;
  for (uint32_t n = 0; n < facts->node_count; n++) {
    if (facts->types[n] != MS_TY_NONE) {
      put_vu32(&e.body, n - prev);
      prev = n;
      put_vu32(&e.body, enc_ty(&e, facts->types[n]));
    }
  }

  /* 2. Sparse node refs (delta-encoded sorted node ids + compact bitmask). */
  uint32_t n_refs = 0;
  for (uint32_t n = 0; n < facts->node_count; n++) {
    if (facts->refs[n].kind != MS_REF_NONE) n_refs++;
  }
  put_vu32(&e.body, n_refs);
  prev = 0;
  for (uint32_t n = 0; n < facts->node_count; n++) {
    if (facts->refs[n].kind != MS_REF_NONE) {
      put_vu32(&e.body, n - prev);
      prev = n;
      enc_ref(&e, &facts->refs[n]);
    }
  }

  /* 3. Sparse local_counts (delta-encoded sorted node ids). */
  uint32_t n_locals = 0;
  for (uint32_t n = 0; n < facts->node_count; n++) {
    if (facts->local_counts[n] != 0) n_locals++;
  }
  put_vu32(&e.body, n_locals);
  prev = 0;
  for (uint32_t n = 0; n < facts->node_count; n++) {
    if (facts->local_counts[n] != 0) {
      put_vu32(&e.body, n - prev);
      prev = n;
      put_vu32(&e.body, facts->local_counts[n]);
    }
  }

  /* 4. Calls. */
  put_vu32(&e.body, (uint32_t)facts->calls.len);
  for (size_t i = 0; i < facts->calls.len; i++) {
    const MsCall *c = &facts->calls.ptr[i];
    put_vu32(&e.body, c->node);
    enc_ref(&e, &c->callee);
    put_vu32(&e.body, enc_ty(&e, c->callee_ty));
    const uint8_t cflags = (uint8_t)((c->constructor ? MS_MOD_CALL_CONSTRUCTOR : 0u) |
                                     (c->type_arg_count > 0 ? MS_MOD_CALL_HAS_TARGS : 0u) |
                                     (c->arg_count > 0 ? MS_MOD_CALL_HAS_ARGS : 0u));
    put_u8(&e.body, cflags);
    if (c->type_arg_count > 0) {
      put_vu32(&e.body, c->type_arg_count);
      for (uint32_t t = 0; t < c->type_arg_count; t++) {
        put_vu32(&e.body, enc_ty(&e, c->type_args[t]));
      }
    }
    if (c->arg_count > 0) {
      put_vu32(&e.body, c->arg_count);
      for (uint32_t a = 0; a < c->arg_count; a++) {
        const MsCallArg *arg = &c->args[a];
        const bool local_node = arg->node.module == module && (arg->node.module != 0 || arg->node.node != 0);
        const bool has_label = arg->label != MS_NAME_EMPTY;
        const bool has_flags = arg->flags != 0;
        const uint8_t ahdr = (uint8_t)(((uint32_t)arg->source & MS_MOD_ARG_SOURCE_MASK) |
                                       (has_label ? MS_MOD_ARG_HAS_LABEL : 0u) |
                                       (has_flags ? MS_MOD_ARG_HAS_FLAGS : 0u) |
                                       (local_node ? MS_MOD_ARG_LOCAL_NODE : 0u));
        put_u8(&e.body, ahdr);
        if (local_node) {
          put_vu32(&e.body, arg->node.node);
        } else {
          enc_node_ref(&e, arg->node, arg->source == MS_ARG_DEFAULT);
        }
        if (has_label) put_vu32(&e.body, enc_name(&e, arg->label));
        if (has_flags) put_u8(&e.body, arg->flags);
      }
    }
  }

  /* 5. Conversions. */
  put_vu32(&e.body, (uint32_t)facts->conversions.len);
  for (size_t i = 0; i < facts->conversions.len; i++) {
    const MsConversion *cv = &facts->conversions.ptr[i];
    put_vu32(&e.body, cv->node);
    put_u8(&e.body, (uint8_t)cv->kind);
    put_vu32(&e.body, enc_ty(&e, cv->from));
    put_vu32(&e.body, enc_ty(&e, cv->to));
  }

  /* 6. Module constant inferred types (`MS_D_CONST` symbols). */
  uint32_t n_consts = 0;
  for (MsSymbolId sid = info->symbols_from; sid < info->symbols_to; sid++) {
    const MsSymbol *sym = &program->symbols.ptr[sid];
    if (sym->module == module && sym->decl != NULL && sym->decl->kind == MS_D_CONST && sym->ty != MS_TY_NONE) {
      n_consts++;
    }
  }
  put_vu32(&e.body, n_consts);
  for (MsSymbolId sid = info->symbols_from; sid < info->symbols_to; sid++) {
    const MsSymbol *sym = &program->symbols.ptr[sid];
    if (sym->module == module && sym->decl != NULL && sym->decl->kind == MS_D_CONST && sym->ty != MS_TY_NONE) {
      put_vu32(&e.body, enc_name(&e, sym->name));
      put_vu32(&e.body, enc_ty(&e, sym->ty));
    }
  }

  /* 7. Body-phase bindings slice. */
  uint32_t n_bindings = 0;
  for (size_t i = bindings_from; i < program->bindings.len; i++) {
    if (program->bindings.ptr[i].module == module) n_bindings++;
  }
  put_vu32(&e.body, n_bindings);
  for (size_t i = bindings_from; i < program->bindings.len; i++) {
    const MsLocalRecord *r = &program->bindings.ptr[i];
    if (r->module != module) continue;
    put_vu32(&e.body, enc_name(&e, r->name));
    put_vu32(&e.body, enc_ty(&e, r->ty));
    put_pos(&e.body, r->pos);
  }

  /* 8. Body-phase type_refs slice. */
  uint32_t n_trefs = 0;
  for (size_t i = type_refs_from; i < program->type_refs.len; i++) {
    if (program->type_refs.ptr[i].module == module) n_trefs++;
  }
  put_vu32(&e.body, n_trefs);
  for (size_t i = type_refs_from; i < program->type_refs.len; i++) {
    const MsTypeRefRecord *tr = &program->type_refs.ptr[i];
    if (tr->module != module) continue;
    put_vu32(&e.body, tr->node);
    put_vu32(&e.body, enc_ty(&e, tr->ty));
  }

  /* 9. Body-phase pending_bounds slice. */
  uint32_t n_pbounds = 0;
  for (size_t i = pending_bounds_from; i < program->pending_bounds.len; i++) {
    if (program->pending_bounds.ptr[i].module == module) n_pbounds++;
  }
  put_vu32(&e.body, n_pbounds);
  for (size_t i = pending_bounds_from; i < program->pending_bounds.len; i++) {
    const MsPendingBound *pb = &program->pending_bounds.ptr[i];
    if (pb->module != module) continue;
    put_pos(&e.body, pb->pos);
    put_vu32(&e.body, enc_ty(&e, pb->ty));
  }

  /* 10. Body-phase diagnostics slice & 11. Body-phase ownership diagnostics slice. */
  enc_diag_slice(&e, &program->diagnostics, diags_from);
  enc_diag_slice(&e, &program->ownership, ownership_from);

  /* Assemble final container: header + string pool + type table + body. */
  const bool ok = e.ok;
  if (ok) {
    ms_strbuild_append_text(out, "MSMD");
    put_u32(out, MS_MOD_VERSION);
    put_vu32(out, facts->node_count);
    const uint32_t str_count = (uint32_t)(e.pool.spans.len > 0 ? e.pool.spans.len - 1 : 0);
    put_vu32(out, str_count);
    for (uint32_t i = 1; i <= str_count; i++) {
      const MsSpan s = ms_names_span(&e.pool, i);
      put_vu32(out, (uint32_t)s.len);
      ms_strbuild_append(out, s);
    }
    put_vu32(out, e.ty_count);
    ms_strbuild_append(out, ms_strbuild_span(&e.ty_buf));
    ms_strbuild_append(out, ms_strbuild_span(&e.body));
  }

  ms_free(e.ty_to_entry);
  ms_names_free(&e.pool);
  ms_strbuild_free(&e.ty_buf);
  ms_strbuild_free(&e.body);
  return ok;
}
