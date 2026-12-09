/* compiler/mir/mir_glue.c: glue demand analysis and drop/clone/closure/JSON-ctor generation. */
#include "compiler/mir/mir_internal.h"
#include "base/strbuild.h"

enum { GL_CLOSURE_CODE_OFFSET = 16, GL_DEEP_DROP_HEADROOM = 192 << 10, GL_MAX_CHAIN_FIELD = 32, TREE_CASES = 6 };

typedef struct GlCx {
  MirModule *module;
  MirLayouts *layouts;
  MsName name;
  MirParam param;
  MirTy ty;
  const MirTyData *data;
} GlCx;

typedef struct GlTail {
  bool some, optional;
  uint32_t field;
  int64_t offset;
} GlTail;

static const MirParam gl_ptr_param = {MIR_PTR, MM_BORROW};

void mir_glue_free(MirGlue *glue) { mir_glue_entry_list_free(&glue->entries); }

uint32_t mir_glue_find(const MirGlue *glue, MirGlueKind kind, MirTy ty, uint32_t a) {
  for (size_t i = 0; i < glue->entries.len; i++) {
    const MirGlueEntry *e = &glue->entries.ptr[i];
    if (e->kind == kind && e->ty == ty && e->a == a) { return e->func; }
  }
  return MIR_NONE;
}

static void mirgl_record(MirGlue *glue, MirGlueKind kind, MirTy ty, uint32_t a, uint32_t func) {
  mir_glue_entry_list_push(&glue->entries, (MirGlueEntry){.kind = (uint8_t)kind, .a = a, .ty = ty, .func = func});
}

static uint32_t mirgl_count(const MirGlue *glue, MirGlueKind kind) {
  uint32_t count = 0;
  for (size_t i = 0; i < glue->entries.len; i++) { count += glue->entries.ptr[i].kind == kind; }
  return count;
}

static MirValue mirgl_ptr_at(MirBuilder *b, MirValue base, int64_t offset) {
  return offset == 0 ? base : mir_b_emit2(b, MOP_PtrAdd, base, mir_b_iconst(b, offset), mir_imm_none(), MIR_PTR);
}

static uint32_t mirgl_finish(MirBuilder *b) {
  b->func.glue = true;
  uint32_t id = MIR_NONE;
  return mir_b_finish(b, &id) ? id : MIR_NONE;
}

static MsName mirgl_name(MirModule *module, size_t n, const char *suffix) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "ms.glue.mir.%zu.%s", n, suffix);
  const MsName name = mir_name(module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return name;
}

static uint32_t mirgl_extern(MirModule *module, const char *name, const MirTy *params, uint32_t nparams, MirTy ret,
                             bool fresh) {
  const uint32_t id = mir_extern_get(module, ms_span_of_text(name), params, nparams, ret, false, MR_NONE);
  if (fresh) { module->externs.ptr[id].fresh = true; }
  return id;
}

static bool mirgl_is_opt(const MirModule *module, MirTy ty, MirTy *inner) {
  const MirTyData *data = mir_ty_data(module, ty);
  if (data->kind != MK_OPT) { return false; }
  *inner = data->elem;
  return true;
}

static void children_of(const MirModule *module, MirTy ty, MirTyList *out) {
  const MirTyData *data = mir_ty_data(module, ty);
  switch ((MirTyKind)data->kind) {
  case MK_OPT: case MK_LIST: case MK_ARRAY: mir_tylist_push(out, data->elem); return;
  case MK_OBJ:
    for (uint32_t i = 0; i < data->nargs && mir_ty_is_map_or_set(module, ty); i++) {
      mir_tylist_push(out, data->args[i]);
    }
    return;
  case MK_TYPE: {
    const MirTypeDef *def = &module->type_defs.ptr[data->id];
    for (uint32_t i = 0; i < def->nfields; i++) { mir_tylist_push(out, def->fields[i].ty); }
    return;
  }
  case MK_ALT: {
    const MirAltDef *def = &module->alts.ptr[data->id];
    for (uint32_t i = 0; i < def->ncases; i++) {
      if (mir_owns(def->borrowed, i)) { continue; }
      for (uint32_t f = 0; f < def->cases[i].nfields; f++) { mir_tylist_push(out, def->cases[i].fields[f].ty); }
    }
    return;
  }
  default: return;
  }
}

static bool mirgl_recurses(const MirModule *module, MirTy ty) {
  MsArena scratch = ms_arena_new();
  MirTyList todo = {0};
  MirBits seen = mir_bits_new(&scratch, (uint32_t)module->types.kinds.len);
  children_of(module, ty, &todo);
  bool found = false;
  while (todo.len > 0 && !found) {
    const MirTy next = todo.ptr[--todo.len];
    found = next == ty;
    if (!found && !mir_bits_test(&seen, mir_ty_unscoped(next))) {
      mir_bits_set(&seen, mir_ty_unscoped(next));
      children_of(module, next, &todo);
    }
  }
  mir_tylist_free(&todo);
  ms_arena_free(&scratch);
  return found;
}

static bool eligible(const MirModule *module, MirLayouts *layouts, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  bool kind = false;
  switch ((MirTyKind)data->kind) {
  case MK_TYPE: case MK_ALT: case MK_LIST: case MK_BYTES: case MK_IFACE: case MK_ARRAY: kind = true; break;
  case MK_OPT:
    kind = (mir_layouts_opt_boxed(layouts, data->elem) || !mir_opt_is_nullable(layouts, data->elem)) &&
           !mir_is_str_like(layouts, ty);
    break;
  case MK_OBJ: kind = mir_ty_is_map_or_set(module, ty); break;
  default: break;
  }
  return kind && mir_needs_drop(module, ty);
}

/* ---- emit helpers ---- */

static void gl_begin(MirBuilder *b, MirModule *m, MsName name, const MirParam *params, uint32_t nparams, MirTy ret,
                     MirValue *out) {
  mir_b_init(b, m, name, params, nparams, ret);
  mir_b_params(b, out, nparams);
}

static void gl_free(MirBuilder *b, MirValue v) { (void)mir_b_emit1(b, MOP_Free, v, mir_imm_none(), MIR_NONE); }

static MirValue gl_alloc(MirBuilder *b, uint32_t alloc_ext, int64_t size) {
  return mir_b_call_rt1(b, alloc_ext, mir_b_iconst(b, size > 1 ? size : 1));
}

static MirValue gl_alt_new(MirBuilder *b, uint32_t alt, uint32_t c, const MirValue *fields, uint32_t n, MirTy ty) {
  return mir_b_emit(b, MOP_AltNew, fields, n, mir_imm_case(alt, c), ty);
}

