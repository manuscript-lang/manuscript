/* compiler/lower/lower_extern.c: extern runtime calls (`T!`, shape/descriptor, optional status, embed/bytes, C errno) and roles. */
#include "abi/status.h"
#include "compiler/lower/lower_internal.h"
#include "compiler/check/effects_directives.h"
#include "compiler/natives/native_sigs.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/own/own.h"
#include <stdio.h>

/* ---- shared signature helpers & operand marshaling ---- */

const MsSymbol *lower_find_std_fn(const Lower *cx, MsSpan name, bool require_external) {
  const MsCheckProgram *program = cx->program;
  for (size_t id = 1; id < program->symbols.len; id++) {
    const MsSymbol *sym = &program->symbols.ptr[id];
    if (sym->decl != NULL && sym->decl->kind == MS_D_FN && (!require_external || sym->decl->u.fn.external) &&
        !ms_check_is_user_module(program, sym->module) && ms_span_equal(ms_names_span(program->names, sym->name), name)) {
      return sym;
    }
  }
  return NULL;
}

static bool has_sig_kind(const MsNativeSig *sig, uint8_t k1, uint8_t k2, uint8_t k3) {
  for (uint32_t at = 0; at < sig->count; at++) {
    const uint8_t k = sig->kinds[at];
    if (k == k1 || k == k2 || k == k3) return true;
  }
  return false;
}

static MirTy collection_arg(const MirTyData *data, uint32_t index) {
  return data->kind == MK_LIST ? (index == 0 ? data->elem : MIR_NONE) : (index < data->nargs ? data->args[index] : MIR_NONE);
}

static bool is_collection(const LowerFn *fn, MirTy type) {
  return fn_ty_data(fn, type)->kind == MK_LIST || mir_ty_is_map_or_set(fn->cx->module, type);
}

void fn_note_value_type(LowerFn *fn, const MirValue *args, uint32_t nargs) {
  fn->native_value_ty = MIR_NONE;
  for (uint32_t at = 0; at < nargs; at++) {
    const MirTy type = fn_val_ty(fn, args[at]);
    if (is_collection(fn, type)) {
      const MirTyData *data = fn_ty_data(fn, type);
      fn->native_value_ty = collection_arg(data, data->kind == MK_LIST ? 0 : 1);
      return;
    }
  }
}

static bool descriptor_argument(LowerFn *fn, uint8_t kind, const MirValue *args, uint32_t nargs, MirValue *out) {
  for (uint32_t at = 0; at < nargs; at++) {
    const MirTy type = fn_val_ty(fn, args[at]);
    if (!is_collection(fn, type)) continue;
    const MirTy elem = collection_arg(fn_ty_data(fn, type), kind == NS_VAL_DESC ? 1 : 0);
    if (elem == MIR_NONE) return false;
    *out = mir_b_type_desc(&fn->b, elem);
    return true;
  }
  return false;
}

static bool is_result_kind(uint8_t kind) {
  return kind == NS_VEC_MUT || kind == NS_STR_MUT || kind == NS_MAP_MUT || kind == NS_ADDR_MUT || kind == NS_OUT_SCALAR;
}

static bool spilled_by_address(LowerFn *fn, MirValue value) {
  const MirTy ty = fn_val_ty(fn, value);
  const MirTyData *data = fn_ty_data(fn, ty);
  return data->kind == MK_FN || data->kind == MK_IFACE || (data->kind == MK_OPT && !fn_drops(fn, ty)) ||
         (data->kind == MK_OBJ && data->obj_class != MIR_OBJ_COLLECTION);
}

MirValue fn_move_out_of_scope(LowerFn *fn, MirValue value) {
  if (!fn_fresh_owner(fn, value)) value = fn_implicit_clone(fn, value, false);
  mir_b_disown(&fn->b, value);
  return value;
}

MirValue fn_spill_operand(LowerFn *fn, MirValue value, bool moved) {
  const MirTy ty = fn_val_ty(fn, value);
  if (!mir_is_scalar(fn->cx->module, ty) && !spilled_by_address(fn, value)) return value;
  return mir_b_slot_with(&fn->b, ty, value, moved && fn_drops(fn, ty));
}

static bool is_plain_enum(const MirModule *module, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  if (data->kind != MK_ALT) return false;
  const MirAltDef *alt = &module->alts.ptr[data->id];
  for (uint32_t i = 0; i < alt->ncases; i++) if (alt->cases[i].nfields > 0) return false;
  return alt->ncases > 0;
}

static bool is_int_wrapper(const MirModule *module, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  if (data->kind != MK_TYPE) return false;
  const MirTypeDef *def = &module->type_defs.ptr[data->id];
  return def->nfields == 1 && def->fields[0].ty == MIR_INT;
}

static MirValue native_scalar(LowerFn *fn, MirValue operand) {
  const MirTy ty = fn_val_ty(fn, operand);
  if (is_int_wrapper(fn->cx->module, ty)) return mir_b_type_get(&fn->b, operand, fn_ty_data(fn, ty)->id, 0, MIR_INT);
  return is_plain_enum(fn->cx->module, ty) ? mir_b_alt_tag(&fn->b, operand) : operand;
}

