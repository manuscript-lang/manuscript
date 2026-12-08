/* compiler/lower/lower_parts.c: the close of a holder. A type with no close of its own closes the resources it
 * holds: its fields last declared first, the payload of a nullable, the elements of a list last first. The
 * helper `fn(move holder)` takes each part out of the holder, closes it with its own close (or its own helper),
 * and drops the rest; a part whose close fails faults, since the holder has nowhere to return the error. */
#include "compiler/check/properties.h"
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/own/own.h"

enum { MAX_PARTS = 32, OK_CASE = 0, ERROR_CASE = 1 };

typedef struct Part {
  MirValue value;
  uint32_t close;
} Part;

static bool is_one_of(const MsCheckProgram *program, MsTy ty, MsBuiltin builtin) {
  return ms_ty_is(&program->types, ty, builtin) && ms_ty_arg_count(&program->types, ty) == 1;
}

/* Whether the own close of `ty` takes the value and leaves nothing to write back. */
static bool closes_by_value(MsCheckProgram *program, MsTy ty) {
  MsCloser closer;
  return ms_check_closeable(program, ty) && ms_own_closer_of(program, ty, &closer) &&
         (closer.flags & MS_CLOSER_CONSUMES) != 0 && (closer.flags & MS_CLOSER_WRITES_BACK) == 0;
}

static bool is_result(const MsCheckProgram *program, MsTy ty) {
  return ms_ty_is(&program->types, ty, MS_BUILTIN_Result) && ms_ty_arg_count(&program->types, ty) == 2;
}

static bool is_map(const MsCheckProgram *program, MsTy ty) {
  return ms_ty_is(&program->types, ty, MS_BUILTIN_Map) && ms_ty_arg_count(&program->types, ty) == 2;
}

/* Whether every resource `ty` holds closes by a helper this file can build. Types being checked count as
 * supported: a holder that holds itself is decided by its other parts. */
static bool supported(MsCheckProgram *program, MsTy ty, MsTyList *seen) {
  if (!ms_check_holds_resource(program, ty)) {
    return true;
  }
  if (ms_check_closeable(program, ty)) {
    return closes_by_value(program, ty);
  }
  for (size_t index = 0; index < seen->len; index++) {
    if (seen->ptr[index] == ty) {
      return true;
    }
  }
  ms_ty_list_push(seen, ty);
  if (is_one_of(program, ty, MS_BUILTIN_Nullable) || is_one_of(program, ty, MS_BUILTIN_List)) {
    return supported(program, ms_ty_args(&program->types, ty)[0], seen);
  }
  if (is_result(program, ty)) {
    const MsTy *args = ms_ty_args(&program->types, ty);
    return supported(program, args[1], seen) && supported(program, args[0], seen);
  }
  if (is_map(program, ty)) {
    const MsTy *args = ms_ty_args(&program->types, ty);
    return !ms_check_holds_resource(program, args[0]) && supported(program, args[1], seen);
  }
  const MsDef *def = ms_check_def_of(program, ty);
  if (def != NULL && ms_ty_kind(&program->types, ty) == MS_TY_ALTERNATIVE) {
    for (size_t kase = 0; kase < def->cases.len; kase++) {
      if (def->cases.ptr[kase].fields.len >= MAX_PARTS) {
        return false;
      }
      for (size_t field = 0; field < def->cases.ptr[kase].fields.len; field++) {
        if (!supported(program, ms_check_part_type(program, ty, def, def->cases.ptr[kase].fields.ptr[field].ty), seen)) {
          return false;
        }
      }
    }
    return true;
  }
  if (def == NULL || ms_ty_kind(&program->types, ty) != MS_TY_TYPE || def->fields.len >= MAX_PARTS) {
    return false;
  }
  for (size_t index = 0; index < def->fields.len; index++) {
    if (!supported(program, ms_check_part_type(program, ty, def, def->fields.ptr[index].ty), seen)) {
      return false;
    }
  }
  return true;
}

