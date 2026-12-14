/* compiler/lower/lower_close.c: scope-end resource closers, part-close helpers, close thunks/exits, and cell slots. */
#include <stdio.h>
#include "compiler/lower/lower_internal.h"

enum { MAX_PARTS = 32, OK_CASE = 0, ERR_CASE = 1 };
static const char *const NO_ERROR_MESSAGE = "a resource could not be closed: its close returned an error";

typedef struct Part { MirValue value; uint32_t close; } Part;

static void fault_return(MirBuilder *b) {
  const uint32_t post = mir_extern_get(b->module, ms_span_of_text("msrt_panic"), &(const MirTy){MIR_STR}, 1, MIR_VOID, false, MR_POSTS_FAULT);
  (void)mir_b_call_rt1(b, post, mir_b_str_cstr(b, NO_ERROR_MESSAGE));
  lower_ret_undef(b, false);
}

static bool has_supported_closer(MsCheckProgram *p, MsTy ty) {
  MsCloser c;
  return ms_check_closeable(p, ty) && ms_own_closer_of(p, ty, &c) && (c.flags & MS_CLOSER_CONSUMES) != 0 && (c.flags & MS_CLOSER_WRITES_BACK) == 0;
}

static bool is_builtin_arity(const MsCheckProgram *p, MsTy ty, MsBuiltin b, size_t n) {
  return ms_ty_is(&p->types, ty, b) && ms_ty_arg_count(&p->types, ty) == n;
}

static bool supported(MsCheckProgram *p, MsTy ty, MsTyList *seen) {
  if (!ms_check_holds_resource(p, ty)) return true;
  if (ms_check_closeable(p, ty)) return has_supported_closer(p, ty);
  for (size_t i = 0; i < seen->len; i++) if (seen->ptr[i] == ty) return true;
  ms_ty_list_push(seen, ty);
  const MsTy *args = ms_ty_args(&p->types, ty);
  if (is_builtin_arity(p, ty, MS_BUILTIN_Nullable, 1) || is_builtin_arity(p, ty, MS_BUILTIN_List, 1)) return supported(p, args[0], seen);
  if (is_builtin_arity(p, ty, MS_BUILTIN_Map, 2)) return !ms_check_holds_resource(p, args[0]) && supported(p, args[1], seen);
  const MsDef *def = ms_check_def_of(p, ty);
  if (def != NULL && ms_ty_kind(&p->types, ty) == MS_TY_ALTERNATIVE) {
    for (size_t k = 0; k < def->cases.len; k++) {
      if (def->cases.ptr[k].fields.len >= MAX_PARTS) return false;
      for (size_t f = 0; f < def->cases.ptr[k].fields.len; f++) {
        if (!supported(p, ms_check_part_type(p, ty, def, def->cases.ptr[k].fields.ptr[f].ty), seen)) return false;
      }
    }
    return true;
  }
  if (def == NULL || ms_ty_kind(&p->types, ty) != MS_TY_TYPE || def->fields.len >= MAX_PARTS) return false;
  for (size_t i = 0; i < def->fields.len; i++) if (!supported(p, ms_check_part_type(p, ty, def, def->fields.ptr[i].ty), seen)) return false;
  return true;
}

static bool lower_parts_supported(Lower *cx, MsTy ty) {
  MsTyList seen = {0};
  const bool ok = supported(cx->program, ty, &seen);
  ms_ty_list_free(&seen);
  return ok;
}

static uint32_t close_iface(Lower *cx, MsTy ty) {
  const MsDef *def = ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, ty)->def);
  const LowerSubst none = {0};
  const MirTy mt = lower_type(cx, &none, ty);
  const MsName close = ms_names_intern(cx->program->names, ms_span_of_text("close"));
  uint32_t op = 0;
  while (def != NULL && op < def->operations.len && def->operations.ptr[op].name != close) op++;
  if (def == NULL || mir_ty_data(cx->module, mt)->kind != MK_IFACE || op == def->operations.len) return MIR_NONE;
  const MsName name = lower_fmt_name(cx, "close.iface.%u", (unsigned)mt);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) return found;
  const MirTy ret = lower_type(cx, &none, ms_ty_result(&cx->program->types, def->operations.ptr[op].ty));
  MirBuilder b;
  const MirValue v = lower_b_thunk_begin(cx, &b, name, mt, MM_MOVE, ret);
  mir_b_ret(&b, mir_b_emit1(&b, MOP_Call, v, (MirImm){.tag = MI_METHOD, .a = mir_ty_data(cx->module, mt)->id, .b = op}, ret));
  return lower_b_finish(&b);
}

static uint32_t part_close(Lower *cx, MsTy ty);

static void close_taken(MirBuilder *b, const Part *parts, uint32_t count) {
  MirValue results[MAX_PARTS];
  for (uint32_t i = 0; i < count; i++) results[i] = mir_b_call1(b, parts[i].close, parts[i].value);
  for (uint32_t i = 0; i < count; i++) lower_close_check(b, results[i]);
  mir_b_ret(b, mir_b_unit(b));
}

static void emit_record(Lower *cx, MirBuilder *b, MirValue holder, MsTy ty, MirTy mt) {
  const MsDef *def = ms_check_def_of(cx->program, ty);
  const uint32_t type = mir_ty_data(cx->module, mt)->id, nfields = cx->module->type_defs.ptr[type].nfields;
  uint32_t single = 0, nwords = 0, *words = lower_mask_words(cx, nfields, &single, &nwords), count = 0;
  Part parts[MAX_PARTS];
  bool any_masked = false;
  for (size_t i = def->fields.len; i > 0; i--) {
    const uint32_t fi = (uint32_t)(i - 1), close = part_close(cx, ms_check_part_type(cx->program, ty, def, def->fields.ptr[fi].ty));
    if (close == MIR_NONE) continue;
    const MirTy fty = cx->module->type_defs.ptr[type].fields[fi].ty;
    MirValue val = mir_b_type_get(b, holder, type, fi, fty);
    if (mir_needs_drop(cx->module, fty)) { val = mir_b_move_out(b, val, fty); lower_mask_set(words, fi); any_masked = true; }
    parts[count++] = (Part){val, close};
  }
  if (any_masked) (void)mir_b_emit1(b, MOP_Release, holder, mir_type_mask_make(cx->module, type, words, nwords), MIR_NONE);
  else mir_b_drop_if_owned(b, holder);
  close_taken(b, parts, count);
}