static GlTail find_chain_tail(const MirModule *module, uint32_t alt, uint32_t case_index, MirTy ty,
                              const MirAltFields *fields, const uint32_t *offsets) {
  const MirCaseDef *def = &module->alts.ptr[alt].cases[case_index];
  for (uint32_t field = def->nfields; field-- > 0;) {
    MirTy inner = MIR_NONE;
    const MirTy field_ty = def->fields[field].ty;
    const bool optional = mirgl_is_opt(module, field_ty, &inner);
    if (field >= GL_MAX_CHAIN_FIELD || (field_ty != ty && !(optional && inner == ty))) { continue; }
    int64_t offset = 0;
    if (fields != NULL) {
      const MirAltField *leaf = &fields->fields[fields->case_start[case_index] + field];
      if (leaf->nleaves == 0) { continue; }
      offset = offsets[leaf->leaves[leaf->nleaves - 1]];
    }
    return (GlTail){.some = true, .optional = field_ty != ty, .field = field, .offset = offset};
  }
  return (GlTail){0};
}

static void emit_tail_branch(MirBuilder *b, MirValue tail_val, bool optional, MirTy ty, MirBlock loop_head,
                             MirBlock done, const MirValue *extra, uint32_t nextra) {
  MirValue args[2] = {tail_val, nextra > 0 ? extra[0] : MIR_NONE};
  if (!optional) { mir_b_br(b, loop_head, args, 1 + nextra); return; }
  const MirBlock more = mir_b_new_block(b), last = mir_b_new_block(b);
  mir_b_cond(b, mir_b_opt_is_some(b, tail_val), more, last);
  mir_b_switch_to(b, more);
  args[0] = mir_b_opt_get(b, tail_val, ty);
  mir_b_br(b, loop_head, args, 1 + nextra);
  mir_b_switch_to(b, last);
  mir_b_jmp(b, done);
}

static MirBlock *case_switch_arms(MirBuilder *b, MirValue tag, const uint32_t *arms, uint32_t narms, MirBlock fallback) {
  MirBlock *blocks = MS_ARENA_NEW_ARRAY(&b->module->arena, MirBlock, narms);
  MirCase *cases = MS_ARENA_NEW_ARRAY(&b->module->arena, MirCase, narms);
  for (uint32_t i = 0; i < narms; i++) {
    blocks[i] = mir_b_new_block(b);
    cases[i] = (MirCase){(int64_t)(arms != NULL ? arms[i] : i), {blocks[i], NULL, 0}};
  }
  const MirBlock unreachable = fallback == MIR_NONE ? mir_b_new_block(b) : MIR_NONE;
  mir_b_switch(b, tag, cases, narms, unreachable != MIR_NONE ? unreachable : fallback);
  if (unreachable != MIR_NONE) {
    mir_b_switch_to(b, unreachable);
    mir_b_unreachable(b);
  }
  return blocks;
}

/* ---- drop glue ---- */

