/* compiler/lower/lower_close.c: scope-end resource closers, part-close helpers, close thunks/exits, and cell slots. */
#include <stdio.h>
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"
#include "compiler/lower/lower_internal.h"

enum { MAX_PARTS = 32, OK_CASE = 0, ERR_CASE = 1 };
static const char *const NO_ERROR_MESSAGE = "a resource could not be closed: its close returned an error";

typedef struct Part { MirValue value; uint32_t close; } Part;

static bool has_supported_closer(MsCheckProgram *p, MsTy ty) {
  MsCloser c;
  return ms_check_closeable(p, ty) && hir_closer_of(p, ty, &c) && (c.flags & MS_CLOSER_CONSUMES) != 0 && (c.flags & MS_CLOSER_WRITES_BACK) == 0;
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
  if (is_builtin_arity(p, ty, MS_BUILTIN_Nullable, 1) || is_builtin_arity(p, ty, MS_BUILTIN_List, 1) ||
      is_builtin_arity(p, ty, MS_BUILTIN_Array, 2))
    return supported(p, args[0], seen);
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
  const MsDecl *decl = def->symbol != 0 ? p->symbols.ptr[def->symbol].decl : NULL;
  if (decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.is_union) return false;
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

static void close_part_shielded(MirBuilder *b, uint32_t close, MirValue item) {
  const uint32_t enter =
      mir_extern_get(b->module, ms_span_of_text("msrt_shield_enter"), NULL, 0, MIR_VOID, false, MR_SHIELD_ENTER);
  const uint32_t exit =
      mir_extern_get(b->module, ms_span_of_text("msrt_shield_exit"), NULL, 0, MIR_VOID, false, MR_SHIELD_EXIT);
  (void)mir_b_call_rt(b, enter, NULL, 0);
  lower_close_check(b, mir_b_call1(b, close, item));
  (void)mir_b_call_rt(b, exit, NULL, 0);
}

static void close_taken(MirBuilder *b, const Part *parts, uint32_t count) {
  for (uint32_t i = 0; i < count; i++) close_part_shielded(b, parts[i].close, parts[i].value);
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
  const MirAltDef mir_alt = cx->module->alts.ptr[alt];
  const MsDef *def = ms_check_def_of(cx->program, ty);
  const MirValue tag = mir_b_alt_tag(b, holder);
  const uint32_t ncases = (uint32_t)def->cases.len;
  for (uint32_t k = 0; k < ncases; k++) {
    const MirBlock yes = mir_b_new_block(b), no = mir_b_new_block(b);
    mir_b_cond_enter(b, mir_b_icmp(b, MCC_EQ, tag, mir_b_iconst(b, k)), yes, no);
    const MirCaseDef *mc = &mir_alt.cases[k];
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

void lower_emit_list_close_body(Lower *cx, MirBuilder *b, MirValue list, MirValue start, bool reverse,
                                uint32_t part_close) {
  const MirTy list_ty = mir_b_ty(b, list);
  const MirTy elem_ty = cx->module->type_defs.ptr[mir_ty_data(cx->module, list_ty)->id].seq_elem1 - 1;
  MirValue ptr_opt = MIR_NONE, len = MIR_NONE, cap = MIR_NONE;
  lower_buf_parts(cx->module, b, list, list_ty, &ptr_opt, &len, &cap);
  const MirValue ptr = mir_b_opt_get(b, ptr_opt, MIR_PTR);
  const int64_t stride = (int64_t)lower_type_mem(cx->module, elem_ty).size;
  if (part_close != MIR_NONE || mir_needs_drop(cx->module, elem_ty)) {
    const MirVar at = mir_b_declare_var(b, MIR_INT, MM_BORROW);
    mir_b_def_var(b, at, reverse ? len : start);
    const MirBlock header = mir_b_new_block(b), body = mir_b_new_block(b), exit = mir_b_new_block(b);
    mir_b_jmp(b, header);
    mir_b_switch_to(b, header);
    const MirValue cur = mir_b_use_var(b, at);
    mir_b_cond(b, reverse ? mir_b_icmp(b, MCC_GT, cur, mir_b_iconst(b, 0)) : mir_b_icmp(b, MCC_LT, cur, len), body, exit);
    mir_b_seal_block(b, exit);
    mir_b_enter(b, body);
    const MirValue idx = reverse ? mir_b_binop(b, MOP_ISub, mir_b_use_var(b, at), mir_b_iconst(b, 1)) : mir_b_use_var(b, at);
    mir_b_def_var(b, at, reverse ? idx : mir_b_binop(b, MOP_IAdd, idx, mir_b_iconst(b, 1)));
    const MirValue slot = mir_b_emit2(b, MOP_PtrAdd, ptr, mir_b_binop(b, MOP_IMul, idx, mir_b_iconst(b, stride)), mir_imm_none(), MIR_PTR);
    const MirValue item = mir_b_take(b, slot, elem_ty);
    if (part_close != MIR_NONE) close_part_shielded(b, part_close, item);
    else mir_b_drop(b, item);
    mir_b_jmp(b, header);
    mir_b_seal_block(b, header);
    mir_b_switch_to(b, exit);
  }
  const MirBlock free_blk = mir_b_new_block(b), done_blk = mir_b_new_block(b);
  mir_b_cond(b, mir_b_icmp(b, MCC_NE, cap, mir_b_iconst(b, 0)), free_blk, done_blk);
  mir_b_seal_block(b, done_blk);
  mir_b_enter(b, free_blk);
  const MirParam fp = {MIR_PTR, (uint8_t)MM_BORROW};
  (void)mir_b_call_rt1(b, lower_rt_extern(cx, "msrt_free", &fp, 1, MIR_VOID, false), ptr);
  mir_b_jmp(b, done_blk);
  mir_b_switch_to(b, done_blk);
  mir_b_forget(b, list);
  mir_b_ret(b, mir_b_unit(b));
}

static void emit_list(Lower *cx, MirBuilder *b, MirValue holder, MsTy elem) {
  lower_emit_list_close_body(cx, b, holder, MIR_NONE, true, part_close(cx, elem));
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
  const int64_t stride = (int64_t)lower_type_mem(cx->module, slot_ty).size;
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
  close_part_shielded(b, close, mir_b_load_or_take(b, vp, val_ty, mir_needs_drop(cx->module, val_ty)));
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

static void emit_array(Lower *cx, MirBuilder *b, MirValue holder, MsTy elem) {
  const uint32_t close = part_close(cx, elem);
  const MirTy arr_ty = mir_b_ty(b, holder);
  const MirTyData *ad = mir_ty_data(cx->module, arr_ty);
  if (ad->kind == MK_TYPE) {
    const uint32_t tid = ad->id;
    const uint32_t n = cx->module->type_defs.ptr[tid].nfields;
    for (uint32_t i = n; i > 0; i--) {
      const uint32_t fi = i - 1;
      const MirTy fty = cx->module->type_defs.ptr[tid].fields[fi].ty;
      const MirValue item = mir_b_type_get(b, holder, tid, fi, fty);
      if (close != MIR_NONE) close_part_shielded(b, close, item);
      else if (mir_needs_drop(cx->module, fty)) mir_b_drop(b, item);
    }
    mir_b_ret(b, mir_b_unit(b));
    return;
  }
  const MirTy elem_ty = ad->elem;
  const int64_t count = (int64_t)ad->id;
  const int64_t stride = (int64_t)lower_type_mem(cx->module, elem_ty).size;
  if (count > 0 && (close != MIR_NONE || mir_needs_drop(cx->module, elem_ty))) {
    const MirVar at = mir_b_declare_var(b, MIR_INT, MM_BORROW);
    mir_b_def_var(b, at, mir_b_iconst(b, count));
    const MirBlock header = mir_b_new_block(b), body = mir_b_new_block(b), exit = mir_b_new_block(b);
    mir_b_jmp(b, header);
    mir_b_switch_to(b, header);
    mir_b_cond(b, mir_b_icmp(b, MCC_GT, mir_b_use_var(b, at), mir_b_iconst(b, 0)), body, exit);
    mir_b_seal_block(b, exit);
    mir_b_enter(b, body);
    const MirValue idx = mir_b_binop(b, MOP_ISub, mir_b_use_var(b, at), mir_b_iconst(b, 1));
    mir_b_def_var(b, at, idx);
    const MirValue slot = mir_b_emit2(b, MOP_PtrAdd, holder, mir_b_binop(b, MOP_IMul, idx, mir_b_iconst(b, stride)), mir_imm_none(), MIR_PTR);
    const MirValue item = mir_b_take(b, slot, elem_ty);
    if (close != MIR_NONE) close_part_shielded(b, close, item);
    else mir_b_drop(b, item);
    mir_b_jmp(b, header);
    mir_b_seal_block(b, header);
    mir_b_switch_to(b, exit);
  }
  mir_b_free(b, holder);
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
  else if (is_builtin_arity(cx->program, ty, MS_BUILTIN_Array, 2)) emit_array(cx, &b, holder, ms_ty_args(types, ty)[0]);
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

static uint32_t build_slot_thunk(Lower *cx, const char *kind, uint32_t method, MirTy ty, bool returns_result) {
  const MsName name = lower_fmt_name(cx, "%s.%u.0", kind, method);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) return found;
  const MirTy mret = cx->module->funcs.ptr[method].ret;
  MirBuilder b;
  const MirValue slot = lower_b_thunk_begin(cx, &b, name, MIR_PTR, MM_BORROW, returns_result ? mret : MIR_VOID);
  const MirValue closed = mir_b_call1(&b, method, mir_b_load_or_take(&b, slot, ty, mir_needs_drop(cx->module, ty)));
  if (returns_result) { mir_b_ret(&b, closed); return lower_b_finish(&b); }
  if (closed != MIR_NONE && mir_needs_drop(cx->module, mret)) {
    if (cx->unwinding == MIR_NONE) cx->unwinding = lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, false);
    const MirBlock ok = lower_branch_fail(&b, mir_b_call_rt(&b, cx->unwinding, NULL, 0), true, true);
    mir_b_ret(&b, mir_b_unit(&b));
    mir_b_switch_to(&b, ok);
    mir_b_drop(&b, closed);
  }
  mir_b_ret(&b, mir_b_unit(&b));
  return lower_b_finish(&b);
}

static bool close_thunks(Lower *cx, uint32_t method, MirTy ty, uint32_t *silent) {
  const MsName name = lower_fmt_name(cx, "close.slot.%u.0", method);
  if ((*silent = mir_func_by_name(cx->module, name)) != MIR_NONE) return true;
  const bool fallible = lower_result_def(cx->module, cx->module->funcs.ptr[method].ret, NULL);
  const uint32_t result = fallible ? build_slot_thunk(cx, "close.result", method, ty, true) : MIR_NONE;
  if (fallible && result == MIR_NONE) return false;
  *silent = build_slot_thunk(cx, "close.slot", method, ty, false);
  if (*silent == MIR_NONE) return false;
  if (fallible) { cx->module->funcs.ptr[*silent].has_slot_result = true; cx->module->funcs.ptr[*silent].slot_result = result; }
  return true;
}


void lower_close_check(MirBuilder *b, MirValue result) {
  if (result == MIR_NONE || !lower_result_def(b->module, mir_b_ty(b, result), NULL)) return;
  const uint32_t unw_ext =
      mir_extern_get(b->module, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
  const MirBlock done = mir_b_new_block(b), check = mir_b_new_block(b);
  mir_b_cond_seal(b, mir_b_call_rt(b, unw_ext, NULL, 0), done, check);
  mir_b_switch_to(b, check);
  const MirBlock ok = lower_branch_fail(b, mir_b_icmp(b, MCC_NE, mir_b_alt_tag(b, result), mir_b_iconst(b, OK_CASE)), true, false);
  const uint32_t post = mir_extern_get(b->module, ms_span_of_text("msrt_panic"), &(const MirTy){MIR_STR}, 1, MIR_VOID, false, MR_POSTS_FAULT);
  (void)mir_b_call_rt1(b, post, mir_b_str_cstr(b, NO_ERROR_MESSAGE));
  mir_b_jmp_enter(b, ok);
  mir_b_drop_if_owned(b, result);
  mir_b_jmp(b, done);
  mir_b_switch_to(b, done);
}

static bool lowerable(uint16_t flags) {
  return (flags & MS_CLOSER_CONSUMES) != 0 && (flags & MS_CLOSER_WRITES_BACK) == 0;
}

static bool prepare_method(Lower *cx, MsTy concrete, MirTy ty, bool fields_only, uint32_t *silent) {
  MsCloser plain;
  if (!hir_closer_of(cx->program, concrete, &plain)) {
    return (*silent = lower_drop_thunk(cx, "close.drop", ty)) != MIR_NONE;
  }
  const bool iface = ms_ty_kind(&cx->program->types, concrete) == MS_TY_CONTRACT;
  const bool parts = fields_only || (!ms_check_closeable(cx->program, concrete) && !iface);
  const uint32_t method =
      iface ? close_iface(cx, concrete) : parts ? close_parts(cx, concrete) : lower_named_method(cx, concrete, MS_HOOK_CLOSE);
  return method != MIR_NONE && close_thunks(cx, method, ty, silent);
}

static uint32_t close_opt_slot(Lower *cx, MsTy inner, MirTy opt_ty) {
  const uint32_t inner_method = part_close(cx, inner);
  if (inner_method == MIR_NONE) return MIR_NONE;
  const MsName name = lower_fmt_name(cx, "close.slot.opt.%u.%u", inner_method, (unsigned)opt_ty);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) return found;
  MirBuilder b;
  const MirValue slot = lower_b_thunk_begin(cx, &b, name, MIR_PTR, MM_BORROW, MIR_VOID);
  const MirValue holder = mir_b_load_or_take(&b, slot, opt_ty, mir_needs_drop(cx->module, opt_ty));
  emit_optional(cx, &b, holder, inner);
  return lower_b_finish(&b);
}

uint32_t lower_resource_closer(Lower *cx, MsTy concrete, MirTy data_ty) {
  uint32_t res_alt = 0;
  if (lower_result_def(cx->module, data_ty, &res_alt) && mir_owns(cx->module->alts.ptr[res_alt].borrowed, 0)) {
    return MIR_NONE;
  }
  MsCloser closer;
  if (!hir_closer_of(cx->program, concrete, &closer) || !lowerable(closer.flags) ||
      ((closer.flags & MS_CLOSER_PARTS) != 0 && !lower_parts_supported(cx, concrete))) {
    return MIR_NONE;
  }
  const MirTyData *d = mir_ty_data(cx->module, data_ty);
  if (d != NULL && d->is_opt && !is_builtin_arity(cx->program, concrete, MS_BUILTIN_Nullable, 1) &&
      lower_type(cx, NULL, concrete) == d->elem) {
    return close_opt_slot(cx, concrete, data_ty);
  }
  uint32_t silent = MIR_NONE;
  return prepare_method(cx, concrete, data_ty, false, &silent) ? silent : MIR_NONE;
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
  uint32_t silent = MIR_NONE;
  return prepare_method(cx, concrete, data_ty, true, &silent) ? silent : MIR_NONE;
}

uint32_t lower_vtable_close_drop(Lower *cx, MsTy receiver, MirTy data_ty) {
  MsCloser closer;
  if (!hir_closer_of(cx->program, receiver, &closer) || !lowerable(closer.flags) ||
      ((closer.flags & MS_CLOSER_PARTS) != 0 && !lower_parts_supported(cx, receiver))) {
    return MIR_NONE;
  }
  uint32_t silent = MIR_NONE;
  if (!prepare_method(cx, receiver, data_ty, false, &silent)) return MIR_NONE;
  const MsName name = lower_fmt_name(cx, "vtable.close.%u", data_ty);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) return found;
  MirBuilder b;
  const MirValue block = lower_b_thunk_begin(cx, &b, name, MIR_PTR, MM_BORROW, MIR_VOID);
  (void)mir_b_call_rt(&b, lower_rt_extern(cx, "msrt_shield_enter", NULL, 0, MIR_VOID, false), NULL, 0);
  (void)mir_b_call1(&b, silent, block);
  (void)mir_b_call_rt(&b, lower_rt_extern(cx, "msrt_shield_exit", NULL, 0, MIR_VOID, false), NULL, 0);
  mir_b_free(&b, block);
  mir_b_ret(&b, mir_b_unit(&b));
  return lower_b_finish(&b);
}

#define HL_UNWIND_MAX_DEPTH 16u

typedef struct HlUnwindLeaf {
  uint8_t proj_len;
  uint8_t is_box;
  uint8_t is_whole_alt;
  uint8_t case_idx;
  HirProj projs[HL_UNWIND_MAX_DEPTH];
} HlUnwindLeaf;

struct HlUnwindPlan {
  uint8_t nleaves;
  HlUnwindLeaf leaves[64];
};

typedef struct HlMovePath {
  HirLocal root;
  uint8_t len;
  HirProj projs[HL_UNWIND_MAX_DEPTH];
} HlMovePath;

static MsTy hl_unwind_local_ct(const HirLowerCtx *hl, uint32_t idx) {
  const MsTy raw = (hl->stub->closer && idx == 0 && hl->receiver_ty != MS_TY_NONE)
                       ? hl->receiver_ty
                       : hl->hfn->locals.ptr[idx].ty;
  return raw != MS_TY_NONE
             ? ms_ty_subst(&hl->cx->program->types, raw, hl->subst->vars, hl->subst->args, hl->subst->count)
             : MS_TY_NONE;
}

static bool hl_proj_eq(HirProj a, HirProj b) { return a.kind == b.kind && a.idx == b.idx; }

static bool hl_norm_place_projs(const HirLowerCtx *hl, HirPlaceId pid, HirProj *out, uint8_t *len_out) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  MirTy cur = hl->local_tys[p.root];
  if (cur == MIR_NONE || cur == MIR_PTR) return false;
  uint32_t cur_case = UINT32_MAX;
  uint8_t len = 0;
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const HirProj pr = hl->hfn->projs.ptr[p.proj_at + k];
    const MirTyData *d = mir_ty_data(hl->cx->module, cur);
    if (d == NULL) return false;
    if (d->kind == MK_REF && cur_case == UINT32_MAX) {
      cur = d->elem;
      d = mir_ty_data(hl->cx->module, cur);
      if (d == NULL) return false;
    }
    if (d->is_opt && cur_case == UINT32_MAX && pr.kind != HP_CASE) {
      if (len + 2u > HL_UNWIND_MAX_DEPTH) return false;
      out[len++] = (HirProj){.kind = HP_CASE, .idx = MIR_OPT_SOME};
      out[len++] = (HirProj){.kind = HP_FIELD, .idx = 0};
      cur = d->elem;
      d = mir_ty_data(hl->cx->module, cur);
      if (d == NULL) return false;
    }
    if (pr.kind == HP_CASE) {
      if (len + 1u > HL_UNWIND_MAX_DEPTH) return false;
      out[len++] = pr;
      cur_case = pr.idx;
    } else if (pr.kind == HP_FIELD || pr.kind == HP_SET_FIELD) {
      if (len + 1u > HL_UNWIND_MAX_DEPTH) return false;
      const uint32_t fi = pr.kind == HP_SET_FIELD ? hl_member_field_index(hl->cx, cur, pr.idx) : pr.idx;
      out[len++] = (HirProj){.kind = HP_FIELD, .idx = fi};
      if (cur_case != UINT32_MAX) {
        if (d->kind != MK_ALTERNATIVE) return false;
        if (d->is_opt) {
          cur = d->elem;
        } else {
          const MirAltDef *alt = &hl->cx->module->alts.ptr[d->id];
          if (cur_case >= alt->ncases || fi >= alt->cases[cur_case].nfields) return false;
          cur = alt->cases[cur_case].fields[fi].ty;
        }
        cur_case = UINT32_MAX;
      } else if (d->kind == MK_TYPE && !hl->cx->module->type_defs.ptr[d->id].c_union) {
        const MirTypeDef *tdef = &hl->cx->module->type_defs.ptr[d->id];
        if (fi >= tdef->nfields) return false;
        cur = tdef->fields[fi].ty;
      } else {
        return false;
      }
    } else {
      return false;
    }
  }
  *len_out = len;
  return true;
}