static void emit_alt(Lower *cx, MirBuilder *b, MirValue holder, MsTy ty) {
  const uint32_t alt = mir_ty_data(cx->module, mir_b_ty(b, holder))->id;
  const MirAltDef *mir_alt = &cx->module->alts.ptr[alt];
  const MsDef *def = ms_check_def_of(cx->program, ty);
  const MirValue tag = mir_b_alt_tag(b, holder);
  const uint32_t ncases = (uint32_t)def->cases.len;
  for (uint32_t k = 0; k < ncases; k++) {
    const MirBlock yes = mir_b_new_block(b), no = mir_b_new_block(b);
    mir_b_cond_enter(b, mir_b_icmp(b, MCC_EQ, tag, mir_b_iconst(b, k)), yes, no);
    const MirCaseDef *mc = &mir_alt->cases[k];
    Part parts[MAX_PARTS];
    uint32_t count = 0, mask = 0;
    const size_t nf = def->cases.ptr[k].fields.len;
    for (size_t f = nf; f > 0; f--) {
      const MsTy pt = ms_check_part_type(cx->program, ty, def, def->cases.ptr[k].fields.ptr[f - 1].ty);
      const uint32_t close = part_close(cx, pt);
      if (close == MIR_NONE) continue;
      const MirTy fty = mc->fields[f - 1].ty;
      const bool owns = mir_needs_drop(cx->module, fty);
      mask |= owns ? 1u << (f - 1) : 0;
      parts[count++] = (Part){mir_b_alt_load_or_take(b, holder, alt, k, (uint32_t)f - 1, fty, owns), close};
    }
    if (mask != 0) mir_b_alt_release(b, holder, alt, k, mask); else mir_b_drop_if_owned(b, holder);
    close_taken(b, parts, count);
    mir_b_switch_to(b, no);
  }
  mir_b_drop_if_owned(b, holder);
  mir_b_ret(b, mir_b_unit(b));
}

static void emit_optional(Lower *cx, MirBuilder *b, MirValue holder, MsTy inner) {
  const MirBlock yes = lower_branch_fail(b, mir_b_opt_is_some(b, holder), false, false);
  mir_b_drop_if_owned(b, holder);
  mir_b_ret(b, mir_b_unit(b));
  mir_b_switch_to(b, yes);
  const MirTy payload = mir_ty_data(cx->module, mir_b_ty(b, holder))->elem;
  close_taken(b, &(const Part){mir_b_opt_unbox(b, holder, payload), part_close(cx, inner)}, 1);
}

static void emit_list(Lower *cx, MirBuilder *b, MirValue holder, MsTy elem) {
  const uint32_t close = part_close(cx, elem);
  const MirTy list = mir_b_ty(b, holder);
  const uint32_t ldef_id = mir_ty_data(cx->module, list)->id;
  const MirTypeDef *ldef = &cx->module->type_defs.ptr[ldef_id];
  const MirTy elem_ty = ldef->seq_elem1 - 1;
  const MirValue buf = mir_b_type_get(b, holder, ldef_id, 0, ldef->fields[0].ty);
  const uint32_t bdef_id = mir_ty_data(cx->module, ldef->fields[0].ty)->id;
  const MirTypeDef *bdef = &cx->module->type_defs.ptr[bdef_id];
  const MirValue ptr = mir_b_opt_get(b, mir_b_type_get(b, buf, bdef_id, 0, bdef->fields[0].ty), MIR_PTR);
  const MirValue len = mir_b_emit1(b, MOP_Conv, mir_b_type_get(b, buf, bdef_id, 1, bdef->fields[1].ty), mir_imm_none(), MIR_INT);
  const MirValue cap = mir_b_emit1(b, MOP_Conv, mir_b_type_get(b, buf, bdef_id, 2, bdef->fields[2].ty), mir_imm_none(), MIR_INT);
  MirLayouts layouts; mir_layouts_init(&layouts, cx->module);
  const int64_t stride = (int64_t)mir_type_mem(&layouts, elem_ty).size;
  mir_layouts_free(&layouts);
  const MirVar at = mir_b_declare_var(b, MIR_INT, MM_BORROW);
  mir_b_def_var(b, at, len);
  const MirBlock header = mir_b_new_block(b), body = mir_b_new_block(b), exit = mir_b_new_block(b);
  mir_b_jmp(b, header);
  mir_b_switch_to(b, header);
  mir_b_cond(b, mir_b_icmp(b, MCC_GT, mir_b_use_var(b, at), mir_b_iconst(b, 0)), body, exit);
  mir_b_seal_block(b, exit);
  mir_b_enter(b, body);
  const MirValue next = mir_b_binop(b, MOP_ISub, mir_b_use_var(b, at), mir_b_iconst(b, 1));
  mir_b_def_var(b, at, next);
  const MirValue slot = mir_b_emit2(b, MOP_PtrAdd, ptr, mir_b_binop(b, MOP_IMul, next, mir_b_iconst(b, stride)), mir_imm_none(), MIR_PTR);
  lower_close_check(b, mir_b_call1(b, close, mir_b_take(b, slot, elem_ty)));
  mir_b_jmp(b, header);
  mir_b_seal_block(b, header);
  mir_b_switch_to(b, exit);
  const MirBlock free_blk = mir_b_new_block(b), done_blk = mir_b_new_block(b);
  mir_b_cond(b, mir_b_icmp(b, MCC_NE, cap, mir_b_iconst(b, 0)), free_blk, done_blk);
  mir_b_seal_block(b, done_blk);
  mir_b_enter(b, free_blk);
  const MirParam fp = {MIR_PTR, (uint8_t)MM_BORROW};
  (void)mir_b_call_rt1(b, lower_rt_extern(cx, "msrt_free", &fp, 1, MIR_VOID, false), ptr);
  mir_b_jmp(b, done_blk);
  mir_b_switch_to(b, done_blk);
  mir_b_forget(b, holder);
  mir_b_ret(b, mir_b_unit(b));
}