static uint32_t drop_type(const GlCx *cx) {
  MirBuilder b;
  MirValue value;
  gl_begin(&b, cx->module, cx->name, &cx->param, 1, MIR_VOID, &value);
  mir_b_type_release(&b, value, cx->data->id, 0);
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

static uint32_t drop_opt(const GlCx *cx) {
  const bool boxed = mir_layouts_opt_boxed(cx->layouts, cx->data->elem);
  MirBuilder b;
  MirValue value;
  gl_begin(&b, cx->module, cx->name, &cx->param, 1, MIR_VOID, &value);
  const MirBlock some = mir_b_new_block(&b), done = mir_b_new_block(&b);
  mir_b_cond(&b, mir_b_opt_is_some(&b, value), some, done);
  mir_b_switch_to(&b, some);
  mir_b_drop(&b, boxed ? mir_b_opt_unbox(&b, value, cx->data->elem) : mir_b_opt_get(&b, value, cx->data->elem));
  mir_b_jmp(&b, done);
  mir_b_switch_to(&b, done);
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

/* The elements of an array, first to last; the storage belongs to the frame or holder, so nothing is freed. */
static uint32_t drop_array(const GlCx *cx) {
  MirBuilder b;
  MirValue array;
  gl_begin(&b, cx->module, cx->name, &cx->param, 1, MIR_VOID, &array);
  const MirBlock head = mir_b_new_block(&b), body = mir_b_new_block(&b), done = mir_b_new_block(&b);
  const MirValue index = mir_b_add_block_param(&b, head, MIR_INT, MM_BORROW);
  const MirValue first = mir_b_iconst(&b, 0);
  mir_b_br(&b, head, &first, 1);
  mir_b_switch_to(&b, head);
  mir_b_cond(&b, mir_b_icmp(&b, MCC_LT, index, mir_b_iconst(&b, cx->data->id)), body, done);
  mir_b_switch_to(&b, body);
  mir_b_drop(&b, mir_b_emit2(&b, MOP_ArrayGet, array, index, mir_imm_none(), cx->data->elem));
  const MirValue next = mir_b_binop(&b, MOP_IAdd, index, mir_b_iconst(&b, 1));
  mir_b_br(&b, head, &next, 1);
  mir_b_switch_to(&b, done);
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

static void drop_elements(MirBuilder *b, MirValue list, MirValue start, MirTy elem) {
  const MirValue len = mir_b_list_len(b, list);
  const MirBlock head = mir_b_new_block(b), body = mir_b_new_block(b), free_block = mir_b_new_block(b);
  const MirValue index = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW);
  const MirValue last = mir_b_binop(b, MOP_ISub, len, mir_b_iconst(b, 1));
  mir_b_br(b, head, &last, 1);
  mir_b_switch_to(b, head);
  mir_b_cond(b, mir_b_icmp(b, MCC_GE, index, start), body, free_block);
  mir_b_switch_to(b, body);
  mir_b_drop(b, mir_b_emit2(b, MOP_ListGetU, list, index, mir_imm_none(), elem));
  const MirValue next = mir_b_binop(b, MOP_ISub, index, mir_b_iconst(b, 1));
  mir_b_br(b, head, &next, 1);
  mir_b_switch_to(b, free_block);
}

static uint32_t drop_list_end(MirModule *module, MirTy ty, MsName name, bool with_from) {
  const MirParam params[2] = {{ty, MM_MOVE}, {MIR_INT, MM_BORROW}};
  MirTy elem = mir_list_elem(module, ty);
  if (elem != MIR_NONE && !mir_needs_drop(module, elem)) { elem = MIR_NONE; }
  MirBuilder b;
  MirValue p[2];
  gl_begin(&b, module, name, params, with_from ? 2 : 1, MIR_VOID, p);
  const MirBlock owned = mir_b_new_block(&b), done = mir_b_new_block(&b);
  const MirValue cap = mir_b_emit1(&b, MOP_ListCap, p[0], mir_imm_none(), MIR_INT);
  const MirValue zero = mir_b_iconst(&b, 0);
  mir_b_cond(&b, mir_b_icmp(&b, MCC_NE, cap, zero), owned, done);
  mir_b_switch_to(&b, owned);
  if (elem != MIR_NONE) {
    const MirValue clamped = with_from ? mir_b_select(&b, mir_b_icmp(&b, MCC_LT, p[1], zero), zero, p[1]) : zero;
    drop_elements(&b, p[0], clamped, elem);
  }
  gl_free(&b, p[0]);
  mir_b_jmp(&b, done);
  mir_b_switch_to(&b, done);
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

uint32_t mir_glue_list_release(MirModule *module, MirTy ty) {
  return drop_list_end(module, ty, mirgl_name(module, module->funcs.len, "release"), true);
}

static uint32_t drop_obj(const GlCx *cx) {
  const MirTy two_ptrs[2] = {MIR_PTR, MIR_PTR};
  const uint32_t drop = mirgl_extern(cx->module, "msrt_slot_drop", two_ptrs, 2, MIR_VOID, false);
  MirBuilder b;
  MirValue value;
  gl_begin(&b, cx->module, cx->name, &cx->param, 1, MIR_VOID, &value);
  const MirValue slot = mir_b_slot_with(&b, cx->ty, value, true);
  const MirValue first = mir_b_load(&b, slot, MIR_INT);
  const MirBlock run = mir_b_new_block(&b), done = mir_b_new_block(&b);
  mir_b_cond_seal(&b, mir_b_icmp(&b, MCC_NE, first, mir_b_iconst(&b, 0)), run, done);
  mir_b_switch_to(&b, run);
  (void)mir_b_call_rt2(&b, drop, mir_b_type_desc(&b, cx->ty), slot);
  mir_b_jmp(&b, done);
  mir_b_switch_to(&b, done);
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

static uint32_t drop_iface(const GlCx *cx) {
  MirBuilder b;
  MirValue value;
  gl_begin(&b, cx->module, cx->name, &cx->param, 1, MIR_VOID, &value);
  const MirBlock owned = mir_b_new_block(&b), rest = mir_b_new_block(&b), boxed = mir_b_new_block(&b),
                 done = mir_b_new_block(&b);
  const MirValue tag = mir_b_emit1(&b, MOP_IfaceTag, value, mir_imm_none(), MIR_INT);
  mir_b_cond(&b, mir_b_icmp(&b, MCC_EQ, tag, mir_b_iconst(&b, 0)), owned, rest);
  mir_b_switch_to(&b, owned);
  (void)mir_b_emit1(&b, MOP_IfaceDestroy, value, mir_imm_none(), MIR_NONE);
  mir_b_jmp(&b, done);
  mir_b_switch_to(&b, rest);
  mir_b_cond(&b, mir_b_icmp(&b, MCC_EQ, tag, mir_b_iconst(&b, 1)), boxed, done);
  mir_b_switch_to(&b, boxed);
  gl_free(&b, mir_b_emit1(&b, MOP_IfaceData, value, mir_imm_none(), MIR_PTR));
  mir_b_jmp(&b, done);
  mir_b_switch_to(&b, done);
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

static uint32_t drop_alt(const GlCx *cx) {
  MirModule *module = cx->module;
  const uint32_t alt = cx->data->id;
  const MirAltDef *def = &module->alts.ptr[alt];
  const uint32_t ncases = def->ncases;
  const bool boxed = mir_layouts_alt_boxed(cx->layouts, alt);
  bool *owns = MS_ARENA_NEW_ARRAY(&module->arena, bool, ncases);
  GlTail *tails = MS_ARENA_NEW_ARRAY(&module->arena, GlTail, ncases);
  uint32_t *arms = MS_ARENA_NEW_ARRAY(&module->arena, uint32_t, ncases);
  bool looped = false;
  uint32_t narms = 0;
  for (uint32_t i = 0; i < ncases; i++) {
    bool any = false;
    for (uint32_t f = 0; f < def->cases[i].nfields && !any; f++) {
      any = mir_needs_drop(module, def->cases[i].fields[f].ty);
    }
    owns[i] = !mir_owns(def->borrowed, i) && any;
    if (boxed) {
      tails[i] = find_chain_tail(module, alt, i, cx->ty, NULL, NULL);
      looped = looped || tails[i].some;
    }
    if (def->cases[i].nfields != 0 && (boxed || owns[i])) { arms[narms++] = i; }
  }
  MirBuilder b;
  MirValue value;
  gl_begin(&b, module, cx->name, &cx->param, 1, MIR_VOID, &value);
  const MirBlock done = mir_b_new_block(&b);
  MirBlock loop_head = MIR_NONE;
  if (looped) {
    loop_head = mir_b_new_block(&b);
    const MirValue param = mir_b_add_block_param(&b, loop_head, cx->ty, MM_MOVE);
    mir_b_br(&b, loop_head, &value, 1);
    mir_b_switch_to(&b, loop_head);
    value = param;
  }
  if (narms == 0) { mir_b_ret(&b, MIR_NONE); return mirgl_finish(&b); }
  MirBlock *blocks = case_switch_arms(&b, mir_b_alt_tag(&b, value), arms, narms, done);
  for (uint32_t i = 0; i < narms; i++) {
    const uint32_t c = arms[i];
    mir_b_switch_to(&b, blocks[i]);
    if (tails[c].some) {
      const MirValue next_block = mir_b_alt_get(&b, value, alt, c, tails[c].field,
                                                def->cases[c].fields[tails[c].field].ty);
      mir_b_alt_release(&b, value, alt, c, 1u << tails[c].field);
      emit_tail_branch(&b, next_block, tails[c].optional, cx->ty, loop_head, done, NULL, 0);
    } else {
      const uint32_t nf = def->cases[c].nfields;
      const uint32_t mask = owns[c] ? 0u : (nf >= 32 ? UINT32_MAX : (1u << nf) - 1);
      mir_b_alt_release(&b, value, alt, c, mask);
      mir_b_jmp(&b, done);
    }
  }
  mir_b_switch_to(&b, done);
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

static uint32_t mirgl_make_drop(MirModule *module, MirLayouts *layouts, MirTy ty, bool recursive) {
  const MirTyData *data = mir_ty_data(module, ty);
  const MsName name = mirgl_name(module, module->funcs.len, recursive ? "drop_body" : "drop");
  const GlCx cx = {.module = module, .layouts = layouts, .name = name, .param = {ty, MM_MOVE}, .ty = ty, .data = data};
  switch ((MirTyKind)data->kind) {
  case MK_TYPE: return drop_type(&cx);
  case MK_ALT: return drop_alt(&cx);
  case MK_OPT: return drop_opt(&cx);
  case MK_ARRAY: return drop_array(&cx);
  case MK_LIST: case MK_BYTES: return drop_list_end(module, ty, name, false);
  case MK_OBJ: return drop_obj(&cx);
  case MK_IFACE: return drop_iface(&cx);
  default: return MIR_NONE;
  }
}

/* ---- clone glue ---- */

static uint32_t clone_type(const GlCx *cx) {
  MirModule *module = cx->module;
  const uint32_t id = cx->data->id;
  const MirTypeDef *def = &module->type_defs.ptr[id];
  MirBuilder b;
  MirValue value;
  gl_begin(&b, module, cx->name, &cx->param, 1, cx->ty, &value);
  MirValue *fields = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, def->nfields);
  for (uint32_t i = 0; i < def->nfields; i++) {
    const MirTy fty = def->fields[i].ty;
    fields[i] = mir_b_clone(&b, mir_b_type_get(&b, value, id, i, fty), fty);
  }
  mir_b_ret(&b, mir_b_emit(&b, MOP_TypeNew, fields, def->nfields, mir_imm_type(id), cx->ty));
  return mirgl_finish(&b);
}

static uint32_t clone_opt(const GlCx *cx) {
  const MirTy elem = cx->data->elem;
  MirBuilder b;
  MirValue value;
  gl_begin(&b, cx->module, cx->name, &cx->param, 1, cx->ty, &value);
  const MirBlock some = mir_b_new_block(&b), none = mir_b_new_block(&b);
  mir_b_cond(&b, mir_b_opt_is_some(&b, value), some, none);
  mir_b_switch_to(&b, some);
  mir_b_ret(&b, mir_b_opt_some(&b, mir_b_clone(&b, mir_b_opt_get(&b, value, elem), elem), cx->ty));
  mir_b_switch_to(&b, none);
  mir_b_ret(&b, mir_b_opt_none(&b, cx->ty));
  return mirgl_finish(&b);
}

/* `clone(src, dst)`: each element of `src` cloned into the storage `dst`, which the caller allocated. */
static uint32_t clone_array(const GlCx *cx) {
  const MirParam params[2] = {{cx->ty, MM_BORROW}, {cx->ty, MM_BORROW}};
  const MirTy elem = cx->data->elem;
  const uint32_t stride = mir_type_mem(cx->layouts, elem).size;
  MirBuilder b;
  MirValue p[2];
  gl_begin(&b, cx->module, cx->name, params, 2, MIR_VOID, p);
  const MirBlock head = mir_b_new_block(&b), body = mir_b_new_block(&b), done = mir_b_new_block(&b);
  const MirValue index = mir_b_add_block_param(&b, head, MIR_INT, MM_BORROW);
  const MirValue first = mir_b_iconst(&b, 0);
  mir_b_br(&b, head, &first, 1);
  mir_b_switch_to(&b, head);
  mir_b_cond(&b, mir_b_icmp(&b, MCC_LT, index, mir_b_iconst(&b, cx->data->id)), body, done);
  mir_b_switch_to(&b, body);
  const MirValue item = mir_b_emit2(&b, MOP_ArrayGet, p[0], index, mir_imm_none(), elem);
  const MirValue at = mir_b_emit2(&b, MOP_PtrAdd, p[1], mir_b_binop(&b, MOP_IMul, index, mir_b_iconst(&b, stride)), mir_imm_none(), MIR_PTR);
  mir_b_put(&b, at, mir_b_clone(&b, item, elem));
  const MirValue next = mir_b_binop(&b, MOP_IAdd, index, mir_b_iconst(&b, 1));
  mir_b_br(&b, head, &next, 1);
  mir_b_switch_to(&b, done);
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

static uint32_t clone_list(const GlCx *cx) {
  const MirTy elem = cx->data->elem;
  MirBuilder b;
  MirValue list;
  gl_begin(&b, cx->module, cx->name, &cx->param, 1, cx->ty, &list);
  const MirValue len = mir_b_list_len(&b, list);
  const MirValue fresh = mir_b_emit1(&b, MOP_ListNew, len, mir_imm_none(), cx->ty);
  const MirBlock head = mir_b_new_block(&b), body = mir_b_new_block(&b), exit = mir_b_new_block(&b);
  const MirValue index = mir_b_add_block_param(&b, head, MIR_INT, MM_BORROW);
  const MirValue acc = mir_b_add_block_param(&b, head, cx->ty, MM_MOVE);
  const MirValue entry_args[2] = {mir_b_iconst(&b, 0), fresh};
  mir_b_br(&b, head, entry_args, 2);
  mir_b_switch_to(&b, head);
  mir_b_cond(&b, mir_b_icmp(&b, MCC_LT, index, len), body, exit);
  mir_b_switch_to(&b, body);
  const MirValue item = mir_b_emit2(&b, MOP_ListGetU, list, index, mir_imm_none(), elem);
  const MirValue grown = mir_b_emit2(&b, MOP_ListPushU, acc, mir_b_clone(&b, item, elem), mir_imm_none(), cx->ty);
  const MirValue next_args[2] = {mir_b_binop(&b, MOP_IAdd, index, mir_b_iconst(&b, 1)), grown};
  mir_b_br(&b, head, next_args, 2);
  mir_b_switch_to(&b, exit);
  mir_b_ret(&b, acc);
  return mirgl_finish(&b);
}

static MirValue emit_slot_copy_call(MirBuilder *b, MirTy ty, MirValue value, uint32_t rt_fn, MirValue first_arg) {
  const MirValue src = mir_b_slot_with(b, ty, value, false), dst = mir_b_slot(b, ty);
  const MirValue args[3] = {first_arg, src, dst};
  (void)mir_b_call_rt(b, rt_fn, args, 3);
  return mir_b_take(b, dst, ty);
}

static uint32_t clone_obj(const GlCx *cx) {
  const MirTy three_ptrs[3] = {MIR_PTR, MIR_PTR, MIR_PTR};
  const uint32_t copy = mirgl_extern(cx->module, "msrt_slot_copy", three_ptrs, 3, MIR_VOID, false);
  MirBuilder b;
  MirValue value;
  gl_begin(&b, cx->module, cx->name, &cx->param, 1, cx->ty, &value);
  mir_b_ret(&b, emit_slot_copy_call(&b, cx->ty, value, copy, mir_b_type_desc(&b, cx->ty)));
  return mirgl_finish(&b);
}

static uint32_t clone_alt(const GlCx *cx) {
  MirModule *module = cx->module;
  const uint32_t alt = cx->data->id;
  const MirAltDef *def = &module->alts.ptr[alt];
  const uint32_t ncases = def->ncases;
  GlTail *tails = MS_ARENA_NEW_ARRAY(&module->arena, GlTail, ncases);
  bool any_chain = false;
  const MirShape *shape = mir_layouts_alt_boxed(cx->layouts, alt) ? mir_shape(cx->layouts, cx->ty) : NULL;
  if (shape != NULL && shape->alt == MIR_ALT_BOXED) {
    const uint32_t *offsets = mir_block_offsets(&cx->layouts->arena, shape);
    const MirAltFields *fields = mir_alt_fields(cx->layouts, alt);
    for (uint32_t i = 0; i < ncases; i++) {
      tails[i] = find_chain_tail(module, alt, i, cx->ty, fields, offsets);
      any_chain = any_chain || tails[i].some;
    }
  }
  MirBuilder b;
  MirValue first;
  gl_begin(&b, module, cx->name, &cx->param, 1, cx->ty, &first);
  MirBlock head = MIR_NONE, exit = MIR_NONE;
  MirValue src = first, dst = MIR_NONE, result = MIR_NONE;
  if (any_chain) {
    head = mir_b_new_block(&b);
    exit = mir_b_new_block(&b);
    src = mir_b_add_block_param(&b, head, cx->ty, MM_BORROW);
    dst = mir_b_add_block_param(&b, head, MIR_PTR, MM_BORROW);
    result = mir_b_slot(&b, cx->ty);
    const MirValue entry_args[2] = {first, result};
    mir_b_br(&b, head, entry_args, 2);
    mir_b_switch_to(&b, head);
  }
  MirBlock *blocks = case_switch_arms(&b, mir_b_alt_tag(&b, src), NULL, ncases, MIR_NONE);
  for (uint32_t i = 0; i < ncases; i++) {
    mir_b_switch_to(&b, blocks[i]);
    const uint32_t nfields = def->cases[i].nfields;
    MirValue *fields = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, nfields);
    MirValue tail_value = MIR_NONE;
    for (uint32_t f = 0; f < nfields; f++) {
      const MirTy fty = def->cases[i].fields[f].ty;
      const MirValue value = mir_b_alt_get(&b, src, alt, i, f, fty);
      const bool is_tail = any_chain && tails[i].some && tails[i].field == f;
      tail_value = is_tail ? value : tail_value;
      fields[f] = is_tail ? value : mir_b_clone(&b, value, fty);
    }
    const MirValue built = gl_alt_new(&b, alt, i, fields, nfields, cx->ty);
    if (!any_chain) { mir_b_ret(&b, built); continue; }
    mir_b_put(&b, dst, built);
    if (tail_value == MIR_NONE) { mir_b_jmp(&b, exit); continue; }
    const MirValue dst_ptr = mirgl_ptr_at(&b, mir_b_load(&b, dst, MIR_PTR), tails[i].offset);
    emit_tail_branch(&b, tail_value, tails[i].optional, cx->ty, head, exit, &dst_ptr, 1);
  }
  if (any_chain) {
    mir_b_switch_to(&b, exit);
    mir_b_ret(&b, mir_b_take(&b, result, cx->ty));
  }
  return mirgl_finish(&b);
}

static uint32_t mirgl_make_clone(MirModule *module, MirGlue *glue, MirLayouts *layouts, MirTy ty, bool recursive) {
  const MirTyData *data = mir_ty_data(module, ty);
  const MsName name = mirgl_name(module, mirgl_count(glue, MG_CLONE), recursive ? "clone_body" : "clone");
  const GlCx cx = {.module = module, .layouts = layouts, .name = name, .param = {ty, MM_BORROW}, .ty = ty, .data = data};
  switch ((MirTyKind)data->kind) {
  case MK_TYPE: return clone_type(&cx);
  case MK_ALT: return clone_alt(&cx);
  case MK_OPT: return clone_opt(&cx);
  case MK_LIST: return clone_list(&cx);
  case MK_ARRAY: return clone_array(&cx);
  case MK_OBJ: return clone_obj(&cx);
  default: return MIR_NONE;
  }
}

/* ---- slot, block, deep recursion, closure, and JSON tree glue ---- */

static uint32_t mirgl_make_slot_drop(MirModule *module, MirTy ty) {
  MirBuilder b;
  MirValue slot;
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "slot_drop"), &gl_ptr_param, 1, MIR_VOID, &slot);
  mir_b_drop(&b, mir_b_take(&b, slot, ty));
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

static uint32_t mirgl_make_slot_copy(MirModule *module, MirTy ty) {
  const MirParam ptrs[2] = {gl_ptr_param, gl_ptr_param};
  MirBuilder b;
  MirValue slots[2];
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "slot_copy"), ptrs, 2, MIR_VOID, slots);
  mir_b_put(&b, slots[1], mir_b_clone(&b, mir_b_load(&b, slots[0], ty), ty));
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

static uint32_t mirgl_make_block_drop(MirModule *module, MirTy ty) {
  const bool needs = mir_needs_drop(module, ty);
  MirBuilder b;
  MirValue block;
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "block_drop"), &gl_ptr_param, 1, MIR_VOID, &block);
  if (needs) { mir_b_drop(&b, mir_b_take(&b, block, ty)); }
  gl_free(&b, block);
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

static uint32_t mirgl_make_block_clone(MirModule *module, MirLayouts *layouts, MirTy ty) {
  const int64_t size = mir_type_mem(layouts, ty).size;
  const MirTy int_param = MIR_INT;
  const uint32_t alloc = mirgl_extern(module, "msrt_alloc", &int_param, 1, MIR_PTR, true);
  MirBuilder b;
  MirValue block;
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "block_clone"), &gl_ptr_param, 1, MIR_PTR, &block);
  const MirValue copy = mir_b_clone(&b, mir_b_load(&b, block, ty), ty);
  const MirValue fresh = gl_alloc(&b, alloc, size);
  mir_b_put(&b, fresh, copy);
  mir_b_ret(&b, fresh);
  return mirgl_finish(&b);
}

