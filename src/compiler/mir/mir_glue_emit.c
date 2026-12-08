/* compiler/mir/mir_glue_emit.c: emits drop, clone, slot, block, closure, deep-recursion wrappers, and JSON
 * tree constructor glue functions. */
#include "compiler/mir/mir_glue_internal.h"
#include "compiler/mir/mir_json_tree.h"

static const MirParam ptr_param = {MIR_PTR, MM_BORROW};

static void gl_begin(MirBuilder *b, MirModule *m, MsName name, const MirParam *params, uint32_t nparams, MirTy ret,
                     MirValue *out) {
  mir_b_init(b, m, name, params, nparams, ret);
  mir_b_params(b, out, nparams);
}

static void gl_free(MirBuilder *b, MirValue value) {
  (void)mir_b_emit1(b, MOP_Free, value, mir_imm_none(), MIR_NONE);
}

static MirValue gl_alt_new(MirBuilder *b, uint32_t alt, uint32_t case_index, const MirValue *fields, uint32_t count,
                           MirTy ty) {
  return mir_b_emit(b, MOP_AltNew, fields, count, mir_imm_case(alt, case_index), ty);
}

/* The chain tail of case `case_index` of `ty`: when `fields` is non-NULL, also reads the leaf byte offset of
 * the tail pointer in the block (`clone_alt`), skipping zero-leaf cases. */
static GlTail find_chain_tail(const MirModule *module, uint32_t alt, uint32_t case_index, MirTy ty,
                              const MirAltFields *fields, const uint32_t *offsets) {
  const MirCaseDef *def = &module->alts.ptr[alt].cases[case_index];
  for (uint32_t field = def->nfields; field-- > 0;) {
    MirTy inner = MIR_NONE;
    const MirTy field_ty = def->fields[field].ty;
    const bool optional = mirgl_is_opt(module, field_ty, &inner);
    if (field >= MIRGL_MAX_CHAIN_FIELD || (field_ty != ty && !(optional && inner == ty))) {
      continue;
    }
    int64_t offset = 0;
    if (fields != NULL) {
      const MirAltField *leaf = &fields->fields[fields->case_start[case_index] + field];
      if (leaf->nleaves == 0) {
        continue;
      }
      offset = offsets[leaf->leaves[leaf->nleaves - 1]];
    }
    return (GlTail){.some = true, .field = field, .optional = field_ty != ty, .offset = offset};
  }
  return (GlTail){0};
}

/* Continues `loop_head` with `tail_val` (and `nextra` trailing args) or branches to `done` if optional and none. */
static void emit_tail_branch(MirBuilder *b, MirValue tail_val, bool optional, MirTy ty, MirBlock loop_head,
                             MirBlock done, const MirValue *extra, uint32_t nextra) {
  MirValue args[2] = {tail_val, nextra > 0 ? extra[0] : MIR_NONE};
  if (!optional) {
    mir_b_br(b, loop_head, args, 1 + nextra);
    return;
  }
  const MirBlock more = mir_b_new_block(b);
  const MirBlock last = mir_b_new_block(b);
  mir_b_cond(b, mir_b_opt_is_some(b, tail_val), more, last);
  mir_b_switch_to(b, more);
  args[0] = mir_b_opt_get(b, tail_val, ty);
  mir_b_br(b, loop_head, args, 1 + nextra);
  mir_b_switch_to(b, last);
  mir_b_jmp(b, done);
}

