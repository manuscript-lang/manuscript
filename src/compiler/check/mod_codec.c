/* compiler/check/mod_codec.c: bidirectional binary `.msmod` codec and bounds-checked reader. */
#include "compiler/check/check_internal.h"

#include "base/alloc.h"
#include "base/wire.h"

enum { MOD_CACHE_UNSET = -2, MOD_CACHE_MISSING = -1 };

typedef struct Codec {
  bool enc;
  const MsModIndex *index;
  const MsCheckProgram *rprog;
  MsCheckProgram *prog;
  uint32_t module, ty_count, str_count;
  MsNames pool;          /* enc: 1-based interned strings */
  uint32_t *ty_to_entry; /* enc: [types.rows.len] */
  size_t ty_cap;
  MsStrBuild ty_buf, body;
  MsWireIn in;           /* dec cursor; enc reuses in.ok as sticky error flag */
  MsSpan *strs;          /* dec */
  MsName *str_names;
  int32_t *str_mods;
  MsTy *tys;
} Codec;

static void *codec_buf(void *stack, uint32_t count, size_t elem_sz) {
  return count == 0 ? NULL : count <= 16 ? stack : ms_alloc((size_t)count * elem_sz);
}

static void codec_unbuf(void *ptr, void *stack) {
  if (ptr != stack) ms_free(ptr);
}

static MsTy fail_ty(Codec *c) { c->in.ok = false; return MS_TY_NONE; }
static MsNodeRef fail_nref(Codec *c) { c->in.ok = false; return (MsNodeRef){0, 0}; }

/* ---- string, module, and type pool helpers ---- */

static uint32_t enc_str(Codec *c, MsSpan span) {
  return span.len == 0 ? 0 : (uint32_t)ms_names_intern(&c->pool, span);
}

static uint32_t enc_name(Codec *c, MsName name) {
  return name == MS_NAME_EMPTY ? 0 : enc_str(c, ms_names_span(c->rprog->names, name));
}

static uint32_t enc_mod_id(Codec *c, uint32_t module) {
  if (module >= c->rprog->modules.len) { c->in.ok = false; return 0; }
  return enc_name(c, c->rprog->modules.ptr[module].id);
}

static MsSpan dec_span(Codec *c, uint32_t sid) {
  if (sid == 0) return (MsSpan){0};
  if (sid > c->str_count) { c->in.ok = false; return (MsSpan){0}; }
  return c->strs[sid];
}

static MsName dec_name(Codec *c, uint32_t sid) {
  if (sid == 0) return MS_NAME_EMPTY;
  if (sid > c->str_count) { c->in.ok = false; return MS_NAME_EMPTY; }
  if (c->str_names[sid] == MS_NAME_EMPTY) c->str_names[sid] = ms_names_intern(c->prog->names, c->strs[sid]);
  return c->str_names[sid];
}

static bool dec_mod(Codec *c, uint32_t sid, uint32_t *out_mod) {
  if (sid == 0 || sid > c->str_count) { c->in.ok = false; return false; }
  int32_t cached = c->str_mods[sid];
  if (cached == MOD_CACHE_UNSET) {
    uint32_t mod = 0;
    cached = ms_mod_find_by_id(c->index, c->prog, c->strs[sid], &mod) ? (int32_t)mod : MOD_CACHE_MISSING;
    c->str_mods[sid] = cached;
  }
  if (cached < 0) { c->in.ok = false; return false; }
  *out_mod = (uint32_t)cached;
  return true;
}

static const MsSymbol *find_module_sym(Codec *c, uint32_t mod, uint32_t name_sid) {
  const MsName name = dec_name(c, name_sid);
  if (!c->in.ok || name == MS_NAME_EMPTY) return NULL;
  const MsSymbolId *found = ms_scope_get(&c->prog->modules.ptr[mod].scope, name);
  return found != NULL && *found != 0 && *found < c->prog->symbols.len ? &c->prog->symbols.ptr[*found] : NULL;
}

static const MsSymbol *dec_mod_sym(Codec *c, uint32_t *out_mod) {
  const uint32_t mod_sid = ms_wire_get_vu32(&c->in), sym_sid = ms_wire_get_vu32(&c->in);
  uint32_t mod = 0;
  if (!c->in.ok || !dec_mod(c, mod_sid, &mod)) { c->in.ok = false; return NULL; }
  const MsSymbol *sym = find_module_sym(c, mod, sym_sid);
  if (sym == NULL) { c->in.ok = false; return NULL; }
  *out_mod = mod;
  return sym;
}

static const MsMethodEntry *dec_mod_method(Codec *c, uint32_t mod, uint32_t ord) {
  const uint32_t base = c->index->mod_method_offsets[mod];
  const uint32_t count = c->index->mod_method_offsets[mod + 1] - base;
  if (ord >= count) { c->in.ok = false; return NULL; }
  return &c->prog->methods.ptr[c->index->mod_methods[base + ord]];
}

/* ---- type table codec ---- */