static uint32_t mirgl_make_block_clone_deny(MirModule *module) {
  const MirTy str_param = MIR_STR;
  const uint32_t post =
      mir_extern_get(module, ms_span_of_text("msrt_panic"), &str_param, 1, MIR_VOID, false, MR_POSTS_FAULT);
  MirBuilder b;
  MirValue block;
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "block_clone_deny"), &gl_ptr_param, 1, MIR_PTR, &block);
  (void)mir_b_call_rt1(&b, post, mir_b_str_cstr(&b, "copy of a value that has one owner"));
  mir_b_fault(&b, MF_POSTED);
  return mirgl_finish(&b);
}

static uint32_t slot_glue(MirModule *module, MirGlue *glue, MirGlueKind kind, MirTy ty) {
  uint32_t func = mir_glue_find(glue, kind, ty, 0);
  if (func == MIR_NONE) {
    func = kind == MG_SLOT_DROP ? mirgl_make_slot_drop(module, ty) : mirgl_make_slot_copy(module, ty);
    mirgl_record(glue, kind, ty, 0, func);
  }
  return func;
}

static uint32_t mirgl_wrap_deep_drop(MirModule *module, MirGlue *glue, MirLayouts *layouts, MirTy ty, uint32_t body) {
  const uint32_t slot_drop = slot_glue(module, glue, MG_SLOT_DROP, ty);
  const MirTy int_param = MIR_INT, two_ptrs[2] = {MIR_PTR, MIR_PTR};
  const uint32_t enter = mirgl_extern(module, "msrt_drop_enter", NULL, 0, MIR_INT, false);
  const uint32_t leave = mirgl_extern(module, "msrt_drop_leave", NULL, 0, MIR_VOID, false);
  const uint32_t defer = mirgl_extern(module, "msrt_drop_defer", two_ptrs, 2, MIR_VOID, false);
  const uint32_t alloc = mirgl_extern(module, "msrt_alloc", &int_param, 1, MIR_PTR, true);
  const MirParam param = {ty, MM_MOVE};
  MirBuilder b;
  MirValue value;
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "drop_deep"), &param, 1, MIR_VOID, &value);
  const MirBlock enter_block = mir_b_new_block(&b), park = mir_b_new_block(&b), run = mir_b_new_block(&b),
                 leave_block = mir_b_new_block(&b), done = mir_b_new_block(&b);
  const MirValue deep = mir_b_emit0(&b, MOP_StackNear, mir_imm_int(GL_DEEP_DROP_HEADROOM), MIR_BOOL);
  mir_b_cond(&b, deep, enter_block, run);
  mir_b_switch_to(&b, enter_block);
  mir_b_cond(&b, mir_b_icmp(&b, MCC_NE, mir_b_call_rt(&b, enter, NULL, 0), mir_b_iconst(&b, 0)), park, run);
  mir_b_switch_to(&b, park);
  const MirValue block = gl_alloc(&b, alloc, mir_type_mem(layouts, ty).size);
  mir_b_put(&b, block, value);
  (void)mir_b_call_rt2(&b, defer, mir_b_emit0(&b, MOP_FuncAddr, mir_imm_func(slot_drop), MIR_PTR), block);
  mir_b_ret(&b, MIR_NONE);
  mir_b_switch_to(&b, run);
  (void)mir_b_emit1(&b, MOP_Call, value, mir_imm_func(body), MIR_NONE);
  mir_b_cond(&b, deep, leave_block, done);
  mir_b_switch_to(&b, leave_block);
  (void)mir_b_call_rt(&b, leave, NULL, 0);
  mir_b_jmp(&b, done);
  mir_b_switch_to(&b, done);
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