static MirBlock *case_switch(MirBuilder *b, uint32_t ncases, MirValue tag) {
  MirBlock *blocks = MS_ARENA_NEW_ARRAY(&b->module->arena, MirBlock, ncases);
  MirCase *cases = MS_ARENA_NEW_ARRAY(&b->module->arena, MirCase, ncases);
  for (uint32_t index = 0; index < ncases; index++) {
    blocks[index] = mir_b_new_block(b);
  }
  const MirBlock fallback = mir_b_new_block(b);
  for (uint32_t index = 0; index < ncases; index++) {
    cases[index] = (MirCase){(int64_t)index, {blocks[index], NULL, 0}};
  }
  mir_b_switch(b, tag, cases, ncases, fallback);
  mir_b_switch_to(b, fallback);
  mir_b_unreachable(b);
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
  const MirBlock some = mir_b_new_block(&b);
  const MirBlock done = mir_b_new_block(&b);
  mir_b_cond(&b, mir_b_opt_is_some(&b, value), some, done);
  mir_b_switch_to(&b, some);
  mir_b_drop(&b, boxed ? mir_b_opt_unbox(&b, value, cx->data->elem) : mir_b_opt_get(&b, value, cx->data->elem));
  mir_b_jmp(&b, done);
  mir_b_switch_to(&b, done);
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

static void drop_elements(MirBuilder *b, MirValue list, MirValue start, MirTy elem) {
  const MirValue len = mir_b_list_len(b, list);
  const MirBlock head = mir_b_new_block(b);
  const MirBlock body = mir_b_new_block(b);
  const MirBlock free_block = mir_b_new_block(b);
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
  MirTy elem = mirgl_elem(module, ty, false);
  if (elem != MIR_NONE && !mir_needs_drop(module, elem)) {
    elem = MIR_NONE;
  }
  MirBuilder b;
  MirValue p[2];
  gl_begin(&b, module, name, params, with_from ? 2 : 1, MIR_VOID, p);
  const MirBlock owned = mir_b_new_block(&b);
  const MirBlock done = mir_b_new_block(&b);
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
  const MirValue slot = mir_b_slot(&b, cx->ty);
  mir_b_put(&b, slot, value);
  const MirValue first = mir_b_load(&b, slot, MIR_INT);
  const MirBlock run = mir_b_new_block(&b);
  const MirBlock done = mir_b_new_block(&b);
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
  const MirBlock owned = mir_b_new_block(&b);
  const MirBlock rest = mir_b_new_block(&b);
  const MirBlock boxed = mir_b_new_block(&b);
  const MirBlock done = mir_b_new_block(&b);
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
  for (uint32_t index = 0; index < ncases; index++) {
    bool any = false;
    for (uint32_t field = 0; field < def->cases[index].nfields && !any; field++) {
      any = mir_needs_drop(module, def->cases[index].fields[field].ty);
    }
    owns[index] = !mir_owns(def->borrowed, index) && any;
    if (boxed) {
      tails[index] = find_chain_tail(module, alt, index, cx->ty, NULL, NULL);
      looped = looped || tails[index].some;
    }
    if (def->cases[index].nfields != 0 && (boxed || owns[index])) {
      arms[narms++] = index;
    }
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
  if (narms == 0) {
    mir_b_ret(&b, MIR_NONE);
    return mirgl_finish(&b);
  }
  MirBlock *blocks = MS_ARENA_NEW_ARRAY(&module->arena, MirBlock, narms);
  MirCase *cases = MS_ARENA_NEW_ARRAY(&module->arena, MirCase, narms);
  for (uint32_t index = 0; index < narms; index++) {
    blocks[index] = mir_b_new_block(&b);
    cases[index] = (MirCase){(int64_t)arms[index], {blocks[index], NULL, 0}};
  }
  mir_b_switch(&b, mir_b_alt_tag(&b, value), cases, narms, done);
  for (uint32_t index = 0; index < narms; index++) {
    const uint32_t c = arms[index];
    mir_b_switch_to(&b, blocks[index]);
    if (tails[c].some) {
      const MirValue next_block = mir_b_alt_get(&b, value, alt, c, tails[c].field,
                                                def->cases[c].fields[tails[c].field].ty);
      mir_b_alt_release(&b, value, alt, c, 1u << tails[c].field);
      emit_tail_branch(&b, next_block, tails[c].optional, cx->ty, loop_head, done, NULL, 0);
    } else {
      const uint32_t nfields = def->cases[c].nfields;
      const uint32_t mask = owns[c] ? 0u : (nfields >= 32 ? UINT32_MAX : (1u << nfields) - 1);
      mir_b_alt_release(&b, value, alt, c, mask);
      mir_b_jmp(&b, done);
    }
  }
  mir_b_switch_to(&b, done);
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

uint32_t mirgl_make_drop(MirModule *module, MirGlue *glue, MirLayouts *layouts, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  const MsName name = mirgl_name(module, module->funcs.len, mirgl_recurses(module, ty) ? "drop_body" : "drop");
  const GlCx cx = {.module = module, .glue = glue, .layouts = layouts, .name = name, .param = {ty, MM_MOVE},
                   .ty = ty, .data = data};
  switch ((MirTyKind)data->kind) {
  case MK_TYPE: return drop_type(&cx);
  case MK_ALT: return drop_alt(&cx);
  case MK_OPT: return drop_opt(&cx);
  case MK_LIST:
  case MK_BYTES: return drop_list_end(module, ty, name, false);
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
  for (uint32_t index = 0; index < def->nfields; index++) {
    const MirTy fty = def->fields[index].ty;
    fields[index] = mir_b_clone(&b, mir_b_type_get(&b, value, id, index, fty), fty);
  }
  mir_b_ret(&b, mir_b_emit(&b, MOP_TypeNew, fields, def->nfields, mir_imm_type(id), cx->ty));
  return mirgl_finish(&b);
}

static uint32_t clone_opt(const GlCx *cx) {
  const MirTy elem = cx->data->elem;
  MirBuilder b;
  MirValue value;
  gl_begin(&b, cx->module, cx->name, &cx->param, 1, cx->ty, &value);
  const MirBlock some = mir_b_new_block(&b);
  const MirBlock none = mir_b_new_block(&b);
  mir_b_cond(&b, mir_b_opt_is_some(&b, value), some, none);
  mir_b_switch_to(&b, some);
  mir_b_ret(&b, mir_b_opt_some(&b, mir_b_clone(&b, mir_b_opt_get(&b, value, elem), elem), cx->ty));
  mir_b_switch_to(&b, none);
  mir_b_ret(&b, mir_b_opt_none(&b, cx->ty));
  return mirgl_finish(&b);
}

static uint32_t clone_list(const GlCx *cx) {
  const MirTy elem = cx->data->elem;
  MirBuilder b;
  MirValue list;
  gl_begin(&b, cx->module, cx->name, &cx->param, 1, cx->ty, &list);
  const MirValue len = mir_b_list_len(&b, list);
  const MirValue fresh = mir_b_emit1(&b, MOP_ListNew, len, mir_imm_none(), cx->ty);
  const MirBlock head = mir_b_new_block(&b);
  const MirBlock body = mir_b_new_block(&b);
  const MirBlock exit = mir_b_new_block(&b);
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

static uint32_t clone_obj(const GlCx *cx) {
  const MirTy three_ptrs[3] = {MIR_PTR, MIR_PTR, MIR_PTR};
  const uint32_t copy = mirgl_extern(cx->module, "msrt_slot_copy", three_ptrs, 3, MIR_VOID, false);
  MirBuilder b;
  MirValue value;
  gl_begin(&b, cx->module, cx->name, &cx->param, 1, cx->ty, &value);
  const MirValue src = mir_b_slot(&b, cx->ty);
  mir_b_store(&b, src, value);
  const MirValue dst = mir_b_slot(&b, cx->ty);
  const MirValue args[3] = {mir_b_type_desc(&b, cx->ty), src, dst};
  (void)mir_b_call_rt(&b, copy, args, 3);
  mir_b_ret(&b, mir_b_take(&b, dst, cx->ty));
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
    uint32_t *offsets = MS_ARENA_NEW_ARRAY(&cx->layouts->arena, uint32_t, shape->block.len + 1);
    (void)mir_mem_layout(shape->block, offsets);
    const MirAltFields *fields = mir_alt_fields(cx->layouts, alt);
    for (uint32_t index = 0; index < ncases; index++) {
      tails[index] = find_chain_tail(module, alt, index, cx->ty, fields, offsets);
      any_chain = any_chain || tails[index].some;
    }
  }
  MirBuilder b;
  MirValue first;
  gl_begin(&b, module, cx->name, &cx->param, 1, cx->ty, &first);
  if (!any_chain) {
    MirBlock *blocks = case_switch(&b, ncases, mir_b_alt_tag(&b, first));
    for (uint32_t index = 0; index < ncases; index++) {
      mir_b_switch_to(&b, blocks[index]);
      const uint32_t nfields = def->cases[index].nfields;
      MirValue *fields = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, nfields);
      for (uint32_t field = 0; field < nfields; field++) {
        const MirTy fty = def->cases[index].fields[field].ty;
        fields[field] = mir_b_clone(&b, mir_b_alt_get(&b, first, alt, index, field, fty), fty);
      }
      mir_b_ret(&b, gl_alt_new(&b, alt, index, fields, nfields, cx->ty));
    }
    return mirgl_finish(&b);
  }
  const MirBlock head = mir_b_new_block(&b), exit = mir_b_new_block(&b);
  const MirValue src = mir_b_add_block_param(&b, head, cx->ty, MM_BORROW);
  const MirValue dst = mir_b_add_block_param(&b, head, MIR_PTR, MM_BORROW);
  const MirValue result = mir_b_slot(&b, cx->ty);
  const MirValue entry_args[2] = {first, result};
  mir_b_br(&b, head, entry_args, 2);
  mir_b_switch_to(&b, head);
  MirBlock *blocks = case_switch(&b, ncases, mir_b_alt_tag(&b, src));
  for (uint32_t index = 0; index < ncases; index++) {
    mir_b_switch_to(&b, blocks[index]);
    const uint32_t nfields = def->cases[index].nfields;
    MirValue *fields = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, nfields);
    MirValue tail_value = MIR_NONE;
    for (uint32_t field = 0; field < nfields; field++) {
      const MirTy fty = def->cases[index].fields[field].ty;
      const MirValue value = mir_b_alt_get(&b, src, alt, index, field, fty);
      const bool is_tail = tails[index].some && tails[index].field == field;
      tail_value = is_tail ? value : tail_value;
      fields[field] = is_tail ? value : mir_b_clone(&b, value, fty);
    }
    mir_b_put(&b, dst, gl_alt_new(&b, alt, index, fields, nfields, cx->ty));
    if (tail_value == MIR_NONE) {
      mir_b_jmp(&b, exit);
    } else {
      const MirValue dst_ptr = mirgl_ptr_at(&b, mir_b_load(&b, dst, MIR_PTR), tails[index].offset);
      emit_tail_branch(&b, tail_value, tails[index].optional, cx->ty, head, exit, &dst_ptr, 1);
    }
  }
  mir_b_switch_to(&b, exit);
  mir_b_ret(&b, mir_b_take(&b, result, cx->ty));
  return mirgl_finish(&b);
}

uint32_t mirgl_make_clone(MirModule *module, MirGlue *glue, MirLayouts *layouts, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  const MsName name = mirgl_name(module, mirgl_count(glue, MG_CLONE),
                                 mirgl_recurses(module, ty) ? "clone_body" : "clone");
  const GlCx cx = {.module = module, .glue = glue, .layouts = layouts, .name = name, .param = {ty, MM_BORROW},
                   .ty = ty, .data = data};
  switch ((MirTyKind)data->kind) {
  case MK_TYPE: return clone_type(&cx);
  case MK_ALT: return clone_alt(&cx);
  case MK_OPT: return clone_opt(&cx);
  case MK_LIST: return clone_list(&cx);
  case MK_OBJ: return clone_obj(&cx);
  default: return MIR_NONE;
  }
}

/* ---- slot, block, deep, closure, and JSON tree glue ---- */

uint32_t mirgl_make_slot_drop(MirModule *module, MirTy ty) {
  MirBuilder b;
  MirValue slot;
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "slot_drop"), &ptr_param, 1, MIR_VOID, &slot);
  mir_b_drop(&b, mir_b_take(&b, slot, ty));
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

uint32_t mirgl_make_slot_copy(MirModule *module, MirTy ty) {
  const MirParam ptrs[2] = {ptr_param, ptr_param};
  MirBuilder b;
  MirValue slots[2];
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "slot_copy"), ptrs, 2, MIR_VOID, slots);
  mir_b_put(&b, slots[1], mir_b_clone(&b, mir_b_load(&b, slots[0], ty), ty));
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