static uint32_t enc_ty(Codec *c, MsTy ty) {
  if (!c->in.ok || ty == MS_TY_NONE) return 0;
  if (ty >= c->ty_cap) { c->in.ok = false; return 0; }
  if (c->ty_to_entry[ty] != 0) return c->ty_to_entry[ty];

  const MsTyTable *types = &c->rprog->types;
  const MsTyRow *row = ms_ty_row(types, ty);
  uint32_t abuf[16], pt_buf[16], pn_buf[16];
  uint8_t pf_buf[16];
  uint32_t *arg_ids = codec_buf(abuf, row->arg_count, sizeof *arg_ids);
  for (uint32_t i = 0; i < row->arg_count; i++) arg_ids[i] = enc_ty(c, ms_ty_args(types, ty)[i]);

  uint32_t res_id = 0, *p_tys = NULL, *p_names = NULL;
  uint8_t *p_flags = NULL;
  if (row->kind == MS_TY_FUNCTION) {
    res_id = enc_ty(c, row->result);
    p_tys = codec_buf(pt_buf, row->param_count, sizeof *p_tys);
    p_names = codec_buf(pn_buf, row->param_count, sizeof *p_names);
    p_flags = codec_buf(pf_buf, row->param_count, sizeof *p_flags);
    const MsTyParam *params = ms_ty_params(types, ty);
    for (uint32_t i = 0; i < row->param_count; i++) {
      p_names[i] = enc_name(c, params[i].name);
      p_tys[i] = enc_ty(c, params[i].ty);
      p_flags[i] = params[i].flags;
    }
  }

  MsStrBuild *tb = &c->ty_buf;
  if (c->in.ok) {
    switch ((MsTyKind)row->kind) {
    case MS_TY_INVALID: ms_wire_u8(tb, MS_MOD_TY_INVALID); break;
    case MS_TY_PRIMITIVE: ms_wire_u8(tb, MS_MOD_TY_PRIMITIVE); ms_wire_u8(tb, row->builtin); break;
    case MS_TY_VARIABLE:
      if (ty >= c->index->var_addr_len || c->index->var_addrs[ty].origin == MS_VAR_NONE) {
        c->in.ok = false;
      } else {
        const MsVarAddr *va = &c->index->var_addrs[ty];
        ms_wire_u8(tb, MS_MOD_TY_VARIABLE); ms_wire_u8(tb, va->origin);
        ms_wire_vu32(tb, enc_mod_id(c, va->module)); ms_wire_vu32(tb, enc_name(c, va->name));
        ms_wire_vu32(tb, va->sub); ms_wire_vu32(tb, va->var_idx);
      }
      break;
    case MS_TY_FUNCTION:
      ms_wire_u8(tb, MS_MOD_TY_FUNCTION); ms_wire_u8(tb, row->result_ref ? 1 : 0);
      ms_wire_vu32(tb, res_id); ms_wire_vu32(tb, row->param_count);
      for (uint32_t i = 0; i < row->param_count; i++) {
        ms_wire_vu32(tb, p_names[i]); ms_wire_vu32(tb, p_tys[i]); ms_wire_u8(tb, p_flags[i]);
      }
      break;
    case MS_TY_TYPE: case MS_TY_ALTERNATIVE: case MS_TY_CONTRACT: case MS_TY_NATIVE:
      if (row->def != 0) {
        const MsSymbol *sym = &c->rprog->symbols.ptr[ms_defs_get(&c->rprog->defs, row->def)->symbol];
        ms_wire_u8(tb, MS_MOD_TY_NOMINAL);
        ms_wire_vu32(tb, enc_mod_id(c, sym->module));
        ms_wire_vu32(tb, enc_name(c, sym->name));
      } else {
        ms_wire_u8(tb, MS_MOD_TY_STRUCTURAL); ms_wire_u8(tb, row->kind); ms_wire_u8(tb, row->builtin);
        ms_wire_vu32(tb, enc_name(c, row->name)); ms_wire_vu32(tb, enc_name(c, row->id));
      }
      ms_wire_vu32(tb, row->arg_count);
      for (uint32_t i = 0; i < row->arg_count; i++) ms_wire_vu32(tb, arg_ids[i]);
      break;
    }
  }
  codec_unbuf(arg_ids, abuf);
  codec_unbuf(p_tys, pt_buf);
  codec_unbuf(p_names, pn_buf);
  codec_unbuf(p_flags, pf_buf);
  if (!c->in.ok) return 0;
  c->ty_to_entry[ty] = ++c->ty_count;
  return c->ty_count;
}

static MsTy dec_ty_ref(Codec *c) {
  const uint32_t tid = ms_wire_get_vu32(&c->in);
  if (tid == 0) return MS_TY_NONE;
  if (tid > c->ty_count) { c->in.ok = false; return MS_TY_NONE; }
  return c->tys[tid];
}

static MsTy *dec_ty_args(Codec *c, uint32_t my_id, uint32_t acount, MsTy buf[16]) {
  MsTy *args = codec_buf(buf, acount, sizeof *args);
  for (uint32_t i = 0; i < acount; i++) {
    const uint32_t aid = ms_wire_get_vu32(&c->in);
    if (!c->in.ok || aid >= my_id) { c->in.ok = false; break; }
    args[i] = c->tys[aid];
  }
  return args;
}