bool lower_parts_supported(Lower *cx, MsTy ty) {
  MsTyList seen = {0};
  const bool ok = supported(cx->program, ty, &seen);
  ms_ty_list_free(&seen);
  return ok;
}

static uint32_t helper_for(Lower *cx, MsTy ty);

/* The function that closes a value of `ty` taken out of its holder, or MIR_NONE when it holds no resource. */
static uint32_t part_close(Lower *cx, MsTy ty) {
  if (!ms_check_holds_resource(cx->program, ty)) {
    return MIR_NONE;
  }
  if (ms_ty_kind(&cx->program->types, ty) == MS_TY_CONTRACT) {
    return lower_close_iface(cx, ty);
  }
  return ms_check_closeable(cx->program, ty) ? lower_named_method(cx, ty, MS_HOOK_CLOSE) : helper_for(cx, ty);
}

uint32_t lower_part_close(Lower *cx, MsTy ty) {
  return lower_parts_supported(cx, ty) || ms_check_closeable(cx->program, ty) ? part_close(cx, ty) : MIR_NONE;
}

/* Closes the taken parts in order; a failed close faults once every part is closed. Ends the function. */
static void close_taken(MirBuilder *b, const Part *parts, uint32_t count) {
  MirValue results[MAX_PARTS];
  for (uint32_t index = 0; index < count; index++) {
    results[index] = mir_b_call1(b, parts[index].close, parts[index].value);
  }
  for (uint32_t index = 0; index < count; index++) {
    lower_close_check(b, results[index]);
  }
  mir_b_ret(b, mir_b_unit(b));
}

static void emit_record(Lower *cx, MirBuilder *b, MirValue holder, MsTy ty, MirTy mt) {
  const MsDef *def = ms_check_def_of(cx->program, ty);
  const uint32_t type = mir_ty_data(cx->module, mt)->id;
  const uint32_t nfields = cx->module->type_defs.ptr[type].nfields;
  const uint32_t nwords = (nfields + 31u) / 32u;
  uint32_t inline_word = 0;
  uint32_t *words = nwords <= 1 ? &inline_word : MS_ARENA_NEW_ARRAY(&cx->module->arena, uint32_t, nwords);
  Part parts[MAX_PARTS];
  uint32_t count = 0;
  bool any_masked = false;
  for (size_t index = def->fields.len; index > 0; index--) {
    const MsTy field = ms_check_part_type(cx->program, ty, def, def->fields.ptr[index - 1].ty);
    const uint32_t close = part_close(cx, field);
    if (close == MIR_NONE) {
      continue;
    }
    const uint32_t fi = (uint32_t)(index - 1);
    const MirTy fty = cx->module->type_defs.ptr[type].fields[fi].ty;
    MirValue value = mir_b_type_get(b, holder, type, fi, fty);
    if (mir_needs_drop(cx->module, fty)) {
      value = mir_b_move_out(b, value, fty);
      words[fi / 32u] |= UINT32_C(1) << (fi % 32u);
      any_masked = true;
    }
    parts[count++] = (Part){value, close};
  }
  if (any_masked) {
    const MirImm mask = mir_type_mask_make(cx->module, type, words, nwords);
    (void)mir_b_emit1(b, MOP_TypeRelease, holder, mask, MIR_NONE);
  } else {
    mir_b_drop_if_owned(b, holder);
  }
  close_taken(b, parts, count);
}