static bool has_raw_pair(LowerFn *fn, MirValue optional, MirValue *out) {
  const MirTyData *data = fn_ty_data(fn, fn_val_ty(fn, optional));
  if (data->kind != MK_OPT) return false;
  if (data->elem == MIR_STR) {
    out[0] = mir_b_opt_is_some(&fn->b, optional);
    out[1] = mir_b_slot_with(&fn->b, MIR_STR, mir_b_opt_get(&fn->b, optional, MIR_STR), false);
    return true;
  }
  if (data->elem != MIR_INT && !is_int_wrapper(fn->cx->module, data->elem) && !is_plain_enum(fn->cx->module, data->elem)) return false;
  const MirValue present = mir_b_opt_is_some(&fn->b, optional);
  const MirValue payload = native_scalar(fn, mir_b_opt_get(&fn->b, optional, data->elem));
  out[0] = present;
  out[1] = mir_b_select(&fn->b, present, payload, mir_b_iconst(&fn->b, 0));
  return true;
}

uint32_t fn_closure_thunk(LowerFn *fn, MirTy closure, bool replaces) {
  const MirTyData *type = mir_ty_data(fn->cx->module, closure);
  const uint32_t nparams = type->nargs;
  if (type->kind != MK_FN || nparams == 0 || nparams > 3) {
    return MIR_NONE;
  }
  const MirTy result = replaces ? type->args[0] : type->elem;
  MirParam params[4] = {{closure, MM_BORROW}, {MIR_PTR, MM_BORROW}, {MIR_PTR, MM_BORROW}, {MIR_PTR, MM_BORROW}};
  MirBuilder b;
  mir_b_init(&b, fn->cx->module, mir_name(fn->cx->module, ms_span_of_text(replaces ? "sort.cmp.update" : "sort.cmp")), params,
             nparams + 1, replaces ? MIR_VOID : result);
  mir_b_func(&b)->sort = MSORT_GENERIC;
  MirValue args[4];
  mir_b_params(&b, args, nparams + 1);
  MirValue call[4] = {args[0]};
  for (uint32_t at = 0; at < nparams; at++) {
    call[at + 1] = mir_b_load(&b, args[at + 1], type->args[at]);
  }
  const MirValue answer = mir_b_emit(&b, MOP_CallInd, call, nparams + 1, mir_imm_none(), type->elem);
  if (!replaces) {
    mir_b_ret(&b, answer);
    return lower_b_finish(&b);
  }
  const bool owns = mir_needs_drop(fn->cx->module, result);
  if (owns) {
    const MirParam drop_params[2] = {{MIR_PTR, MM_BORROW}, {MIR_PTR, MM_BORROW}};
    const MirValue desc = mir_b_type_desc(&b, result);
    (void)mir_b_call_rt2(&b, lower_rt_extern(fn->cx, "msrt_slot_drop", drop_params, 2, MIR_VOID, false), desc, args[1]);
  }
  mir_b_store_or_put(&b, args[1], answer, owns);
  mir_b_ret(&b, mir_b_unit(&b));
  return lower_b_finish(&b);
}

bool fn_signature_arguments(LowerFn *fn, const MsNativeSig *sig, const MirValue *args, uint32_t nargs,
                            MirTy ret, MirValue *out, uint32_t *count) {
  uint32_t params = sig->count, next = 0, used = 0;
  if (ret != MIR_VOID && params > 0 && is_result_kind(sig->kinds[params - 1])) params--;
  fn->native_moves = 0;
  for (uint32_t at = 0; at < params; at++) {
    const uint8_t kind = sig->kinds[at];
    if (kind == NS_ELEM_DESC || kind == NS_KEY_DESC || kind == NS_VAL_DESC) {
      if (!descriptor_argument(fn, kind, args, nargs, &out[used++])) return false;
    } else if (kind == NS_CMP_FN && next < nargs && next > 0 && at + 1 < params) {
      const MirTy recv_ty = fn_val_ty(fn, args[0]);
      const MirTyData *recv = fn_ty_data(fn, recv_ty);
      const bool map = mir_ty_is_map_or_set(fn->cx->module, recv_ty) && recv->nargs >= 2;
      const uint32_t thunk = recv->kind == MK_LIST || map ? fn_closure_thunk(fn, fn_val_ty(fn, args[next]), map) : MIR_NONE;
      if (thunk == MIR_NONE) return false;
      fn->update_thunk = map ? thunk : MIR_NONE;
      fn->update_map = map ? recv_ty : MIR_NONE;
      out[used++] = fn_emit0(fn, MOP_FuncAddr, mir_imm_func(thunk), MIR_PTR);
      out[used++] = args[next++];
      at++;
    } else if (kind == NS_HAS_RAW && next < nargs) {
      if (!has_raw_pair(fn, args[next++], &out[used])) return false;
      used += 2;
      at++;
    } else if (next < nargs) {
      const bool declared = next > 0 && next < 32 && (fn->native_arg_moves >> next & 1u) != 0;
      if ((declared || (kind == NS_ADDR_MUT && at > 0)) && used < 32 && fn_val_drops(fn, args[next])) fn->native_moves |= 1u << used;
      MirValue operand = args[next++];
      const bool taken = used < 32 && (fn->native_moves >> used & 1u) != 0;
      if (taken && spilled_by_address(fn, operand)) operand = fn_move_out_of_scope(fn, operand);
      out[used++] = (kind == NS_ADDR_IN || kind == NS_ADDR_MUT) ? fn_spill_operand(fn, operand, taken)
                    : kind == NS_VALUE                          ? native_scalar(fn, operand)
                                                                : operand;
    } else {
      return false;
    }
  }
  *count = used;
  return next == nargs;
}