static MsTy dec_ty_entry(Codec *c, uint32_t my_id) {
  MsCheckProgram *prog = c->prog;
  const uint8_t tag = ms_wire_get_u8(&c->in);
  if (!c->in.ok) return MS_TY_NONE;

  switch (tag) {
  case MS_MOD_TY_INVALID: return c->index->invalid_ty;
  case MS_MOD_TY_PRIMITIVE: {
    const MsBuiltin b = (MsBuiltin)ms_wire_get_u8(&c->in);
    if (!c->in.ok || b == MS_BUILTIN_NONE || b >= MS_BUILTIN_COUNT || c->index->primitives[b] == MS_TY_NONE) {
      return fail_ty(c);
    }
    return c->index->primitives[b];
  }
  case MS_MOD_TY_VARIABLE: {
    const uint8_t origin = ms_wire_get_u8(&c->in);
    const uint32_t mod_sid = ms_wire_get_vu32(&c->in), sym_sid = ms_wire_get_vu32(&c->in);
    const uint32_t sub = ms_wire_get_vu32(&c->in), vidx = ms_wire_get_vu32(&c->in);
    uint32_t mod = 0;
    if (!c->in.ok || !dec_mod(c, mod_sid, &mod)) return fail_ty(c);
    if (origin == MS_VAR_SYMBOL) {
      const MsSymbol *sym = find_module_sym(c, mod, sym_sid);
      return sym != NULL && vidx < sym->var_count ? prog->symbol_vars.ptr[sym->var_at + vidx] : fail_ty(c);
    }
    if (origin == MS_VAR_IFACE_OP) {
      const MsSymbol *sym = find_module_sym(c, mod, sym_sid);
      if (sym == NULL || sym->def == 0) return fail_ty(c);
      const MsDef *def = ms_defs_get(&prog->defs, sym->def);
      if (sub >= def->operations.len || vidx >= def->operations.ptr[sub].variables.len) return fail_ty(c);
      return def->operations.ptr[sub].variables.ptr[vidx];
    }
    if (origin == MS_VAR_METHOD) {
      const MsMethodEntry *entry = dec_mod_method(c, mod, sub);
      return entry != NULL && vidx < entry->variables.len ? entry->variables.ptr[vidx] : fail_ty(c);
    }
    return fail_ty(c);
  }
  case MS_MOD_TY_FUNCTION: {
    const bool result_ref = ms_wire_get_u8(&c->in) != 0;
    const uint32_t res_id = ms_wire_get_vu32(&c->in), pcount = ms_wire_get_vu32(&c->in);
    if (!c->in.ok || res_id >= my_id || pcount > 1024) return fail_ty(c);
    MsTyParam pbuf[16], *params = codec_buf(pbuf, pcount, sizeof *params);
    for (uint32_t i = 0; i < pcount; i++) {
      const uint32_t n_sid = ms_wire_get_vu32(&c->in), t_id = ms_wire_get_vu32(&c->in);
      const uint8_t flags = ms_wire_get_u8(&c->in);
      if (!c->in.ok || t_id >= my_id) { c->in.ok = false; break; }
      params[i] = (MsTyParam){.name = dec_name(c, n_sid), .ty = c->tys[t_id], .flags = flags};
    }
    MsTy out = MS_TY_NONE;
    if (c->in.ok) {
      out = ms_ty_intern(&prog->types, &(MsTyDesc){.name = c->index->fn_name, .id = c->index->fn_name,
                                                   .kind = MS_TY_FUNCTION, .params = params, .param_count = pcount,
                                                   .result = c->tys[res_id], .result_ref = result_ref});
    }
    codec_unbuf(params, pbuf);
    return out;
  }
  case MS_MOD_TY_NOMINAL: {
    uint32_t mod = 0;
    const MsSymbol *sym = dec_mod_sym(c, &mod);
    const uint32_t acount = ms_wire_get_vu32(&c->in);
    if (!c->in.ok || sym == NULL || sym->ty == MS_TY_NONE || sym->def == 0 || acount > 256) return fail_ty(c);
    MsTy abuf[16], *args = dec_ty_args(c, my_id, acount, abuf), out = MS_TY_NONE;
    if (c->in.ok) {
      const MsTyRow base = *ms_ty_row(&prog->types, sym->ty);
      out = ms_ty_intern(&prog->types, &(MsTyDesc){.name = base.name, .id = base.id, .kind = (MsTyKind)base.kind,
                                                   .builtin = (MsBuiltin)base.builtin, .def = base.def,
                                                   .args = args, .arg_count = acount});
    }
    codec_unbuf(args, abuf);
    return out;
  }
  case MS_MOD_TY_STRUCTURAL: {
    const uint8_t raw_kind = ms_wire_get_u8(&c->in), raw_builtin = ms_wire_get_u8(&c->in);
    const bool kind_ok = raw_kind == MS_TY_TYPE || raw_kind == MS_TY_ALTERNATIVE ||
                         raw_kind == MS_TY_CONTRACT || raw_kind == MS_TY_NATIVE;
    const MsName name = dec_name(c, ms_wire_get_vu32(&c->in)), id = dec_name(c, ms_wire_get_vu32(&c->in));
    const uint32_t acount = ms_wire_get_vu32(&c->in);
    if (!c->in.ok || !kind_ok || raw_builtin >= MS_BUILTIN_COUNT || acount > 256) return fail_ty(c);
    MsTy abuf[16], *args = dec_ty_args(c, my_id, acount, abuf), out = MS_TY_NONE;
    if (c->in.ok) {
      out = ms_ty_intern(&prog->types, &(MsTyDesc){.name = name, .id = id, .kind = (MsTyKind)raw_kind,
                                                   .builtin = (MsBuiltin)raw_builtin, .args = args, .arg_count = acount});
    }
    codec_unbuf(args, abuf);
    return out;
  }
  default: return fail_ty(c);
  }
}

/* ---- node-ref codec ---- */

static bool target_meta(uint8_t tag, bool *has_name, bool *has_b) {
  if (tag < MS_MOD_NREF_IFACE_OP || tag > MS_MOD_NREF_DEF_OP_PARAM) return false;
  *has_name = tag != MS_MOD_NREF_DEF_METHOD_PARAM;
  *has_b = tag == MS_MOD_NREF_DEF_METHOD_PARAM || tag == MS_MOD_NREF_DEF_CASE_FIELD || tag == MS_MOD_NREF_DEF_OP_PARAM;
  return true;
}

static bool enc_node_target(Codec *c, uint32_t mod_str, const MsNodeTarget *t) {
  bool has_name = false, has_b = false;
  if (!target_meta(t->tag, &has_name, &has_b)) return false;
  ms_wire_u8(&c->body, t->tag);
  ms_wire_vu32(&c->body, mod_str);
  if (has_name) ms_wire_vu32(&c->body, enc_name(c, t->name));
  ms_wire_vu32(&c->body, t->a);
  if (has_b) ms_wire_vu32(&c->body, t->b);
  return true;
}