uint32_t mirgl_make_block_drop(MirModule *module, MirTy ty) {
  const bool needs = mir_needs_drop(module, ty);
  MirBuilder b;
  MirValue block;
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "block_drop"), &ptr_param, 1, MIR_VOID, &block);
  if (needs) {
    mir_b_drop(&b, mir_b_take(&b, block, ty));
  }
  gl_free(&b, block);
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

uint32_t mirgl_make_block_clone(MirModule *module, MirLayouts *layouts, MirTy ty) {
  const int64_t size = mir_type_mem(layouts, ty).size;
  const MirTy int_param = MIR_INT;
  const uint32_t alloc = mirgl_extern(module, "msrt_alloc", &int_param, 1, MIR_PTR, true);
  MirBuilder b;
  MirValue block;
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "block_clone"), &ptr_param, 1, MIR_PTR, &block);
  const MirValue copy = mir_b_clone(&b, mir_b_load(&b, block, ty), ty);
  const MirValue fresh = mir_b_call_rt1(&b, alloc, mir_b_iconst(&b, size > 1 ? size : 1));
  mir_b_put(&b, fresh, copy);
  mir_b_ret(&b, fresh);
  return mirgl_finish(&b);
}

uint32_t mirgl_make_block_clone_deny(MirModule *module) {
  const MirTy str_param = MIR_STR;
  const uint32_t post =
      mir_extern_get(module, ms_span_of_text("msrt_panic"), &str_param, 1, MIR_VOID, false, MR_POSTS_FAULT);
  MirBuilder b;
  MirValue block;
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "block_clone_deny"), &ptr_param, 1, MIR_PTR, &block);
  (void)mir_b_call_rt1(&b, post, mir_b_str_cstr(&b, "copy of a value that has one owner"));
  mir_b_fault(&b, MF_POSTED);
  return mirgl_finish(&b);
}