MirValue fn_scalar_result_slot(LowerFn *fn, const MsNativeSig *sig, MirTy ret) {
  const bool scalar = ret == MIR_INT || ret == MIR_BOOL || ret == MIR_FLOAT || ret == MIR_FLOAT32;
  const MirTyData *data = fn_ty_data(fn, ret);
  const bool optional = data->kind == MK_OPT && sig->status, whole_value = optional && fn->native_value_ty == ret;
  const uint8_t last = sig->count > 0 ? sig->kinds[sig->count - 1] : NS_VALUE;
  const bool text = optional && data->elem == MIR_STR && last == NS_STR_MUT;
  const bool whole = data->kind == MK_OPT && !sig->status && sig->count > 0 && last == NS_ADDR_MUT;
  const bool listed = optional && last == NS_VEC_MUT && data->elem != MIR_STR;
  if (!(scalar || optional || whole) || (last != NS_ADDR_MUT && last != NS_OUT_SCALAR && !text && !listed)) return MIR_NONE;
  const MirValue slot = mir_b_slot(&fn->b, optional && !whole_value ? data->elem : ret);
  if (text) mir_b_store(&fn->b, slot, mir_b_str_cstr(&fn->b, ""));
  return slot;
}

MirValue fn_optional_from_status(LowerFn *fn, MsName name, MirValue *wanted, uint32_t count, MirTy ret, MirValue slot) {
  const MirValue status = mir_b_call_rt(&fn->b, fn_runtime_extern(fn, name, wanted, count, MIR_UINT8), wanted, count);
  const MirValue present = mir_b_icmp(&fn->b, MCC_NE, status, fn_emit0(fn, MOP_IConst, mir_imm_int(0), MIR_UINT8));
  const LowerPick pick = lower_pick_begin(&fn->b, present, ret, MM_MOVE);
  const bool whole = fn->native_value_ty == ret;
  const MirTy payload = whole ? ret : fn_ty_data(fn, ret)->elem;
  const MirValue val = mir_b_load_or_take(&fn->b, slot, payload, fn_drops(fn, payload));
  lower_pick_else(&fn->b, &pick, whole ? val : mir_b_opt_some(&fn->b, val, ret));
  const MirValue result = lower_pick_end(&fn->b, &pick, mir_b_opt_none(&fn->b, ret));
  fn_own_if_drop(fn, result);
  return result;
}

/* ---- status-returning `T!` externs & error helpers ---- */

static uint32_t find_native_source_fn(LowerFn *fn, const char *name) {
  const MsSymbol *sym = lower_find_std_fn(fn->cx, ms_span_of_text(name), false);
  if (sym == NULL || sym->native != MS_NATIVE_SOURCE) return MIR_NONE;
  const LowerTarget target = lower_symbol_target(fn->cx, (MsSymbolId)(sym - fn->cx->program->symbols.ptr));
  return lower_instance(fn->cx, &target, NULL, 0, &fn->subst);
}

MirValue fn_missing_value(LowerFn *fn, MsPos at) {
  const uint32_t build = find_native_source_fn(fn, "status_error_text");
  if (build == MIR_NONE) return fn_fail_val(fn, "`ok_or` without a cause needs core's Error builder");
  const MsSpan path = fn->cx->module->files.ptr[fn->file];
  size_t base = path.len;
  while (base > 0 && path.ptr[base - 1] != '/' && path.ptr[base - 1] != '\\') base--;
  MsStrBuild said = ms_strbuild_new();
  ms_strbuild_printf(&said, "missing value at %.*s:%u", (int)(path.len - base), (const char *)(path.ptr + base), at.line);
  const MirValue text = fn_clone(fn, mir_b_str_lit(&fn->b, ms_strbuild_span(&said)), MIR_STR);
  ms_strbuild_free(&said);
  const MirValue args[4] = {mir_b_str_cstr(&fn->b, "-"), fn_clone(fn, mir_b_str_cstr(&fn->b, "ENOENT"), MIR_STR), mir_b_str_cstr(&fn->b, ""), text};
  const MirValue error = mir_b_call(&fn->b, build, args, 4);
  fn_own_result(fn, error);
  return error;
}

static bool result_alt(const LowerFn *fn, MirTy ret, uint32_t *alt, MirTy *payload) {
  if (!lower_result_def(fn->cx->module, ret, alt)) return false;
  const MirCaseDef *ok = &fn->cx->module->alts.ptr[*alt].cases[0];
  *payload = ok->nfields > 0 ? ok->fields[0].ty : MIR_VOID;
  return true;
}

static MirValue build_result(LowerFn *fn, uint32_t alt, uint32_t which, MirValue payload, MirTy ret) {
  return fn_emit1(fn, MOP_AltNew, payload, mir_imm_case(alt, which), ret);
}