static void enc_node_ref(Codec *c, MsNodeRef ref, bool allow_default) {
  if (!c->in.ok) return;
  if (ref.module == 0 && ref.node == 0) { ms_wire_u8(&c->body, MS_MOD_NREF_NONE); return; }
  if (ref.module == c->module) { ms_wire_u8(&c->body, MS_MOD_NREF_LOCAL_NODE); ms_wire_vu32(&c->body, ref.node); return; }
  const MsCheckProgram *prog = c->rprog;
  if (ref.module >= prog->modules.len) { c->in.ok = false; return; }
  const uint32_t mod_str = enc_mod_id(c, ref.module);
  if (ref.node == 0) { ms_wire_u8(&c->body, MS_MOD_NREF_MODULE_ONLY); ms_wire_vu32(&c->body, mod_str); return; }
  if (allow_default) {
    const MsNodeTarget *dt = ms_mod_find_node_target(c->index, ref.module, ref.node, true);
    if (dt != NULL && dt->tag != MS_MOD_NREF_IFACE_OP && enc_node_target(c, mod_str, dt)) return;
  }
  const MsMethodEntry *method = ms_check_method_at(prog, ref.module, ref.node);
  if (method != NULL) {
    ms_wire_u8(&c->body, MS_MOD_NREF_METHOD);
    ms_wire_vu32(&c->body, mod_str);
    ms_wire_vu32(&c->body, c->index->method_ordinal[(size_t)(method - prog->methods.ptr)]);
    return;
  }
  if (prog->decl_base != NULL && ref.module < prog->decl_modules_len &&
      ref.node < prog->decl_base[ref.module + 1] - prog->decl_base[ref.module]) {
    const MsSymbolId sid = prog->decl_symbols[prog->decl_base[ref.module] + ref.node];
    if (sid != 0 && sid < prog->symbols.len) {
      const MsSymbol *sym = &prog->symbols.ptr[sid];
      if (sym->module == ref.module && sym->decl != NULL && sym->decl->id == ref.node) {
        ms_wire_u8(&c->body, MS_MOD_NREF_SYMBOL);
        ms_wire_vu32(&c->body, mod_str);
        ms_wire_vu32(&c->body, enc_name(c, sym->name));
        return;
      }
    }
  }
  const MsNodeTarget *ot = ms_mod_find_node_target(c->index, ref.module, ref.node, false);
  if (ot != NULL && enc_node_target(c, mod_str, ot)) return;
  c->in.ok = false;
}

static MsNodeRef dec_param_def(Codec *c, uint32_t mod, MsParams params, uint32_t idx) {
  if (idx >= params.len || params.ptr[idx]->def == NULL) return fail_nref(c);
  return (MsNodeRef){mod, params.ptr[idx]->def->id};
}

static MsNodeRef dec_node_ref(Codec *c) {
  const uint8_t tag = ms_wire_get_u8(&c->in);
  if (!c->in.ok || tag == MS_MOD_NREF_NONE) return (MsNodeRef){0, 0};
  if (tag == MS_MOD_NREF_LOCAL_NODE) {
    const uint32_t node = ms_wire_get_vu32(&c->in);
    return node < c->prog->modules.ptr[c->module].tree->node_count ? (MsNodeRef){c->module, node} : fail_nref(c);
  }
  uint32_t mod = 0;
  if (tag == MS_MOD_NREF_MODULE_ONLY) {
    return dec_mod(c, ms_wire_get_vu32(&c->in), &mod) ? (MsNodeRef){mod, 0} : (MsNodeRef){0, 0};
  }
  if (tag == MS_MOD_NREF_METHOD) {
    const uint32_t msid = ms_wire_get_vu32(&c->in), ord = ms_wire_get_vu32(&c->in);
    if (!c->in.ok || !dec_mod(c, msid, &mod)) return (MsNodeRef){0, 0};
    const MsMethodEntry *entry = dec_mod_method(c, mod, ord);
    return entry != NULL ? (MsNodeRef){mod, entry->source != NULL ? entry->source->id : 0} : (MsNodeRef){0, 0};
  }
  if (tag == MS_MOD_NREF_SYMBOL) {
    const MsSymbol *sym = dec_mod_sym(c, &mod);
    return sym != NULL && sym->decl != NULL ? (MsNodeRef){mod, sym->decl->id} : fail_nref(c);
  }
  bool has_name = false, has_b = false;
  if (!target_meta(tag, &has_name, &has_b)) return fail_nref(c);
  const uint32_t mod_sid = ms_wire_get_vu32(&c->in);
  const uint32_t name_sid = has_name ? ms_wire_get_vu32(&c->in) : 0;
  const uint32_t a = ms_wire_get_vu32(&c->in);
  const uint32_t b = has_b ? ms_wire_get_vu32(&c->in) : 0;
  if (!c->in.ok || !dec_mod(c, mod_sid, &mod)) return fail_nref(c);
  if (tag == MS_MOD_NREF_DEF_METHOD_PARAM) {
    const MsMethodEntry *entry = dec_mod_method(c, mod, a);
    return entry != NULL && entry->source != NULL ? dec_param_def(c, mod, entry->source->func.params, b) : fail_nref(c);
  }
  const MsSymbol *sym = find_module_sym(c, mod, name_sid);
  if (sym == NULL) return fail_nref(c);
  if (tag == MS_MOD_NREF_IFACE_OP) {
    if (sym->def == 0) return fail_nref(c);
    const MsDef *def = ms_defs_get(&c->prog->defs, sym->def);
    return a < def->operations.len ? (MsNodeRef){def->operations.ptr[a].decl.file, def->operations.ptr[a].decl.node}
                                   : fail_nref(c);
  }
  const MsDecl *d = sym->decl;
  if (d == NULL) return fail_nref(c);
  if (tag == MS_MOD_NREF_DEF_FN_PARAM && d->kind == MS_D_FN) return dec_param_def(c, mod, d->u.fn.params, a);
  if (tag == MS_MOD_NREF_DEF_TYPE_FIELD && d->kind == MS_D_TYPE) return dec_param_def(c, mod, d->u.type.fields, a);
  if (tag == MS_MOD_NREF_DEF_CASE_FIELD && d->kind == MS_D_ENUM && a < d->u.enumeration.cases.len) {
    return dec_param_def(c, mod, d->u.enumeration.cases.ptr[a]->fields, b);
  }
  if (tag == MS_MOD_NREF_DEF_OP_PARAM && d->kind == MS_D_INTERFACE && a < d->u.iface.methods.len) {
    return dec_param_def(c, mod, d->u.iface.methods.ptr[a]->func.params, b);
  }
  return fail_nref(c);
}