static bool hl_is_whole_case_move(const HirLowerCtx *hl, HirPlaceId pid) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  if (p.proj_len < 2 || (p.proj_len % 2u) != 0) return false;
  MirTy step_ty = hl->local_tys[p.root];
  if (step_ty == MIR_NONE || step_ty == MIR_PTR) return false;
  for (uint32_t k = 0; k < p.proj_len; k += 2) {
    const HirProj cp = hl->hfn->projs.ptr[p.proj_at + k], fp = hl->hfn->projs.ptr[p.proj_at + k + 1];
    const MirTyData *sd = step_ty != MIR_NONE ? mir_ty_data(hl->cx->module, step_ty) : NULL;
    if (cp.kind != HP_CASE || fp.kind != HP_FIELD || sd == NULL || sd->kind != MK_ALTERNATIVE) return false;
    if (sd->is_opt) {
      step_ty = sd->elem;
    } else if (cp.idx < hl->cx->module->alts.ptr[sd->id].ncases &&
               !mir_owns(hl->cx->module->alts.ptr[sd->id].borrowed, cp.idx) &&
               hl->cx->module->alts.ptr[sd->id].cases[cp.idx].nfields == 1 && fp.idx == 0) {
      step_ty = hl->cx->module->alts.ptr[sd->id].cases[cp.idx].fields[0].ty;
    } else {
      return false;
    }
  }
  return true;
}