static MirValue status_words_text(LowerFn *fn, uint32_t module) {
  if (module >= fn->cx->program->modules.len) return mir_b_str_cstr(&fn->b, "");
  MsDirectives header = ms_directives_header(fn->cx->program->modules.ptr[module].source);
  MsStrBuild text = ms_strbuild_new();
  for (size_t at = 0; at < header.words.len; at++) { ms_strbuild_append(&text, header.words.ptr[at]); ms_strbuild_append_byte(&text, '\n'); }
  ms_directives_free(&header);
  const MirValue literal = mir_b_str_lit(&fn->b, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return literal;
}

static uint8_t derived_kind(LowerFn *fn, MirValue operand) {
  const MirTyData *data = fn_ty_data(fn, fn_val_ty(fn, operand));
  if (data->kind == MK_OPT) return NS_HAS_RAW;
  if (data->kind != MK_TYPE) return NS_VALUE;
  const MirTypeDef *def = &fn->cx->module->type_defs.ptr[data->id];
  for (uint32_t f = 0; f < def->nfields; f++) if (fn_ty_data(fn, def->fields[f].ty)->kind != MK_OPT) return NS_VALUE;
  return def->nfields > 0 ? NS_HAS_RAW : NS_VALUE;
}

static bool marshal_has_raw(LowerFn *fn, const MsNativeSig *sig, bool derived, MirValue operand, uint32_t operands,
                            MirValue *wanted, uint32_t *count, uint32_t *at) {
  const MirTyData *rec = fn_ty_data(fn, fn_val_ty(fn, operand));
  if (rec->kind != MK_TYPE) {
    if (!has_raw_pair(fn, operand, &wanted[*count])) return false;
    *count += 2;
    *at += derived ? 0u : 1u;
    return true;
  }
  const MirTypeDef *def = &fn->cx->module->type_defs.ptr[rec->id];
  for (uint32_t f = 0; f < def->nfields; f++) {
    if ((!derived && (*at + 1 >= operands || sig->kinds[*at] != NS_HAS_RAW)) || *count + 4 > NS_MAX_PARAMS) return false;
    if (!has_raw_pair(fn, mir_b_type_get(&fn->b, operand, rec->id, f, def->fields[f].ty), &wanted[*count])) return false;
    *count += 2;
    *at += derived ? 0u : 2u;
  }
  *at -= derived ? 0u : 1u;
  return true;
}

bool fn_status_call(LowerFn *fn, MsName name, uint32_t module, const MirValue *args, uint32_t nargs, MirTy ret,
                    const StatusGeneric *generic, MirValue *out) {
  uint32_t alt = 0;
  MirTy payload_ty = MIR_VOID;
  const MsNativeSig *sig = ms_native_sig_find(ms_names_span(&fn->cx->module->names, name));
  const bool derived = sig == NULL && module < fn->cx->program->modules.len && !ms_check_is_user_module(fn->cx->program, module);
  if ((sig == NULL && !derived) || (sig != NULL && !sig->status) || !result_alt(fn, ret, &alt, &payload_ty) || nargs + 2 > NS_MAX_PARAMS) return false;
  const bool shaped = derived && generic != NULL && generic->type_arg != MIR_NONE;
  const MirTy ok_ty = payload_ty;
  const bool ends = fn_ty_data(fn, ok_ty)->kind == MK_OPT;
  if (ends) payload_ty = fn_ty_data(fn, ok_ty)->elem;
  const bool has_out = payload_ty != MIR_VOID, has_err = derived || (sig->count > 0 && sig->kinds[sig->count - 1] == NS_ERR_SLOT);
  const bool by_shape = !derived && has_sig_kind(sig, NS_SHAPE, NS_SHAPE, NS_SHAPE);
  const uint32_t err_params = has_err ? 1u : 0u;
  const bool scratch_out = !has_out && (shaped || (by_shape && sig->count > err_params && sig->kinds[sig->count - err_params - 1] == NS_ADDR_MUT));
  const uint32_t tail = err_params + (has_out || scratch_out ? 1u : 0u);
  if (!derived && sig->count < tail) return false;
  const uint32_t operands = derived ? nargs : sig->count - tail, error_fn = find_native_source_fn(fn, "msstd_status_error");
  if (error_fn == MIR_NONE) return false;
  MirValue wanted[NS_MAX_PARAMS];
  uint32_t count = 0, source = 0, shape_at = NS_MAX_PARAMS;
  MirTy shape_ty = payload_ty;
  bool shape_from_operand = false;
  fn->native_moves = 0;
  if (shaped) { shape_ty = generic->type_arg; shape_at = count++; }
  for (uint32_t at = 0; at < operands; at++) {
    const bool by_address = shaped && source < nargs && (generic->by_address >> source & 1u) != 0;
    const uint8_t kind = !derived ? sig->kinds[at] : by_address ? NS_ADDR_IN : derived_kind(fn, args[at]);
    if (count + 4 > NS_MAX_PARAMS) return false;
    if (kind == NS_SHAPE) shape_at = count++;
    else if (kind == NS_ELEM_DESC || kind == NS_KEY_DESC || kind == NS_VAL_DESC) {
      if (!descriptor_argument(fn, kind, args, nargs, &wanted[count++])) return false;
    } else if (kind == NS_HAS_RAW && source < nargs) {
      if (!marshal_has_raw(fn, sig, derived, args[source++], operands, wanted, &count, &at)) return false;
    } else if (kind == NS_ADDR_IN && by_shape && source < nargs) {
      const MirTy ty = fn_val_ty(fn, args[source]);
      if (!shape_from_operand) { shape_ty = ty; shape_from_operand = true; }
      wanted[count++] = mir_b_slot_with(&fn->b, ty, args[source++], false);
    } else if (by_address) {
      wanted[count++] = mir_b_slot_with(&fn->b, fn_val_ty(fn, args[source]), args[source], false);
      source++;
    } else if (kind == NS_VALUE_DESC || source >= nargs) return false;
    else {
      if (source < 32 && (fn->native_arg_moves >> source & 1u) != 0 && count < 32 && fn_val_drops(fn, args[source])) fn->native_moves |= 1u << count;
      wanted[count++] = kind == NS_VALUE ? native_scalar(fn, args[source]) : args[source];
      source++;
    }
  }
  if (source != nargs) return false;
  if (shape_at != NS_MAX_PARAMS) wanted[shape_at] = fn_shape(fn, shape_ty);
  MirValue out_slot = has_out ? mir_b_slot(&fn->b, payload_ty) : MIR_NONE;
  if (has_out) wanted[count++] = out_slot;
  if (scratch_out) wanted[count++] = mir_b_slot(&fn->b, MIR_INT);
  MirValue err_slot = has_err ? mir_b_slot_with(&fn->b, MIR_STR, mir_b_str_cstr(&fn->b, ""), false) : MIR_NONE;
  if (has_err) wanted[count++] = err_slot;
  const MirValue status = mir_b_call_rt(&fn->b, fn_runtime_extern(fn, name, wanted, count, MIR_UINT8), wanted, count);
  const MirValue zero = fn_emit0(fn, MOP_IConst, mir_imm_int(0), MIR_UINT8);
  MirValue failed = mir_b_icmp(&fn->b, MCC_NE, status, zero);
  if (ends) failed = mir_b_emit2(&fn->b, MOP_And, failed, mir_b_icmp(&fn->b, MCC_NE, status, fn_emit0(fn, MOP_IConst, mir_imm_int(MS_STATUS_NONE), MIR_UINT8)), mir_imm_none(), MIR_BOOL);
  const LowerPick outer = lower_pick_begin(&fn->b, failed, ret, MM_MOVE);
  const MirValue said = has_err ? mir_b_take(&fn->b, err_slot, MIR_STR) : mir_b_clone(&fn->b, mir_b_str_cstr(&fn->b, ""), MIR_STR);
  const MirValue err_args[3] = {status, said, status_words_text(fn, module)};
  lower_pick_else(&fn->b, &outer, build_result(fn, alt, 1, mir_b_call(&fn->b, error_fn, err_args, 3), ret));
  const bool takes = fn_drops(fn, payload_ty);
  MirValue success;
  if (ends) {
    const LowerPick inner = lower_pick_begin(&fn->b, mir_b_icmp(&fn->b, MCC_EQ, status, zero), ret, MM_MOVE);
    const MirValue val = has_out ? mir_b_load_or_take(&fn->b, out_slot, payload_ty, takes) : mir_b_unit(&fn->b);
    lower_pick_else(&fn->b, &inner, build_result(fn, alt, 0, mir_b_opt_some(&fn->b, val, ok_ty), ret));
    success = lower_pick_end(&fn->b, &inner, build_result(fn, alt, 0, mir_b_opt_none(&fn->b, ok_ty), ret));
  } else {
    const MirValue val = has_out ? mir_b_load_or_take(&fn->b, out_slot, payload_ty, takes) : mir_b_unit(&fn->b);
    success = build_result(fn, alt, 0, val, ret);
  }
  const MirValue result = lower_pick_end(&fn->b, &outer, success);
  fn_own_if_drop(fn, result);
  if (sig != NULL && sig->borrows) FN_PUSH(fn, fn->native_views, fn->nnative_views, fn->cnative_views, result);
  *out = result;
  return true;
}

static bool optional_extern_call(LowerFn *fn, MsName name, uint32_t module, const MirValue *args, uint32_t nargs, MirTy ret, MirValue *out) {
  const MirTyData *data = fn_ty_data(fn, ret);
  if (ms_native_sig_find(ms_names_span(&fn->cx->module->names, name)) != NULL || module >= fn->cx->program->modules.len ||
      ms_check_is_user_module(fn->cx->program, module) || data->kind != MK_OPT ||
      fn_ty_data(fn, data->elem)->kind == MK_PTR || lower_result_def(fn->cx->module, ret, NULL) || nargs + 1 > NS_MAX_PARAMS) {
    return false;
  }
  MirValue wanted[NS_MAX_PARAMS];
  for (uint32_t at = 0; at < nargs; at++) wanted[at] = native_scalar(fn, args[at]);
  const MirValue slot = mir_b_slot(&fn->b, data->elem);
  wanted[nargs] = slot;
  fn->native_value_ty = MIR_NONE;
  *out = fn_optional_from_status(fn, name, wanted, nargs + 1, ret, slot);
  return true;
}

static bool value_extern_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret, MirTy first_type_arg, MirValue *out) {
  const MsNativeSig *sig = ms_native_sig_find(ms_names_span(&fn->cx->module->names, name));
  if (sig == NULL || sig->count > NS_MAX_PARAMS || !has_sig_kind(sig, NS_VALUE_DESC, NS_SHAPE, NS_SHAPE)) return false;
  const MirTyData *optional = fn_ty_data(fn, ret);
  const bool takes_out = optional->kind == MK_OPT && sig->count > 0 && sig->kinds[sig->count - 1] == NS_ADDR_MUT;
  if (sig->status && !takes_out) return false;
  MirValue wanted[NS_MAX_PARAMS], out_slot = MIR_NONE;
  uint32_t used = 0, next = 0, shape_at = NS_MAX_PARAMS;
  MirTy value_ty = takes_out ? (first_type_arg == ret ? ret : optional->elem) : MIR_NONE;
  bool has_shape = false;
  for (uint32_t at = 0; at < sig->count; at++) {
    const uint8_t kind = sig->kinds[at];
    if (kind == NS_SHAPE) {
      has_shape = true;
      if (at + 1 < sig->count && sig->kinds[at + 1] == NS_ADDR_IN && next < nargs) {
        value_ty = fn_val_ty(fn, args[next]);
        wanted[used++] = fn_shape(fn, value_ty);
      } else {
        shape_at = used++;
      }
    } else if (kind == NS_ADDR_IN && has_shape && next < nargs) {
      const MirTy ty = fn_val_ty(fn, args[next]);
      if (value_ty == MIR_NONE) value_ty = ty;
      wanted[used++] = mir_b_slot_with(&fn->b, ty, args[next++], false);
    } else if (kind == NS_STR_MUT && has_shape && at + 1 == sig->count && ret == MIR_STR) {
      continue;
    } else if (kind == NS_VALUE_DESC) {
      if (value_ty == MIR_NONE) {
        for (uint32_t scan = at; scan < sig->count && value_ty == MIR_NONE; scan++) {
          if (sig->kinds[scan] == NS_ADDR_MUT && next < nargs) value_ty = fn_val_ty(fn, args[next]);
        }
        if (value_ty == MIR_NONE && next < nargs) value_ty = fn_val_ty(fn, args[next]);
      }
      wanted[used++] = mir_b_type_desc(&fn->b, value_ty);
    } else if (takes_out && at + 1 == sig->count) {
      wanted[used++] = out_slot = mir_b_slot(&fn->b, value_ty);
    } else if (kind == NS_ADDR_MUT && next < nargs) {
      value_ty = fn_val_ty(fn, args[next]);
      wanted[used++] = mir_b_slot_with(&fn->b, value_ty, args[next++], fn_drops(fn, value_ty));
    } else if (next < nargs) {
      wanted[used++] = args[next++];
    } else {
      return false;
    }
  }
  if (next != nargs) return false;
  if (shape_at != NS_MAX_PARAMS) {
    if (value_ty == MIR_NONE) { if (nargs == 0) return false; value_ty = fn_val_ty(fn, args[0]); }
    wanted[shape_at] = fn_shape(fn, value_ty);
  }
  if (!takes_out) { *out = fn_runtime_call(fn, name, wanted, used, ret); return true; }
  fn->native_value_ty = value_ty;
  *out = fn_optional_from_status(fn, name, wanted, used, ret, out_slot);
  fn->native_value_ty = MIR_NONE;
  return true;
}

