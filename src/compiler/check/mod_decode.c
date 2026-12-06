/* compiler/check/mod_decode.c: fast bounds-checked binary `.msmod` decoder for C checker facts. */
#include "compiler/check/mod_cache.h"

#include "base/alloc.h"
#include "compiler/check/facts_build.h"

typedef struct Reader {
  const uint8_t *ptr;
  size_t len;
  size_t at;
  bool ok;
} Reader;

static uint8_t get_u8(Reader *r) {
  if (!r->ok || r->at + 1 > r->len) {
    r->ok = false;
    return 0;
  }
  return r->ptr[r->at++];
}

static uint32_t get_u32(Reader *r) {
  if (!r->ok || r->at + 4 > r->len) {
    r->ok = false;
    return 0;
  }
  const uint8_t *p = r->ptr + r->at;
  r->at += 4;
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t get_vu32(Reader *r) {
  if (!r->ok || r->at >= r->len) {
    r->ok = false;
    return 0;
  }
  const uint8_t b0 = r->ptr[r->at++];
  if (b0 < 128u) return b0;
  uint32_t out = (uint32_t)(b0 & 0x7Fu);
  for (uint32_t shift = 7; shift <= 28; shift += 7) {
    if (r->at >= r->len) {
      r->ok = false;
      return 0;
    }
    const uint8_t b = r->ptr[r->at++];
    if (shift == 28 && b >= 16u) {
      r->ok = false;
      return 0;
    }
    out |= (uint32_t)(b & 0x7Fu) << shift;
    if (b < 128u) return out;
  }
  r->ok = false;
  return 0;
}

static MsSpan get_bytes(Reader *r, size_t n) {
  if (!r->ok || n > r->len - r->at) {
    r->ok = false;
    return (MsSpan){0};
  }
  const MsSpan out = ms_span_of(r->ptr + r->at, n);
  r->at += n;
  return out;
}

static MsPos get_pos(Reader *r) {
  MsPos pos;
  pos.line = get_vu32(r);
  pos.column = get_vu32(r);
  pos.offset = get_vu32(r);
  return pos;
}

/* ---- decoder ---- */

enum { MOD_CACHE_UNSET = -2, MOD_CACHE_MISSING = -1 };

typedef struct Decoder {
  const MsModIndex *index;
  MsCheckProgram *program;
  uint32_t module;
  Reader r;
  MsSpan *strs;       /* 1..str_count */
  MsName *str_names;  /* 1..str_count: lazily interned MsName (0 = not interned yet) */
  int32_t *str_mods;  /* 1..str_count: lazily resolved module index (-2 = unset, -1 = none) */
  uint32_t str_count;
  MsTy *tys; /* 1..ty_count */
  uint32_t ty_count;
} Decoder;

static MsSpan dec_span(Decoder *d, uint32_t sid) {
  if (sid == 0) return (MsSpan){0};
  if (sid > d->str_count) {
    d->r.ok = false;
    return (MsSpan){0};
  }
  return d->strs[sid];
}

static MsName dec_name(Decoder *d, uint32_t sid) {
  if (sid == 0) return MS_NAME_EMPTY;
  if (sid > d->str_count) {
    d->r.ok = false;
    return MS_NAME_EMPTY;
  }
  if (d->str_names[sid] == MS_NAME_EMPTY) {
    d->str_names[sid] = ms_names_intern(d->program->names, d->strs[sid]);
  }
  return d->str_names[sid];
}

static bool dec_mod(Decoder *d, uint32_t sid, uint32_t *out_mod) {
  if (sid == 0 || sid > d->str_count) {
    d->r.ok = false;
    return false;
  }
  int32_t cached = d->str_mods[sid];
  if (cached == MOD_CACHE_UNSET) {
    uint32_t mod = 0;
    if (ms_mod_find_by_id(d->index, d->program, d->strs[sid], &mod)) {
      cached = (int32_t)mod;
    } else {
      cached = MOD_CACHE_MISSING;
    }
    d->str_mods[sid] = cached;
  }
  if (cached < 0) {
    d->r.ok = false;
    return false;
  }
  *out_mod = (uint32_t)cached;
  return true;
}

static MsTy dec_ty_ref(Decoder *d) {
  const uint32_t tid = get_vu32(&d->r);
  if (tid == 0) return MS_TY_NONE;
  if (tid > d->ty_count) {
    d->r.ok = false;
    return MS_TY_NONE;
  }
  return d->tys[tid];
}

static const MsSymbol *find_module_sym(Decoder *d, uint32_t mod, uint32_t name_sid) {
  const MsName name = dec_name(d, name_sid);
  if (!d->r.ok || name == MS_NAME_EMPTY) return NULL;
  const MsSymbolId *found = ms_scope_get(&d->program->modules.ptr[mod].scope, name);
  if (found == NULL || *found == 0 || *found >= d->program->symbols.len) return NULL;
  return &d->program->symbols.ptr[*found];
}

static MsTy dec_ty_entry(Decoder *d, uint32_t my_id) {
  MsCheckProgram *program = d->program;
  const uint8_t tag = get_u8(&d->r);
  if (!d->r.ok) return MS_TY_NONE;

  switch (tag) {
  case MS_MOD_TY_INVALID:
    return d->index->invalid_ty;
  case MS_MOD_TY_PRIMITIVE: {
    const MsBuiltin b = (MsBuiltin)get_u8(&d->r);
    if (!d->r.ok || b == MS_BUILTIN_NONE || b >= MS_BUILTIN_COUNT || d->index->primitives[b] == MS_TY_NONE) {
      d->r.ok = false;
      return MS_TY_NONE;
    }
    return d->index->primitives[b];
  }
  case MS_MOD_TY_VARIABLE: {
    const uint8_t origin = get_u8(&d->r);
    const uint32_t mod_sid = get_vu32(&d->r);
    const uint32_t sym_sid = get_vu32(&d->r);
    const uint32_t sub = get_vu32(&d->r);
    const uint32_t vidx = get_vu32(&d->r);
    uint32_t mod = 0;
    if (!d->r.ok || !dec_mod(d, mod_sid, &mod)) {
      d->r.ok = false;
      return MS_TY_NONE;
    }
    if (origin == MS_VAR_SYMBOL) {
      const MsSymbol *sym = find_module_sym(d, mod, sym_sid);
      if (sym == NULL || vidx >= sym->var_count) {
        d->r.ok = false;
        return MS_TY_NONE;
      }
      return program->symbol_vars.ptr[sym->var_at + vidx];
    }
    if (origin == MS_VAR_IFACE_OP) {
      const MsSymbol *sym = find_module_sym(d, mod, sym_sid);
      if (sym == NULL || sym->def == 0) {
        d->r.ok = false;
        return MS_TY_NONE;
      }
      const MsDef *def = ms_defs_get(&program->defs, sym->def);
      if (sub >= def->operations.len || vidx >= def->operations.ptr[sub].variables.len) {
        d->r.ok = false;
        return MS_TY_NONE;
      }
      return def->operations.ptr[sub].variables.ptr[vidx];
    }
    if (origin == MS_VAR_METHOD) {
      const uint32_t base = d->index->mod_method_offsets[mod];
      const uint32_t count = d->index->mod_method_offsets[mod + 1] - base;
      if (sub >= count) {
        d->r.ok = false;
        return MS_TY_NONE;
      }
      const MsMethodEntry *entry = &program->methods.ptr[d->index->mod_methods[base + sub]];
      if (vidx >= entry->variables.len) {
        d->r.ok = false;
        return MS_TY_NONE;
      }
      return entry->variables.ptr[vidx];
    }
    d->r.ok = false;
    return MS_TY_NONE;
  }
  case MS_MOD_TY_FUNCTION: {
    const bool result_ref = get_u8(&d->r) != 0;
    const uint32_t res_id = get_vu32(&d->r);
    const uint32_t pcount = get_vu32(&d->r);
    if (!d->r.ok || res_id >= my_id || pcount > 1024) {
      d->r.ok = false;
      return MS_TY_NONE;
    }
    MsTyParam pbuf[16];
    MsTyParam *params = pcount == 0 ? NULL : pcount <= 16 ? pbuf : ms_alloc((size_t)pcount * sizeof *params);
    for (uint32_t i = 0; i < pcount; i++) {
      const uint32_t n_sid = get_vu32(&d->r);
      const uint32_t t_id = get_vu32(&d->r);
      const uint8_t flags = get_u8(&d->r);
      if (!d->r.ok || t_id >= my_id) {
        d->r.ok = false;
        break;
      }
      params[i] = (MsTyParam){.name = dec_name(d, n_sid), .ty = d->tys[t_id], .flags = flags};
    }
    MsTy out = MS_TY_NONE;
    if (d->r.ok) {
      const MsTyDesc desc = {.name = d->index->fn_name,
                             .id = d->index->fn_name,
                             .kind = MS_TY_FUNCTION,
                             .params = params,
                             .param_count = pcount,
                             .result = d->tys[res_id],
                             .result_ref = result_ref};
      out = ms_ty_intern(&program->types, &desc);
    }
    if (params != pbuf) ms_free(params);
    return out;
  }
  case MS_MOD_TY_NOMINAL: {
    const uint32_t mod_sid = get_vu32(&d->r);
    const uint32_t sym_sid = get_vu32(&d->r);
    const uint32_t acount = get_vu32(&d->r);
    uint32_t mod = 0;
    if (!d->r.ok || acount > 256 || !dec_mod(d, mod_sid, &mod)) {
      d->r.ok = false;
      return MS_TY_NONE;
    }
    const MsSymbol *sym = find_module_sym(d, mod, sym_sid);
    if (sym == NULL || sym->ty == MS_TY_NONE || sym->def == 0) {
      d->r.ok = false;
      return MS_TY_NONE;
    }
    MsTy abuf[16];
    MsTy *args = acount == 0 ? NULL : acount <= 16 ? abuf : ms_alloc((size_t)acount * sizeof *args);
    for (uint32_t i = 0; i < acount; i++) {
      const uint32_t aid = get_vu32(&d->r);
      if (!d->r.ok || aid >= my_id) {
        d->r.ok = false;
        break;
      }
      args[i] = d->tys[aid];
    }
    MsTy out = MS_TY_NONE;
    if (d->r.ok) {
      const MsTyRow base = *ms_ty_row(&program->types, sym->ty);
      const MsTyDesc desc = {.name = base.name,
                             .id = base.id,
                             .kind = (MsTyKind)base.kind,
                             .builtin = (MsBuiltin)base.builtin,
                             .def = base.def,
                             .args = args,
                             .arg_count = acount};
      out = ms_ty_intern(&program->types, &desc);
    }
    if (args != abuf) ms_free(args);
    return out;
  }
  case MS_MOD_TY_STRUCTURAL: {
    const uint8_t raw_kind = get_u8(&d->r);
    const uint8_t raw_builtin = get_u8(&d->r);
    const bool kind_ok = raw_kind == MS_TY_TYPE || raw_kind == MS_TY_ALTERNATIVE || raw_kind == MS_TY_CONTRACT ||
                         raw_kind == MS_TY_NATIVE;
    const MsName name = dec_name(d, get_vu32(&d->r));
    const MsName id = dec_name(d, get_vu32(&d->r));
    const uint32_t acount = get_vu32(&d->r);
    if (!d->r.ok || !kind_ok || raw_builtin >= MS_BUILTIN_COUNT || acount > 256) {
      d->r.ok = false;
      return MS_TY_NONE;
    }
    MsTy abuf[16];
    MsTy *args = acount == 0 ? NULL : acount <= 16 ? abuf : ms_alloc((size_t)acount * sizeof *args);
    for (uint32_t i = 0; i < acount; i++) {
      const uint32_t aid = get_vu32(&d->r);
      if (!d->r.ok || aid >= my_id) {
        d->r.ok = false;
        break;
      }
      args[i] = d->tys[aid];
    }
    MsTy out = MS_TY_NONE;
    if (d->r.ok) {
      const MsTyDesc desc = {.name = name,
                             .id = id,
                             .kind = (MsTyKind)raw_kind,
                             .builtin = (MsBuiltin)raw_builtin,
                             .args = args,
                             .arg_count = acount};
      out = ms_ty_intern(&program->types, &desc);
    }
    if (args != abuf) ms_free(args);
    return out;
  }
  default:
    d->r.ok = false;
    return MS_TY_NONE;
  }
}

static MsNodeRef dec_node_ref(Decoder *d) {
  MsCheckProgram *program = d->program;
  const uint8_t tag = get_u8(&d->r);
  if (!d->r.ok) return (MsNodeRef){0, 0};

  switch (tag) {
  case MS_MOD_NREF_NONE:
    return (MsNodeRef){0, 0};
  case MS_MOD_NREF_LOCAL_NODE: {
    const uint32_t node = get_vu32(&d->r);
    if (node >= program->modules.ptr[d->module].tree->node_count) {
      d->r.ok = false;
      return (MsNodeRef){0, 0};
    }
    return (MsNodeRef){d->module, node};
  }
  case MS_MOD_NREF_MODULE_ONLY: {
    uint32_t mod = 0;
    if (!dec_mod(d, get_vu32(&d->r), &mod)) return (MsNodeRef){0, 0};
    return (MsNodeRef){mod, 0};
  }
  case MS_MOD_NREF_SYMBOL: {
    const uint32_t mod_sid = get_vu32(&d->r);
    const uint32_t sym_sid = get_vu32(&d->r);
    uint32_t mod = 0;
    if (!d->r.ok || !dec_mod(d, mod_sid, &mod)) return (MsNodeRef){0, 0};
    const MsSymbol *sym = find_module_sym(d, mod, sym_sid);
    if (sym == NULL || sym->decl == NULL) {
      d->r.ok = false;
      return (MsNodeRef){0, 0};
    }
    return (MsNodeRef){mod, sym->decl->id};
  }
  case MS_MOD_NREF_METHOD: {
    const uint32_t mod_sid = get_vu32(&d->r);
    const uint32_t ord = get_vu32(&d->r);
    uint32_t mod = 0;
    if (!d->r.ok || !dec_mod(d, mod_sid, &mod)) return (MsNodeRef){0, 0};
    const uint32_t base = d->index->mod_method_offsets[mod];
    const uint32_t count = d->index->mod_method_offsets[mod + 1] - base;
    if (ord >= count) {
      d->r.ok = false;
      return (MsNodeRef){0, 0};
    }
    const MsMethodEntry *entry = &program->methods.ptr[d->index->mod_methods[base + ord]];
    return (MsNodeRef){mod, entry->source != NULL ? entry->source->id : 0};
  }
  case MS_MOD_NREF_IFACE_OP: {
    const uint32_t mod_sid = get_vu32(&d->r);
    const uint32_t sym_sid = get_vu32(&d->r);
    const uint32_t op = get_vu32(&d->r);
    uint32_t mod = 0;
    if (!d->r.ok || !dec_mod(d, mod_sid, &mod)) return (MsNodeRef){0, 0};
    const MsSymbol *sym = find_module_sym(d, mod, sym_sid);
    if (sym == NULL || sym->def == 0) {
      d->r.ok = false;
      return (MsNodeRef){0, 0};
    }
    const MsDef *def = ms_defs_get(&program->defs, sym->def);
    if (op >= def->operations.len) {
      d->r.ok = false;
      return (MsNodeRef){0, 0};
    }
    return (MsNodeRef){def->operations.ptr[op].decl.file, def->operations.ptr[op].decl.node};
  }
  case MS_MOD_NREF_DEF_FN_PARAM: {
    const uint32_t mod_sid = get_vu32(&d->r);
    const uint32_t sym_sid = get_vu32(&d->r);
    const uint32_t pidx = get_vu32(&d->r);
    uint32_t mod = 0;
    if (!d->r.ok || !dec_mod(d, mod_sid, &mod)) return (MsNodeRef){0, 0};
    const MsSymbol *sym = find_module_sym(d, mod, sym_sid);
    if (sym == NULL || sym->decl == NULL || sym->decl->kind != MS_D_FN || pidx >= sym->decl->u.fn.params.len ||
        sym->decl->u.fn.params.ptr[pidx]->def == NULL) {
      d->r.ok = false;
      return (MsNodeRef){0, 0};
    }
    return (MsNodeRef){mod, sym->decl->u.fn.params.ptr[pidx]->def->id};
  }
  case MS_MOD_NREF_DEF_METHOD_PARAM: {
    const uint32_t mod_sid = get_vu32(&d->r);
    const uint32_t ord = get_vu32(&d->r);
    const uint32_t pidx = get_vu32(&d->r);
    uint32_t mod = 0;
    if (!d->r.ok || !dec_mod(d, mod_sid, &mod)) return (MsNodeRef){0, 0};
    const uint32_t base = d->index->mod_method_offsets[mod];
    const uint32_t count = d->index->mod_method_offsets[mod + 1] - base;
    if (ord >= count) {
      d->r.ok = false;
      return (MsNodeRef){0, 0};
    }
    const MsMethodEntry *entry = &program->methods.ptr[d->index->mod_methods[base + ord]];
    if (entry->source == NULL || pidx >= entry->source->func.params.len ||
        entry->source->func.params.ptr[pidx]->def == NULL) {
      d->r.ok = false;
      return (MsNodeRef){0, 0};
    }
    return (MsNodeRef){mod, entry->source->func.params.ptr[pidx]->def->id};
  }
  case MS_MOD_NREF_DEF_TYPE_FIELD: {
    const uint32_t mod_sid = get_vu32(&d->r);
    const uint32_t sym_sid = get_vu32(&d->r);
    const uint32_t fidx = get_vu32(&d->r);
    uint32_t mod = 0;
    if (!d->r.ok || !dec_mod(d, mod_sid, &mod)) return (MsNodeRef){0, 0};
    const MsSymbol *sym = find_module_sym(d, mod, sym_sid);
    if (sym == NULL || sym->decl == NULL || sym->decl->kind != MS_D_TYPE || fidx >= sym->decl->u.type.fields.len ||
        sym->decl->u.type.fields.ptr[fidx]->def == NULL) {
      d->r.ok = false;
      return (MsNodeRef){0, 0};
    }
    return (MsNodeRef){mod, sym->decl->u.type.fields.ptr[fidx]->def->id};
  }
  case MS_MOD_NREF_DEF_CASE_FIELD: {
    const uint32_t mod_sid = get_vu32(&d->r);
    const uint32_t sym_sid = get_vu32(&d->r);
    const uint32_t cidx = get_vu32(&d->r);
    const uint32_t fidx = get_vu32(&d->r);
    uint32_t mod = 0;
    if (!d->r.ok || !dec_mod(d, mod_sid, &mod)) return (MsNodeRef){0, 0};
    const MsSymbol *sym = find_module_sym(d, mod, sym_sid);
    if (sym == NULL || sym->decl == NULL || sym->decl->kind != MS_D_ENUM ||
        cidx >= sym->decl->u.enumeration.cases.len) {
      d->r.ok = false;
      return (MsNodeRef){0, 0};
    }
    const MsCase *kase = sym->decl->u.enumeration.cases.ptr[cidx];
    if (fidx >= kase->fields.len || kase->fields.ptr[fidx]->def == NULL) {
      d->r.ok = false;
      return (MsNodeRef){0, 0};
    }
    return (MsNodeRef){mod, kase->fields.ptr[fidx]->def->id};
  }
  case MS_MOD_NREF_DEF_OP_PARAM: {
    const uint32_t mod_sid = get_vu32(&d->r);
    const uint32_t sym_sid = get_vu32(&d->r);
    const uint32_t op = get_vu32(&d->r);
    const uint32_t pidx = get_vu32(&d->r);
    uint32_t mod = 0;
    if (!d->r.ok || !dec_mod(d, mod_sid, &mod)) return (MsNodeRef){0, 0};
    const MsSymbol *sym = find_module_sym(d, mod, sym_sid);
    if (sym == NULL || sym->decl == NULL || sym->decl->kind != MS_D_INTERFACE ||
        op >= sym->decl->u.iface.methods.len) {
      d->r.ok = false;
      return (MsNodeRef){0, 0};
    }
    const MsParams params = sym->decl->u.iface.methods.ptr[op]->func.params;
    if (pidx >= params.len || params.ptr[pidx]->def == NULL) {
      d->r.ok = false;
      return (MsNodeRef){0, 0};
    }
    return (MsNodeRef){mod, params.ptr[pidx]->def->id};
  }
  default:
    d->r.ok = false;
    return (MsNodeRef){0, 0};
  }
}

static bool rem_allows(const Reader *r, uint32_t count, size_t min_bytes_per_item) {
  if (!r->ok) return false;
  const size_t rem = r->len - r->at;
  return (size_t)count <= rem / min_bytes_per_item;
}

static MsRef dec_ref(Decoder *d) {
  const uint8_t hdr = get_u8(&d->r);
  const uint8_t kind = (uint8_t)(hdr & MS_MOD_REF_KIND_MASK);
  if (kind > MS_REF_MODULE) {
    d->r.ok = false;
    return (MsRef){0};
  }
  MsRef ref = {.kind = (MsRefKind)kind};
  if ((hdr & MS_MOD_REF_HAS_DECL) != 0) ref.decl = dec_node_ref(d);
  if ((hdr & MS_MOD_REF_HAS_LOCAL) != 0) ref.local = get_vu32(&d->r);
  if ((hdr & MS_MOD_REF_HAS_INDEX) != 0) ref.index = get_vu32(&d->r);
  if ((hdr & MS_MOD_REF_HAS_OWNER) != 0) ref.owner = dec_ty_ref(d);
  return ref;
}

static void dec_diag_slice(Decoder *d, MsCheckDiagList *list) {
  const uint32_t n = get_vu32(&d->r);
  if (!rem_allows(&d->r, n, 8)) {
    d->r.ok = false;
    return;
  }
  for (uint32_t i = 0; i < n && d->r.ok; i++) {
    MsCheckDiag diag = {.module = d->module};
    diag.pos = get_pos(&d->r);
    const uint8_t phase = get_u8(&d->r);
    diag.message = ms_string_from_span(dec_span(d, get_vu32(&d->r)));
    const uint8_t flags = get_u8(&d->r);
    diag.has_end = (flags & 1u) != 0;
    diag.ends_decl = (flags & 2u) != 0;
    diag.has_fix = (flags & 4u) != 0;
    if (diag.has_end) diag.end = get_pos(&d->r);
    diag.stage = get_u8(&d->r);
    diag.anchor = get_vu32(&d->r);
    if (phase > MS_CHECK_TYPE || diag.stage > MS_STAGE_FINAL) {
      d->r.ok = false;
    }
    diag.phase = (MsCheckPhase)phase;
    if (diag.has_fix) {
      diag.fix_pos = get_pos(&d->r);
      diag.fix_end = get_pos(&d->r);
      diag.fix_text = ms_string_from_span(dec_span(d, get_vu32(&d->r)));
    } else {
      diag.fix_text = ms_string_empty();
    }
    if (d->r.ok) {
      ms_check_diag_list_push(list, diag);
    } else {
      ms_string_release(&diag.message);
      ms_string_release(&diag.fix_text);
    }
  }
}

static void rollback_diags(MsCheckDiagList *list, size_t mark) {
  for (size_t i = mark; i < list->len; i++) {
    ms_string_release(&list->ptr[i].message);
    ms_string_release(&list->ptr[i].fix_text);
  }
  list->len = mark;
}

typedef struct PendingConstTy {
  MsSymbolId sid;
  MsTy ty;
} PendingConstTy;

bool ms_mod_decode(const MsModIndex *index, MsCheckProgram *program, uint32_t module, MsSpan bytes) {
  MsModuleInfo *info = &program->modules.ptr[module];
  Decoder d = {.index = index, .program = program, .module = module, .r = {.ptr = bytes.ptr, .len = bytes.len, .at = 0, .ok = true}};

  const MsSpan magic = get_bytes(&d.r, 4);
  const uint32_t version = get_u32(&d.r);
  const uint32_t node_count = get_vu32(&d.r);
  if (!d.r.ok || !ms_span_is_text(magic, "MSMD") || version != MS_MOD_VERSION || node_count != info->tree->node_count) {
    return false;
  }

  /* String pool. */
  d.str_count = get_vu32(&d.r);
  if (!rem_allows(&d.r, d.str_count, 1) || d.str_count > 1000000u) return false;
  d.strs = ms_alloc_zeroed(((size_t)d.str_count + 1) * sizeof *d.strs);
  d.str_names = ms_alloc_zeroed(((size_t)d.str_count + 1) * sizeof *d.str_names);
  d.str_mods = ms_alloc(((size_t)d.str_count + 1) * sizeof *d.str_mods);
  for (uint32_t i = 0; i <= d.str_count; i++) d.str_mods[i] = MOD_CACHE_UNSET;
  for (uint32_t i = 1; i <= d.str_count && d.r.ok; i++) {
    const uint32_t slen = get_vu32(&d.r);
    d.strs[i] = get_bytes(&d.r, slen);
  }

  /* Type table. */
  d.ty_count = get_vu32(&d.r);
  if (!rem_allows(&d.r, d.ty_count, 1) || d.ty_count > 1000000u) {
    ms_free(d.strs);
    ms_free(d.str_names);
    ms_free(d.str_mods);
    return false;
  }
  d.tys = ms_alloc_zeroed(((size_t)d.ty_count + 1) * sizeof *d.tys);
  for (uint32_t i = 1; i <= d.ty_count && d.r.ok; i++) {
    d.tys[i] = dec_ty_entry(&d, i);
  }
  if (!d.r.ok) {
    ms_free(d.tys);
    ms_free(d.strs);
    ms_free(d.str_names);
    ms_free(d.str_mods);
    return false;
  }

  /* Rollback marks in case a corrupt payload fails mid-body. */
  const size_t bindings_mark = program->bindings.len;
  const size_t trefs_mark = program->type_refs.len;
  const size_t pbounds_mark = program->pending_bounds.len;
  const size_t diags_mark = program->diagnostics.len;
  const size_t own_mark = program->ownership.len;

  ms_facts_init(&info->facts, &program->arena, module, node_count);
  MsFacts *facts = &info->facts;

  /* 1. Node types (strictly increasing delta-encoded node ids). */
  const uint32_t n_types = get_vu32(&d.r);
  if (!rem_allows(&d.r, n_types, 2)) d.r.ok = false;
  uint32_t cur = 0;
  for (uint32_t i = 0; i < n_types && d.r.ok; i++) {
    const uint32_t delta = get_vu32(&d.r);
    const MsTy ty = dec_ty_ref(&d);
    if ((i > 0 && delta == 0) || delta >= node_count - cur) {
      d.r.ok = false;
      break;
    }
    cur += delta;
    facts->types[cur] = ty;
  }

  /* 2. Node refs (strictly increasing delta-encoded node ids). */
  const uint32_t n_refs = get_vu32(&d.r);
  if (!rem_allows(&d.r, n_refs, 2)) d.r.ok = false;
  cur = 0;
  for (uint32_t i = 0; i < n_refs && d.r.ok; i++) {
    const uint32_t delta = get_vu32(&d.r);
    const MsRef ref = dec_ref(&d);
    if ((i > 0 && delta == 0) || delta >= node_count - cur) {
      d.r.ok = false;
      break;
    }
    cur += delta;
    facts->refs[cur] = ref;
  }

  /* 3. Local counts (strictly increasing delta-encoded node ids). */
  const uint32_t n_locals = get_vu32(&d.r);
  if (!rem_allows(&d.r, n_locals, 2)) d.r.ok = false;
  cur = 0;
  for (uint32_t i = 0; i < n_locals && d.r.ok; i++) {
    const uint32_t delta = get_vu32(&d.r);
    const uint32_t cnt = get_vu32(&d.r);
    if ((i > 0 && delta == 0) || delta >= node_count - cur) {
      d.r.ok = false;
      break;
    }
    cur += delta;
    facts->local_counts[cur] = cnt;
  }

  /* 4. Calls (strictly increasing node ids for binary search in ms_facts_call). */
  const uint32_t n_calls = get_vu32(&d.r);
  if (!rem_allows(&d.r, n_calls, 4)) d.r.ok = false;
  if (d.r.ok && n_calls > 0) ms_call_list_reserve(&facts->calls, n_calls);
  uint32_t prev_call_node = 0;
  for (uint32_t i = 0; i < n_calls && d.r.ok; i++) {
    MsCall c = {0};
    c.node = get_vu32(&d.r);
    c.callee = dec_ref(&d);
    c.callee_ty = dec_ty_ref(&d);
    const uint8_t cflags = get_u8(&d.r);
    c.constructor = (cflags & MS_MOD_CALL_CONSTRUCTOR) != 0;
    c.type_arg_count = (cflags & MS_MOD_CALL_HAS_TARGS) != 0 ? get_vu32(&d.r) : 0;
    if (!d.r.ok || c.node >= node_count || (i > 0 && c.node <= prev_call_node) || c.type_arg_count > 256 ||
        !rem_allows(&d.r, c.type_arg_count, 1)) {
      d.r.ok = false;
      break;
    }
    prev_call_node = c.node;
    if (c.type_arg_count > 0) {
      MsTy *targs = MS_ARENA_NEW_ARRAY(&program->arena, MsTy, c.type_arg_count);
      for (uint32_t t = 0; t < c.type_arg_count && d.r.ok; t++) {
        targs[t] = dec_ty_ref(&d);
      }
      c.type_args = targs;
    }
    c.arg_count = (cflags & MS_MOD_CALL_HAS_ARGS) != 0 ? get_vu32(&d.r) : 0;
    if (!d.r.ok || c.arg_count > 1024 || !rem_allows(&d.r, c.arg_count, 2)) {
      d.r.ok = false;
      break;
    }
    if (c.arg_count > 0) {
      MsCallArg *args = MS_ARENA_NEW_ARRAY(&program->arena, MsCallArg, c.arg_count);
      for (uint32_t a = 0; a < c.arg_count && d.r.ok; a++) {
        const uint8_t ahdr = get_u8(&d.r);
        const uint8_t src = (uint8_t)(ahdr & MS_MOD_ARG_SOURCE_MASK);
        if (src > MS_ARG_MISSING_VALUE) {
          d.r.ok = false;
          break;
        }
        args[a].source = (MsArgSource)src;
        if ((ahdr & MS_MOD_ARG_LOCAL_NODE) != 0) {
          const uint32_t anode = get_vu32(&d.r);
          if (anode >= node_count) {
            d.r.ok = false;
            break;
          }
          args[a].node = (MsNodeRef){module, anode};
        } else {
          args[a].node = dec_node_ref(&d);
        }
        args[a].label = (ahdr & MS_MOD_ARG_HAS_LABEL) != 0 ? dec_name(&d, get_vu32(&d.r)) : MS_NAME_EMPTY;
        args[a].flags = (ahdr & MS_MOD_ARG_HAS_FLAGS) != 0 ? get_u8(&d.r) : 0;
      }
      c.args = args;
    }
    if (d.r.ok) ms_call_list_push(&facts->calls, c);
  }

  /* 5. Conversions (non-decreasing node ids for binary search in ms_facts_conversion). */
  const uint32_t n_convs = get_vu32(&d.r);
  if (!rem_allows(&d.r, n_convs, 4)) d.r.ok = false;
  if (d.r.ok && n_convs > 0) ms_conversion_list_reserve(&facts->conversions, n_convs);
  uint32_t prev_conv_node = 0;
  for (uint32_t i = 0; i < n_convs && d.r.ok; i++) {
    MsConversion cv;
    cv.node = get_vu32(&d.r);
    const uint8_t ckind = get_u8(&d.r);
    cv.from = dec_ty_ref(&d);
    cv.to = dec_ty_ref(&d);
    if (!d.r.ok || cv.node >= node_count || (i > 0 && cv.node < prev_conv_node) || ckind > MS_CONV_NARROW) {
      d.r.ok = false;
      break;
    }
    prev_conv_node = cv.node;
    cv.kind = (MsConversionKind)ckind;
    ms_conversion_list_push(&facts->conversions, cv);
  }

  /* 6. Module constant inferred types (buffered and committed only after full payload validates). */
  const uint32_t n_consts = get_vu32(&d.r);
  if (!rem_allows(&d.r, n_consts, 2)) d.r.ok = false;
  PendingConstTy *pending_consts = d.r.ok && n_consts > 0 ? ms_alloc((size_t)n_consts * sizeof *pending_consts) : NULL;
  uint32_t pending_const_len = 0;
  for (uint32_t i = 0; i < n_consts && d.r.ok; i++) {
    const uint32_t name_sid = get_vu32(&d.r);
    const MsTy cty = dec_ty_ref(&d);
    if (!d.r.ok) break;
    const MsName nm = dec_name(&d, name_sid);
    const MsSymbolId *sid = nm != MS_NAME_EMPTY ? ms_scope_get(&info->scope, nm) : NULL;
    if (sid == NULL || *sid == 0 || *sid >= program->symbols.len) {
      d.r.ok = false;
      break;
    }
    const MsSymbol *sym = &program->symbols.ptr[*sid];
    if (sym->module != module || sym->decl == NULL || sym->decl->kind != MS_D_CONST) {
      d.r.ok = false;
      break;
    }
    pending_consts[pending_const_len++] = (PendingConstTy){.sid = *sid, .ty = cty};
  }

  /* 7. Body bindings slice. */
  const uint32_t n_bindings = get_vu32(&d.r);
  if (!rem_allows(&d.r, n_bindings, 5)) d.r.ok = false;
  for (uint32_t i = 0; i < n_bindings && d.r.ok; i++) {
    const MsName bname = dec_name(&d, get_vu32(&d.r));
    const MsTy bty = dec_ty_ref(&d);
    const MsPos bpos = get_pos(&d.r);
    if (d.r.ok) {
      ms_local_record_list_push(&program->bindings, (MsLocalRecord){.module = module, .name = bname, .ty = bty, .pos = bpos});
    }
  }

  /* 8. Body type_refs slice. */
  const uint32_t n_trefs = get_vu32(&d.r);
  if (!rem_allows(&d.r, n_trefs, 2)) d.r.ok = false;
  for (uint32_t i = 0; i < n_trefs && d.r.ok; i++) {
    const uint32_t node = get_vu32(&d.r);
    const MsTy ty = dec_ty_ref(&d);
    if (!d.r.ok || node >= node_count) {
      d.r.ok = false;
      break;
    }
    ms_type_ref_record_list_push(&program->type_refs, (MsTypeRefRecord){.module = module, .node = node, .ty = ty});
  }

  /* 9. Body pending_bounds slice. */
  const uint32_t n_pbounds = get_vu32(&d.r);
  if (!rem_allows(&d.r, n_pbounds, 4)) d.r.ok = false;
  for (uint32_t i = 0; i < n_pbounds && d.r.ok; i++) {
    const MsPos pos = get_pos(&d.r);
    const MsTy ty = dec_ty_ref(&d);
    if (d.r.ok) {
      ms_pending_bound_list_push(&program->pending_bounds, (MsPendingBound){.module = module, .pos = pos, .ty = ty});
    }
  }

  /* 10. Body diagnostics slice & 11. Body ownership diagnostics slice. */
  dec_diag_slice(&d, &program->diagnostics);
  dec_diag_slice(&d, &program->ownership);

  if (d.r.ok && d.r.at != d.r.len) {
    d.r.ok = false;
  }

  ms_free(d.tys);
  ms_free(d.strs);
  ms_free(d.str_names);
  ms_free(d.str_mods);

  if (!d.r.ok) {
    ms_free(pending_consts);
    ms_call_list_free(&facts->calls);
    ms_conversion_list_free(&facts->conversions);
    *facts = (MsFacts){0};
    program->bindings.len = bindings_mark;
    program->type_refs.len = trefs_mark;
    program->pending_bounds.len = pbounds_mark;
    rollback_diags(&program->diagnostics, diags_mark);
    rollback_diags(&program->ownership, own_mark);
    return false;
  }

  for (uint32_t i = 0; i < pending_const_len; i++) {
    program->symbols.ptr[pending_consts[i].sid].ty = pending_consts[i].ty;
  }
  ms_free(pending_consts);
  return true;
}