static bool hl_has_strict_desc_move(const HirProj *pfx, uint8_t plen, const HlMovePath *moves, uint32_t nmoves,
                                    HirLocal root) {
  for (uint32_t i = 0; i < nmoves; i++) {
    if (moves[i].root != root || moves[i].len <= plen) continue;
    bool match = true;
    for (uint8_t k = 0; k < plen; k++) {
      if (!hl_proj_eq(moves[i].projs[k], pfx[k])) { match = false; break; }
    }
    if (match) return true;
  }
  return false;
}

static bool hl_plan_push_leaf(HlUnwindPlan *plan, const HirProj *pfx, uint8_t plen, bool is_box, bool is_whole_alt,
                              uint8_t case_idx) {
  if (plan->nleaves >= 64) return false;
  HlUnwindLeaf *lf = &plan->leaves[plan->nleaves++];
  lf->proj_len = plen;
  lf->is_box = is_box ? 1u : 0u;
  lf->is_whole_alt = is_whole_alt ? 1u : 0u;
  lf->case_idx = case_idx;
  for (uint8_t k = 0; k < plen; k++) lf->projs[k] = pfx[k];
  return true;
}

static bool hl_collect_unwind_leaves(HirLowerCtx *hl, uint32_t idx, MsTy ct, MirTy mty, HirProj *pfx, uint8_t plen,
                                     const HlMovePath *moves, uint32_t nmoves, HlUnwindPlan *plan) {
  const MirTyData *d = mty != MIR_NONE ? mir_ty_data(hl->cx->module, mty) : NULL;
  if (d == NULL) return true;
  const bool has_desc = hl_has_strict_desc_move(pfx, plen, moves, nmoves, idx);
  if (has_desc && d->kind == MK_TYPE) {
    const MirTypeDef tdef = hl->cx->module->type_defs.ptr[d->id];
    const MsDef *def = ct != MS_TY_NONE ? ms_check_def_of(hl->cx->program, ct) : NULL;
    if (tdef.c_union || def == NULL || plen + 1u > HL_UNWIND_MAX_DEPTH) return false;
    if (ms_check_closeable(hl->cx->program, ct) && !(plen == 0 && hl->stub->closer && idx == 0)) return false;
    for (uint32_t fi = 0; fi < tdef.nfields && fi < def->fields.len; fi++) {
      const MirTy fty = tdef.fields[fi].ty;
      if (tdef.fields[fi].borrowed && mir_ty_data(hl->cx->module, fty)->kind != MK_IFACE) continue;
      pfx[plen] = (HirProj){.kind = HP_FIELD, .idx = fi};
      const MsTy fct = tdef.fields[fi].borrowed ? MS_TY_NONE : ms_check_part_type(hl->cx->program, ct, def, def->fields.ptr[fi].ty);
      if (!hl_collect_unwind_leaves(hl, idx, fct, fty, pfx, (uint8_t)(plen + 1u), moves, nmoves, plan)) {
        return false;
      }
    }
    return true;
  }
  if (has_desc && d->kind == MK_ALTERNATIVE) {
    if (plen + 2u > HL_UNWIND_MAX_DEPTH) return false;
    if (d->is_opt) {
      const MsTy inner_ct = ct != MS_TY_NONE ? ms_ty_unwrap_nullable(&hl->cx->program->types, ct) : MS_TY_NONE;
      pfx[plen] = (HirProj){.kind = HP_CASE, .idx = MIR_OPT_SOME};
      pfx[plen + 1u] = (HirProj){.kind = HP_FIELD, .idx = 0};
      if (!hl_collect_unwind_leaves(hl, idx, inner_ct, d->elem, pfx, (uint8_t)(plen + 2u), moves, nmoves, plan)) {
        return false;
      }
      if (mir_ty_opt_boxed(hl->cx->module, d->elem)) {
        if (!hl_plan_push_leaf(plan, pfx, (uint8_t)(plen + 1u), true, false, MIR_OPT_SOME)) return false;
      }
      return true;
    }
    const MirAltDef alt = hl->cx->module->alts.ptr[d->id];
    const MsDef *def = ct != MS_TY_NONE ? ms_check_def_of(hl->cx->program, ct) : NULL;
    if (def == NULL) return false;
    for (uint32_t ci = 0; ci < alt.ncases && ci < def->cases.len; ci++) {
      if (alt.cases[ci].nfields == 0) continue;
      pfx[plen] = (HirProj){.kind = HP_CASE, .idx = ci};
      if (hl_has_strict_desc_move(pfx, (uint8_t)(plen + 1u), moves, nmoves, idx)) {
        if (!mir_owns(alt.borrowed, ci)) {
          for (uint32_t fi = 0; fi < alt.cases[ci].nfields && fi < def->cases.ptr[ci].fields.len; fi++) {
            const MirTy fty = alt.cases[ci].fields[fi].ty;
            if (alt.cases[ci].fields[fi].borrowed && mir_ty_data(hl->cx->module, fty)->kind != MK_IFACE) continue;
            pfx[plen + 1u] = (HirProj){.kind = HP_FIELD, .idx = fi};
            const MsTy fct = alt.cases[ci].fields[fi].borrowed
                                 ? MS_TY_NONE
                                 : ms_check_part_type(hl->cx->program, ct, def, def->cases.ptr[ci].fields.ptr[fi].ty);
            if (!hl_collect_unwind_leaves(hl, idx, fct, fty, pfx, (uint8_t)(plen + 2u), moves, nmoves, plan)) {
              return false;
            }
          }
        }
        if (!hl_plan_push_leaf(plan, pfx, (uint8_t)(plen + 1u), true, false, (uint8_t)ci)) return false;
      } else {
        if (!hl_plan_push_leaf(plan, pfx, (uint8_t)(plen + 1u), false, true, (uint8_t)ci)) return false;
      }
    }
    return true;
  }
  const bool is_res = ct != MS_TY_NONE && ms_check_holds_resource(hl->cx->program, ct);
  const uint32_t cl = is_res ? lower_resource_closer(hl->cx, ct, mty) : MIR_NONE;
  const bool is_drop = !is_res && mir_needs_drop(hl->cx->module, mty);
  if (cl == MIR_NONE && !is_drop) return true;
  return hl_plan_push_leaf(plan, pfx, plen, false, false, 0);
}