static void emit_map(Lower *cx, MirBuilder *b, MirValue holder, MsTy value_ty) {
  const uint32_t close = part_close(cx, value_ty);
  const MirTy map = mir_b_ty(b, holder);
  const uint32_t mdef_id = mir_ty_data(cx->module, map)->id;
  const MirTypeDef *mdef = &cx->module->type_defs.ptr[mdef_id];
  const MirTy key_ty = mdef->map_key1 - 1, val_ty = mdef->map_val1 - 1, slot_ty = mdef->map_slot1 - 1;
  const uint32_t slot_id = mir_ty_data(cx->module, slot_ty)->id;
  const MirValue tbl = mir_b_type_get(b, holder, mdef_id, 0, mdef->fields[0].ty);
  const uint32_t tdef_id = mir_ty_data(cx->module, mdef->fields[0].ty)->id;
  const MirTypeDef *tdef = &cx->module->type_defs.ptr[tdef_id];
  const MirValue slots = mir_b_opt_get(b, mir_b_type_get(b, tbl, tdef_id, 0, tdef->fields[0].ty), MIR_PTR);
  const MirValue index_ptr = mir_b_opt_get(b, mir_b_type_get(b, tbl, tdef_id, 1, tdef->fields[1].ty), MIR_PTR);
  const MirValue used = mir_b_emit1(b, MOP_Conv, mir_b_type_get(b, tbl, tdef_id, 3, tdef->fields[3].ty), mir_imm_none(), MIR_INT);
  const MirValue cap = mir_b_emit1(b, MOP_Conv, mir_b_type_get(b, tbl, tdef_id, 4, tdef->fields[4].ty), mir_imm_none(), MIR_INT);
  MirLayouts layouts; mir_layouts_init(&layouts, cx->module);
  const int64_t stride = (int64_t)mir_type_mem(&layouts, slot_ty).size;
  mir_layouts_free(&layouts);
  const MirVar index = mir_b_declare_var(b, MIR_INT, MM_BORROW);
  mir_b_def_var(b, index, used);
  const MirBlock header = mir_b_new_block(b), probe = mir_b_new_block(b), body = mir_b_new_block(b), exit = mir_b_new_block(b);
  mir_b_jmp(b, header);
  mir_b_switch_to(b, header);
  mir_b_cond(b, mir_b_icmp(b, MCC_GT, mir_b_use_var(b, index), mir_b_iconst(b, 0)), probe, exit);
  mir_b_enter(b, probe);
  const MirValue at = mir_b_binop(b, MOP_ISub, mir_b_use_var(b, index), mir_b_iconst(b, 1));
  mir_b_def_var(b, index, at);
  const MirValue entry = mir_b_emit2(b, MOP_PtrAdd, slots, mir_b_binop(b, MOP_IMul, at, mir_b_iconst(b, stride)), mir_imm_none(), MIR_PTR);
  const MirValue hash = mir_b_load(b, entry, MIR_INT);
  const MirValue live = mir_b_icmp(b, MCC_LT, hash, mir_b_iconst(b, 0));
  mir_b_cond(b, live, body, header);
  mir_b_enter(b, body);
  const MirValue vp = mir_b_ptr_field(b, entry, slot_id, 2);
  lower_close_check(b, mir_b_call1(b, close, mir_b_load_or_take(b, vp, val_ty, mir_needs_drop(cx->module, val_ty))));
  if (mir_needs_drop(cx->module, key_ty)) mir_b_drop(b, mir_b_take(b, mir_b_ptr_field(b, entry, slot_id, 1), key_ty));
  mir_b_jmp(b, header);
  mir_b_seal_block(b, header);
  mir_b_enter(b, exit);
  const MirBlock free_blk = mir_b_new_block(b), done_blk = mir_b_new_block(b);
  mir_b_cond(b, mir_b_icmp(b, MCC_NE, cap, mir_b_iconst(b, 0)), free_blk, done_blk);
  mir_b_seal_block(b, done_blk);
  mir_b_enter(b, free_blk);
  const MirParam fp = {MIR_PTR, (uint8_t)MM_BORROW};
  const uint32_t free_fn = lower_rt_extern(cx, "msrt_free", &fp, 1, MIR_VOID, false);
  (void)mir_b_call_rt1(b, free_fn, slots);
  (void)mir_b_call_rt1(b, free_fn, index_ptr);
  mir_b_jmp(b, done_blk);
  mir_b_switch_to(b, done_blk);
  mir_b_forget(b, holder);
  mir_b_ret(b, mir_b_unit(b));
}

static uint32_t close_parts(Lower *cx, MsTy ty) {
  if (!lower_parts_supported(cx, ty)) return MIR_NONE;
  const MsName name = lower_fmt_name(cx, "close.parts.%u", (unsigned)ty);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) return found;
  const LowerSubst none = {0};
  const MirTy mt = lower_type(cx, &none, ty);
  MirFunc stub;
  mir_func_init(cx->module, &stub, name, &(const MirParam){mt, MM_MOVE}, 1, MIR_VOID);
  stub.display = mir_name(cx->module, ms_span_of_text("close.parts"));
  const uint32_t id = mir_add_func(cx->module, &stub);
  MirBuilder b;
  const MirValue holder = lower_b_thunk_begin(cx, &b, name, mt, MM_MOVE, MIR_VOID);
  b.func.display = mir_name(cx->module, ms_span_of_text("close.parts"));
  const MsTyTable *types = &cx->program->types;
  if (is_builtin_arity(cx->program, ty, MS_BUILTIN_Nullable, 1)) emit_optional(cx, &b, holder, ms_ty_args(types, ty)[0]);
  else if (is_builtin_arity(cx->program, ty, MS_BUILTIN_List, 1)) emit_list(cx, &b, holder, ms_ty_args(types, ty)[0]);
  else if (ms_ty_kind(types, ty) == MS_TY_ALTERNATIVE) emit_alt(cx, &b, holder, ty);
  else if (is_builtin_arity(cx->program, ty, MS_BUILTIN_Map, 2)) emit_map(cx, &b, holder, ms_ty_args(types, ty)[1]);
  else emit_record(cx, &b, holder, ty, mt);
  return lower_install_built(cx, id, &b, true, MFK_NORMAL, ML_INTERNAL) ? id : MIR_NONE;
}

static uint32_t part_close(Lower *cx, MsTy ty) {
  if (!ms_check_holds_resource(cx->program, ty)) return MIR_NONE;
  if (ms_ty_kind(&cx->program->types, ty) == MS_TY_CONTRACT) return close_iface(cx, ty);
  return ms_check_closeable(cx->program, ty) ? lower_named_method(cx, ty, MS_HOOK_CLOSE) : close_parts(cx, ty);
}