/* ---- bidirectional body codecs ---- */

static void c_u8(Codec *c, uint8_t *v) { if (c->enc) ms_wire_u8(&c->body, *v); else *v = ms_wire_get_u8(&c->in); }
static void c_bool(Codec *c, bool *v) { uint8_t b = *v ? 1u : 0u; c_u8(c, &b); if (!c->enc) *v = b != 0; }
static void c_vu32(Codec *c, uint32_t *v) { if (c->enc) ms_wire_vu32(&c->body, *v); else *v = ms_wire_get_vu32(&c->in); }
static void c_pos(Codec *c, MsPos *p) { c_vu32(c, &p->line); c_vu32(c, &p->column); c_vu32(c, &p->offset); }
static void c_name(Codec *c, MsName *n) {
  if (c->enc) ms_wire_vu32(&c->body, enc_name(c, *n));
  else *n = dec_name(c, ms_wire_get_vu32(&c->in));
}
static void c_ty_ref(Codec *c, MsTy *t) {
  if (c->enc) ms_wire_vu32(&c->body, enc_ty(c, *t));
  else *t = dec_ty_ref(c);
}
static void c_node_ref(Codec *c, MsNodeRef *r, bool allow_default) {
  if (c->enc) enc_node_ref(c, *r, allow_default);
  else *r = dec_node_ref(c);
}
static void c_str(Codec *c, MsString *s) {
  if (c->enc) ms_wire_vu32(&c->body, enc_str(c, ms_string_span(s)));
  else *s = ms_string_from_span(dec_span(c, ms_wire_get_vu32(&c->in)));
}

static void c_ref(Codec *c, MsRef *ref) {
  uint8_t kind = c->enc ? (uint8_t)ref->kind : 0;
  c_u8(c, &kind);
  if (!c->enc) {
    if (kind > MS_REF_MODULE) { c->in.ok = false; *ref = (MsRef){0}; return; }
    *ref = (MsRef){.kind = (MsRefKind)kind};
  }
  c_node_ref(c, &ref->decl, false);
  c_vu32(c, &ref->local);
  c_vu32(c, &ref->index);
  c_ty_ref(c, &ref->owner);
}

static void c_call(Codec *c, MsCall *call, uint32_t node_count, uint32_t *prev_node, bool has_prev) {
  c_vu32(c, &call->node);
  c_ref(c, &call->callee);
  c_ty_ref(c, &call->callee_ty);
  c_bool(c, &call->constructor);
  c_vu32(c, &call->type_arg_count);
  MsTy *dec_type_args = NULL;
  if (!c->enc) {
    if (!c->in.ok || call->node >= node_count || (has_prev && call->node <= *prev_node) ||
        call->type_arg_count > 256 || !ms_wire_rem_allows(&c->in, call->type_arg_count, 1)) {
      c->in.ok = false; return;
    }
    *prev_node = call->node;
    if (call->type_arg_count > 0) {
      dec_type_args = MS_ARENA_NEW_ARRAY(&c->prog->arena, MsTy, call->type_arg_count);
      call->type_args = dec_type_args;
    }
  }
  for (uint32_t t = 0; t < call->type_arg_count && c->in.ok; t++) {
    MsTy ta = c->enc ? call->type_args[t] : 0;
    c_ty_ref(c, &ta);
    if (!c->enc) dec_type_args[t] = ta;
  }
  c_vu32(c, &call->arg_count);
  MsCallArg *dec_args = NULL;
  if (!c->enc) {
    if (!c->in.ok || call->arg_count > 1024 || !ms_wire_rem_allows(&c->in, call->arg_count, 4)) {
      c->in.ok = false; return;
    }
    if (call->arg_count > 0) {
      dec_args = MS_ARENA_NEW_ARRAY(&c->prog->arena, MsCallArg, call->arg_count);
      call->args = dec_args;
    }
  }
  for (uint32_t a = 0; a < call->arg_count && c->in.ok; a++) {
    MsCallArg arg = c->enc ? call->args[a] : (MsCallArg){0};
    uint8_t src = c->enc ? (uint8_t)arg.source : 0;
    c_u8(c, &src);
    if (!c->enc) {
      if (src > MS_ARG_MISSING_VALUE) { c->in.ok = false; return; }
      arg.source = (MsArgSource)src;
    }
    c_node_ref(c, &arg.node, arg.source == MS_ARG_DEFAULT);
    c_name(c, &arg.label);
    c_u8(c, &arg.flags);
    if (!c->enc) dec_args[a] = arg;
  }
}

static void c_conv(Codec *c, MsConversion *cv, uint32_t node_count, uint32_t *prev_node, bool has_prev) {
  c_vu32(c, &cv->node);
  uint8_t ckind = c->enc ? (uint8_t)cv->kind : 0;
  c_u8(c, &ckind);
  c_ty_ref(c, &cv->from);
  c_ty_ref(c, &cv->to);
  if (!c->enc) {
    if (!c->in.ok || cv->node >= node_count || (has_prev && cv->node < *prev_node) || ckind > MS_CONV_UINT_INDEX) {
      c->in.ok = false; return;
    }
    *prev_node = cv->node;
    cv->kind = (MsConversionKind)ckind;
  }
}