static void hl_record_partial_move_op(const HirLowerCtx *hl, HirOperand op, uint8_t *has_move, HlMovePath **paths,
                                      uint32_t *npaths, uint32_t *cap) {
  const HirFunc *hfn = hl->hfn;
  if (op.mode != HIR_MOVE || op.place >= hfn->places.len) return;
  const HirPlace p = hfn->places.ptr[op.place];
  if (p.proj_len == 0 || hl_is_whole_case_move(hl, op.place)) return;
  HirProj norm[HL_UNWIND_MAX_DEPTH];
  uint8_t nlen = 0;
  if (!hl_norm_place_projs(hl, op.place, norm, &nlen) || nlen == 0) return;
  has_move[p.root] = 1;
  for (uint32_t i = 0; i < *npaths; i++) {
    if ((*paths)[i].root != p.root || (*paths)[i].len != nlen) continue;
    bool same = true;
    for (uint8_t k = 0; k < nlen; k++) {
      if (!hl_proj_eq((*paths)[i].projs[k], norm[k])) { same = false; break; }
    }
    if (same) return;
  }
  if (*npaths == *cap) {
    const uint32_t ncap = *cap == 0 ? 16u : *cap * 2u;
    HlMovePath *np = ms_alloc(ncap * sizeof *np);
    if (*npaths > 0) __builtin_memcpy(np, *paths, *npaths * sizeof *np);
    ms_free(*paths);
    *paths = np;
    *cap = ncap;
  }
  HlMovePath *dst = &(*paths)[(*npaths)++];
  dst->root = p.root;
  dst->len = nlen;
  for (uint8_t k = 0; k < nlen; k++) dst->projs[k] = norm[k];
}