/* A user alternative closes the fields of the case it holds, last declared first. */
static void emit_alt(Lower *cx, MirBuilder *b, MirValue holder, MsTy ty) {
  const MsDef *def = ms_check_def_of(cx->program, ty);
  const uint32_t alt = mir_ty_data(cx->module, mir_b_ty(b, holder))->id;
  const MirValue tag = mir_b_alt_tag(b, holder);
  for (uint32_t kase = 0; kase < def->cases.len; kase++) {
    const MirBlock yes = mir_b_new_block(b);
    const MirBlock no = mir_b_new_block(b);
    mir_b_cond_enter(b, mir_b_icmp(b, MCC_EQ, tag, mir_b_iconst(b, kase)), yes, no);
    const MirCaseDef *mir_case = &cx->module->alts.ptr[alt].cases[kase];
    Part parts[MAX_PARTS];
    uint32_t count = 0, mask = 0;
    for (size_t field = def->cases.ptr[kase].fields.len; field > 0; field--) {
      const MsTy part = ms_check_part_type(cx->program, ty, def, def->cases.ptr[kase].fields.ptr[field - 1].ty);
      const uint32_t close = part_close(cx, part);
      if (close == MIR_NONE) {
        continue;
      }
      const MirTy fty = mir_case->fields[field - 1].ty;
      const bool owns = mir_needs_drop(cx->module, fty);
      const MirValue value = mir_b_alt_load_or_take(b, holder, alt, kase, (uint32_t)field - 1, fty, owns);
      mask |= owns ? 1u << (field - 1) : 0;
      parts[count++] = (Part){value, close};
    }
    if (mask != 0) {
      mir_b_alt_release(b, holder, alt, kase, mask);
    } else {
      mir_b_drop_if_owned(b, holder);
    }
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
  const MirValue value = mir_b_opt_unbox(b, holder, payload);
  const Part part = {value, part_close(cx, inner)};
  close_taken(b, &part, 1);
}

/* The elements close last first; the list shrinks past each one as it is taken, so that an unwind during a
 * close frees only the elements still in it. */
static void emit_list(Lower *cx, MirBuilder *b, MirValue holder, MsTy elem) {
  const MirTy list = mir_b_ty(b, holder);
  const MirTy elem_ty = mir_ty_data(cx->module, list)->elem;
  const uint32_t close = part_close(cx, elem);
  const MirVar rest = mir_b_declare_var(b, list, MM_MOVE);
  mir_b_def_var(b, rest, holder);
  const MirBlock header = mir_b_new_block(b);
  const MirBlock body = mir_b_new_block(b);
  const MirBlock exit = mir_b_new_block(b);
  mir_b_jmp(b, header);
  mir_b_switch_to(b, header);
  MirValue current = mir_b_use_var(b, rest);
  const MirValue length = mir_b_list_len(b, current);
  mir_b_cond(b, mir_b_icmp(b, MCC_GT, length, mir_b_iconst(b, 0)), body, exit);
  mir_b_seal_block(b, exit);
  mir_b_enter(b, body);
  current = mir_b_use_var(b, rest);
  const MirValue count = mir_b_list_len(b, current);
  const MirValue last = mir_b_binop(b, MOP_ISub, count, mir_b_iconst(b, 1));
  const MirValue item = mir_b_emit2(b, MOP_ListTake, current, last, mir_imm_none(), elem_ty);
  mir_b_def_var(b, rest, mir_b_emit1(b, MOP_ListDropLast, current, mir_imm_int(1), list));
  lower_close_check(b, mir_b_call1(b, close, item));
  mir_b_jmp(b, header);
  mir_b_seal_block(b, header);
  mir_b_switch_to(b, exit);
  const MirValue left = mir_b_use_var(b, rest);
  (void)mir_b_emit2(b, MOP_ListRelease, left, mir_b_iconst(b, 0), mir_imm_none(), MIR_NONE);
  mir_b_ret(b, mir_b_unit(b));
}

/* Takes the payload of case `kase` out of the Result `holder` and closes it; ends the function. A case that holds no
 * resource only drops the holder. */
static void emit_result_case(Lower *cx, MirBuilder *b, MirValue holder, uint32_t alt, uint32_t kase, MsTy ty) {
  if (!ms_check_holds_resource(cx->program, ty)) {
    mir_b_drop_if_owned(b, holder);
    mir_b_ret(b, mir_b_unit(b));
    return;
  }
  const MirTy payload = cx->module->alts.ptr[alt].cases[kase].fields[0].ty;
  const bool owns = mir_needs_drop(cx->module, payload);
  const MirValue value = mir_b_alt_load_or_take(b, holder, alt, kase, 0, payload, owns);
  if (owns) {
    mir_b_alt_release(b, holder, alt, kase, 1);
  } else {
    mir_b_drop_if_owned(b, holder); /* the payload holds nothing on the heap: it is its own copy, and the holder's shell goes now */
  }
  const Part part = {value, part_close(cx, ty)};
  close_taken(b, &part, 1);
}

/* A Result closes the payload of the case it holds, when that payload holds a resource. */
static void emit_result(Lower *cx, MirBuilder *b, MirValue holder, MsTy ok_ty, MsTy error_ty) {
  const uint32_t alt = mir_ty_data(cx->module, mir_b_ty(b, holder))->id;
  const MirValue tag = mir_b_alt_tag(b, holder);
  const MirBlock yes = mir_b_new_block(b);
  const MirBlock no = mir_b_new_block(b);
  mir_b_cond_seal(b, mir_b_icmp(b, MCC_EQ, tag, mir_b_iconst(b, OK_CASE)), yes, no);
  mir_b_switch_to(b, no);
  emit_result_case(cx, b, holder, alt, ERROR_CASE, error_ty);
  mir_b_switch_to(b, yes);
  emit_result_case(cx, b, holder, alt, OK_CASE, ok_ty);
}

/* The values of a map close last slot first; the map and its keys are freed once the values are gone. */
static void emit_map(Lower *cx, MirBuilder *b, MirValue holder, MsTy value_ty) {
  const MirTy map = mir_b_ty(b, holder);
  const MirTy key_ty = mir_ty_data(cx->module, map)->args[0];
  const MirTy val_ty = mir_ty_data(cx->module, map)->args[1];
  const uint32_t close = part_close(cx, value_ty);
  const MirParam on_map = {map, (uint8_t)MM_BORROW}, ptr = {MIR_PTR, (uint8_t)MM_BORROW}, num = {MIR_INT, (uint8_t)MM_BORROW};
  const MirParam entry_params[] = {on_map, ptr, ptr, num, ptr, ptr};
  const uint32_t count_fn = lower_rt_extern(cx, "msrt_map_slot_count", &on_map, 1, MIR_INT, false);
  const uint32_t entry_fn = lower_rt_extern(cx, "msrt_map_entry_ptrs", entry_params, 6, MIR_BOOL, false);
  const uint32_t drop_fn = lower_rt_extern(cx, "msrt_map_drop", entry_params, 3, MIR_VOID, false);
  const MirValue kd = mir_b_type_desc(b, key_ty);
  const MirValue vd = mir_b_type_desc(b, val_ty);
  const MirValue kp = mir_b_slot(b, MIR_PTR);
  const MirValue vp = mir_b_slot(b, MIR_PTR);
  const MirVar index = mir_b_declare_var(b, MIR_INT, MM_BORROW);
  mir_b_def_var(b, index, mir_b_call_rt1(b, count_fn, holder));
  const MirBlock header = mir_b_new_block(b), probe = mir_b_new_block(b);
  const MirBlock body = mir_b_new_block(b), exit = mir_b_new_block(b);
  mir_b_jmp(b, header);
  mir_b_switch_to(b, header);
  const MirValue more = mir_b_icmp(b, MCC_GT, mir_b_use_var(b, index), mir_b_iconst(b, 0));
  mir_b_cond(b, more, probe, exit);
  mir_b_enter(b, probe);
  const MirValue at = mir_b_binop(b, MOP_ISub, mir_b_use_var(b, index), mir_b_iconst(b, 1));
  mir_b_def_var(b, index, at);
  const MirValue entry_args[] = {holder, kd, vd, at, kp, vp};
  mir_b_cond(b, mir_b_call_rt(b, entry_fn, entry_args, 6), body, header);
  mir_b_enter(b, body);
  const MirValue addr = mir_b_load(b, vp, MIR_PTR);
  const MirValue item = mir_b_load_or_take(b, addr, val_ty, mir_needs_drop(cx->module, val_ty));
  lower_close_check(b, mir_b_call1(b, close, item));
  mir_b_jmp(b, header);
  mir_b_seal_block(b, header);
  mir_b_enter(b, exit);
  const MirValue none = mir_b_ptr_null(b);
  const MirValue drop_args[] = {holder, kd, none};
  (void)mir_b_call_rt(b, drop_fn, drop_args, 3);
  mir_b_forget(b, holder);
  mir_b_ret(b, mir_b_unit(b));
}

static MsName helper_name(Lower *cx, MsTy ty) {
  return lower_fmt_name(cx, "close.parts.%u", (unsigned)ty);
}

/* A function that does nothing yet, so a holder that holds itself can call the helper being built. */
static uint32_t declare(Lower *cx, MsName name, MirTy mt) {
  MirBuilder b;
  (void)lower_b_thunk_begin(cx, &b, name, mt, MM_MOVE, MIR_VOID);
  b.func.display = mir_name(cx->module, ms_span_of_text("close.parts"));
  mir_b_ret(&b, mir_b_unit(&b));
  return lower_b_finish(&b);
}

static uint32_t helper_for(Lower *cx, MsTy ty) {
  const MsName name = helper_name(cx, ty);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) {
    return found;
  }
  const LowerSubst none = {0};
  const MirTy mt = lower_type(cx, &none, ty);
  const uint32_t id = declare(cx, name, mt);
  MirBuilder b;
  const MirValue holder = lower_b_thunk_begin(cx, &b, name, mt, MM_MOVE, MIR_VOID);
  b.func.display = mir_name(cx->module, ms_span_of_text("close.parts"));
  const MsTyTable *types = &cx->program->types;
  if (is_one_of(cx->program, ty, MS_BUILTIN_Nullable)) {
    emit_optional(cx, &b, holder, ms_ty_args(types, ty)[0]);
  } else if (is_one_of(cx->program, ty, MS_BUILTIN_List)) {
    emit_list(cx, &b, holder, ms_ty_args(types, ty)[0]);
  } else if (is_result(cx->program, ty)) {
    emit_result(cx, &b, holder, ms_ty_args(types, ty)[0], ms_ty_args(types, ty)[1]);
  } else if (is_map(cx->program, ty)) {
    emit_map(cx, &b, holder, ms_ty_args(types, ty)[1]);
  } else if (ms_ty_kind(types, ty) == MS_TY_ALTERNATIVE) {
    emit_alt(cx, &b, holder, ty);
  } else {
    emit_record(cx, &b, holder, ty, mt);
  }
  return lower_install_built(cx, id, &b, true, MFK_NORMAL, ML_INTERNAL) ? id : MIR_NONE;
}