uint32_t lower_part_close(Lower *cx, MsTy ty) {
  return lower_parts_supported(cx, ty) || ms_check_closeable(cx->program, ty) ? part_close(cx, ty) : MIR_NONE;
}

/* ---- close thunks & exits ---- */

enum { THUNK_SILENT = 0, THUNK_RESULT = 1, THUNK_FAULT = 2 };

static uint32_t build_slot_thunk(Lower *cx, const char *kind, uint32_t method, MirTy ty, int mode) {
  const MsName name = lower_fmt_name(cx, "%s.%u.0", kind, method);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) return found;
  const MirTy mret = cx->module->funcs.ptr[method].ret;
  MirBuilder b;
  const MirValue slot = lower_b_thunk_begin(cx, &b, name, MIR_PTR, MM_BORROW, mode == THUNK_RESULT ? mret : MIR_VOID);
  const MirValue closed = mir_b_call1(&b, method, mir_b_load_or_take(&b, slot, ty, mir_needs_drop(cx->module, ty)));
  if (mode == THUNK_RESULT) { mir_b_ret(&b, closed); return lower_b_finish(&b); }
  if (mode == THUNK_FAULT && closed != MIR_NONE && lower_result_def(cx->module, mret, NULL)) {
    const MirBlock good = lower_branch_fail(&b, mir_b_icmp(&b, MCC_NE, mir_b_alt_tag(&b, closed), mir_b_iconst(&b, OK_CASE)), true, false);
    mir_b_drop(&b, closed);
    fault_return(&b);
    mir_b_switch_to(&b, good);
  }
  if (closed != MIR_NONE && mir_needs_drop(cx->module, mret)) mir_b_drop(&b, closed);
  mir_b_ret(&b, mir_b_unit(&b));
  return lower_b_finish(&b);
}

static bool close_thunks(Lower *cx, uint32_t method, MirTy ty, uint32_t *silent) {
  const MsName name = lower_fmt_name(cx, "close.slot.%u.0", method);
  if ((*silent = mir_func_by_name(cx->module, name)) != MIR_NONE) return true;
  const bool fallible = lower_result_def(cx->module, cx->module->funcs.ptr[method].ret, NULL);
  const uint32_t result = fallible ? build_slot_thunk(cx, "close.result", method, ty, THUNK_RESULT) : MIR_NONE;
  if (fallible && result == MIR_NONE) return false;
  *silent = build_slot_thunk(cx, "close.slot", method, ty, THUNK_SILENT);
  if (*silent == MIR_NONE) return false;
  if (fallible) { cx->module->funcs.ptr[*silent].has_slot_result = true; cx->module->funcs.ptr[*silent].slot_result = result; }
  return true;
}

static void pending_close(Lower *cx, MirBuilder *b, MsTy checked, MirValue pending) {
  const uint32_t close = lower_part_close(cx, checked);
  mir_b_drop_if_owned(b, close == MIR_NONE ? pending : mir_b_call1(b, close, pending));
}

static uint32_t add_exit(Lower *cx, MirTy ret, MsTy ret_checked, MirTy outcome_ty, bool pending) {
  MirModule *m = cx->module;
  const bool closes_pending = pending && ret_checked != MS_TY_NONE && ms_check_holds_resource(cx->program, ret_checked) && lower_parts_supported(cx, ret_checked);
  const char *kind = pending ? "close.exit.pending" : "close.exit";
  const MsName name = closes_pending ? lower_fmt_name(cx, "%s.%u.%u.t%u", kind, ret, outcome_ty, ret_checked) : lower_fmt_name(cx, "%s.%u.%u", kind, ret, outcome_ty);
  const uint32_t found = mir_func_by_name(m, name);
  if (found != MIR_NONE) return found;
  uint32_t from_id = 0, to_id = 0;
  const bool known = lower_result_def(m, outcome_ty, &from_id) && m->alts.ptr[from_id].cases[ERR_CASE].nfields > 0;
  const bool to_is_res = lower_result_def(m, ret, &to_id) && m->alts.ptr[to_id].cases[ERR_CASE].nfields > 0;
  const bool returns = known && to_is_res && m->alts.ptr[to_id].cases[ERR_CASE].fields[0].ty == m->alts.ptr[from_id].cases[ERR_CASE].fields[0].ty;
  const bool keeps_pending = pending && !returns && to_is_res;
  MirBuilder b;
  mir_b_init(&b, m, name, (const MirParam[]){{outcome_ty, (uint8_t)MM_MOVE}, {ret, (uint8_t)MM_MOVE}}, pending ? 2 : 1, ret);
  b.func.linkage = ML_INTERNAL;
  MirValue values[2] = {MIR_NONE, MIR_NONE};
  mir_b_params(&b, values, pending ? 2 : 1);
  if (returns || keeps_pending) {
    if (pending) {
      const MirBlock replace = lower_branch_fail(&b, mir_b_icmp(&b, MCC_NE, mir_b_alt_tag(&b, values[1]), mir_b_iconst(&b, OK_CASE)), true, false);
      mir_b_drop_if_owned(&b, values[0]);
      mir_b_ret(&b, values[1]);
      mir_b_switch_to(&b, replace);
      if (closes_pending) pending_close(cx, &b, ret_checked, values[1]); else mir_b_drop_if_owned(&b, values[1]);
    }
    if (keeps_pending) { mir_b_drop_if_owned(&b, values[0]); fault_return(&b); return lower_b_finish(&b); }
    const MirTy ety = m->alts.ptr[from_id].cases[ERR_CASE].fields[0].ty;
    const bool owns = mir_needs_drop(m, ety);
    const MirValue payload = mir_b_alt_load_or_take(&b, values[0], from_id, ERR_CASE, 0, ety, owns);
    if (owns) mir_b_alt_release(&b, values[0], from_id, ERR_CASE, 1);
    mir_b_ret(&b, mir_b_emit1(&b, MOP_AltNew, payload, mir_imm_case(to_id, ERR_CASE), ret));
  } else {
    mir_b_drop_if_owned(&b, values[0]);
    if (pending) { if (closes_pending) pending_close(cx, &b, ret_checked, values[1]); else mir_b_drop_if_owned(&b, values[1]); }
    fault_return(&b);
  }
  return lower_b_finish(&b);
}

