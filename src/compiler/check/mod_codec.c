/* compiler/check/mod_codec.c: bidirectional binary `.msmod` codec and bounds-checked reader. */
#include "compiler/check/check_internal.h"

#include "base/alloc.h"

enum { MOD_CACHE_UNSET = -2, MOD_CACHE_MISSING = -1 };

typedef struct Codec {
  bool enc, ok;
  const MsModIndex *index;
  const MsCheckProgram *prog_r;
  MsCheckProgram *prog_w;
  uint32_t module, ty_count, str_count;
  MsNames pool;          /* enc: 1-based interned strings */
  uint32_t *ty_to_entry; /* enc: [types.rows.len] */
  size_t ty_cap;
  MsStrBuild ty_buf, body;
  const uint8_t *ptr; /* dec */
  size_t len, at;
  MsSpan *strs;
  MsName *str_names;
  int32_t *str_mods;
  MsTy *tys;
} Codec;

/* ---- low-level wire primitives ---- */

static void put_u8(MsStrBuild *b, uint8_t v) { ms_strbuild_append_byte(b, v); }

static void put_u32(MsStrBuild *b, uint32_t v) {
  const uint8_t raw[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
  ms_strbuild_append(b, ms_span_of(raw, 4));
}

static void put_vu32(MsStrBuild *b, uint32_t v) {
  if (v < 128u) { ms_strbuild_append_byte(b, (uint8_t)v); return; }
  uint8_t tmp[5];
  size_t n = 0;
  while (v >= 128u) { tmp[n++] = (uint8_t)((v & 0x7Fu) | 0x80u); v >>= 7; }
  tmp[n++] = (uint8_t)v;
  ms_strbuild_append(b, ms_span_of(tmp, n));
}

static uint8_t get_u8(Codec *c) {
  if (!c->ok || c->at + 1 > c->len) { c->ok = false; return 0; }
  return c->ptr[c->at++];
}

static uint32_t get_u32(Codec *c) {
  if (!c->ok || c->at + 4 > c->len) { c->ok = false; return 0; }
  const uint8_t *p = c->ptr + c->at;
  c->at += 4;
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t get_vu32(Codec *c) {
  if (!c->ok || c->at >= c->len) { c->ok = false; return 0; }
  const uint8_t b0 = c->ptr[c->at++];
  if (b0 < 128u) return b0;
  uint32_t out = (uint32_t)(b0 & 0x7Fu);
  for (uint32_t shift = 7; shift <= 28; shift += 7) {
    if (c->at >= c->len) { c->ok = false; return 0; }
    const uint8_t b = c->ptr[c->at++];
    if (shift == 28 && b >= 16u) { c->ok = false; return 0; }
    out |= (uint32_t)(b & 0x7Fu) << shift;
    if (b < 128u) return out;
  }
  c->ok = false;
  return 0;
}

static MsSpan get_bytes(Codec *c, size_t n) {
  if (!c->ok || n > c->len - c->at) { c->ok = false; return (MsSpan){0}; }
  const MsSpan out = ms_span_of(c->ptr + c->at, n);
  c->at += n;
  return out;
}

static bool rem_allows(const Codec *c, uint32_t count, size_t min_bytes) {
  return c->ok && (size_t)count <= (c->len - c->at) / min_bytes;
}

/* ---- encoder pool & node-ref tables ---- */

static uint32_t enc_str(Codec *c, MsSpan span) {
  return span.len == 0 ? 0 : (uint32_t)ms_names_intern(&c->pool, span);
}

static uint32_t enc_name(Codec *c, MsName name) {
  return name == MS_NAME_EMPTY ? 0 : enc_str(c, ms_names_span(c->prog_r->names, name));
}

static uint32_t enc_mod_id(Codec *c, uint32_t module) {
  if (module >= c->prog_r->modules.len) { c->ok = false; return 0; }
  return enc_name(c, c->prog_r->modules.ptr[module].id);
}

static uint32_t enc_ty(Codec *c, MsTy ty) {
  if (!c->ok || ty == MS_TY_NONE) return 0;
  if (ty >= c->ty_cap) { c->ok = false; return 0; }
  if (c->ty_to_entry[ty] != 0) return c->ty_to_entry[ty];

  const MsTyTable *types = &c->prog_r->types;
  const MsTyRow *row = ms_ty_row(types, ty);
  uint32_t arg_buf[16], *arg_ids = NULL, pt_buf[16], pn_buf[16], *p_tys = NULL, *p_names = NULL, res_id = 0;
  uint8_t pf_buf[16], *p_flags = NULL;
  if (row->arg_count > 0) {
    arg_ids = row->arg_count <= 16 ? arg_buf : ms_alloc((size_t)row->arg_count * sizeof *arg_ids);
    const MsTy *args = ms_ty_args(types, ty);
    for (uint32_t i = 0; i < row->arg_count; i++) arg_ids[i] = enc_ty(c, args[i]);
  }
  if (row->kind == MS_TY_FUNCTION) {
    res_id = enc_ty(c, row->result);
    if (row->param_count > 0) {
      p_tys = row->param_count <= 16 ? pt_buf : ms_alloc((size_t)row->param_count * sizeof *p_tys);
      p_names = row->param_count <= 16 ? pn_buf : ms_alloc((size_t)row->param_count * sizeof *p_names);
      p_flags = row->param_count <= 16 ? pf_buf : ms_alloc((size_t)row->param_count * sizeof *p_flags);
      const MsTyParam *params = ms_ty_params(types, ty);
      for (uint32_t i = 0; i < row->param_count; i++) {
        p_names[i] = enc_name(c, params[i].name);
        p_tys[i] = enc_ty(c, params[i].ty);
        p_flags[i] = params[i].flags;
      }
    }
  }

  MsStrBuild *tb = &c->ty_buf;
  if (c->ok) {
    switch ((MsTyKind)row->kind) {
    case MS_TY_INVALID: put_u8(tb, MS_MOD_TY_INVALID); break;
    case MS_TY_PRIMITIVE: put_u8(tb, MS_MOD_TY_PRIMITIVE); put_u8(tb, row->builtin); break;
    case MS_TY_VARIABLE:
      if (ty >= c->index->var_addr_len || c->index->var_addrs[ty].origin == MS_VAR_NONE) {
        c->ok = false;
      } else {
        const MsVarAddr *va = &c->index->var_addrs[ty];
        put_u8(tb, MS_MOD_TY_VARIABLE); put_u8(tb, va->origin);
        put_vu32(tb, enc_mod_id(c, va->module)); put_vu32(tb, enc_name(c, va->name));
        put_vu32(tb, va->sub); put_vu32(tb, va->var_idx);
      }
      break;
    case MS_TY_FUNCTION:
      put_u8(tb, MS_MOD_TY_FUNCTION); put_u8(tb, row->result_ref ? 1 : 0);
      put_vu32(tb, res_id); put_vu32(tb, row->param_count);
      for (uint32_t i = 0; i < row->param_count; i++) {
        put_vu32(tb, p_names[i]); put_vu32(tb, p_tys[i]); put_u8(tb, p_flags[i]);
      }
      break;
    case MS_TY_TYPE: case MS_TY_ALTERNATIVE: case MS_TY_CONTRACT: case MS_TY_NATIVE:
      if (row->def != 0) {
        const MsSymbol *sym = &c->prog_r->symbols.ptr[ms_defs_get(&c->prog_r->defs, row->def)->symbol];
        put_u8(tb, MS_MOD_TY_NOMINAL);
        put_vu32(tb, enc_mod_id(c, sym->module));
        put_vu32(tb, enc_name(c, sym->name));
      } else {
        put_u8(tb, MS_MOD_TY_STRUCTURAL); put_u8(tb, row->kind); put_u8(tb, row->builtin);
        put_vu32(tb, enc_name(c, row->name)); put_vu32(tb, enc_name(c, row->id));
      }
      put_vu32(tb, row->arg_count);
      for (uint32_t i = 0; i < row->arg_count; i++) put_vu32(tb, arg_ids[i]);
      break;
    }
  }
  if (arg_ids != arg_buf) ms_free(arg_ids);
  if (p_tys != pt_buf) ms_free(p_tys);
  if (p_names != pn_buf) ms_free(p_names);
  if (p_flags != pf_buf) ms_free(p_flags);
  if (!c->ok) return 0;
  c->ty_to_entry[ty] = ++c->ty_count;
  return c->ty_count;
}

static bool enc_node_target(Codec *c, uint32_t mod_str, const MsNodeTarget *t) {
  put_u8(&c->body, t->tag);
  put_vu32(&c->body, mod_str);
  switch (t->tag) {
  case MS_MOD_NREF_IFACE_OP: case MS_MOD_NREF_DEF_FN_PARAM: case MS_MOD_NREF_DEF_TYPE_FIELD:
    put_vu32(&c->body, enc_name(c, t->name)); put_vu32(&c->body, t->a); return true;
  case MS_MOD_NREF_DEF_CASE_FIELD: case MS_MOD_NREF_DEF_OP_PARAM:
    put_vu32(&c->body, enc_name(c, t->name)); put_vu32(&c->body, t->a); put_vu32(&c->body, t->b); return true;
  case MS_MOD_NREF_DEF_METHOD_PARAM:
    put_vu32(&c->body, t->a); put_vu32(&c->body, t->b); return true;
  default: return false;
  }
}

static void enc_node_ref(Codec *c, MsNodeRef ref, bool allow_default) {
  if (!c->ok) return;
  if (ref.module == 0 && ref.node == 0) { put_u8(&c->body, MS_MOD_NREF_NONE); return; }
  if (ref.module == c->module) { put_u8(&c->body, MS_MOD_NREF_LOCAL_NODE); put_vu32(&c->body, ref.node); return; }
  const MsCheckProgram *prog = c->prog_r;
  if (ref.module >= prog->modules.len) { c->ok = false; return; }
  const uint32_t mod_str = enc_mod_id(c, ref.module);
  if (ref.node == 0) { put_u8(&c->body, MS_MOD_NREF_MODULE_ONLY); put_vu32(&c->body, mod_str); return; }
  if (allow_default) {
    const MsNodeTarget *dt = ms_mod_find_node_target(c->index, ref.module, ref.node, true);
    if (dt != NULL && dt->tag != MS_MOD_NREF_IFACE_OP && enc_node_target(c, mod_str, dt)) return;
  }
  const MsMethodEntry *method = ms_check_method_at(prog, ref.module, ref.node);
  if (method != NULL) {
    put_u8(&c->body, MS_MOD_NREF_METHOD);
    put_vu32(&c->body, mod_str);
    put_vu32(&c->body, c->index->method_ordinal[(size_t)(method - prog->methods.ptr)]);
    return;
  }
  if (prog->decl_base != NULL && ref.module < prog->decl_modules_len &&
      ref.node < prog->decl_base[ref.module + 1] - prog->decl_base[ref.module]) {
    const MsSymbolId sid = prog->decl_symbols[prog->decl_base[ref.module] + ref.node];
    if (sid != 0 && sid < prog->symbols.len) {
      const MsSymbol *sym = &prog->symbols.ptr[sid];
      if (sym->module == ref.module && sym->decl != NULL && sym->decl->id == ref.node) {
        put_u8(&c->body, MS_MOD_NREF_SYMBOL);
        put_vu32(&c->body, mod_str);
        put_vu32(&c->body, enc_name(c, sym->name));
        return;
      }
    }
  }
  const MsNodeTarget *ot = ms_mod_find_node_target(c->index, ref.module, ref.node, false);
  if (ot != NULL && enc_node_target(c, mod_str, ot)) return;
  c->ok = false;
}

/* ---- decoder pool & node-ref tables ---- */

static MsSpan dec_span(Codec *c, uint32_t sid) {
  if (sid == 0) return (MsSpan){0};
  if (sid > c->str_count) { c->ok = false; return (MsSpan){0}; }
  return c->strs[sid];
}

static MsName dec_name(Codec *c, uint32_t sid) {
  if (sid == 0) return MS_NAME_EMPTY;
  if (sid > c->str_count) { c->ok = false; return MS_NAME_EMPTY; }
  if (c->str_names[sid] == MS_NAME_EMPTY) c->str_names[sid] = ms_names_intern(c->prog_w->names, c->strs[sid]);
  return c->str_names[sid];
}

static bool dec_mod(Codec *c, uint32_t sid, uint32_t *out_mod) {
  if (sid == 0 || sid > c->str_count) { c->ok = false; return false; }
  int32_t cached = c->str_mods[sid];
  if (cached == MOD_CACHE_UNSET) {
    uint32_t mod = 0;
    cached = ms_mod_find_by_id(c->index, c->prog_r, c->strs[sid], &mod) ? (int32_t)mod : MOD_CACHE_MISSING;
    c->str_mods[sid] = cached;
  }
  if (cached < 0) { c->ok = false; return false; }
  *out_mod = (uint32_t)cached;
  return true;
}

static MsTy dec_ty_ref(Codec *c) {
  const uint32_t tid = get_vu32(c);
  if (tid == 0) return MS_TY_NONE;
  if (tid > c->ty_count) { c->ok = false; return MS_TY_NONE; }
  return c->tys[tid];
}

static const MsSymbol *find_module_sym(Codec *c, uint32_t mod, uint32_t name_sid) {
  const MsName name = dec_name(c, name_sid);
  if (!c->ok || name == MS_NAME_EMPTY) return NULL;
  const MsSymbolId *found = ms_scope_get(&c->prog_r->modules.ptr[mod].scope, name);
  if (found == NULL || *found == 0 || *found >= c->prog_r->symbols.len) return NULL;
  return &c->prog_r->symbols.ptr[*found];
}

static const MsSymbol *dec_mod_sym(Codec *c, uint32_t *out_mod) {
  const uint32_t mod_sid = get_vu32(c), sym_sid = get_vu32(c);
  uint32_t mod = 0;
  if (!c->ok || !dec_mod(c, mod_sid, &mod)) { c->ok = false; return NULL; }
  const MsSymbol *sym = find_module_sym(c, mod, sym_sid);
  if (sym == NULL) { c->ok = false; return NULL; }
  *out_mod = mod;
  return sym;
}

static const MsDecl *dec_decl_sym(Codec *c, uint32_t *out_mod, MsDeclKind kind) {
  const MsSymbol *sym = dec_mod_sym(c, out_mod);
  if (!c->ok || sym == NULL || sym->decl == NULL || sym->decl->kind != kind) { c->ok = false; return NULL; }
  return sym->decl;
}

static const MsMethodEntry *dec_mod_method(Codec *c, uint32_t mod, uint32_t ord) {
  const uint32_t base = c->index->mod_method_offsets[mod];
  const uint32_t count = c->index->mod_method_offsets[mod + 1] - base;
  if (ord >= count) { c->ok = false; return NULL; }
  return &c->prog_r->methods.ptr[c->index->mod_methods[base + ord]];
}

static MsTy *dec_ty_args(Codec *c, uint32_t my_id, uint32_t acount, MsTy buf[16]) {
  MsTy *args = acount == 0 ? NULL : acount <= 16 ? buf : ms_alloc((size_t)acount * sizeof *args);
  for (uint32_t i = 0; i < acount; i++) {
    const uint32_t aid = get_vu32(c);
    if (!c->ok || aid >= my_id) { c->ok = false; break; }
    args[i] = c->tys[aid];
  }
  return args;
}

static MsTy dec_ty_entry(Codec *c, uint32_t my_id) {
  MsCheckProgram *prog = c->prog_w;
  const uint8_t tag = get_u8(c);
  if (!c->ok) return MS_TY_NONE;

  switch (tag) {
  case MS_MOD_TY_INVALID: return c->index->invalid_ty;
  case MS_MOD_TY_PRIMITIVE: {
    const MsBuiltin b = (MsBuiltin)get_u8(c);
    if (!c->ok || b == MS_BUILTIN_NONE || b >= MS_BUILTIN_COUNT || c->index->primitives[b] == MS_TY_NONE) {
      c->ok = false;
      return MS_TY_NONE;
    }
    return c->index->primitives[b];
  }
  case MS_MOD_TY_VARIABLE: {
    const uint8_t origin = get_u8(c);
    const uint32_t mod_sid = get_vu32(c), sym_sid = get_vu32(c), sub = get_vu32(c), vidx = get_vu32(c);
    uint32_t mod = 0;
    if (!c->ok || !dec_mod(c, mod_sid, &mod)) { c->ok = false; return MS_TY_NONE; }
    if (origin == MS_VAR_SYMBOL) {
      const MsSymbol *sym = find_module_sym(c, mod, sym_sid);
      if (sym == NULL || vidx >= sym->var_count) { c->ok = false; return MS_TY_NONE; }
      return prog->symbol_vars.ptr[sym->var_at + vidx];
    }
    if (origin == MS_VAR_IFACE_OP) {
      const MsSymbol *sym = find_module_sym(c, mod, sym_sid);
      if (sym == NULL || sym->def == 0) { c->ok = false; return MS_TY_NONE; }
      const MsDef *def = ms_defs_get(&prog->defs, sym->def);
      if (sub >= def->operations.len || vidx >= def->operations.ptr[sub].variables.len) {
        c->ok = false;
        return MS_TY_NONE;
      }
      return def->operations.ptr[sub].variables.ptr[vidx];
    }
    if (origin == MS_VAR_METHOD) {
      const MsMethodEntry *entry = dec_mod_method(c, mod, sub);
      if (entry == NULL || vidx >= entry->variables.len) { c->ok = false; return MS_TY_NONE; }
      return entry->variables.ptr[vidx];
    }
    c->ok = false;
    return MS_TY_NONE;
  }
  case MS_MOD_TY_FUNCTION: {
    const bool result_ref = get_u8(c) != 0;
    const uint32_t res_id = get_vu32(c), pcount = get_vu32(c);
    if (!c->ok || res_id >= my_id || pcount > 1024) { c->ok = false; return MS_TY_NONE; }
    MsTyParam pbuf[16];
    MsTyParam *params = pcount == 0 ? NULL : pcount <= 16 ? pbuf : ms_alloc((size_t)pcount * sizeof *params);
    for (uint32_t i = 0; i < pcount; i++) {
      const uint32_t n_sid = get_vu32(c), t_id = get_vu32(c);
      const uint8_t flags = get_u8(c);
      if (!c->ok || t_id >= my_id) { c->ok = false; break; }
      params[i] = (MsTyParam){.name = dec_name(c, n_sid), .ty = c->tys[t_id], .flags = flags};
    }
    MsTy out = MS_TY_NONE;
    if (c->ok) {
      out = ms_ty_intern(&prog->types, &(MsTyDesc){.name = c->index->fn_name, .id = c->index->fn_name,
                                                   .kind = MS_TY_FUNCTION, .params = params, .param_count = pcount,
                                                   .result = c->tys[res_id], .result_ref = result_ref});
    }
    if (params != pbuf) ms_free(params);
    return out;
  }
  case MS_MOD_TY_NOMINAL: {
    uint32_t mod = 0;
    const MsSymbol *sym = dec_mod_sym(c, &mod);
    const uint32_t acount = get_vu32(c);
    if (!c->ok || sym == NULL || sym->ty == MS_TY_NONE || sym->def == 0 || acount > 256) {
      c->ok = false;
      return MS_TY_NONE;
    }
    MsTy abuf[16], *args = dec_ty_args(c, my_id, acount, abuf);
    MsTy out = MS_TY_NONE;
    if (c->ok) {
      const MsTyRow base = *ms_ty_row(&prog->types, sym->ty);
      out = ms_ty_intern(&prog->types, &(MsTyDesc){.name = base.name, .id = base.id, .kind = (MsTyKind)base.kind,
                                                   .builtin = (MsBuiltin)base.builtin, .def = base.def,
                                                   .args = args, .arg_count = acount});
    }
    if (args != abuf) ms_free(args);
    return out;
  }
  case MS_MOD_TY_STRUCTURAL: {
    const uint8_t raw_kind = get_u8(c), raw_builtin = get_u8(c);
    const bool kind_ok = raw_kind == MS_TY_TYPE || raw_kind == MS_TY_ALTERNATIVE ||
                         raw_kind == MS_TY_CONTRACT || raw_kind == MS_TY_NATIVE;
    const MsName name = dec_name(c, get_vu32(c)), id = dec_name(c, get_vu32(c));
    const uint32_t acount = get_vu32(c);
    if (!c->ok || !kind_ok || raw_builtin >= MS_BUILTIN_COUNT || acount > 256) {
      c->ok = false;
      return MS_TY_NONE;
    }
    MsTy abuf[16], *args = dec_ty_args(c, my_id, acount, abuf);
    MsTy out = MS_TY_NONE;
    if (c->ok) {
      out = ms_ty_intern(&prog->types, &(MsTyDesc){.name = name, .id = id, .kind = (MsTyKind)raw_kind,
                                                   .builtin = (MsBuiltin)raw_builtin, .args = args, .arg_count = acount});
    }
    if (args != abuf) ms_free(args);
    return out;
  }
  default: c->ok = false; return MS_TY_NONE;
  }
}

static MsNodeRef dec_param_def(Codec *c, uint32_t mod, MsParams params, uint32_t idx) {
  if (idx >= params.len || params.ptr[idx]->def == NULL) { c->ok = false; return (MsNodeRef){0, 0}; }
  return (MsNodeRef){mod, params.ptr[idx]->def->id};
}

static MsNodeRef dec_node_ref(Codec *c) {
  const uint8_t tag = get_u8(c);
  if (!c->ok) return (MsNodeRef){0, 0};
  uint32_t mod = 0;

  switch (tag) {
  case MS_MOD_NREF_NONE: return (MsNodeRef){0, 0};
  case MS_MOD_NREF_LOCAL_NODE: {
    const uint32_t node = get_vu32(c);
    if (node >= c->prog_r->modules.ptr[c->module].tree->node_count) { c->ok = false; return (MsNodeRef){0, 0}; }
    return (MsNodeRef){c->module, node};
  }
  case MS_MOD_NREF_MODULE_ONLY:
    if (!dec_mod(c, get_vu32(c), &mod)) return (MsNodeRef){0, 0};
    return (MsNodeRef){mod, 0};
  case MS_MOD_NREF_SYMBOL: {
    const MsSymbol *sym = dec_mod_sym(c, &mod);
    if (sym == NULL || sym->decl == NULL) { c->ok = false; return (MsNodeRef){0, 0}; }
    return (MsNodeRef){mod, sym->decl->id};
  }
  case MS_MOD_NREF_METHOD: {
    const uint32_t mod_sid = get_vu32(c), ord = get_vu32(c);
    if (!c->ok || !dec_mod(c, mod_sid, &mod)) return (MsNodeRef){0, 0};
    const MsMethodEntry *entry = dec_mod_method(c, mod, ord);
    return entry != NULL ? (MsNodeRef){mod, entry->source != NULL ? entry->source->id : 0} : (MsNodeRef){0, 0};
  }
  case MS_MOD_NREF_IFACE_OP: {
    const MsSymbol *sym = dec_mod_sym(c, &mod);
    const uint32_t op = get_vu32(c);
    if (!c->ok || sym == NULL || sym->def == 0) { c->ok = false; return (MsNodeRef){0, 0}; }
    const MsDef *def = ms_defs_get(&c->prog_r->defs, sym->def);
    if (op >= def->operations.len) { c->ok = false; return (MsNodeRef){0, 0}; }
    return (MsNodeRef){def->operations.ptr[op].decl.file, def->operations.ptr[op].decl.node};
  }
  case MS_MOD_NREF_DEF_FN_PARAM: {
    const MsDecl *d = dec_decl_sym(c, &mod, MS_D_FN);
    const uint32_t pidx = get_vu32(c);
    return (c->ok && d != NULL) ? dec_param_def(c, mod, d->u.fn.params, pidx) : (c->ok = false, (MsNodeRef){0, 0});
  }
  case MS_MOD_NREF_DEF_METHOD_PARAM: {
    const uint32_t mod_sid = get_vu32(c), ord = get_vu32(c), pidx = get_vu32(c);
    if (!c->ok || !dec_mod(c, mod_sid, &mod)) return (MsNodeRef){0, 0};
    const MsMethodEntry *entry = dec_mod_method(c, mod, ord);
    if (entry == NULL || entry->source == NULL) { c->ok = false; return (MsNodeRef){0, 0}; }
    return dec_param_def(c, mod, entry->source->func.params, pidx);
  }
  case MS_MOD_NREF_DEF_TYPE_FIELD: {
    const MsDecl *d = dec_decl_sym(c, &mod, MS_D_TYPE);
    const uint32_t fidx = get_vu32(c);
    return (c->ok && d != NULL) ? dec_param_def(c, mod, d->u.type.fields, fidx) : (c->ok = false, (MsNodeRef){0, 0});
  }
  case MS_MOD_NREF_DEF_CASE_FIELD: {
    const MsDecl *d = dec_decl_sym(c, &mod, MS_D_ENUM);
    const uint32_t cidx = get_vu32(c), fidx = get_vu32(c);
    if (!c->ok || d == NULL || cidx >= d->u.enumeration.cases.len) { c->ok = false; return (MsNodeRef){0, 0}; }
    return dec_param_def(c, mod, d->u.enumeration.cases.ptr[cidx]->fields, fidx);
  }
  case MS_MOD_NREF_DEF_OP_PARAM: {
    const MsDecl *d = dec_decl_sym(c, &mod, MS_D_INTERFACE);
    const uint32_t op = get_vu32(c), pidx = get_vu32(c);
    if (!c->ok || d == NULL || op >= d->u.iface.methods.len) { c->ok = false; return (MsNodeRef){0, 0}; }
    return dec_param_def(c, mod, d->u.iface.methods.ptr[op]->func.params, pidx);
  }
  default: c->ok = false; return (MsNodeRef){0, 0};
  }
}

/* ---- bidirectional body codecs ---- */

static void c_u8(Codec *c, uint8_t *v) { if (c->enc) put_u8(&c->body, *v); else *v = get_u8(c); }
static void c_vu32(Codec *c, uint32_t *v) { if (c->enc) put_vu32(&c->body, *v); else *v = get_vu32(c); }
static void c_pos(Codec *c, MsPos *p) { c_vu32(c, &p->line); c_vu32(c, &p->column); c_vu32(c, &p->offset); }
static void c_name(Codec *c, MsName *n) { if (c->enc) put_vu32(&c->body, enc_name(c, *n)); else *n = dec_name(c, get_vu32(c)); }
static void c_ty_ref(Codec *c, MsTy *t) { if (c->enc) put_vu32(&c->body, enc_ty(c, *t)); else *t = dec_ty_ref(c); }

static void c_node_ref(Codec *c, MsNodeRef *r, bool allow_default) {
  if (c->enc) enc_node_ref(c, *r, allow_default);
  else *r = dec_node_ref(c);
}

static void c_ref(Codec *c, MsRef *ref) {
  const bool hd = c->enc && (ref->decl.module != 0 || ref->decl.node != 0);
  uint8_t hdr = c->enc ? (uint8_t)(((uint32_t)ref->kind & MS_MOD_REF_KIND_MASK) | (hd ? MS_MOD_REF_HAS_DECL : 0u) |
                                   (ref->local != 0 ? MS_MOD_REF_HAS_LOCAL : 0u) |
                                   (ref->index != 0 ? MS_MOD_REF_HAS_INDEX : 0u) |
                                   (ref->owner != MS_TY_NONE ? MS_MOD_REF_HAS_OWNER : 0u)) : 0;
  c_u8(c, &hdr);
  const uint8_t kind = (uint8_t)(hdr & MS_MOD_REF_KIND_MASK);
  if (!c->enc) {
    if (kind > MS_REF_MODULE) { c->ok = false; *ref = (MsRef){0}; return; }
    *ref = (MsRef){.kind = (MsRefKind)kind};
  }
  if ((hdr & MS_MOD_REF_HAS_DECL) != 0) c_node_ref(c, &ref->decl, false);
  if ((hdr & MS_MOD_REF_HAS_LOCAL) != 0) c_vu32(c, &ref->local);
  if ((hdr & MS_MOD_REF_HAS_INDEX) != 0) c_vu32(c, &ref->index);
  if ((hdr & MS_MOD_REF_HAS_OWNER) != 0) c_ty_ref(c, &ref->owner);
}

static void c_call(Codec *c, MsCall *call, uint32_t node_count, uint32_t *prev_node, bool has_prev) {
  c_vu32(c, &call->node);
  c_ref(c, &call->callee);
  c_ty_ref(c, &call->callee_ty);
  uint8_t cflags = c->enc ? (uint8_t)((call->constructor ? MS_MOD_CALL_CONSTRUCTOR : 0u) |
                                      (call->type_arg_count > 0 ? MS_MOD_CALL_HAS_TARGS : 0u) |
                                      (call->arg_count > 0 ? MS_MOD_CALL_HAS_ARGS : 0u)) : 0;
  c_u8(c, &cflags);
  if (!c->enc) {
    call->constructor = (cflags & MS_MOD_CALL_CONSTRUCTOR) != 0;
    call->type_arg_count = (cflags & MS_MOD_CALL_HAS_TARGS) != 0 ? get_vu32(c) : 0;
    if (!c->ok || call->node >= node_count || (has_prev && call->node <= *prev_node) ||
        call->type_arg_count > 256 || !rem_allows(c, call->type_arg_count, 1)) { c->ok = false; return; }
    *prev_node = call->node;
  } else if (call->type_arg_count > 0) {
    put_vu32(&c->body, call->type_arg_count);
  }
  if (call->type_arg_count > 0) {
    MsTy *targs = c->enc ? NULL : MS_ARENA_NEW_ARRAY(&c->prog_w->arena, MsTy, call->type_arg_count);
    for (uint32_t t = 0; t < call->type_arg_count && c->ok; t++) {
      MsTy ta = c->enc ? call->type_args[t] : 0;
      c_ty_ref(c, &ta);
      if (!c->enc) targs[t] = ta;
    }
    if (!c->enc) call->type_args = targs;
  }
  if (!c->enc) {
    call->arg_count = (cflags & MS_MOD_CALL_HAS_ARGS) != 0 ? get_vu32(c) : 0;
    if (!c->ok || call->arg_count > 1024 || !rem_allows(c, call->arg_count, 2)) { c->ok = false; return; }
  } else if (call->arg_count > 0) {
    put_vu32(&c->body, call->arg_count);
  }
  if (call->arg_count > 0) {
    MsCallArg *args = c->enc ? NULL : MS_ARENA_NEW_ARRAY(&c->prog_w->arena, MsCallArg, call->arg_count);
    for (uint32_t a = 0; a < call->arg_count && c->ok; a++) {
      MsCallArg arg = c->enc ? call->args[a] : (MsCallArg){0};
      const bool local_w = c->enc && arg.node.module == c->module && (arg.node.module != 0 || arg.node.node != 0);
      uint8_t ahdr = c->enc ? (uint8_t)(((uint32_t)arg.source & MS_MOD_ARG_SOURCE_MASK) |
                                        (arg.label != MS_NAME_EMPTY ? MS_MOD_ARG_HAS_LABEL : 0u) |
                                        (arg.flags != 0 ? MS_MOD_ARG_HAS_FLAGS : 0u) |
                                        (local_w ? MS_MOD_ARG_LOCAL_NODE : 0u)) : 0;
      c_u8(c, &ahdr);
      if (!c->enc) {
        const uint8_t src = (uint8_t)(ahdr & MS_MOD_ARG_SOURCE_MASK);
        if (src > MS_ARG_MISSING_VALUE) { c->ok = false; return; }
        arg.source = (MsArgSource)src;
      }
      if ((ahdr & MS_MOD_ARG_LOCAL_NODE) != 0) {
        uint32_t anode = arg.node.node;
        c_vu32(c, &anode);
        if (!c->enc && anode >= node_count) { c->ok = false; return; }
        arg.node = (MsNodeRef){c->module, anode};
      } else {
        c_node_ref(c, &arg.node, arg.source == MS_ARG_DEFAULT);
      }
      if ((ahdr & MS_MOD_ARG_HAS_LABEL) != 0) c_name(c, &arg.label);
      if ((ahdr & MS_MOD_ARG_HAS_FLAGS) != 0) c_u8(c, &arg.flags);
      if (!c->enc) args[a] = arg;
    }
    if (!c->enc) call->args = args;
  }
}

static void c_conv(Codec *c, MsConversion *cv, uint32_t node_count, uint32_t *prev_node, bool has_prev) {
  c_vu32(c, &cv->node);
  uint8_t ckind = c->enc ? (uint8_t)cv->kind : 0;
  c_u8(c, &ckind);
  c_ty_ref(c, &cv->from);
  c_ty_ref(c, &cv->to);
  if (!c->enc) {
    if (!c->ok || cv->node >= node_count || (has_prev && cv->node < *prev_node) || ckind > MS_CONV_NARROW) {
      c->ok = false;
      return;
    }
    *prev_node = cv->node;
    cv->kind = (MsConversionKind)ckind;
  }
}

static void c_diag(Codec *c, MsCheckDiag *d) {
  c_pos(c, &d->pos);
  uint8_t phase = c->enc ? (uint8_t)d->phase : 0;
  c_u8(c, &phase);
  if (c->enc) {
    put_vu32(&c->body, enc_str(c, ms_string_span(&d->message)));
  } else {
    d->message = ms_string_from_span(dec_span(c, get_vu32(c)));
  }
  uint8_t flags = c->enc ? (uint8_t)((d->has_end ? 1u : 0u) | (d->ends_decl ? 2u : 0u) | (d->has_fix ? 4u : 0u)) : 0;
  c_u8(c, &flags);
  if (!c->enc) {
    d->has_end = (flags & 1u) != 0;
    d->ends_decl = (flags & 2u) != 0;
    d->has_fix = (flags & 4u) != 0;
  }
  if (d->has_end) c_pos(c, &d->end);
  c_u8(c, &d->stage);
  c_vu32(c, &d->anchor);
  if (!c->enc) {
    if (phase > MS_CHECK_TYPE || d->stage > MS_STAGE_FINAL) c->ok = false;
    d->phase = (MsCheckPhase)phase;
  }
  if (d->has_fix) {
    c_pos(c, &d->fix_pos);
    c_pos(c, &d->fix_end);
    if (c->enc) put_vu32(&c->body, enc_str(c, ms_string_span(&d->fix_text)));
    else d->fix_text = ms_string_from_span(dec_span(c, get_vu32(c)));
  } else if (!c->enc) {
    d->fix_text = ms_string_empty();
  }
}

static void c_diag_slice(Codec *c, const MsCheckDiagList *src, MsCheckDiagList *dst, size_t from) {
  if (c->enc) {
    uint32_t count = 0;
    for (size_t i = from; i < src->len; i++) { if (src->ptr[i].module == c->module) count++; }
    put_vu32(&c->body, count);
    for (size_t i = from; i < src->len; i++) {
      if (src->ptr[i].module != c->module) continue;
      MsCheckDiag copy = src->ptr[i];
      c_diag(c, &copy);
    }
    return;
  }
  const uint32_t n = get_vu32(c);
  if (!rem_allows(c, n, 8)) { c->ok = false; return; }
  for (uint32_t i = 0; i < n && c->ok; i++) {
    MsCheckDiag diag = {.module = c->module};
    c_diag(c, &diag);
    if (c->ok) ms_check_diag_list_push(dst, diag);
    else { ms_string_release(&diag.message); ms_string_release(&diag.fix_text); }
  }
}

static void c_binding(Codec *c, MsLocalRecord *r) {
  c_name(c, &r->name);
  c_ty_ref(c, &r->ty);
  c_pos(c, &r->pos);
}

static void c_tref(Codec *c, MsTypeRefRecord *tr, uint32_t node_count) {
  c_vu32(c, &tr->node);
  c_ty_ref(c, &tr->ty);
  if (!c->enc && tr->node >= node_count) c->ok = false;
}

static void c_pbound(Codec *c, MsPendingBound *pb) {
  c_pos(c, &pb->pos);
  c_ty_ref(c, &pb->ty);
}

#define ENC_SPARSE(nc, cond, emit)                                                                                     \
  do {                                                                                                                 \
    uint32_t n_ = 0, prev_ = 0;                                                                                        \
    for (uint32_t n = 0; n < (nc); n++) { if (cond) n_++; }                                                            \
    put_vu32(&c.body, n_);                                                                                             \
    for (uint32_t n = 0; n < (nc); n++) { if (cond) { put_vu32(&c.body, n - prev_); prev_ = n; emit; } }               \
  } while (0)

#define ENC_SLICE(list, from, type, it, body_stmt)                                                                     \
  do {                                                                                                                 \
    uint32_t n_ = 0;                                                                                                   \
    for (size_t i_ = (from); i_ < (list).len; i_++) { if ((list).ptr[i_].module == module) n_++; }                      \
    put_vu32(&c.body, n_);                                                                                             \
    for (size_t i_ = (from); i_ < (list).len; i_++) {                                                                  \
      if ((list).ptr[i_].module != module) continue;                                                                   \
      type it = (list).ptr[i_]; body_stmt;                                                                             \
    }                                                                                                                  \
  } while (0)

#define DEC_SPARSE(read_stmt, store_stmt)                                                                              \
  do {                                                                                                                 \
    const uint32_t cnt_ = get_vu32(&c);                                                                                \
    if (!rem_allows(&c, cnt_, 2)) c.ok = false;                                                                        \
    uint32_t cur_ = 0;                                                                                                 \
    for (uint32_t i_ = 0; i_ < cnt_ && c.ok; i_++) {                                                                   \
      const uint32_t delta_ = get_vu32(&c);                                                                            \
      read_stmt;                                                                                                       \
      if ((i_ > 0 && delta_ == 0) || delta_ >= node_count - cur_) { c.ok = false; break; }                             \
      cur_ += delta_;                                                                                                  \
      store_stmt;                                                                                                      \
    }                                                                                                                  \
  } while (0)

#define DEC_SLICE(list, type, min_b, it, read_stmt, push_fn)                                                           \
  do {                                                                                                                 \
    const uint32_t cnt_ = get_vu32(&c);                                                                                \
    if (!rem_allows(&c, cnt_, (min_b))) c.ok = false;                                                                  \
    for (uint32_t i_ = 0; i_ < cnt_ && c.ok; i_++) {                                                                   \
      type it = {.module = module}; read_stmt;                                                                         \
      if (c.ok) push_fn(&(list), it);                                                                                  \
    }                                                                                                                  \
  } while (0)

/* ---- entry points ---- */

bool ms_mod_encode(const MsModIndex *index, const MsCheckProgram *program, uint32_t module, size_t bindings_from,
                   size_t type_refs_from, size_t pending_bounds_from, size_t diags_from, size_t ownership_from,
                   MsStrBuild *out) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  const MsFacts *facts = &info->facts;
  Codec c = {.enc = true, .ok = true, .index = index, .prog_r = program, .module = module,
             .ty_cap = program->types.rows.len, .ty_buf = ms_strbuild_new(), .body = ms_strbuild_new()};
  ms_names_init(&c.pool);
  c.ty_to_entry = ms_alloc_zeroed((c.ty_cap + 1) * sizeof *c.ty_to_entry);

  ENC_SPARSE(facts->node_count, facts->types[n] != MS_TY_NONE, put_vu32(&c.body, enc_ty(&c, facts->types[n])));
  ENC_SPARSE(facts->node_count, facts->refs[n].kind != MS_REF_NONE,
             { MsRef r = facts->refs[n]; c_ref(&c, &r); });
  ENC_SPARSE(facts->node_count, facts->local_counts[n] != 0, put_vu32(&c.body, facts->local_counts[n]));

  put_vu32(&c.body, (uint32_t)facts->calls.len);
  for (size_t i = 0; i < facts->calls.len; i++) {
    MsCall call = facts->calls.ptr[i];
    c_call(&c, &call, facts->node_count, NULL, false);
  }
  put_vu32(&c.body, (uint32_t)facts->conversions.len);
  for (size_t i = 0; i < facts->conversions.len; i++) {
    MsConversion cv = facts->conversions.ptr[i];
    c_conv(&c, &cv, facts->node_count, NULL, false);
  }

  uint32_t n_consts = 0;
  for (MsSymbolId sid = info->symbols_from; sid < info->symbols_to; sid++) {
    const MsSymbol *s = &program->symbols.ptr[sid];
    if (s->module == module && s->decl != NULL && s->decl->kind == MS_D_CONST && s->ty != MS_TY_NONE) n_consts++;
  }
  put_vu32(&c.body, n_consts);
  for (MsSymbolId sid = info->symbols_from; sid < info->symbols_to; sid++) {
    const MsSymbol *s = &program->symbols.ptr[sid];
    if (s->module == module && s->decl != NULL && s->decl->kind == MS_D_CONST && s->ty != MS_TY_NONE) {
      put_vu32(&c.body, enc_name(&c, s->name));
      put_vu32(&c.body, enc_ty(&c, s->ty));
    }
  }

  ENC_SLICE(program->bindings, bindings_from, MsLocalRecord, r, c_binding(&c, &r));
  ENC_SLICE(program->type_refs, type_refs_from, MsTypeRefRecord, tr, c_tref(&c, &tr, facts->node_count));
  ENC_SLICE(program->pending_bounds, pending_bounds_from, MsPendingBound, pb, c_pbound(&c, &pb));
  c_diag_slice(&c, &program->diagnostics, NULL, diags_from);
  c_diag_slice(&c, &program->ownership, NULL, ownership_from);

  const bool ok = c.ok;
  if (ok) {
    ms_strbuild_append_text(out, "MSMD");
    put_u32(out, MS_MOD_VERSION);
    put_vu32(out, facts->node_count);
    const uint32_t sc = (uint32_t)(c.pool.spans.len > 0 ? c.pool.spans.len - 1 : 0);
    put_vu32(out, sc);
    for (uint32_t i = 1; i <= sc; i++) {
      const MsSpan s = ms_names_span(&c.pool, i);
      put_vu32(out, (uint32_t)s.len);
      ms_strbuild_append(out, s);
    }
    put_vu32(out, c.ty_count);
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

typedef struct PendingConstTy { MsSymbolId sid; MsTy ty; } PendingConstTy;

bool ms_mod_decode(const MsModIndex *index, MsCheckProgram *program, uint32_t module, MsSpan bytes) {
  MsModuleInfo *info = &program->modules.ptr[module];
  Codec c = {.enc = false, .ok = true, .index = index, .prog_r = program, .prog_w = program, .module = module,
             .ptr = bytes.ptr, .len = bytes.len};
  PendingConstTy *pending_consts = NULL;
  bool body_started = false;
  const size_t bindings_mark = program->bindings.len, trefs_mark = program->type_refs.len,
               pbounds_mark = program->pending_bounds.len, diags_mark = program->diagnostics.len,
               own_mark = program->ownership.len;

  const MsSpan magic = get_bytes(&c, 4);
  const uint32_t version = get_u32(&c), node_count = get_vu32(&c);
  if (!c.ok || !ms_span_is_text(magic, "MSMD") || version != MS_MOD_VERSION || node_count != info->tree->node_count) {
    return false;
  }
  c.str_count = get_vu32(&c);
  if (!rem_allows(&c, c.str_count, 1) || c.str_count > 1000000u) return false;
  c.strs = ms_alloc_zeroed(((size_t)c.str_count + 1) * sizeof *c.strs);
  c.str_names = ms_alloc_zeroed(((size_t)c.str_count + 1) * sizeof *c.str_names);
  c.str_mods = ms_alloc(((size_t)c.str_count + 1) * sizeof *c.str_mods);
  for (uint32_t i = 0; i <= c.str_count; i++) c.str_mods[i] = MOD_CACHE_UNSET;
  for (uint32_t i = 1; i <= c.str_count && c.ok; i++) c.strs[i] = get_bytes(&c, get_vu32(&c));

  c.ty_count = get_vu32(&c);
  if (!rem_allows(&c, c.ty_count, 1) || c.ty_count > 1000000u) { c.ok = false; goto done; }
  c.tys = ms_alloc_zeroed(((size_t)c.ty_count + 1) * sizeof *c.tys);
  for (uint32_t i = 1; i <= c.ty_count && c.ok; i++) c.tys[i] = dec_ty_entry(&c, i);
  if (!c.ok) goto done;

  body_started = true;
  ms_facts_init(&info->facts, &program->arena, module, node_count);
  MsFacts *facts = &info->facts;

  DEC_SPARSE(const MsTy ty_ = dec_ty_ref(&c), facts->types[cur_] = ty_);
  DEC_SPARSE(MsRef rf_ = {0}; c_ref(&c, &rf_), facts->refs[cur_] = rf_);
  DEC_SPARSE(const uint32_t lc_ = get_vu32(&c), facts->local_counts[cur_] = lc_);

  const uint32_t n_calls = get_vu32(&c);
  if (!rem_allows(&c, n_calls, 4)) c.ok = false;
  if (c.ok && n_calls > 0) ms_call_list_reserve(&facts->calls, n_calls);
  uint32_t prev_call = 0;
  for (uint32_t i = 0; i < n_calls && c.ok; i++) {
    MsCall call = {0};
    c_call(&c, &call, node_count, &prev_call, i > 0);
    if (c.ok) ms_call_list_push(&facts->calls, call);
  }

  const uint32_t n_convs = get_vu32(&c);
  if (!rem_allows(&c, n_convs, 4)) c.ok = false;
  if (c.ok && n_convs > 0) ms_conversion_list_reserve(&facts->conversions, n_convs);
  uint32_t prev_conv = 0;
  for (uint32_t i = 0; i < n_convs && c.ok; i++) {
    MsConversion cv = {0};
    c_conv(&c, &cv, node_count, &prev_conv, i > 0);
    if (c.ok) ms_conversion_list_push(&facts->conversions, cv);
  }

  const uint32_t n_consts = get_vu32(&c);
  if (!rem_allows(&c, n_consts, 2)) c.ok = false;
  pending_consts = c.ok && n_consts > 0 ? ms_alloc((size_t)n_consts * sizeof *pending_consts) : NULL;
  uint32_t pending_const_len = 0;
  for (uint32_t i = 0; i < n_consts && c.ok; i++) {
    const uint32_t name_sid = get_vu32(&c);
    const MsTy cty = dec_ty_ref(&c);
    if (!c.ok) break;
    const MsName nm = dec_name(&c, name_sid);
    const MsSymbolId *sid = nm != MS_NAME_EMPTY ? ms_scope_get(&info->scope, nm) : NULL;
    if (sid == NULL || *sid == 0 || *sid >= program->symbols.len) { c.ok = false; break; }
    const MsSymbol *sym = &program->symbols.ptr[*sid];
    if (sym->module != module || sym->decl == NULL || sym->decl->kind != MS_D_CONST) { c.ok = false; break; }
    pending_consts[pending_const_len++] = (PendingConstTy){.sid = *sid, .ty = cty};
  }

  DEC_SLICE(program->bindings, MsLocalRecord, 5, r, c_binding(&c, &r), ms_local_record_list_push);
  DEC_SLICE(program->type_refs, MsTypeRefRecord, 2, tr, c_tref(&c, &tr, node_count), ms_type_ref_record_list_push);
  DEC_SLICE(program->pending_bounds, MsPendingBound, 4, pb, c_pbound(&c, &pb), ms_pending_bound_list_push);
  c_diag_slice(&c, NULL, &program->diagnostics, 0);
  c_diag_slice(&c, NULL, &program->ownership, 0);
  if (c.ok && c.at != c.len) c.ok = false;

  if (c.ok) {
    for (uint32_t i = 0; i < pending_const_len; i++) program->symbols.ptr[pending_consts[i].sid].ty = pending_consts[i].ty;
  }

done:
  ms_free(pending_consts);
  ms_free(c.tys);
  ms_free(c.strs);
  ms_free(c.str_names);
  ms_free(c.str_mods);
  if (body_started && !c.ok) {
    ms_call_list_free(&info->facts.calls);
    ms_conversion_list_free(&info->facts.conversions);
    info->facts = (MsFacts){0};
    program->bindings.len = bindings_mark;
    program->type_refs.len = trefs_mark;
    program->pending_bounds.len = pbounds_mark;
    rollback_diags(&program->diagnostics, diags_mark);
    rollback_diags(&program->ownership, own_mark);
  }
  return c.ok;
}