uint32_t lower_close_parts(Lower *cx, MsTy ty) {
  return lower_parts_supported(cx, ty) ? helper_for(cx, ty) : MIR_NONE;
}

/* ---- interface values ---- */

/* The index of the `close` operation of the interface `def`, or the operation count when it has none. */
static uint32_t close_operation(const Lower *cx, const MsDef *def) {
  const MsName close = ms_names_intern(cx->program->names, ms_span_of_text("close"));
  uint32_t index = 0;
  while (index < def->operations.len && def->operations.ptr[index].name != close) {
    index++;
  }
  return index;
}

uint32_t lower_close_iface(Lower *cx, MsTy ty) {
  const MsDef *def = ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, ty)->def);
  const LowerSubst none = {0};
  const MirTy mt = lower_type(cx, &none, ty);
  const uint32_t op = def != NULL ? close_operation(cx, def) : 0;
  if (def == NULL || mir_ty_data(cx->module, mt)->kind != MK_IFACE || op == def->operations.len) {
    return MIR_NONE;
  }
  const MsName name = lower_fmt_name(cx, "close.iface.%u", (unsigned)mt);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) {
    return found;
  }
  const MirTy ret = lower_type(cx, &none, ms_ty_result(&cx->program->types, def->operations.ptr[op].ty));
  MirBuilder b;
  const MirValue value = lower_b_thunk_begin(cx, &b, name, mt, MM_MOVE, ret);
  const MirImm method = {.tag = MI_METHOD, .a = mir_ty_data(cx->module, mt)->id, .b = op};
  mir_b_ret(&b, mir_b_emit1(&b, MOP_CallMethod, value, method, ret));
  return lower_b_finish(&b);
}