void lower_close_check(MirBuilder *b, MirValue result) {
  if (result == MIR_NONE || !lower_result_def(b->module, mir_b_ty(b, result), NULL)) return;
  const MirBlock ok = lower_branch_fail(b, mir_b_icmp(b, MCC_NE, mir_b_alt_tag(b, result), mir_b_iconst(b, OK_CASE)), true, false);
  const uint32_t post = mir_extern_get(b->module, ms_span_of_text("msrt_panic"), &(const MirTy){MIR_STR}, 1, MIR_VOID, false, MR_POSTS_FAULT);
  (void)mir_b_call_rt1(b, post, mir_b_str_cstr(b, NO_ERROR_MESSAGE));
  mir_b_jmp_enter(b, ok);
  mir_b_drop_if_owned(b, result);
}

static bool lowerable(uint16_t flags, bool in_slot) {
  if ((flags & MS_CLOSER_DROP) != 0 && (flags & MS_CLOSER_MOVED) == 0) return false;
  const bool taken = (flags & MS_CLOSER_PARTS) != 0 && (flags & MS_CLOSER_TAKEN) != 0;
  const bool changed = !in_slot && (flags & MS_CLOSER_MUTATED) != 0 && (flags & (MS_CLOSER_DROP | MS_CLOSER_VAR)) == 0;
  return (flags & MS_CLOSER_CONSUMES) != 0 && !taken && !changed && (flags & (MS_CLOSER_WRITES_BACK | MS_CLOSER_PARTIAL)) == 0;
}

bool fn_closer_for(LowerFn *fn, const MsCloser *closer, MsTy checked, bool in_slot) {
  if (closer == NULL || fn->slots == NULL) return false;
  const MsTy ty = fn_subst(fn, checked);
  uint16_t flags = closer->flags;
  MsCloser inst;
  if ((flags & MS_CLOSER_GENERIC) != 0) {
    if (!ms_own_closer_of(fn->cx->program, ty, &inst)) {
      if ((flags & MS_CLOSER_VAR) == 0) return false;
      inst = (MsCloser){.flags = MS_CLOSER_DROP | MS_CLOSER_CONSUMES};
      flags = (uint16_t)(flags & ~MS_CLOSER_VAR);
    }
    flags = (uint16_t)((flags & ~MS_CLOSER_GENERIC) | inst.flags);
  }
  return !((flags & MS_CLOSER_DROP) != 0 && !fn_drops(fn, fn_type(fn, ty))) && lowerable(flags, in_slot) &&
         ((flags & MS_CLOSER_PARTS) == 0 || lower_parts_supported(fn->cx, ty));
}

static MirValue own_slot_in(LowerFn *fn, uint32_t scope, MirTy ty, MirValue value, uint32_t silent) {
  const MirValue slot = mir_b_slot_with(&fn->b, ty, value, fn_drops(fn, ty));
  const MirImm own = {.tag = MI_SCOPE, .i = MSO_OWN, .a = scope, .b = silent + 2, .c = fn->bind_scope != 0 && scope + 1 != fn->bind_scope ? 1u : 0u};
  (void)mir_b_emit1(&fn->b, MOP_Scope, slot, own, MIR_NONE);
  for (uint32_t d = fn->nopen; d > 0; d--) if (fn->open[d - 1] == scope) { fn->open_closes[d - 1] = ++fn->own_seq; break; }
  return slot;
}

static bool prepare_method(LowerFn *fn, MsTy checked, MirTy ty, bool fields_only, uint32_t *silent, uint32_t *method_out) {
  Lower *cx = fn->cx;
  const MsTy concrete = fn_subst(fn, checked);
  MsCloser plain;
  if (!ms_own_closer_of(cx->program, concrete, &plain)) {
    return (*silent = lower_drop_thunk(cx, "close.drop", ty)) != MIR_NONE || fn_fail(fn, "the drop of a variable could not be lowered");
  }
  const bool iface = ms_ty_kind(&cx->program->types, concrete) == MS_TY_CONTRACT;
  const bool parts = fields_only || (!ms_check_closeable(cx->program, concrete) && !iface);
  const uint32_t method = iface ? close_iface(cx, concrete) : parts ? close_parts(cx, concrete) : lower_named_method(cx, concrete, MS_HOOK_CLOSE);
  if (method == MIR_NONE || !close_thunks(cx, method, ty, silent)) return fn_fail(fn, "the close of a resource binding could not be lowered");
  if (method_out != NULL) *method_out = method;
  const MirTy mret = cx->module->funcs.ptr[method].ret;
  if (!fn->b.func.has_close_exit && lower_result_def(cx->module, mret, NULL)) {
    const uint32_t p = add_exit(cx, fn->ret, fn->ret_checked, mret, false), q = add_exit(cx, fn->ret, fn->ret_checked, mret, true);
    if (p == MIR_NONE || q == MIR_NONE) return fn_fail(fn, "the close exit functions were not built");
    fn->b.func.has_close_exit = true;
    fn->b.func.close_exit[0] = p;
    fn->b.func.close_exit[1] = q;
  }
  return true;
}

uint32_t lower_resource_closer(Lower *cx, MsTy concrete, MirTy data_ty) {
  MsCloser closer;
  if (!ms_own_closer_of(cx->program, concrete, &closer) || !lowerable(closer.flags, false) ||
      ((closer.flags & MS_CLOSER_PARTS) != 0 && !lower_parts_supported(cx, concrete))) return MIR_NONE;
  LowerFn fn = {.cx = cx, .facts = &cx->program->modules.ptr[0].facts, .file = lower_file(cx, 0), .ret = MIR_VOID};
  uint32_t silent = MIR_NONE;
  return prepare_method(&fn, concrete, data_ty, false, &silent, NULL) ? silent : MIR_NONE;
}

uint32_t lower_resource_parts_closer(Lower *cx, MsTy concrete, MirTy data_ty) {
  const MsDef *def = ms_check_def_of(cx->program, concrete);
  if (def == NULL || ms_ty_kind(&cx->program->types, concrete) != MS_TY_TYPE) return MIR_NONE;
  bool any = false;
  for (size_t i = 0; i < def->fields.len; i++) {
    if (ms_check_holds_resource(cx->program, ms_check_part_type(cx->program, concrete, def, def->fields.ptr[i].ty))) {
      any = true;
      break;
    }
  }
  if (!any || !lower_parts_supported(cx, concrete)) return MIR_NONE;
  LowerFn fn = {.cx = cx, .facts = &cx->program->modules.ptr[0].facts, .file = lower_file(cx, 0), .ret = MIR_VOID};
  uint32_t silent = MIR_NONE;
  return prepare_method(&fn, concrete, data_ty, true, &silent, NULL) ? silent : MIR_NONE;
}