/* Allocates a per-leaf 64-bit liveness bitmask for record/alternative locals
 * that have partial moves (including nested fields and Closeable.close() self),
 * so unwinding closes/drops only still-live subvalues and releases live boxes. */
void hl_res_field_mask_init(HirLowerCtx *hl) {
  const HirFunc *hfn = hl->hfn;
  const uint32_t nlocals = (uint32_t)hfn->locals.len;
  uint8_t *has_move = ms_alloc_zeroed(nlocals + 1);
  HlMovePath *paths = NULL;
  uint32_t npaths = 0, cap = 0;
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN) continue;
      hl_record_partial_move_op(hl, s.rvalue.a, has_move, &paths, &npaths, &cap);
      hl_record_partial_move_op(hl, s.rvalue.b, has_move, &paths, &npaths, &cap);
      for (uint32_t ai = 0; ai < s.rvalue.nargs; ai++) {
        hl_record_partial_move_op(hl, s.rvalue.args[ai], has_move, &paths, &npaths, &cap);
      }
    }
    const HirTerm t = bb->term;
    if (t.kind == HT_CALL) {
      for (uint32_t ai = 0; ai < t.nargs; ai++) {
        hl_record_partial_move_op(hl, t.args[ai], has_move, &paths, &npaths, &cap);
      }
    } else if (t.kind == HT_RETURN) {
      hl_record_partial_move_op(hl, t.value, has_move, &paths, &npaths, &cap);
    }
  }
  for (uint32_t i = 0; i < nlocals; i++) {
    if (has_move[i] == 0 || hl->res_live[i] == MIR_NONE || hl->slots[i] == MIR_NONE) continue;
    const MsTy ct = hl_unwind_local_ct(hl, i);
    if (ct == MS_TY_NONE) continue;
    HlUnwindPlan tmp = {0};
    HirProj pfx[HL_UNWIND_MAX_DEPTH];
    if (!hl_collect_unwind_leaves(hl, i, ct, hl->local_tys[i], pfx, 0, paths, npaths, &tmp) || tmp.nleaves == 0) {
      continue;
    }
    HlUnwindPlan *plan = MS_ARENA_NEW(hl->scratch, HlUnwindPlan);
    *plan = tmp;
    hl->res_field_plans[i] = plan;
    hl->res_field_mask[i] = mir_b_slot(hl->b, MIR_UINT64);
    const uint64_t all_bits = plan->nleaves == 64 ? ~UINT64_C(0) : (UINT64_C(1) << plan->nleaves) - 1u;
    mir_b_store(hl->b, hl->res_field_mask[i],
                mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)(i < hfn->nparams ? all_bits : 0u)), MIR_UINT64));
  }
  ms_free(paths);
  ms_free(has_move);
}