static bool signature_extern_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret, MirValue *out) {
  const MsNativeSig *sig = ms_native_sig_find(ms_names_span(&fn->cx->module->names, name));
  if (sig == NULL || nargs > NS_MAX_PARAMS) return false;
  bool described = has_sig_kind(sig, NS_ELEM_DESC, NS_KEY_DESC, NS_VAL_DESC) ||
                   (sig->count == nargs + 1 && is_result_kind(sig->kinds[sig->count - 1]) && ret != MIR_VOID);
  MirValue wanted[NS_MAX_PARAMS];
  uint32_t count = 0;
  if (!described || !fn_signature_arguments(fn, sig, args, nargs, ret, wanted, &count)) return false;
  const MirValue slot = fn_scalar_result_slot(fn, sig, ret);
  if (slot == MIR_NONE) { *out = fn_runtime_call(fn, name, wanted, count, ret); return true; }
  wanted[count++] = slot;
  if (fn_ty_data(fn, ret)->kind == MK_OPT && sig->status) *out = fn_optional_from_status(fn, name, wanted, count, ret, slot);
  else { (void)fn_runtime_call(fn, name, wanted, count, MIR_VOID); *out = fn_load_or_take(fn, slot, ret, fn_drops(fn, ret)); }
  return true;
}