uint32_t lower_vtable_close_drop(Lower *cx, MsTy receiver, MirTy data_ty) {
  MsCloser closer;
  if (!ms_own_closer_of(cx->program, receiver, &closer) || !lowerable(closer.flags, false) ||
      ((closer.flags & MS_CLOSER_PARTS) != 0 && !lower_parts_supported(cx, receiver))) return MIR_NONE;
  LowerFn fn = {.cx = cx, .facts = &cx->program->modules.ptr[0].facts, .file = lower_file(cx, 0), .ret = MIR_VOID};
  uint32_t silent = MIR_NONE;
  if (!prepare_method(&fn, receiver, data_ty, false, &silent, NULL)) return MIR_NONE;
  const MsName name = lower_fmt_name(cx, "vtable.close.%u", data_ty);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) return found;
  MirBuilder b;
  const MirValue block = lower_b_thunk_begin(cx, &b, name, MIR_PTR, MM_BORROW, MIR_VOID);
  (void)mir_b_call1(&b, silent, block);
  (void)mir_b_emit1(&b, MOP_Free, block, mir_imm_none(), MIR_NONE);
  mir_b_ret(&b, mir_b_unit(&b));
  return lower_b_finish(&b);
}

bool fn_capture_closer(LowerFn *fn, MsTy checked, MirTy ty, uint32_t *silent) {
  const MsTy concrete = fn_subst(fn, checked);
  MsCloser plain;
  if (!ms_own_closer_of(fn->cx->program, concrete, &plain) || (plain.flags & MS_CLOSER_DROP) != 0 ||
      ((plain.flags & MS_CLOSER_PARTS) != 0 && !lower_parts_supported(fn->cx, concrete))) return false;
  return prepare_method(fn, checked, ty, false, silent, NULL);
}

bool fn_own_param(LowerFn *fn, uint32_t index, MsTy checked, MirValue value, MirVar var, bool fields_only) {
  const MirTy ty = fn_val_ty(fn, value);
  uint32_t silent = MIR_NONE;
  if (!prepare_method(fn, checked, ty, fields_only, &silent, NULL)) return false;
  const MirValue slot = own_slot_in(fn, fn_scope(fn), ty, value, silent);
  mir_b_def_var(&fn->b, var, mir_b_load(&fn->b, slot, ty));
  fn->slots[fn->nvars + index].closing = slot;
  return !fn->failed;
}

void fn_slots_init(LowerFn *fn, uint32_t nvars) {
  const size_t count = (size_t)nvars + LOWER_MAX_CLOSING_PARAMS + 1;
  fn->nvars = nvars;
  fn->slots = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, LowerSlot, count);
  for (size_t i = 0; i < count; i++) { fn->slots[i].closing = MIR_NONE; fn->slots[i].part_addr = MIR_NONE; }
}

bool fn_close_replaced(LowerFn *fn, MsTy checked, MirValue old) {
  uint32_t silent = MIR_NONE;
  if (!prepare_method(fn, checked, fn_val_ty(fn, old), false, &silent, NULL)) return false;
  (void)own_slot_in(fn, fn_scope(fn), fn_val_ty(fn, old), old, silent);
  return !fn->failed;
}

bool fn_discard_replaced(LowerFn *fn, MsTy checked, MirValue old) {
  MsCloser closer;
  const MsTy inst = fn_subst_or_none(fn, checked);
  if (inst != MS_TY_NONE && ms_own_closer_of(fn->cx->program, inst, &closer)) return fn_close_replaced(fn, checked, old);
  if (fn_val_drops(fn, old)) mir_b_drop(&fn->b, old);
  return true;
}

bool fn_bind_closing_in(LowerFn *fn, uint32_t scope, uint32_t local, MsTy checked, MirValue value, bool is_var) {
  const MirTy ty = fn_val_ty(fn, value);
  MsCloser plain_closer;
  const bool closes = checked != MS_TY_NONE && ms_own_closer_of(fn->cx->program, checked, &plain_closer);
  const bool shared_plain = fn->slots != NULL && local < fn->nvars && fn->slots[local].shared == LOWER_SHARED && !closes;
  const bool plain_record = is_var && local < fn->nvars && fn_ty_data(fn, ty)->kind == MK_TYPE && !closes;
  if ((shared_plain || plain_record) && !fn_drops(fn, ty)) {
    if (shared_plain) fn->slots[local].shared = LOWER_SHARED_PLAIN;
    fn_slot_set_cell(fn, local, mir_b_slot_with(&fn->b, ty, value, false), ty, true);
    return !fn->failed;
  }
  uint32_t silent = MIR_NONE;
  if (!prepare_method(fn, checked, ty, false, &silent, NULL)) return false;
  fn_disown_if_drop(fn, value);
  const MirValue slot = own_slot_in(fn, scope, ty, value, silent);
  fn_slot_set_cell(fn, local, slot, ty, is_var);
  if (!is_var) mir_b_def_var(&fn->b, fn_local(fn, local, ty), mir_b_load(&fn->b, slot, ty));
  return !fn->failed;
}

bool fn_temp_closes(LowerFn *fn, MsTy checked) {
  MsCloser closer;
  return fn->slots != NULL && ms_own_closer_of(fn->cx->program, checked, &closer) && lowerable(closer.flags, false) &&
         ((closer.flags & MS_CLOSER_PARTS) == 0 || lower_parts_supported(fn->cx, checked));
}

MirValue fn_own_temporary_in(LowerFn *fn, uint32_t scope, MsTy checked, MirValue value) {
  const MirTy ty = fn_val_ty(fn, value);
  uint32_t silent = MIR_NONE;
  if (!prepare_method(fn, checked, ty, false, &silent, NULL)) return value;
  fn_disown_if_drop(fn, value);
  return mir_b_load(&fn->b, own_slot_in(fn, scope, ty, value, silent), ty);
}