static void c_diag_slice(Codec *c, const MsCheckDiagList *rlist, MsCheckDiagList *list, size_t from) {
  uint32_t count = 0;
  if (c->enc) {
    for (size_t i = from; i < rlist->len; i++) count += rlist->ptr[i].module == c->module ? 1u : 0u;
    ms_wire_vu32(&c->body, count);
  } else {
    count = ms_wire_get_vu32(&c->in);
    if (!ms_wire_rem_allows(&c->in, count, 8)) { c->in.ok = false; return; }
  }
  const size_t limit = c->enc ? rlist->len : (size_t)count;
  for (size_t i = c->enc ? from : 0; i < limit && c->in.ok; i++) {
    if (c->enc && rlist->ptr[i].module != c->module) continue;
    MsCheckDiag d = c->enc ? rlist->ptr[i] : (MsCheckDiag){.module = c->module};
    c_pos(c, &d.pos);
    uint8_t phase = c->enc ? (uint8_t)d.phase : 0;
    c_u8(c, &phase);
    c_str(c, &d.message);
    uint8_t flags = c->enc ? (uint8_t)((d.has_end ? 1u : 0u) | (d.ends_decl ? 2u : 0u) | (d.has_fix ? 4u : 0u)) : 0;
    c_u8(c, &flags);
    if (!c->enc) { d.has_end = (flags & 1u) != 0; d.ends_decl = (flags & 2u) != 0; d.has_fix = (flags & 4u) != 0; }
    if (d.has_end) c_pos(c, &d.end);
    c_u8(c, &d.stage);
    c_vu32(c, &d.anchor);
    if (!c->enc) {
      if (phase > MS_CHECK_TYPE || d.stage > MS_STAGE_FINAL) c->in.ok = false;
      d.phase = (MsCheckPhase)phase;
      d.fix_text = ms_string_empty();
    }
    if (d.has_fix) {
      c_pos(c, &d.fix_pos);
      c_pos(c, &d.fix_end);
      c_str(c, &d.fix_text);
    }
    if (!c->enc) {
      if (c->in.ok) ms_check_diag_list_push(list, d);
      else { ms_string_release(&d.message); ms_string_release(&d.fix_text); }
    }
  }
}

typedef struct PendingConstTy { MsSymbolId sid; MsTy ty; } PendingConstTy;

static bool dec_sparse_next(Codec *c, uint32_t i, uint32_t nc, uint32_t *cur) {
  const uint32_t delta = ms_wire_get_vu32(&c->in);
  if (!c->in.ok || (i > 0 && delta == 0) || delta >= nc - *cur) { c->in.ok = false; return false; }
  *cur += delta;
  return true;
}

static bool dec_sparse_head(Codec *c, uint32_t *count) {
  *count = ms_wire_get_vu32(&c->in);
  if (!ms_wire_rem_allows(&c->in, *count, 2)) c->in.ok = false;
  return c->in.ok;
}