static uint64_t hl_plan_prefix_bits(const HlUnwindPlan *plan, const HirProj *pfx, uint8_t plen) {
  uint64_t bits = 0;
  for (uint8_t li = 0; li < plan->nleaves; li++) {
    const HlUnwindLeaf *lf = &plan->leaves[li];
    if (lf->proj_len < plen) continue;
    bool match = true;
    for (uint8_t k = 0; k < plen; k++) {
      if (!hl_proj_eq(lf->projs[k], pfx[k])) { match = false; break; }
    }
    if (match) bits |= UINT64_C(1) << li;
  }
  return bits;
}

static int hl_plan_find_leaf(const HlUnwindPlan *plan, const HirProj *pfx, uint8_t plen, bool is_box,
                             bool is_whole_alt) {
  for (uint8_t li = 0; li < plan->nleaves; li++) {
    const HlUnwindLeaf *lf = &plan->leaves[li];
    if (lf->proj_len != plen || (lf->is_box != 0) != is_box || (lf->is_whole_alt != 0) != is_whole_alt) continue;
    bool match = true;
    for (uint8_t k = 0; k < plen; k++) {
      if (!hl_proj_eq(lf->projs[k], pfx[k])) { match = false; break; }
    }
    if (match) return (int)li;
  }
  return -1;
}

void hl_res_field_mask_update(HirLowerCtx *hl, HirPlaceId pid, bool live) {
  if (hl->res_field_mask == NULL || hl->res_field_plans == NULL || pid >= hl->hfn->places.len) return;
  const HirPlace p = hl->hfn->places.ptr[pid];
  const MirValue slot = hl->res_field_mask[p.root];
  const HlUnwindPlan *plan = hl->res_field_plans[p.root];
  if (slot == MIR_NONE || plan == NULL) return;
  const uint64_t all_bits = plan->nleaves == 64 ? ~UINT64_C(0) : (UINT64_C(1) << plan->nleaves) - 1u;
  if (p.proj_len == 0) {
    mir_b_store(hl->b, slot, mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)(live ? all_bits : 0u)), MIR_UINT64));
    return;
  }
  HirProj norm[HL_UNWIND_MAX_DEPTH];
  uint8_t nlen = 0;
  if (!hl_norm_place_projs(hl, pid, norm, &nlen)) return;
  const uint64_t bits = hl_plan_prefix_bits(plan, norm, nlen);
  if (bits == 0) return;
  const MirValue cur = mir_b_load(hl->b, slot, MIR_UINT64);
  const MirValue mask = mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)(live ? bits : ~bits)), MIR_UINT64);
  mir_b_store(hl->b, slot, mir_b_emit2(hl->b, live ? MOP_Or : MOP_And, cur, mask, mir_imm_none(), MIR_UINT64));
}