MirValue fn_pending_own(LowerFn *fn, MsTy checked, MirValue value) {
  const MirTy ty = fn_val_ty(fn, value);
  uint32_t silent = MIR_NONE, method = MIR_NONE;
  if (!fn_temp_closes(fn, checked) || fn_type(fn, checked) != ty || (fn_drops(fn, ty) && !fn_fresh_owner(fn, value)) ||
      !prepare_method(fn, checked, ty, false, &silent, &method)) return MIR_NONE;
  if (fn->cx->module->funcs.ptr[silent].has_slot_result &&
      (silent = build_slot_thunk(fn->cx, "close.fault", method, ty, THUNK_FAULT)) == MIR_NONE) return MIR_NONE;
  fn_disown_if_drop(fn, value);
  return own_slot_in(fn, fn_scope(fn), ty, value, silent);
}

MirValue fn_pending_take(LowerFn *fn, MirValue slot, MirTy ty) {
  mir_b_disown(&fn->b, slot);
  return fn_load_or_take(fn, slot, ty, fn_drops(fn, ty));
}

uint32_t fn_closing_index(const LowerFn *fn, const MsRef *ref, MsName name) {
  if (fn->slots == NULL || ref == NULL) return UINT32_MAX;
  if (ref->kind == MS_REF_PARAM && fn->lambda != NULL && name != MS_NAME_EMPTY) {
    const MsParams *own = (const MsParams *)&fn->lambda->expr->u.lambda.params;
    if (ref->local < own->len && own->ptr[ref->local]->name == name) return UINT32_MAX;
  }
  if (ref->kind == MS_REF_LOCAL && ref->local < fn->nvars) return ref->local;
  return ref->kind == MS_REF_PARAM && ref->local < LOWER_MAX_CLOSING_PARAMS ? fn->nvars + ref->local : UINT32_MAX;
}

uint32_t fn_closing_at(const LowerFn *fn, const MsRef *ref, MsName name) {
  const uint32_t at = fn_closing_index(fn, ref, name);
  return at != UINT32_MAX && fn->slots[at].closing_var && fn->cell_old_at != at + 1 ? at : UINT32_MAX;
}

bool fn_slot_hands_over(const LowerFn *fn, const MsExpr *name) {
  const uint32_t at = fn_closing_index(fn, ms_facts_ref(fn->facts, name->id), name->u.sym);
  return at != UINT32_MAX && fn->slots[at].closing != MIR_NONE && fn_leaves_binding(fn, name) &&
         ms_facts_conversion(fn->facts, name->id) == NULL && ms_check_holds_resource(fn->cx->program, ms_facts_type(fn->facts, name->id));
}

bool fn_cell_old_read(const LowerFn *fn, const MsRef *ref, MsName name, MirValue *value) {
  const uint32_t at = fn->cell_old_at == 0 ? UINT32_MAX : fn_closing_index(fn, ref, name);
  *value = fn->cell_old;
  return at != UINT32_MAX && fn->cell_old_at == at + 1;
}

bool fn_cell_gives_up(LowerFn *fn, const MsRef *ref, MsName name, MsTy checked) {
  const uint32_t at = fn_closing_at(fn, ref, name);
  const MirTy ty = at == UINT32_MAX ? MIR_VOID : fn->slots[at].closing_ty;
  MsCloser closer;
  const MsTy inst = fn_subst_or_none(fn, checked);
  if (at == UINT32_MAX || ref->kind != MS_REF_LOCAL || fn->slots[ref->local].shared != 0 ||
      fn_ty_data(fn, ty)->kind != MK_TYPE || !fn_drops(fn, ty) || (inst != MS_TY_NONE && ms_own_closer_of(fn->cx->program, inst, &closer))) {
    return false;
  }
  const MirValue slot = fn->slots[at].closing;
  mir_b_disown(&fn->b, slot);
  fn->cell_old = mir_b_take(&fn->b, slot, ty);
  fn_own(fn, fn_scope(fn), fn->cell_old);
  fn->cell_old_at = at + 1;
  return true;
}

void fn_cell_takes_back(LowerFn *fn, const MsRef *ref, MsName name, MirValue value) {
  const MirValue old = fn->cell_old, slot = fn->slots[fn_closing_index(fn, ref, name)].closing;
  const MirTy ty = fn_val_ty(fn, old);
  fn->cell_old_at = 0;
  mir_b_disown(&fn->b, old);
  if (!fn_was_moved(fn, old)) mir_b_drop(&fn->b, old);
  (void)mir_b_emit1(&fn->b, MOP_ScopeMark, slot, mir_imm_int(MSM_LEND), MIR_NONE);
  mir_b_store_or_put(&fn->b, slot, value, fn_drops(fn, ty));
}

bool fn_closing_read(LowerFn *fn, const MsRef *ref, MsName name, MirValue *view) {
  const uint32_t at = fn_closing_at(fn, ref, name);
  if (at == UINT32_MAX) return false;
  *view = mir_b_load(&fn->b, fn->slots[at].closing, fn->slots[at].closing_ty);
  return true;
}

bool fn_closing_assign(LowerFn *fn, const MsRef *ref, MsName name, MsTy checked, MirValue value, bool *done) {
  const uint32_t at = fn_closing_at(fn, ref, name);
  *done = at != UINT32_MAX;
  if (at == UINT32_MAX) return true;
  const MirValue slot = fn->slots[at].closing;
  const MirTy ty = fn_val_ty(fn, value);
  const bool owns = fn_drops(fn, ty);
  MsCloser sc;
  const MsTy inst = fn_subst_or_none(fn, checked);
  const bool scoped = owns || (inst != MS_TY_NONE && ms_own_closer_of(fn->cx->program, inst, &sc));
  if (owns) mir_b_disown(&fn->b, value);
  const uint8_t kind = ref->kind == MS_REF_LOCAL ? fn->slots[ref->local].shared : (ref->kind == MS_REF_PARAM ? LOWER_SHARED_BORROWED : 0);
  if (kind == LOWER_SHARED_BORROWED && owns) {
    if (!fn_discard_replaced(fn, checked, mir_b_take(&fn->b, slot, ty))) return false;
  } else if (scoped && kind != LOWER_SHARED_PLAIN && kind != LOWER_SHARED_BORROWED) {
    (void)mir_b_emit1(&fn->b, MOP_ScopeMark, slot, mir_imm_int(MSM_REFILL), MIR_NONE);
  }
  mir_b_store_or_put(&fn->b, slot, value, owns);
  return !fn->failed;
}