static void c_mod_body(Codec *c, MsModuleInfo *info, size_t bindings_from, size_t type_refs_from,
                       size_t pending_bounds_from, size_t diags_from, size_t ownership_from,
                       PendingConstTy **pconsts_out, uint32_t *npconsts_out) {
  const MsCheckProgram *rprog = c->rprog;
  MsCheckProgram *prog = c->prog;
  MsFacts *facts = &info->facts;
  const uint32_t nc = facts->node_count;

  /* 1-3: sparse node columns (`types`, `refs`, `local_counts`) */
  if (c->enc) {
    for (uint32_t col = 0; col < 3; col++) {
      uint32_t cnt = 0, prev = 0;
      for (uint32_t n = 0; n < nc; n++) {
        const bool present = col == 0 ? facts->types[n] != MS_TY_NONE
                                      : col == 1 ? facts->refs[n].kind != MS_REF_NONE : facts->local_counts[n] != 0;
        cnt += present ? 1u : 0u;
      }
      ms_wire_vu32(&c->body, cnt);
      for (uint32_t n = 0; n < nc; n++) {
        const bool present = col == 0 ? facts->types[n] != MS_TY_NONE
                                      : col == 1 ? facts->refs[n].kind != MS_REF_NONE : facts->local_counts[n] != 0;
        if (!present) continue;
        ms_wire_vu32(&c->body, n - prev);
        prev = n;
        if (col == 0) c_ty_ref(c, &facts->types[n]);
        else if (col == 1) c_ref(c, &facts->refs[n]);
        else c_vu32(c, &facts->local_counts[n]);
      }
    }
  } else {
    for (uint32_t col = 0; col < 3 && c->in.ok; col++) {
      uint32_t cnt = 0, cur = 0;
      if (!dec_sparse_head(c, &cnt)) break;
      for (uint32_t i = 0; i < cnt && c->in.ok; i++) {
        if (!dec_sparse_next(c, i, nc, &cur)) break;
        if (col == 0) facts->types[cur] = dec_ty_ref(c);
        else if (col == 1) c_ref(c, &facts->refs[cur]);
        else facts->local_counts[cur] = ms_wire_get_vu32(&c->in);
      }
    }
  }

  /* 4: calls */
  uint32_t n_calls = (uint32_t)facts->calls.len, prev_call = 0;
  c_vu32(c, &n_calls);
  if (!c->enc) {
    if (!ms_wire_rem_allows(&c->in, n_calls, 4)) c->in.ok = false;
    if (c->in.ok && n_calls > 0) ms_call_list_reserve(&facts->calls, n_calls);
  }
  for (uint32_t i = 0; i < n_calls && c->in.ok; i++) {
    MsCall call = c->enc ? facts->calls.ptr[i] : (MsCall){0};
    c_call(c, &call, nc, &prev_call, i > 0);
    if (!c->enc && c->in.ok) ms_call_list_push(&facts->calls, call);
  }

  /* 5: conversions */
  uint32_t n_convs = (uint32_t)facts->conversions.len, prev_conv = 0;
  c_vu32(c, &n_convs);
  if (!c->enc) {
    if (!ms_wire_rem_allows(&c->in, n_convs, 4)) c->in.ok = false;
    if (c->in.ok && n_convs > 0) ms_conversion_list_reserve(&facts->conversions, n_convs);
  }
  for (uint32_t i = 0; i < n_convs && c->in.ok; i++) {
    MsConversion cv = c->enc ? facts->conversions.ptr[i] : (MsConversion){0};
    c_conv(c, &cv, nc, &prev_conv, i > 0);
    if (!c->enc && c->in.ok) ms_conversion_list_push(&facts->conversions, cv);
  }

  /* 6: module constant inferred types */
  if (c->enc) {
    uint32_t n_consts = 0;
    for (MsSymbolId sid = info->symbols_from; sid < info->symbols_to; sid++) {
      const MsSymbol *s = &rprog->symbols.ptr[sid];
      if (s->module == c->module && s->decl != NULL && s->decl->kind == MS_D_CONST && s->ty != MS_TY_NONE) n_consts++;
    }
    ms_wire_vu32(&c->body, n_consts);
    for (MsSymbolId sid = info->symbols_from; sid < info->symbols_to; sid++) {
      const MsSymbol *s = &rprog->symbols.ptr[sid];
      if (s->module == c->module && s->decl != NULL && s->decl->kind == MS_D_CONST && s->ty != MS_TY_NONE) {
        ms_wire_vu32(&c->body, enc_name(c, s->name));
        ms_wire_vu32(&c->body, enc_ty(c, s->ty));
      }
    }
  } else if (c->in.ok) {
    const uint32_t n_consts = ms_wire_get_vu32(&c->in);
    if (!ms_wire_rem_allows(&c->in, n_consts, 2)) c->in.ok = false;
    *pconsts_out = c->in.ok && n_consts > 0 ? ms_alloc((size_t)n_consts * sizeof **pconsts_out) : NULL;
    for (uint32_t i = 0; i < n_consts && c->in.ok; i++) {
      const MsName nm = dec_name(c, ms_wire_get_vu32(&c->in));
      const MsTy cty = dec_ty_ref(c);
      const MsSymbolId *sid = c->in.ok && nm != MS_NAME_EMPTY ? ms_scope_get(&info->scope, nm) : NULL;
      if (sid == NULL || *sid == 0 || *sid >= prog->symbols.len) { c->in.ok = false; break; }
      const MsSymbol *sym = &prog->symbols.ptr[*sid];
      if (sym->module != c->module || sym->decl == NULL || sym->decl->kind != MS_D_CONST) { c->in.ok = false; break; }
      (*pconsts_out)[(*npconsts_out)++] = (PendingConstTy){.sid = *sid, .ty = cty};
    }
  }

  /* 7: bindings */
  if (c->enc) {
    uint32_t n = 0;
    for (size_t i = bindings_from; i < rprog->bindings.len; i++) n += rprog->bindings.ptr[i].module == c->module;
    ms_wire_vu32(&c->body, n);
  }
  const uint32_t n_bind = c->enc ? 0 : ms_wire_get_vu32(&c->in);
  if (!c->enc && !ms_wire_rem_allows(&c->in, n_bind, 5)) c->in.ok = false;
  for (size_t i = c->enc ? bindings_from : 0; i < (c->enc ? rprog->bindings.len : (size_t)n_bind) && c->in.ok; i++) {
    if (c->enc && rprog->bindings.ptr[i].module != c->module) continue;
    MsLocalRecord r = c->enc ? rprog->bindings.ptr[i] : (MsLocalRecord){.module = c->module};
    c_name(c, &r.name); c_ty_ref(c, &r.ty); c_pos(c, &r.pos);
    if (!c->enc && c->in.ok) ms_local_record_list_push(&prog->bindings, r);
  }

  /* 8: type_refs */
  if (c->enc) {
    uint32_t n = 0;
    for (size_t i = type_refs_from; i < rprog->type_refs.len; i++) n += rprog->type_refs.ptr[i].module == c->module;
    ms_wire_vu32(&c->body, n);
  }
  const uint32_t n_tref = c->enc ? 0 : ms_wire_get_vu32(&c->in);
  if (!c->enc && !ms_wire_rem_allows(&c->in, n_tref, 2)) c->in.ok = false;
  for (size_t i = c->enc ? type_refs_from : 0; i < (c->enc ? rprog->type_refs.len : (size_t)n_tref) && c->in.ok; i++) {
    if (c->enc && rprog->type_refs.ptr[i].module != c->module) continue;
    MsTypeRefRecord tr = c->enc ? rprog->type_refs.ptr[i] : (MsTypeRefRecord){.module = c->module};
    c_vu32(c, &tr.node); c_ty_ref(c, &tr.ty);
    if (!c->enc) { if (tr.node >= nc) c->in.ok = false; else if (c->in.ok) ms_type_ref_record_list_push(&prog->type_refs, tr); }
  }

  /* 9: pending_bounds */
  if (c->enc) {
    uint32_t n = 0;
    for (size_t i = pending_bounds_from; i < rprog->pending_bounds.len; i++) {
      n += rprog->pending_bounds.ptr[i].module == c->module;
    }
    ms_wire_vu32(&c->body, n);
  }
  const uint32_t n_pb = c->enc ? 0 : ms_wire_get_vu32(&c->in);
  if (!c->enc && !ms_wire_rem_allows(&c->in, n_pb, 4)) c->in.ok = false;
  for (size_t i = c->enc ? pending_bounds_from : 0; i < (c->enc ? rprog->pending_bounds.len : (size_t)n_pb) && c->in.ok;
       i++) {
    if (c->enc && rprog->pending_bounds.ptr[i].module != c->module) continue;
    MsPendingBound pb = c->enc ? rprog->pending_bounds.ptr[i] : (MsPendingBound){.module = c->module};
    c_pos(c, &pb.pos); c_ty_ref(c, &pb.ty);
    if (!c->enc && c->in.ok) ms_pending_bound_list_push(&prog->pending_bounds, pb);
  }

  /* 10-11: diagnostics & ownership */
  c_diag_slice(c, &rprog->diagnostics, prog != NULL ? &prog->diagnostics : NULL, diags_from);
  c_diag_slice(c, &rprog->ownership, prog != NULL ? &prog->ownership : NULL, ownership_from);
}