static MirBlock hl_unwind_bit_begin(HirLowerCtx *hl, uint32_t idx, uint8_t bit_idx) {
  const bool cold = mir_b_func(hl->b)->blocks.ptr[hl->b->cur].cold;
  const uint64_t bit = UINT64_C(1) << bit_idx;
  const MirValue cur = mir_b_load(hl->b, hl->res_field_mask[idx], MIR_UINT64);
  const MirValue masked =
      mir_b_emit2(hl->b, MOP_And, cur, mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)bit), MIR_UINT64),
                  mir_imm_none(), MIR_UINT64);
  const MirValue live = mir_b_icmp(hl->b, MCC_NE, masked, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT64));
  const MirBlock run = mir_b_new_block(hl->b), skip = mir_b_new_block(hl->b);
  if (cold) {
    mir_b_func(hl->b)->blocks.ptr[run].cold = true;
    mir_b_func(hl->b)->blocks.ptr[skip].cold = true;
  }
  mir_b_cond_enter(hl->b, live, run, skip);
  const MirValue cleared =
      mir_b_emit2(hl->b, MOP_And, cur, mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)~bit), MIR_UINT64),
                  mir_imm_none(), MIR_UINT64);
  mir_b_store(hl->b, hl->res_field_mask[idx], cleared);
  return skip;
}

static void hl_emit_unwind_leaf_action(HirLowerCtx *hl, MsTy ct, MirTy mty, MirValue addr) {
  const bool is_res = ct != MS_TY_NONE && ms_check_holds_resource(hl->cx->program, ct);
  const uint32_t cl = is_res ? lower_resource_closer(hl->cx, ct, mty) : MIR_NONE;
  if (cl != MIR_NONE) {
    hl_call_void_rt(hl, "msrt_shield_enter");
    (void)mir_b_call1(hl->b, cl, addr);
    hl_call_void_rt(hl, "msrt_shield_exit");
  } else if (mir_needs_drop(hl->cx->module, mty)) {
    mir_b_drop(hl->b, mir_b_take(hl->b, addr, mty));
  }
}