bool fn_closing_take(LowerFn *fn, const MsRef *ref, MirValue view, MirValue *taken) {
  const uint32_t idx = fn_closing_index(fn, ref, MS_NAME_EMPTY);
  if (idx == UINT32_MAX || fn->slots[idx].closing == MIR_NONE) return false;
  if (fn->cell_old_at == idx + 1) { FN_PUSH(fn, fn->moved_names, fn->nmoved_names, fn->moved_names_cap, fn->cell_old); *taken = fn->cell_old; return true; }
  mir_b_disown(&fn->b, fn->slots[idx].closing);
  *taken = fn_load_or_take(fn, fn->slots[idx].closing, fn_val_ty(fn, view), fn_val_drops(fn, view));
  return true;
}

/* ---- residual fields, part closing & destructuring rest ---- */

static void settle_partial(LowerFn *fn, MirValue value, MsTy record, uint32_t taken, const MirVar *owner, uint32_t maybe,
                           MirValue flag, uint32_t flag_shift, const LowerPartMoves *parts, uint32_t *out);

static void close_part_rec(LowerFn *fn, MirValue val, uint32_t type_id, uint32_t index, MsTy left, MirTy ty,
                           bool closes, const LowerPartMoves *parts) {
  MirValue part = mir_b_type_get(&fn->b, val, type_id, index, ty);
  const bool drops = fn_drops(fn, ty);
  if (drops) part = fn_move_out(fn, part, ty);
  if (parts != NULL && (parts->partial & (UINT32_C(1) << index)) != 0 && index < 8) {
    const uint32_t handed = (uint32_t)(parts->bits >> (index * 8)) & 0xffu;
    uint32_t sub = handed;
    settle_partial(fn, part, parts->inner[index], 0, NULL, handed, parts->flag, index * 8, NULL, &sub);
    if (drops) mir_b_type_release(&fn->b, part, fn_ty_data(fn, ty)->id, sub);
  } else if (closes) lower_close_check(&fn->b, mir_b_call1(&fn->b, lower_part_close(fn->cx, left), part));
  else if (drops) mir_b_drop(&fn->b, part);
}

static void settle_partial(LowerFn *fn, MirValue value, MsTy record, uint32_t taken, const MirVar *owner, uint32_t maybe,
                           MirValue flag, uint32_t flag_shift, const LowerPartMoves *parts, uint32_t *out) {
  const MirModule *m = fn->cx->module;
  const MirTyData *data = fn_ty_data(fn, fn_val_ty(fn, value));
  record = fn_subst_or_none(fn, record);
  const MsDef *def = data->kind == MK_TYPE && record != MS_TY_NONE ? ms_check_def_of(fn->cx->program, record) : NULL;
  const MirTypeDef *fields = def != NULL ? &m->type_defs.ptr[data->id] : NULL;
  for (uint32_t at = 0; def != NULL && at < fields->nfields && at < def->fields.len && at < 32; at++) {
    const uint32_t idx = fields->nfields - 1 - at, bit = UINT32_C(1) << idx;
    const MsTy left = ms_check_part_type(fn->cx->program, record, def, def->fields.ptr[idx].ty);
    const MirTy ty = fields->fields[idx].ty;
    const bool cond = (maybe & bit) != 0, partial = parts != NULL && (parts->partial & bit) != 0 && idx < 8;
    const bool closes = fn_temp_closes(fn, left) && lower_part_close(fn->cx, left) != MIR_NONE;
    if ((taken & bit) != 0 || (!closes && !partial && !(cond && mir_needs_drop(m, ty)))) continue;
    MirBlock join = MIR_NONE;
    if (cond) {
      const MirValue kept = mir_b_icmp(&fn->b, MCC_EQ, mir_b_binop(&fn->b, MOP_And, flag, mir_b_iconst(&fn->b, (int64_t)((uint64_t)bit << flag_shift))), mir_b_iconst(&fn->b, 0));
      const MirBlock hold = mir_b_new_block(&fn->b);
      join = mir_b_new_block(&fn->b);
      mir_b_cond(&fn->b, kept, hold, join);
      mir_b_enter(&fn->b, hold);
    }
    close_part_rec(fn, value, data->id, idx, left, ty, closes, parts);
    if (cond) mir_b_jmp_enter(&fn->b, join);
    taken |= bit;
    if (owner != NULL) fn_scope_var_moved(fn, *owner, idx, record);
  }
  *out = taken;
}

uint32_t fn_close_left_fields(LowerFn *fn, MirValue value, MsTy record, uint32_t taken, const MirVar *owner, uint32_t maybe, MirValue flag, const LowerPartMoves *parts) {
  uint32_t res = taken;
  settle_partial(fn, value, record, taken, owner, maybe, flag, 0, parts, &res);
  return res;
}

MirImm fn_close_rest(LowerFn *fn, const MsExpr *member, MirValue base, uint32_t type_id, uint32_t moved) {
  MsCheckProgram *program = fn->cx->program;
  MsTy owner = fn_node_checked(fn, member->u.member.left->id);
  if (owner != MS_TY_NONE && ms_ty_is(&program->types, owner, MS_BUILTIN_Nullable)) owner = ms_ty_args(&program->types, owner)[0];
  const MsDef *def = owner != MS_TY_NONE ? ms_check_def_of(program, owner) : NULL;
  const MirTypeDef *record = &fn->cx->module->type_defs.ptr[type_id];
  uint32_t single = 0, nwords = 0, *words = lower_mask_words(fn->cx, record->nfields, &single, &nwords);
  if (moved < record->nfields) lower_mask_set(words, moved);
  for (uint32_t at = 0; def != NULL && at < record->nfields && at < def->fields.len; at++) {
    const MirTy fty = record->fields[at].ty;
    const MsTy checked = ms_check_part_type(program, owner, def, def->fields.ptr[at].ty);
    if (at == moved || !fn_temp_closes(fn, checked)) continue;
    const MirValue field = mir_b_type_get(&fn->b, base, type_id, at, fty);
    const bool drops = fn_drops(fn, fty);
    if (fn_pending_own(fn, checked, drops ? fn_move_out(fn, field, fty) : field) != MIR_NONE && drops) lower_mask_set(words, at);
  }
  return mir_type_mask_make(fn->cx->module, type_id, words, nwords);
}