static uint32_t mirgl_wrap_deep_clone(MirModule *module, MirGlue *glue, MirTy ty, uint32_t body) {
  const uint32_t slot_copy = slot_glue(module, glue, MG_SLOT_COPY, ty);
  const MirTy three_ptrs[3] = {MIR_PTR, MIR_PTR, MIR_PTR};
  const uint32_t grown = mirgl_extern(module, "msrt_slot_copy_grown", three_ptrs, 3, MIR_VOID, false);
  const MirParam param = {ty, MM_BORROW};
  MirBuilder b;
  MirValue value;
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "clone_deep"), &param, 1, ty, &value);
  const MirBlock grow = mir_b_new_block(&b), run = mir_b_new_block(&b);
  mir_b_cond(&b, mir_b_emit0(&b, MOP_StackNear, mir_imm_int(0), MIR_BOOL), grow, run);
  mir_b_switch_to(&b, grow);
  mir_b_ret(&b, emit_slot_copy_call(&b, ty, value, grown, mir_b_emit0(&b, MOP_FuncAddr, mir_imm_func(slot_copy), MIR_PTR)));
  mir_b_switch_to(&b, run);
  mir_b_ret(&b, mir_b_emit1(&b, MOP_Call, value, mir_imm_func(body), ty));
  return mirgl_finish(&b);
}