static uint32_t slot_glue(MirModule *module, MirGlue *glue, MirGlueKind kind, MirTy ty) {
  uint32_t func = mir_glue_find(glue, kind, ty, 0, 0);
  if (func == MIR_NONE) {
    func = kind == MG_SLOT_DROP ? mirgl_make_slot_drop(module, ty) : mirgl_make_slot_copy(module, ty);
    mirgl_record(glue, kind, ty, 0, 0, func);
  }
  return func;
}

uint32_t mirgl_wrap_deep_drop(MirModule *module, MirGlue *glue, MirLayouts *layouts, MirTy ty, uint32_t body) {
  mir_idlist_push(&glue->bodies, body);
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
  const MirValue deep = mir_b_emit0(&b, MOP_StackNear, mir_imm_int(MIRGL_DEEP_DROP_HEADROOM), MIR_BOOL);
  mir_b_cond(&b, deep, enter_block, run);
  mir_b_switch_to(&b, enter_block);
  const MirValue defer_it = mir_b_call_rt(&b, enter, NULL, 0);
  const MirValue zero = mir_b_iconst(&b, 0);
  mir_b_cond(&b, mir_b_icmp(&b, MCC_NE, defer_it, zero), park, run);
  mir_b_switch_to(&b, park);
  const int64_t size = mir_type_mem(layouts, ty).size;
  const MirValue block = mir_b_call_rt1(&b, alloc, mir_b_iconst(&b, size > 1 ? size : 1));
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

uint32_t mirgl_wrap_deep_clone(MirModule *module, MirGlue *glue, MirLayouts *layouts, MirTy ty, uint32_t body) {
  (void)layouts;
  mir_idlist_push(&glue->bodies, body);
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
  const MirValue src = mir_b_slot(&b, ty);
  mir_b_store(&b, src, value);
  const MirValue dst = mir_b_slot(&b, ty);
  const MirValue args[3] = {mir_b_emit0(&b, MOP_FuncAddr, mir_imm_func(slot_copy), MIR_PTR), src, dst};
  (void)mir_b_call_rt(&b, grown, args, 3);
  mir_b_ret(&b, mir_b_take(&b, dst, ty));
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

uint32_t mirgl_make_closure_drop(MirModule *module, MirLayouts *layouts, uint32_t closure, bool framed) {
  uint32_t count = 0, size = 0;
  const Capture *captures = captures_of(module, layouts, closure, &count, &size);
  uint32_t shield_in = MIR_NONE, shield_out = MIR_NONE;
  MirBuilder b;
  MirValue object;
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "closure_drop"), &ptr_param, 1, MIR_VOID, &object);
  for (uint32_t index = 0; index < count; index++) {
    const MirValue at = mirgl_ptr_at(&b, object, captures[index].offset);
    if (captures[index].has_closer) {
      if (shield_in == MIR_NONE) {
        shield_in = mirgl_extern(module, "msrt_shield_enter", NULL, 0, MIR_VOID, false);
        shield_out = mirgl_extern(module, "msrt_shield_exit", NULL, 0, MIR_VOID, false);
      }
      (void)mir_b_call_rt(&b, shield_in, NULL, 0);
      (void)mir_b_emit1(&b, MOP_Call, at, mir_imm_func(captures[index].closer), MIR_NONE);
      (void)mir_b_call_rt(&b, shield_out, NULL, 0);
    }
    if (captures[index].dropped) {
      mir_b_drop(&b, mir_b_take(&b, at, captures[index].ty));
    }
  }
  if (!framed) {
    gl_free(&b, object);
  }
  mir_b_ret(&b, MIR_NONE);
  return mirgl_finish(&b);
}