/* ---- entry points ---- */

bool ms_mod_encode(const MsModIndex *index, const MsCheckProgram *program, uint32_t module, size_t bindings_from,
                   size_t type_refs_from, size_t pending_bounds_from, size_t diags_from, size_t ownership_from,
                   MsStrBuild *out) {
  MsModuleInfo *info = &program->modules.ptr[module];
  Codec c = {.enc = true, .index = index, .rprog = program, .module = module,
             .ty_cap = program->types.rows.len, .ty_buf = ms_strbuild_new(), .body = ms_strbuild_new(),
             .in = {.ok = true}};
  ms_names_init(&c.pool);
  c.ty_to_entry = ms_alloc_zeroed((c.ty_cap + 1) * sizeof *c.ty_to_entry);

  c_mod_body(&c, info, bindings_from, type_refs_from, pending_bounds_from, diags_from, ownership_from, NULL, NULL);

  const bool ok = c.in.ok;
  if (ok) {
    ms_strbuild_append_text(out, "MSMD");
    ms_wire_u32(out, MS_MOD_VERSION);
    ms_wire_vu32(out, info->facts.node_count);
    const uint32_t sc = (uint32_t)(c.pool.spans.len > 0 ? c.pool.spans.len - 1 : 0);
    ms_wire_vu32(out, sc);
    for (uint32_t i = 1; i <= sc; i++) {
      const MsSpan s = ms_names_span(&c.pool, i);
      ms_wire_vu32(out, (uint32_t)s.len);
      ms_strbuild_append(out, s);
    }
    ms_wire_vu32(out, c.ty_count);
    ms_strbuild_append(out, ms_strbuild_span(&c.ty_buf));
    ms_strbuild_append(out, ms_strbuild_span(&c.body));
  }
  ms_free(c.ty_to_entry);
  ms_names_free(&c.pool);
  ms_strbuild_free(&c.ty_buf);
  ms_strbuild_free(&c.body);
  return ok;
}

static void rollback_diags(MsCheckDiagList *list, size_t mark) {
  for (size_t i = mark; i < list->len; i++) {
    ms_string_release(&list->ptr[i].message);
    ms_string_release(&list->ptr[i].fix_text);
  }
  list->len = mark;
}

bool ms_mod_decode(const MsModIndex *index, MsCheckProgram *program, uint32_t module, MsSpan bytes) {
  MsModuleInfo *info = &program->modules.ptr[module];
  Codec c = {.enc = false, .index = index, .rprog = program, .prog = program, .module = module,
             .in = ms_wire_in(bytes)};
  PendingConstTy *pending_consts = NULL;
  uint32_t pending_const_len = 0;
  bool body_started = false;
  const size_t bindings_mark = program->bindings.len, trefs_mark = program->type_refs.len,
               pbounds_mark = program->pending_bounds.len, diags_mark = program->diagnostics.len,
               own_mark = program->ownership.len;

  const MsSpan magic = ms_wire_get_bytes(&c.in, 4);
  const uint32_t version = ms_wire_get_u32(&c.in), node_count = ms_wire_get_vu32(&c.in);
  if (!c.in.ok || !ms_span_is_text(magic, "MSMD") || version != MS_MOD_VERSION || node_count != info->tree->node_count) {
    return false;
  }
  c.str_count = ms_wire_get_vu32(&c.in);
  if (!ms_wire_rem_allows(&c.in, c.str_count, 1) || c.str_count > 1000000u) return false;
  c.strs = ms_alloc_zeroed(((size_t)c.str_count + 1) * sizeof *c.strs);
  c.str_names = ms_alloc_zeroed(((size_t)c.str_count + 1) * sizeof *c.str_names);
  c.str_mods = ms_alloc(((size_t)c.str_count + 1) * sizeof *c.str_mods);
  for (uint32_t i = 0; i <= c.str_count; i++) c.str_mods[i] = MOD_CACHE_UNSET;
  for (uint32_t i = 1; i <= c.str_count && c.in.ok; i++) c.strs[i] = ms_wire_get_bytes(&c.in, ms_wire_get_vu32(&c.in));

  c.ty_count = ms_wire_get_vu32(&c.in);
  if (!ms_wire_rem_allows(&c.in, c.ty_count, 1) || c.ty_count > 1000000u) { c.in.ok = false; goto done; }
  c.tys = ms_alloc_zeroed(((size_t)c.ty_count + 1) * sizeof *c.tys);
  for (uint32_t i = 1; i <= c.ty_count && c.in.ok; i++) c.tys[i] = dec_ty_entry(&c, i);
  if (!c.in.ok) goto done;

  body_started = true;
  ms_facts_init(&info->facts, &program->arena, module, node_count);
  c_mod_body(&c, info, 0, 0, 0, 0, 0, &pending_consts, &pending_const_len);
  if (c.in.ok && c.in.at != c.in.len) c.in.ok = false;
  if (c.in.ok) {
    for (uint32_t i = 0; i < pending_const_len; i++) program->symbols.ptr[pending_consts[i].sid].ty = pending_consts[i].ty;
  }

done:
  ms_free(pending_consts); ms_free(c.tys); ms_free(c.strs); ms_free(c.str_names); ms_free(c.str_mods);
  if (body_started && !c.in.ok) {
    ms_call_list_free(&info->facts.calls);
    ms_conversion_list_free(&info->facts.conversions);
    info->facts = (MsFacts){0};
    program->bindings.len = bindings_mark;
    program->type_refs.len = trefs_mark;
    program->pending_bounds.len = pbounds_mark;
    rollback_diags(&program->diagnostics, diags_mark);
    rollback_diags(&program->ownership, own_mark);
  }
  return c.in.ok;
}