typedef struct Capture {
  MirTy ty;
  int64_t offset;
  bool dropped, has_closer;
  uint32_t closer;
} Capture;

static Capture *captures_of(MirModule *module, MirLayouts *layouts, uint32_t closure, uint32_t *count, uint32_t *size) {
  const MirFunc *func = &module->funcs.ptr[closure];
  const MirClosureLayout layout = mir_closure_layout(layouts, func);
  Capture *captures = MS_ARENA_NEW_ARRAY(&module->arena, Capture, layout.ncaptures);
  for (uint32_t index = 0; index < layout.ncaptures; index++) {
    Capture *c = &captures[index];
    c->ty = layout.captures[index].ty;
    c->offset = layout.captures[index].offset;
    for (uint32_t i = 0; i < func->ncapture_closers && !c->has_closer; i++) {
      if (func->capture_closers[i].capture == index) {
        c->has_closer = true;
        c->closer = func->capture_closers[i].func;
      }
    }
    c->dropped = !func->scoped && mir_needs_drop(module, c->ty) &&
                 (!c->has_closer || module->funcs.ptr[c->closer].has_slot_close);
  }
  *count = layout.ncaptures;
  *size = layout.size;
  return captures;
}

static uint32_t mirgl_make_closure_drop(MirModule *module, MirLayouts *layouts, uint32_t closure, bool framed) {
  uint32_t count = 0, size = 0;
  const Capture *captures = captures_of(module, layouts, closure, &count, &size);
  uint32_t shield_in = MIR_NONE, shield_out = MIR_NONE;
  MirBuilder b;
  MirValue object;
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "closure_drop"), &gl_ptr_param, 1, MIR_VOID, &object);
  for (uint32_t i = 0; i < count; i++) {
    const MirValue at = mirgl_ptr_at(&b, object, captures[i].offset);
    if (captures[i].has_closer) {
      if (shield_in == MIR_NONE) {
        shield_in = mirgl_extern(module, "msrt_shield_enter", NULL, 0, MIR_VOID, false);
        shield_out = mirgl_extern(module, "msrt_shield_exit", NULL, 0, MIR_VOID, false);
      }
      (void)mir_b_call_rt(&b, shield_in, NULL, 0);
      (void)mir_b_emit1(&b, MOP_Call, at, mir_imm_func(captures[i].closer), MIR_NONE);
      (void)mir_b_call_rt(&b, shield_out, NULL, 0);
    }
    if (captures[i].dropped) { mir_b_drop(&b, mir_b_take(&b, at, captures[i].ty)); }
  }
  if (!framed) { gl_free(&b, object); }
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

static uint32_t mirgl_make_closure_clone(MirModule *module, MirGlue *glue, MirLayouts *layouts, uint32_t closure) {
  uint32_t count = 0, size = 0;
  const Capture *captures = captures_of(module, layouts, closure, &count, &size);
  const uint32_t drop = mir_glue_find(glue, MG_CLOSURE_DROP, MIR_VOID, closure);
  const MirTy int_param = MIR_INT;
  const uint32_t alloc = mirgl_extern(module, "msrt_alloc", &int_param, 1, MIR_PTR, true);
  MirBuilder b;
  MirValue src;
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "closure_clone"), &gl_ptr_param, 1, MIR_PTR, &src);
  MirValue *copies = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, count);
  for (uint32_t i = 0; i < count; i++) {
    const MirValue at = mirgl_ptr_at(&b, src, captures[i].offset);
    copies[i] = mir_b_clone(&b, mir_b_load(&b, at, captures[i].ty), captures[i].ty);
  }
  const MirValue object = gl_alloc(&b, alloc, size);
  const int64_t words[2] = {0, GL_CLOSURE_CODE_OFFSET};
  for (uint32_t i = 0; i < 2; i++) {
    mir_b_put(&b, mirgl_ptr_at(&b, object, words[i]), mir_b_load(&b, mirgl_ptr_at(&b, src, words[i]), MIR_PTR));
  }
  mir_b_put(&b, mirgl_ptr_at(&b, object, 8), mir_b_emit0(&b, MOP_FuncAddr, mir_imm_func(drop), MIR_PTR));
  for (uint32_t i = 0; i < count; i++) { mir_b_put(&b, mirgl_ptr_at(&b, object, captures[i].offset), copies[i]); }
  mir_b_ret(&b, object);
  return mirgl_finish(&b);
}