/* ---- runtime call entry (`extern fn`, embed/bytes decode, C errno) ---- */

static uint32_t runtime_function(LowerFn *fn, const MsSymbol *symbol, MirTy ret, MsTy call_ty) {
  const MsTyTable *types = &fn->cx->program->types;
  const bool variadic = symbol->decl != NULL && symbol->decl->kind == MS_D_FN && symbol->decl->u.fn.variadic;
  const MsTy sig_ty = variadic ? call_ty : symbol->ty;
  const uint32_t count = (uint32_t)ms_ty_param_count(types, sig_ty);
  const MsTyParam *params = ms_ty_params(types, sig_ty);
  MirParam *mir_params = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirParam, (size_t)count + 1);
  for (uint32_t i = 0; i < count; i++) {
    const MirTy ty = (params[i].flags & MS_PARAM_VAR) != 0 ? MIR_PTR : fn_type(fn, params[i].ty);
    mir_params[i] = (MirParam){ty, (uint8_t)((params[i].flags & MS_PARAM_MOVE) != 0 ? MM_MOVE : MM_BORROW)};
  }
  const MsName name = mir_name(fn->cx->module, ms_names_span(fn->cx->program->names, symbol->name));
  const MsSpan sym_name = ms_names_span(&fn->cx->module->names, name);
  const MsNativeSig *sig = ms_native_sig_find(sym_name);
  const bool bundled = sig == NULL && symbol->decl != NULL && !ms_check_is_user_module(fn->cx->program, symbol->module);
  const bool fresh = bundled && fn_drops(fn, ret) && ms_own_result_borrow_mask(fn->cx->program, symbol->module, symbol->decl->id) == 0;
  const MirExtern def = {.name = name, .params = mir_params, .nparams = count, .ret = ret, .fresh = fresh, .variadic = variadic,
                         .nfixed = variadic ? (uint32_t)ms_ty_param_count(types, symbol->ty) : count,
                         .role = (uint8_t)(sig != NULL && sig->keeps ? MR_KEEPS_SLOT : fn_native_role(fn->cx->module, sym_name, count > 0 ? mir_params[0].ty : MIR_VOID)),
                         .c_abi = !ms_span_starts_with_text(sym_name, "msrt_") && !ms_span_starts_with_text(sym_name, "msstd_")};
  return mir_extern_intern(fn->cx->module, &def);
}