static void hl_emit_unwind_node(HirLowerCtx *hl, uint32_t idx, const HlUnwindPlan *plan, MsTy ct, MirTy mty,
                                MirValue addr, HirProj *pfx, uint8_t plen) {
  if (hl_plan_prefix_bits(plan, pfx, plen) == 0) return;
  const int exact = hl_plan_find_leaf(plan, pfx, plen, false, false);
  if (exact >= 0) {
    const MirBlock skip = hl_unwind_bit_begin(hl, idx, (uint8_t)exact);
    hl_emit_unwind_leaf_action(hl, ct, mty, addr);
    mir_b_jmp(hl->b, skip);
    mir_b_enter(hl->b, skip);
    return;
  }
  const MirTyData *d = mty != MIR_NONE ? mir_ty_data(hl->cx->module, mty) : NULL;
  if (d == NULL) return;
  const bool cold = mir_b_func(hl->b)->blocks.ptr[hl->b->cur].cold;
  if (d->kind == MK_TYPE) {
    const MirTypeDef tdef = hl->cx->module->type_defs.ptr[d->id];
    const MsDef *def = ct != MS_TY_NONE ? ms_check_def_of(hl->cx->program, ct) : NULL;
    if (def == NULL) return;
    for (uint32_t f = tdef.nfields; f > 0; f--) {
      const uint32_t fi = f - 1u;
      if (fi >= def->fields.len) continue;
      pfx[plen] = (HirProj){.kind = HP_FIELD, .idx = fi};
      if (hl_plan_prefix_bits(plan, pfx, (uint8_t)(plen + 1u)) == 0) continue;
      const MsTy fct = tdef.fields[fi].borrowed ? MS_TY_NONE : ms_check_part_type(hl->cx->program, ct, def, def->fields.ptr[fi].ty);
      const MirValue fp = mir_b_ptr_field(hl->b, addr, d->id, fi);
      hl_emit_unwind_node(hl, idx, plan, fct, tdef.fields[fi].ty, fp, pfx, (uint8_t)(plen + 1u));
    }
    return;
  }
  if (d->kind == MK_ALTERNATIVE) {
    const MirValue v = mir_b_load(hl->b, addr, mty);
    if (d->is_opt) {
      const MirBlock some_b = mir_b_new_block(hl->b), after_b = mir_b_new_block(hl->b);
      if (cold) {
        mir_b_func(hl->b)->blocks.ptr[some_b].cold = true;
        mir_b_func(hl->b)->blocks.ptr[after_b].cold = true;
      }
      mir_b_cond_enter(hl->b, mir_b_opt_is_some(hl->b, v), some_b, after_b);
      const MirValue ep =
          mir_b_emit1(hl->b, MOP_PtrField, addr, mir_imm_altfield(mir_b_opt_alt(hl->b, mty), MIR_OPT_SOME, 0), MIR_PTR);
      const MsTy inner_ct = ct != MS_TY_NONE ? ms_ty_unwrap_nullable(&hl->cx->program->types, ct) : MS_TY_NONE;
      pfx[plen] = (HirProj){.kind = HP_CASE, .idx = MIR_OPT_SOME};
      pfx[plen + 1u] = (HirProj){.kind = HP_FIELD, .idx = 0};
      hl_emit_unwind_node(hl, idx, plan, inner_ct, d->elem, ep, pfx, (uint8_t)(plen + 2u));
      const int box_i = hl_plan_find_leaf(plan, pfx, (uint8_t)(plen + 1u), true, false);
      if (box_i >= 0) {
        const MirBlock skip = hl_unwind_bit_begin(hl, idx, (uint8_t)box_i);
        mir_b_alt_release(hl->b, v, d->id, MIR_OPT_SOME, UINT32_MAX);
        mir_b_jmp(hl->b, skip);
        mir_b_enter(hl->b, skip);
      }
      mir_b_jmp(hl->b, after_b);
      mir_b_enter(hl->b, after_b);
      return;
    }
    const MirAltDef alt = hl->cx->module->alts.ptr[d->id];
    const MsDef *def = ct != MS_TY_NONE ? ms_check_def_of(hl->cx->program, ct) : NULL;
    if (def == NULL) return;
    const MirValue tag = mir_b_alt_tag(hl->b, v);
    const MirBlock done_b = mir_b_new_block(hl->b);
    if (cold) mir_b_func(hl->b)->blocks.ptr[done_b].cold = true;
    for (uint32_t ci = 0; ci < alt.ncases && ci < def->cases.len; ci++) {
      pfx[plen] = (HirProj){.kind = HP_CASE, .idx = ci};
      if (hl_plan_prefix_bits(plan, pfx, (uint8_t)(plen + 1u)) == 0) continue;
      const MirBlock case_b = mir_b_new_block(hl->b), next_b = mir_b_new_block(hl->b);
      if (cold) {
        mir_b_func(hl->b)->blocks.ptr[case_b].cold = true;
        mir_b_func(hl->b)->blocks.ptr[next_b].cold = true;
      }
      mir_b_cond_enter(hl->b, mir_b_icmp(hl->b, MCC_EQ, tag, mir_b_iconst(hl->b, (int64_t)ci)), case_b, next_b);
      const int whole_i = hl_plan_find_leaf(plan, pfx, (uint8_t)(plen + 1u), false, true);
      if (whole_i >= 0) {
        const MirBlock skip = hl_unwind_bit_begin(hl, idx, (uint8_t)whole_i);
        hl_emit_unwind_leaf_action(hl, ct, mty, addr);
        mir_b_jmp(hl->b, skip);
        mir_b_enter(hl->b, skip);
      } else {
        for (uint32_t f = alt.cases[ci].nfields; f > 0; f--) {
          const uint32_t fi = f - 1u;
          if (fi >= def->cases.ptr[ci].fields.len) continue;
          pfx[plen + 1u] = (HirProj){.kind = HP_FIELD, .idx = fi};
          if (hl_plan_prefix_bits(plan, pfx, (uint8_t)(plen + 2u)) == 0) continue;
          const MsTy fct = alt.cases[ci].fields[fi].borrowed
                               ? MS_TY_NONE
                               : ms_check_part_type(hl->cx->program, ct, def, def->cases.ptr[ci].fields.ptr[fi].ty);
          const MirValue fp = mir_b_emit1(hl->b, MOP_PtrField, addr, mir_imm_altfield(d->id, ci, fi), MIR_PTR);
          hl_emit_unwind_node(hl, idx, plan, fct, alt.cases[ci].fields[fi].ty, fp, pfx, (uint8_t)(plen + 2u));
        }
        const int box_i = hl_plan_find_leaf(plan, pfx, (uint8_t)(plen + 1u), true, false);
        if (box_i >= 0) {
          const MirBlock skip = hl_unwind_bit_begin(hl, idx, (uint8_t)box_i);
          mir_b_alt_release(hl->b, v, d->id, ci, UINT32_MAX);
          mir_b_jmp(hl->b, skip);
          mir_b_enter(hl->b, skip);
        }
      }
      mir_b_jmp(hl->b, done_b);
      mir_b_enter(hl->b, next_b);
    }
    mir_b_jmp(hl->b, done_b);
    mir_b_enter(hl->b, done_b);
  }
}

bool hl_emit_res_field_unwind(HirLowerCtx *hl, uint32_t idx) {
  if (hl->res_field_mask == NULL || hl->res_field_plans == NULL || hl->res_field_mask[idx] == MIR_NONE ||
      hl->res_field_plans[idx] == NULL) {
    return false;
  }
  const MsTy ct = hl_unwind_local_ct(hl, idx);
  if (ct == MS_TY_NONE) return false;
  const bool cold = mir_b_func(hl->b)->blocks.ptr[hl->b->cur].cold;
  const MirValue cur = mir_b_load(hl->b, hl->res_field_mask[idx], MIR_UINT64);
  const MirValue any = mir_b_icmp(hl->b, MCC_NE, cur, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT64));
  const MirBlock run = mir_b_new_block(hl->b), skip = mir_b_new_block(hl->b);
  if (cold) {
    mir_b_func(hl->b)->blocks.ptr[run].cold = true;
    mir_b_func(hl->b)->blocks.ptr[skip].cold = true;
  }
  mir_b_cond_enter(hl->b, any, run, skip);
  HirProj pfx[HL_UNWIND_MAX_DEPTH];
  hl_emit_unwind_node(hl, idx, hl->res_field_plans[idx], ct, hl->local_tys[idx], hl->slots[idx], pfx, 0);
  mir_b_store(hl->b, hl->res_field_mask[idx], mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT64));
  mir_b_store(hl->b, hl->res_live[idx], mir_b_bconst(hl->b, false));
  mir_b_jmp(hl->b, skip);
  mir_b_enter(hl->b, skip);
  return true;
}