uint32_t mirgl_make_closure_clone(MirModule *module, MirGlue *glue, MirLayouts *layouts, uint32_t closure) {
  uint32_t count = 0, size = 0;
  const Capture *captures = captures_of(module, layouts, closure, &count, &size);
  const uint32_t drop = mir_glue_find(glue, MG_CLOSURE_DROP, MIR_VOID, closure, 0);
  const MirTy int_param = MIR_INT;
  const uint32_t alloc = mirgl_extern(module, "msrt_alloc", &int_param, 1, MIR_PTR, true);
  MirBuilder b;
  MirValue src;
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "closure_clone"), &ptr_param, 1, MIR_PTR, &src);
  MirValue *copies = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, count);
  for (uint32_t index = 0; index < count; index++) {
    const MirValue at = mirgl_ptr_at(&b, src, captures[index].offset);
    copies[index] = mir_b_clone(&b, mir_b_load(&b, at, captures[index].ty), captures[index].ty);
  }
  const MirValue object = mir_b_call_rt1(&b, alloc, mir_b_iconst(&b, size));
  const int64_t words[2] = {0, MIRGL_CLOSURE_CODE_OFFSET};
  for (uint32_t index = 0; index < 2; index++) {
    const MirValue word = mir_b_load(&b, mirgl_ptr_at(&b, src, words[index]), MIR_PTR);
    mir_b_put(&b, mirgl_ptr_at(&b, object, words[index]), word);
  }
  const MirValue drop_addr = mir_b_emit0(&b, MOP_FuncAddr, mir_imm_func(drop), MIR_PTR);
  mir_b_put(&b, mirgl_ptr_at(&b, object, 8), drop_addr);
  for (uint32_t index = 0; index < count; index++) {
    mir_b_put(&b, mirgl_ptr_at(&b, object, captures[index].offset), copies[index]);
  }
  mir_b_ret(&b, object);
  return mirgl_finish(&b);
}