static MirValue embedded_bytes(LowerFn *fn, const MsExpr *expr, MsSpan name) {
  if (!ms_span_is_text(name, "msstd_embed_bytes") || expr->u.call.args.len != 1 ||
      expr->u.call.args.ptr[0].value->kind != MS_E_TEXT || expr->u.call.args.ptr[0].value->u.text.len > 1) return MIR_NONE;
  const MsExpr *text = expr->u.call.args.ptr[0].value;
  const MsSpan encoded = text->u.text.len == 0 ? ms_span_of_text("") : text->u.text.ptr[0].lit;
  MsStrBuild decoded = ms_strbuild_new();
  uint32_t bits = 0;
  int held = 0;
  for (size_t at = 0; at < encoded.len && encoded.ptr[at] != '='; at++) {
    const uint8_t c = encoded.ptr[at];
    const int d = (c >= 'A' && c <= 'Z') ? c - 'A' : (c >= 'a' && c <= 'z') ? c - 'a' + 26 : (c >= '0' && c <= '9') ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
    if (d < 0) return ms_strbuild_free(&decoded), fn_fail_val(fn, "an embedded file is not base64 text");
    bits = bits << 6 | (uint32_t)d;
    held += 6;
    if (held >= 8) { held -= 8; ms_strbuild_append_byte(&decoded, (uint8_t)(bits >> held & 0xffu)); }
  }
  const MsSpan bytes = ms_strbuild_span(&decoded);
  uint8_t *stored = ms_arena_alloc_array(&fn->cx->module->arena, 1, 1, bytes.len + 1);
  __builtin_memcpy(stored, bytes.ptr, bytes.len);
  const MirValue data = lower_bytes_blob(fn, ms_span_of(stored, bytes.len));
  ms_strbuild_free(&decoded);
  return fn_clone(fn, data, MIR_BYTES);
}

MirValue fn_extern_call(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MirValue *args, MirTy ret) {
  const MsSymbolId id = fn_symbol_at(fn->cx, call->callee.decl);
  if (id == 0 || fn->cx->program->symbols.ptr[id].native != MS_NATIVE_EXTERN) {
    return fn_fail_val(fn, "this callee is not lowered yet (reference kind %d)", (int)call->callee.kind);
  }
  const MsSymbol *sym = &fn->cx->program->symbols.ptr[id];
  const MsName name = mir_name(fn->cx->module, ms_names_span(fn->cx->program->names, sym->name));
  const MsSpan sym_span = ms_names_span(&fn->cx->module->names, name);
  if (ms_span_is_text(sym_span, "msstd_embed_bytes")) return embedded_bytes(fn, expr, sym_span);
  MirValue checked = MIR_NONE;
  fn->native_arg_moves = fn_arg_move_mask(call, 0);
  StatusGeneric generic = {.type_arg = call->type_arg_count == 1 ? fn_type(fn, call->type_args[0]) : MIR_NONE};
  const MsTyTable *types = &fn->cx->program->types;
  const size_t declared_n = ms_ty_param_count(types, call->callee_ty);
  const MsTyParam *declared_p = ms_ty_params(types, call->callee_ty);
  const size_t extra = call->arg_count >= declared_n ? call->arg_count - declared_n : call->arg_count;
  for (uint32_t i = 0; generic.type_arg != MIR_NONE && i < call->arg_count && i < 32 && declared_n > 0; i++) {
    const size_t pi = i >= extra ? i - extra : 0;
    if (ms_ty_row(types, declared_p[pi].ty)->kind == MS_TY_VARIABLE) generic.by_address |= 1u << i;
  }
  const bool status = fn_status_call(fn, name, sym->module, args, call->arg_count, ret, &generic, &checked);
  fn->native_arg_moves = 0;
  if (status) return checked;
  fn->native_arg_moves = fn_arg_move_mask(call, 0);
  const bool declared = fn_declared_generic_call(fn, name, args, call->arg_count, ret,
                                                 call->type_arg_count > 0 ? fn_type(fn, call->type_args[0]) : MIR_NONE, &checked);
  fn->native_arg_moves = 0;
  if (declared) return checked;
  if (optional_extern_call(fn, name, sym->module, args, call->arg_count, ret, &checked)) return checked;
  fn->native_view_of = ms_own_declared_view_result(fn->cx->program, &call->callee) ? name : 0;
  const MirTy first_ta = call->type_arg_count > 0 ? fn_type(fn, call->type_args[0]) : MIR_NONE;
  const bool described = value_extern_call(fn, name, args, call->arg_count, ret, first_ta, &checked) ||
                         signature_extern_call(fn, name, args, call->arg_count, ret, &checked);
  fn->native_view_of = 0;
  if (described) return checked;
  MsTy errno_inner = MS_TY_NONE;
  bool is_last = false;
  if (fn_c_errno_info(fn, ms_facts_type(fn->facts, expr->id), &errno_inner, &is_last)) {
    const uint32_t ext = runtime_function(fn, sym, fn_type(fn, errno_inner), call->callee_ty);
    const MirValue raw = mir_b_call_rt(&fn->b, ext, args, call->arg_count);
    const uint32_t err_ext = mir_extern_get(fn->cx->module, ms_span_of_text(is_last ? "msrt_c_last_error" : "msrt_c_errno"),
                                            NULL, 0, is_last ? MIR_UINT32 : MIR_INT32, false, MR_NONE);
    return fn_emit2(fn, MOP_TypeNew, raw, mir_b_call_rt(&fn->b, err_ext, NULL, 0), mir_imm_type(fn_ty_data(fn, ret)->id), ret);
  }
  const uint32_t external = runtime_function(fn, sym, ret, call->callee_ty);
  const char *op = fn_native_op(sym_span);
  if (op != NULL && fn_inline_scalar_op(fn, op, args, call->arg_count, ret, &checked)) return checked;
  const MsNativeSig *sig = ms_native_sig_find(sym_span);
  MirValue scalars[NS_MAX_PARAMS];
  const bool bundled = sig == NULL && !ms_check_is_user_module(fn->cx->program, sym->module);
  const bool by_sig = (bundled || (sig != NULL && sig->count == call->arg_count)) && call->arg_count <= NS_MAX_PARAMS;
  bool retyped = false;
  for (uint32_t at = 0; by_sig && at < call->arg_count; at++) {
    const bool place = (call->args[at].flags & MS_PARAM_VAR) != 0;
    scalars[at] = !place && (bundled || sig->kinds[at] == NS_VALUE) ? native_scalar(fn, args[at]) : args[at];
    retyped |= scalars[at] != args[at];
  }
  const uint32_t callee = retyped ? fn_runtime_extern(fn, name, scalars, call->arg_count, ret) : external;
  const MirValue result = mir_b_call_rt(&fn->b, callee, by_sig ? scalars : args, call->arg_count);
  fn_own_result(fn, result);
  return result;
}