/* ---- demand analysis, planning, and driver ---- */

typedef struct GlDemand {
  MirBits drops, clones, slots, blocks, closures;
  bool block_clone_deny;
} GlDemand;

static void want(MirBits *set, MirTy ty) {
  if (ty != MIR_NONE) { mir_bits_set(set, mir_ty_unscoped(ty)); }
}

static MirTy arg_type(const MirFunc *func, const MirInst *inst, uint32_t index) {
  return index < inst->nargs ? mir_value_ty(func, inst->args[index]) : MIR_NONE;
}

static void close_into(const MirModule *module, const MirBits *seed, MirBits *out) {
  MirTyList todo = {0};
  for (uint32_t ty = 0; ty < seed->nbits; ty++) {
    if (mir_bits_test(seed, ty)) { mir_tylist_push(&todo, ty); }
  }
  while (todo.len > 0) {
    const MirTy ty = mir_ty_unscoped(todo.ptr[--todo.len]);
    if (ty < out->nbits && !mir_bits_test(out, ty)) {
      mir_bits_set(out, ty);
      children_of(module, ty, &todo);
    }
  }
  mir_tylist_free(&todo);
}

static void merge_bits(MirBits *into, const MirBits *from) {
  for (uint32_t i = 0; i < (into->nbits + 63) / 64; i++) { into->words[i] |= from->words[i]; }
}

static void scan_inst(const MirModule *module, MirLayouts *layouts, const MirFunc *func, const MirInst *inst,
                      MirBits *drops, MirBits *clones, MirIdList *keys, GlDemand *demand) {
  const MirTy first = arg_type(func, inst, 0);
  switch ((MirOp)inst->op) {
  case MOP_Drop: case MOP_AltRelease: case MOP_AltUnbox: case MOP_AltTake: case MOP_TypeRelease: case MOP_OptUnbox:
    want(drops, first); return;
  case MOP_DropIf: want(drops, arg_type(func, inst, 1)); return;
  case MOP_Clone: want(clones, first); return;
  case MOP_ListSetU: case MOP_ListDropLast: case MOP_ListRelease:
    want(drops, first == MIR_NONE ? MIR_NONE : mir_list_elem(module, first)); return;
  case MOP_ArraySet: want(drops, mir_ty_data(module, first)->elem); return;
  case MOP_TypeDesc:
    if (inst->imm.tag == MI_TY) { want(drops, inst->imm.a); want(clones, inst->imm.a); mir_idlist_push(keys, inst->imm.a); }
    return;
  case MOP_Shape:
    if (inst->imm.tag == MI_TY) { mir_shape_desc_types(module, layouts, inst->imm.a, keys); }
    return;
  case MOP_ClosureNew:
    if (inst->imm.tag == MI_FUNC && inst->res != MIR_NONE) { mir_bits_set(&demand->closures, inst->imm.a); }
    return;
  default: return;
  }
}

static void collect_demand(MsArena *arena, const MirModule *module, MirLayouts *layouts, GlDemand *demand) {
  const uint32_t ntypes = (uint32_t)module->types.kinds.len, nfuncs = (uint32_t)module->funcs.len;
  MirBits drops = mir_bits_new(arena, ntypes), clones = mir_bits_new(arena, ntypes);
  demand->slots = mir_bits_new(arena, ntypes);
  demand->blocks = mir_bits_new(arena, ntypes);
  demand->closures = mir_bits_new(arena, nfuncs);
  demand->block_clone_deny = false;
  MirIdList keys = {0};
  MirBits seen = mir_bits_new(arena, ntypes);
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    const MirFunc *func = &module->funcs.ptr[fi];
    for (size_t bi = 0; bi < func->blocks.len; bi++) {
      const MirBlockData *block = &func->blocks.ptr[bi];
      for (size_t ii = 0; ii < block->insts.len; ii++) {
        scan_inst(module, layouts, func, &block->insts.ptr[ii], &drops, &clones, &keys, demand);
      }
    }
  }
  while (keys.len > 0) {
    const MirTy key = keys.ptr[--keys.len];
    if (mir_ty_scope(key) == MIR_FORGOTTEN_SCOPE) { continue; }
    const MirTy uk = mir_ty_unscoped(key);
    if (uk >= ntypes || mir_bits_test(&seen, uk)) { continue; }
    mir_bits_set(&seen, uk);
    const MirDescPlan plan = mir_desc_plan(module, layouts, key);
    for (uint32_t i = 0; i < 2; i++) {
      if (plan.inner[i] != MIR_NONE) { mir_idlist_push(&keys, plan.inner[i]); }
    }
    want(&demand->slots, plan.slot_glue);
  }
  mir_idlist_free(&keys);
  for (size_t i = 0; i < module->vtables.len; i++) {
    const MirVtable *vtable = &module->vtables.ptr[i];
    if (vtable->close_drop != 0) { demand->block_clone_deny = true; } else { want(&demand->blocks, vtable->data_ty); }
  }
  MirBits addressed = mir_bits_new(arena, ntypes), closed = mir_bits_new(arena, ntypes);
  merge_bits(&addressed, &demand->slots);
  merge_bits(&addressed, &demand->blocks);
  close_into(module, &addressed, &closed);
  demand->drops = mir_bits_new(arena, ntypes);
  demand->clones = mir_bits_new(arena, ntypes);
  close_into(module, &drops, &demand->drops);
  close_into(module, &clones, &demand->clones);
  merge_bits(&demand->drops, &closed);
  merge_bits(&demand->clones, &closed);
}

typedef struct GlPlan {
  MirTyList drops, clones, slots, blocks;
  MirIdList closures;
  bool block_clone_deny;
} GlPlan;

static bool back_end_copies(const MirModule *module, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  return (data->kind == MK_LIST && !mir_needs_drop(module, data->elem)) || data->kind == MK_BYTES ||
         data->kind == MK_IFACE;
}

static bool missing(const MirGlue *glue, MirGlueKind kind, MirTy ty, uint32_t a) {
  return mir_glue_find(glue, kind, ty, a) == MIR_NONE;
}