/* ---- destructuring bindings and residual field closes ---- */

/* Binds the names of `pattern` to the parts of `value`: a record pattern reads fields, a list pattern reads
 * elements. The parts are borrowed from `value`, which the binding's source keeps alive. */
bool fn_bind_parts(LowerFn *fn, const MsPattern *pattern, MirValue value, bool owned, const MirVar *owner,
                   bool reassignable, bool part_owned, MsTy checked_record) {
  const MirModule *module = fn->cx->module;
  if (pattern->kind == MS_P_NAME) {
    const MsRef *ref = ms_facts_ref(fn->facts, pattern->id);
    if (ref == NULL || ref->kind != MS_REF_LOCAL) {
      return fn_fail(fn, "a bound name has no local");
    }
    const MsTy checked = ms_facts_type(fn->facts, pattern->id);
    if (part_owned && fn_closer_for(fn, ms_facts_closer(fn->facts, pattern->id), checked)) {
      /* A resource part taken out of its record closes where this scope ends, and may be reassigned if `var`. */
      return fn_bind_closing_in(fn, fn_scope(fn), ref->local, checked, value, reassignable);
    }
    const MirTy ty = mir_b_ty(&fn->b, value);
    if (reassignable) { /* `var` takes its own copy of the part, which the name then owns and may reassign */
      if (!mir_needs_drop(module, ty)) {
        mir_b_def_var(&fn->b, fn_local(fn, ref->local, ty), value);
        return !fn->failed;
      }
      if (ref->local >= fn->nvars) {
        return fn_fail(fn, "a local binding is outside the function's locals");
      }
      const MirValue copy = part_owned ? value : fn_clone(fn, value, ty); /* a taken part is already the name's */
      fn->vars[ref->local] = mir_b_declare_var(&fn->b, ty, MM_MOVE) + 1;
      mir_b_disown(&fn->b, copy);
      mir_b_def_var(&fn->b, fn->vars[ref->local] - 1, copy);
      return fn_scope_own_var(fn, fn->vars[ref->local] - 1, MS_TY_NONE) && !fn->failed;
    }
    if (!part_owned && fn->local_owns != NULL && ref->local < fn->nvars && mir_needs_drop(module, ty)) {
      fn->local_owns[ref->local] = 2;
    }
    mir_b_def_var(&fn->b, fn_local(fn, ref->local, ty), value);
    return !fn->failed;
  }
  const MirTyData *data = mir_ty_data(module, mir_b_ty(&fn->b, value));
  if (pattern->kind == MS_P_LIST) {
    if (data->kind != MK_LIST) {
      return fn_fail(fn, "a list pattern binds a list");
    }
    /* The pattern binds as many names as the list has elements: any other length is a fault. */
    const MirValue length = mir_b_list_len(&fn->b, value);
    const MirValue names = mir_b_iconst(&fn->b, (int64_t)pattern->u.list.len);
    const MirBlock good = lower_branch_fail(&fn->b, mir_b_icmp(&fn->b, MCC_EQ, length, names), false, true);
    (void)fn_rt_cstr2(fn, "msrt_post_destructure", names, length, MIR_VOID);
    fn_unwind_exit(fn); /* the posted fault leaves by the exit that closes what is owned here */
    mir_b_switch_to(&fn->b, good);
    for (uint32_t at = 0; at < pattern->u.list.len; at++) {
      const MirValue element = fn_checked_emit2(fn, MOP_ListGet, value, mir_b_iconst(&fn->b, (int64_t)at),
                                                mir_imm_none(), data->elem);
      if (!fn_bind_parts(fn, pattern->u.list.ptr[at], element, false, NULL, reassignable, false, MS_TY_NONE)) {
        return false;
      }
    }
    return true;
  }
  if (data->kind != MK_TYPE) {
    return fn_fail(fn, "a field pattern binds a record");
  }
  const MirTypeDef *def = &module->type_defs.ptr[data->id];
  const uint32_t nwords = (def->nfields + 31u) / 32u;
  uint32_t inline_word = 0;
  uint32_t *words = nwords <= 1 ? &inline_word : MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, uint32_t, nwords);
  bool any_taken = false;
  for (uint32_t at = 0; at < pattern->u.fields.len; at++) {
    const MsPatternField *field = &pattern->u.fields.ptr[at];
    const MsSpan wanted = ms_names_span(fn->cx->program->names, field->name);
    uint32_t found = def->nfields;
    for (uint32_t index = 0; index < def->nfields; index++) {
      if (ms_span_equal(ms_names_span(&module->names, def->fields[index].name), wanted)) {
        found = index;
      }
    }
    if (found == def->nfields) {
      return fn_fail(fn, "a pattern names a field the record does not have");
    }
    MirValue part = mir_b_type_get(&fn->b, value, data->id, found, def->fields[found].ty);
    const bool name = field->pattern->kind == MS_P_NAME;
    const bool drops = mir_needs_drop(module, def->fields[found].ty);
    /* A resource part closes with the name that takes it, even when it holds nothing to drop. */
    const bool closes = owned && name &&
                        fn_closer_for(fn, ms_facts_closer(fn->facts, field->pattern->id), ms_facts_type(fn->facts, field->pattern->id));
    const bool takes = owned && name && (drops || closes);
    if (takes) { /* a fresh record hands its part to the name; what the pattern leaves out is released with it */
      if (drops) {
        part = fn_move_out(fn, part, def->fields[found].ty);
      }
      words[found / 32u] |= UINT32_C(1) << (found % 32u);
      any_taken = true;
      if (owner != NULL && !fn_scope_var_moved(fn, *owner, found, checked_record)) {
        owner = NULL; /* only a `var` record keeps what is left to its scope's end; any other owner releases it here */
      }
    }
    if (!fn_bind_parts(fn, field->pattern, part, false, NULL, reassignable, takes, MS_TY_NONE)) {
      return false;
    }
  }
  /* A resource the pattern leaves out is taken from the record too, and closes at the statement. */
  if (owned && checked_record != MS_TY_NONE && nwords > 0) {
    const uint32_t closed = fn_close_left_fields(fn, value, checked_record, words[0], owner, 0, MIR_NONE, NULL);
    if (closed != words[0]) {
      words[0] = closed;
      any_taken = true;
    }
  }
  if (any_taken && owner == NULL) {
    const MirImm mask = mir_type_mask_make(fn->cx->module, data->id, words, nwords);
    (void)mir_b_emit1(&fn->b, MOP_TypeRelease, value, mask, MIR_NONE);
  }
  return true;
}