/* ---- optimizer roles and twin tags ---- */

static MirRole string_role(MsSpan name) {
  static const struct { const char *name; MirRole role; } TABLE[] = {
      {"msrt_panic", MR_POSTS_FAULT},
      {"msrt_bytesbuilder_append", MR_BYTES_APPEND}, {"msrt_bytes_concat", MR_BYTES_CONCAT},
      {"msrt_list_sorted", MR_LIST_SORTED},         {"msrt_list_sort", MR_LIST_SORT_IN_PLACE},
      {"msrt_bytes_read_word", MR_BYTES_READ_WORD}, {"msrt_bytes_index_of_byte", MR_BYTES_INDEX_OF_BYTE},
      {"msrt_string_parse_int", MR_STRING_PARSE_INT}, {"msrt_string_contains", MR_STRING_CONTAINS},
      {"msrt_string_eq", MR_STRING_EQ},             {"msrt_string_compare", MR_STRING_COMPARE},
      {"msrt_string_starts_with", MR_STRING_STARTS_WITH}, {"msrt_string_ends_with", MR_STRING_ENDS_WITH},
      {"msrt_string_slice", MR_STRING_SLICE},       {"msrt_string_scalar_at", MR_STRING_SCALAR_AT},
      {"msrt_string_to_bytes", MR_STRING_TO_BYTES}, {"msrt_bytesbuilder_reserve", MR_BYTES_RESERVE},
  };
  for (size_t i = 0; i < MS_COUNT_OF(TABLE); i++) if (ms_span_is_text(name, TABLE[i].name)) return TABLE[i].role;
  return MR_NONE;
}

MirRole fn_native_role(const MirModule *module, MsSpan name, MirTy first) {
  const bool set = ms_span_is_text(name, "msrt_set_contains");
  const bool map = ms_span_is_text(name, "msrt_map_contains") || ms_span_is_text(name, "msrt_map_get") || ms_span_is_text(name, "msrt_map_get_ptr");
  const MirTyData *data = mir_ty_data(module, first);
  if ((set || map) && mir_ty_is_map_or_set(module, first)) {
    if (set && data->nargs == 1) return data->args[0] == MIR_INT ? MR_SET_PROBE_INT : data->args[0] == MIR_STR ? MR_SET_PROBE_STR : MR_NONE;
    if (map && data->nargs == 2 && (!ms_span_is_text(name, "msrt_map_get") || data->args[1] == MIR_INT || data->args[1] == MIR_FLOAT)) {
      return data->args[0] == MIR_INT ? MR_MAP_PROBE_INT : data->args[0] == MIR_STR ? MR_MAP_PROBE_STR : MR_NONE;
    }
    return MR_NONE;
  }
  return string_role(name);
}

bool fn_native_takes_dying(const struct MsNativeSig *sig) {
  if (sig == NULL || sig->count == 0 || (sig->kinds[0] != NS_VEC_IN && sig->kinds[0] != NS_STR_IN)) return false;
  char stack[128];
  const size_t length = __builtin_strlen(sig->name);
  const MsNativeSig *taker = NULL;
  if (length + 6 <= sizeof stack) {
    (void)snprintf(stack, sizeof stack, "%s_take", sig->name);
    taker = ms_native_sig_find(ms_span_of((const uint8_t *)stack, length + 5));
  } else {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_printf(&text, "%s_take", sig->name);
    taker = ms_native_sig_find(ms_strbuild_span(&text));
    ms_strbuild_free(&text);
  }
  return taker != NULL && taker->count > 0 && taker->kinds[0] == (sig->kinds[0] == NS_VEC_IN ? NS_VEC_MUT : NS_STR_MUT);
}