static void plan_missing(const MirModule *module, const MirGlue *glue, MirLayouts *layouts, const GlDemand *demand,
                         GlPlan *plan) {
  for (uint32_t ty = 0; ty < demand->drops.nbits; ty++) {
    if (mir_bits_test(&demand->drops, ty) && eligible(module, layouts, ty) && missing(glue, MG_DROP, ty, 0)) {
      mir_tylist_push(&plan->drops, ty);
    }
    if (mir_bits_test(&demand->clones, ty) && eligible(module, layouts, ty) && missing(glue, MG_CLONE, ty, 0) &&
        !back_end_copies(module, ty)) {
      mir_tylist_push(&plan->clones, ty);
    }
    if (mir_bits_test(&demand->slots, ty) && missing(glue, MG_SLOT_COPY, ty, 0)) {
      mir_tylist_push(&plan->slots, ty);
    }
    if (mir_bits_test(&demand->blocks, ty) && missing(glue, MG_BLOCK_DROP, ty, 0)) {
      mir_tylist_push(&plan->blocks, ty);
    }
  }
  plan->block_clone_deny = demand->block_clone_deny && missing(glue, MG_BLOCK_CLONE_DENY, MIR_VOID, 0);
  for (uint32_t func = 0; func < demand->closures.nbits; func++) {
    if (mir_bits_test(&demand->closures, func) &&
        (missing(glue, MG_CLOSURE_DROP, MIR_VOID, func) || missing(glue, MG_CLOSURE_DROP_FRAMED, MIR_VOID, func) ||
         missing(glue, MG_CLOSURE_CLONE, MIR_VOID, func))) {
      mir_idlist_push(&plan->closures, func);
    }
  }
}

bool mir_glue(MirModule *module, MirGlue *glue) {
  MsArena scratch = ms_arena_new();
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  GlDemand demand = {0};
  collect_demand(&scratch, module, &layouts, &demand);
  GlPlan plan = {0};
  plan_missing(module, glue, &layouts, &demand, &plan);
  ms_arena_free(&scratch);
  const bool made = plan.drops.len + plan.clones.len + plan.slots.len + plan.blocks.len +
                    (uint32_t)plan.block_clone_deny + plan.closures.len > 0;
  for (size_t i = 0; i < plan.drops.len; i++) {
    const MirTy ty = plan.drops.ptr[i];
    const bool recursive = mirgl_recurses(module, ty);
    uint32_t id = mirgl_make_drop(module, &layouts, ty, recursive);
    mirgl_record(glue, MG_DROP, ty, 0, recursive ? mirgl_wrap_deep_drop(module, glue, &layouts, ty, id) : id);
  }
  for (size_t i = 0; i < plan.clones.len; i++) {
    const MirTy ty = plan.clones.ptr[i];
    const bool recursive = mirgl_recurses(module, ty);
    uint32_t id = mirgl_make_clone(module, glue, &layouts, ty, recursive);
    mirgl_record(glue, MG_CLONE, ty, 0, recursive ? mirgl_wrap_deep_clone(module, glue, ty, id) : id);
  }
  for (size_t i = 0; i < plan.slots.len; i++) {
    const MirTy ty = plan.slots.ptr[i];
    if (missing(glue, MG_SLOT_DROP, ty, 0)) { mirgl_record(glue, MG_SLOT_DROP, ty, 0, mirgl_make_slot_drop(module, ty)); }
    mirgl_record(glue, MG_SLOT_COPY, ty, 0, mirgl_make_slot_copy(module, ty));
  }
  for (size_t i = 0; i < plan.blocks.len; i++) {
    const MirTy ty = plan.blocks.ptr[i];
    mirgl_record(glue, MG_BLOCK_DROP, ty, 0, mirgl_make_block_drop(module, ty));
    mirgl_record(glue, MG_BLOCK_CLONE, ty, 0, mirgl_make_block_clone(module, &layouts, ty));
  }
  if (plan.block_clone_deny) {
    mirgl_record(glue, MG_BLOCK_CLONE_DENY, MIR_VOID, 0, mirgl_make_block_clone_deny(module));
  }
  for (size_t i = 0; i < plan.closures.len; i++) {
    const uint32_t func = plan.closures.ptr[i];
    if (missing(glue, MG_CLOSURE_DROP, MIR_VOID, func)) {
      mirgl_record(glue, MG_CLOSURE_DROP, MIR_VOID, func, mirgl_make_closure_drop(module, &layouts, func, false));
    }
    if (missing(glue, MG_CLOSURE_DROP_FRAMED, MIR_VOID, func)) {
      mirgl_record(glue, MG_CLOSURE_DROP_FRAMED, MIR_VOID, func, mirgl_make_closure_drop(module, &layouts, func, true));
    }
  }
  for (size_t i = 0; i < plan.closures.len; i++) {
    const uint32_t func = plan.closures.ptr[i];
    if (missing(glue, MG_CLOSURE_CLONE, MIR_VOID, func)) {
      mirgl_record(glue, MG_CLOSURE_CLONE, MIR_VOID, func, mirgl_make_closure_clone(module, glue, &layouts, func));
    }
  }
  mir_tylist_free(&plan.drops);
  mir_tylist_free(&plan.clones);
  mir_tylist_free(&plan.slots);
  mir_tylist_free(&plan.blocks);
  mir_idlist_free(&plan.closures);
  mir_layouts_free(&layouts);
  return made;
}

void mir_glue_run_and_expand(MirModule *module, MirGlue *glue) {
  while (mir_glue(module, glue)) { (void)mir_expand_owned(module); }
  (void)mir_expand_owned(module);
}

bool mir_json_tree_shape(const MirModule *module, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  if (data->kind != MK_ALT || module->alts.ptr[data->id].std != MSTD_JSON_VALUE) { return false; }
  const MirAltDef *alt = &module->alts.ptr[data->id];
  if (alt->ncases != TREE_CASES) { return false; }
  for (uint32_t i = 0; i < TREE_CASES; i++) {
    if (alt->cases[i].nfields != (i == 0 ? 0u : 1u)) { return false; }
  }
  return true;
}

uint32_t mir_json_tree_ctor(MirModule *module, MirTy ty) {
  if (!mir_json_tree_shape(module, ty)) { return MIR_NONE; }
  const uint32_t alt = mir_ty_data(module, ty)->id;
  const MirCaseDef *cases = module->alts.ptr[alt].cases;
  const MirParam params[3] = {{MIR_INT, MM_BORROW}, {MIR_PTR, MM_BORROW}, {MIR_PTR, MM_BORROW}};
  MirBuilder b;
  MirValue args[3];
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "json_tree_ctor"), params, 3, MIR_INT, args);
  MirBlock blocks[TREE_CASES];
  MirCase switch_cases[TREE_CASES];
  for (uint32_t i = 0; i < TREE_CASES; i++) {
    blocks[i] = mir_b_new_block(&b);
    switch_cases[i] = (MirCase){.value = i, .target = {.block = blocks[i]}};
  }
  mir_b_switch(&b, args[0], switch_cases, TREE_CASES, blocks[0]);
  for (uint32_t i = 0; i < TREE_CASES; i++) {
    mir_b_seal_block(&b, blocks[i]);
    mir_b_switch_to(&b, blocks[i]);
    const MirValue payload = i > 0 ? mir_b_take(&b, args[1], cases[i].fields[0].ty) : MIR_NONE;
    mir_b_put(&b, args[2], gl_alt_new(&b, alt, i, &payload, i > 0 ? 1u : 0u, ty));
    mir_b_ret(&b, mir_b_iconst(&b, 0));
  }
  return mirgl_finish(&b);
}