/* Closes the field `index` of `value`, or drops it when it only owns memory. */
static void settle_field(LowerFn *fn, MirValue value, uint32_t type_id, uint32_t index, MsTy left, MirTy ty, bool closes) {
  MirValue part = mir_b_type_get(&fn->b, value, type_id, index, ty);
  const bool drops = mir_needs_drop(fn->cx->module, ty);
  if (drops) {
    part = fn_move_out(fn, part, ty);
  }
  if (closes) {
    lower_close_check(&fn->b, mir_b_call1(&fn->b, lower_part_close(fn->cx, left), part));
  } else if (drops) {
    mir_b_drop(&fn->b, part);
  }
}

static uint32_t close_left_fields(LowerFn *fn, MirValue value, MsTy record, uint32_t taken, const MirVar *owner, uint32_t maybe,
                                  MirValue flag, uint32_t flag_shift, const LowerPartMoves *parts);

/* Closes what is left of the field `index` of `value`, whose parts `parts` handed on: the parts that stay close, and the
 * field's own storage is released. */
static void settle_partial_field(LowerFn *fn, MirValue value, uint32_t type_id, uint32_t index, MirTy ty,
                                 const LowerPartMoves *parts) {
  MirValue part = mir_b_type_get(&fn->b, value, type_id, index, ty);
  const bool drops = mir_needs_drop(fn->cx->module, ty); /* a field of plain resources only closes what stays */
  part = drops ? fn_move_out(fn, part, ty) : part;
  const uint32_t handed = (uint32_t)(parts->bits >> (index * 8)) & 0xffu;
  uint32_t handled = handed;
  handled |= close_left_fields(fn, part, parts->inner[index], 0, NULL, handed, parts->flag, index * 8, NULL);
  if (drops) {
    mir_b_type_release(&fn->b, part, mir_ty_data(fn->cx->module, ty)->id, handled);
  }
}