enum { TREE_CASES = 6 };

bool mir_json_tree_shape(const MirModule *module, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  if (data->kind != MK_ALT || module->alts.ptr[data->id].std != MSTD_JSON_VALUE) {
    return false;
  }
  const MirAltDef *alt = &module->alts.ptr[data->id];
  if (alt->ncases != TREE_CASES) {
    return false;
  }
  for (uint32_t index = 0; index < TREE_CASES; index++) {
    if (alt->cases[index].nfields != (index == 0 ? 0u : 1u)) {
      return false;
    }
  }
  return true;
}

uint32_t mir_json_tree_ctor(MirModule *module, MirTy ty) {
  if (!mir_json_tree_shape(module, ty)) {
    return MIR_NONE;
  }
  const uint32_t alt = mir_ty_data(module, ty)->id;
  const MirCaseDef *cases = module->alts.ptr[alt].cases;
  const MirParam params[3] = {{MIR_INT, MM_BORROW}, {MIR_PTR, MM_BORROW}, {MIR_PTR, MM_BORROW}};
  MirBuilder b;
  MirValue args[3];
  gl_begin(&b, module, mirgl_name(module, module->funcs.len, "json_tree_ctor"), params, 3, MIR_INT, args);
  MirBlock blocks[TREE_CASES];
  MirCase switch_cases[TREE_CASES];
  for (uint32_t index = 0; index < TREE_CASES; index++) {
    blocks[index] = mir_b_new_block(&b);
    switch_cases[index] = (MirCase){.value = index, .target = {.block = blocks[index]}};
  }
  mir_b_switch(&b, args[0], switch_cases, TREE_CASES, blocks[0]);
  for (uint32_t index = 0; index < TREE_CASES; index++) {
    mir_b_seal_block(&b, blocks[index]);
    mir_b_switch_to(&b, blocks[index]);
    const MirValue payload = index > 0 ? mir_b_take(&b, args[1], cases[index].fields[0].ty) : MIR_NONE;
    mir_b_put(&b, args[2], gl_alt_new(&b, alt, index, &payload, index > 0 ? 1u : 0u, ty));
    mir_b_ret(&b, mir_b_iconst(&b, 0));
  }
  return mirgl_finish(&b);
}