uint32_t fn_close_left_fields(LowerFn *fn, MirValue value, MsTy record, uint32_t taken, const MirVar *owner, uint32_t maybe,
                              MirValue flag, const LowerPartMoves *parts) {
  return close_left_fields(fn, value, record, taken, owner, maybe, flag, 0, parts);
}

static uint32_t close_left_fields(LowerFn *fn, MirValue value, MsTy record, uint32_t taken, const MirVar *owner, uint32_t maybe,
                                  MirValue flag, uint32_t flag_shift, const LowerPartMoves *parts) {
  const MirModule *module = fn->cx->module;
  const MirTyData *data = mir_ty_data(module, mir_b_ty(&fn->b, value));
  record = record != MS_TY_NONE ? fn_subst(fn, record) : record;
  const MsDef *def = data->kind == MK_TYPE && record != MS_TY_NONE ? ms_check_def_of(fn->cx->program, record) : NULL;
  const MirTypeDef *fields = def != NULL ? &module->type_defs.ptr[data->id] : NULL;
  for (uint32_t at = 0; def != NULL && at < fields->nfields && at < def->fields.len && at < 32; at++) {
    const uint32_t index = fields->nfields - 1 - at; /* the last field closes first */
    const uint32_t bit = UINT32_C(1) << index;
    const MsTy left = ms_check_part_type(fn->cx->program, record, def, def->fields.ptr[index].ty);
    const MirTy ty = fields->fields[index].ty;
    const bool conditional = (maybe & bit) != 0;
    const bool partial = parts != NULL && (parts->partial & bit) != 0 && index < 8;
    const bool closes = fn_temp_closes(fn, left) && lower_part_close(fn->cx, left) != MIR_NONE;
    if ((taken & bit) != 0 || (!closes && !partial && !(conditional && mir_needs_drop(module, ty)))) {
      continue;
    }
    MirBlock join = MIR_NONE;
    if (conditional) {
      const MirValue kept = mir_b_icmp(&fn->b, MCC_EQ,
                                       mir_b_binop(&fn->b, MOP_And, flag, mir_b_iconst(&fn->b, (int64_t)((uint64_t)bit << flag_shift))),
                                       mir_b_iconst(&fn->b, 0));
      const MirBlock hold = mir_b_new_block(&fn->b);
      join = mir_b_new_block(&fn->b);
      mir_b_cond(&fn->b, kept, hold, join);
      mir_b_enter(&fn->b, hold);
    }
    if (partial) {
      settle_partial_field(fn, value, data->id, index, ty, parts);
    } else {
      settle_field(fn, value, data->id, index, left, ty, closes);
    }
    if (conditional) {
      mir_b_jmp_enter(&fn->b, join);
    }
    taken |= bit;
    if (owner != NULL) {
      fn_scope_var_moved(fn, *owner, index, record);
    }
  }
  return taken;
}
