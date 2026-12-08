/* compiler/lower/lower_extern.c: calls to extern declarations whose runtime function takes more than the written
 * operands: a status and an out slot (`T!`), the shape table of the value it reads, or the descriptor and address
 * of a generic value. The extern's `ms-sig` header says which. */
#include "abi/status.h"
#include "compiler/lower/lower_internal.h"
#include "compiler/check/effects_directives.h"
#include "compiler/natives/native_sigs.h"
#include "compiler/mir/mir_analysis.h"

/* ---- native signature marshaling & thunks ---- */

static MirTy collection_arg(const MirTyData *data, uint32_t index) {
  return data->kind == MK_LIST ? (index == 0 ? data->elem : MIR_NONE)
                               : (index < data->nargs ? data->args[index] : MIR_NONE);
}

static bool is_collection(const LowerFn *fn, MirTy type) {
  const MirTyData *data = mir_ty_data(fn->cx->module, type);
  return data->kind == MK_LIST || mir_ty_is_map_or_set(fn->cx->module, type);
}

void fn_note_value_type(LowerFn *fn, const MirValue *args, uint32_t nargs) {
  fn->native_value_ty = MIR_NONE;
  for (uint32_t at = 0; at < nargs; at++) {
    const MirTy type = mir_b_ty(&fn->b, args[at]);
    if (is_collection(fn, type)) {
      const MirTyData *data = mir_ty_data(fn->cx->module, type);
      fn->native_value_ty = collection_arg(data, data->kind == MK_LIST ? 0 : 1);
      return;
    }
  }
}

static bool descriptor_argument(LowerFn *fn, uint8_t kind, const MirValue *args, uint32_t nargs, MirValue *out) {
  for (uint32_t at = 0; at < nargs; at++) {
    const MirTy type = mir_b_ty(&fn->b, args[at]);
    if (!is_collection(fn, type)) {
      continue;
    }
    const MirTy element = collection_arg(mir_ty_data(fn->cx->module, type), kind == NS_VAL_DESC ? 1 : 0);
    if (element == MIR_NONE) {
      return false;
    }
    *out = mir_b_type_desc(&fn->b, element);
    return true;
  }
  return false;
}

bool fn_is_result_kind(uint8_t kind) {
  return kind == NS_VEC_MUT || kind == NS_STR_MUT || kind == NS_MAP_MUT || kind == NS_ADDR_MUT ||
         kind == NS_OUT_SCALAR;
}

static bool spilled_by_address(LowerFn *fn, MirValue value) {
  const MirTy ty = mir_b_ty(&fn->b, value);
  const MirTyData *data = mir_ty_data(fn->cx->module, ty);
  const MirTyKind kind = (MirTyKind)data->kind;
  return kind == MK_FN || kind == MK_IFACE || (kind == MK_OPT && !mir_needs_drop(fn->cx->module, ty)) ||
         (kind == MK_OBJ && data->obj_class != MIR_OBJ_COLLECTION);
}

MirValue fn_move_out_of_scope(LowerFn *fn, MirValue value) {
  if (!fn_fresh_owner(fn, value)) {
    value = fn_implicit_clone(fn, value, false);
  }
  mir_b_disown(&fn->b, value);
  return value;
}

/* The address the native reads `value` from: a scalar or a value held by address goes in a slot of its own (owning it
 * when `moved`); any other value is its own address. */
MirValue fn_spill_operand(LowerFn *fn, MirValue value, bool moved) {
  const MirTy ty = mir_b_ty(&fn->b, value);
  if (!mir_is_scalar(fn->cx->module, ty) && !spilled_by_address(fn, value)) {
    return value;
  }
  const MirValue slot = mir_b_slot(&fn->b, ty);
  (void)fn_emit2(fn, moved && mir_needs_drop(fn->cx->module, ty) ? MOP_Put : MOP_Store, slot, value, mir_imm_none(), MIR_NONE);
  return slot;
}

static bool is_plain_enum(const MirModule *module, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  if (data->kind != MK_ALT) {
    return false;
  }
  const MirAltDef *alt = &module->alts.ptr[data->id];
  for (uint32_t index = 0; index < alt->ncases; index++) {
    if (alt->cases[index].nfields > 0) {
      return false;
    }
  }
  return alt->ncases > 0;
}

MirValue fn_native_scalar(LowerFn *fn, MirValue operand) {
  const MirTy ty = mir_b_ty(&fn->b, operand);
  const MirTyData *data = mir_ty_data(fn->cx->module, ty);
  const MirTypeDef *def = data->kind == MK_TYPE ? &fn->cx->module->type_defs.ptr[data->id] : NULL;
  if (def != NULL && def->nfields == 1 && def->fields[0].ty == MIR_INT) {
    return mir_b_type_get(&fn->b, operand, data->id, 0, MIR_INT);
  }
  return is_plain_enum(fn->cx->module, ty) ? mir_b_alt_tag(&fn->b, operand) : operand;
}

static bool has_raw_pair(LowerFn *fn, MirValue optional, MirValue *out) {
  const MirTyData *data = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, optional));
  if (data->kind != MK_OPT) {
    return false;
  }
  if (data->elem == MIR_STR) {
    out[0] = mir_b_opt_is_some(&fn->b, optional);
    out[1] = mir_b_slot_with(&fn->b, MIR_STR, mir_b_opt_get(&fn->b, optional, MIR_STR), false);
    return true;
  }
  const MirTyData *elem = mir_ty_data(fn->cx->module, data->elem);
  const MirTypeDef *def = elem->kind == MK_TYPE ? &fn->cx->module->type_defs.ptr[elem->id] : NULL;
  const bool wrapped = def != NULL && def->nfields == 1 && def->fields[0].ty == MIR_INT;
  if (data->elem != MIR_INT && !wrapped && !is_plain_enum(fn->cx->module, data->elem)) {
    return false;
  }
  const MirValue present = mir_b_opt_is_some(&fn->b, optional);
  MirValue payload = mir_b_opt_get(&fn->b, optional, data->elem);
  if (wrapped) {
    payload = mir_b_type_get(&fn->b, payload, elem->id, 0, MIR_INT);
  } else if (data->elem != MIR_INT) {
    payload = fn_emit1(fn, MOP_AltTag, payload, mir_imm_none(), MIR_INT);
  }
  out[0] = present;
  out[1] = mir_b_select(&fn->b, present, payload, mir_b_iconst(&fn->b, 0));
  return true;
}

/* The C callback of a closure a native takes (`fn(V) V`, `fn(T, T) Int`): `cb(env, &p1, ..., &pn)`. Each argument arrives by
 * address and is loaded for the call. A closure that answers its own first parameter's type (`fn(V) V`) replaces the value
 * at `&p1` in place and the callback returns nothing; any other result is the callback's return. */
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
  uint32_t params = sig->count;
  if (ret != MIR_VOID && params > 0 && fn_is_result_kind(sig->kinds[params - 1])) {
    params--;
  }
  uint32_t next = 0, used = 0;
  fn->native_moves = 0;
  for (uint32_t at = 0; at < params; at++) {
    const uint8_t kind = sig->kinds[at];
    if (kind == NS_ELEM_DESC || kind == NS_KEY_DESC || kind == NS_VAL_DESC) {
      if (!descriptor_argument(fn, kind, args, nargs, &out[used++])) {
        return false;
      }
    } else if (kind == NS_CMP_FN && next < nargs && next > 0 && at + 1 < params) {
      const MirTy recv_ty = mir_b_ty(&fn->b, args[0]);
      const MirTyData *receiver = mir_ty_data(fn->cx->module, recv_ty);
      const MirTy closure = mir_b_ty(&fn->b, args[next]);
      const bool map = mir_ty_is_map_or_set(fn->cx->module, recv_ty) && receiver->nargs >= 2;
      const uint32_t thunk = receiver->kind == MK_LIST || map ? fn_closure_thunk(fn, closure, map) : MIR_NONE;
      if (thunk == MIR_NONE) {
        return false;
      }
      fn->update_thunk = map ? thunk : MIR_NONE;
      fn->update_map = map ? recv_ty : MIR_NONE;
      out[used++] = fn_emit0(fn, MOP_FuncAddr, mir_imm_func(thunk), MIR_PTR);
      out[used++] = args[next++];
      at++;
    } else if (kind == NS_HAS_RAW && next < nargs) {
      if (!has_raw_pair(fn, args[next++], &out[used])) {
        return false;
      }
      used += 2;
      at++;
    } else if (next < nargs) {
      const bool declared = next > 0 && next < 32 && (fn->native_arg_moves >> next & 1u) != 0;
      if ((declared || (kind == NS_ADDR_MUT && at > 0)) && used < 32 &&
          mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, args[next]))) {
        fn->native_moves |= 1u << used;
      }
      MirValue operand = args[next++];
      const bool taken = used < 32 && (fn->native_moves >> used & 1u) != 0;
      if (taken && spilled_by_address(fn, operand)) {
        operand = fn_move_out_of_scope(fn, operand);
      }
      out[used++] = kind == NS_ADDR_IN || kind == NS_ADDR_MUT ? fn_spill_operand(fn, operand, taken)
                    : kind == NS_VALUE                         ? fn_native_scalar(fn, operand)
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
  const MirTyData *data = mir_ty_data(fn->cx->module, ret);
  const bool optional = data->kind == MK_OPT && sig->status;
  const bool whole_value = optional && fn->native_value_ty == ret;
  const uint8_t last = sig->count > 0 ? sig->kinds[sig->count - 1] : NS_VALUE;
  const bool text = optional && data->elem == MIR_STR && last == NS_STR_MUT;
  const bool whole = data->kind == MK_OPT && !sig->status && sig->count > 0 && last == NS_ADDR_MUT;
  const bool listed = optional && last == NS_VEC_MUT && data->elem != MIR_STR;
  if (!(scalar || optional || whole) || (last != NS_ADDR_MUT && last != NS_OUT_SCALAR && !text && !listed)) {
    return MIR_NONE;
  }
  const MirValue slot = mir_b_slot(&fn->b, optional && !whole_value ? data->elem : ret);
  if (text) {
    mir_b_store(&fn->b, slot, mir_b_str_cstr(&fn->b, ""));
  }
  return slot;
}

MirValue fn_optional_from_status(LowerFn *fn, MsName name, MirValue *wanted, uint32_t count, MirTy ret, MirValue slot) {
  const uint32_t external = fn_runtime_extern(fn, name, wanted, count, MIR_UINT8);
  const MirValue status = mir_b_call_rt(&fn->b, external, wanted, count);
  const MirValue zero = mir_b_emit0(&fn->b, MOP_IConst, mir_imm_int(0), MIR_UINT8);
  const MirValue present = mir_b_icmp(&fn->b, MCC_NE, status, zero);
  const LowerPick pick = lower_pick_begin(&fn->b, present, ret, MM_MOVE);
  const bool whole = fn->native_value_ty == ret;
  const MirTy payload = whole ? ret : mir_ty_data(fn->cx->module, ret)->elem;
  const MirValue value = mir_b_load_or_take(&fn->b, slot, payload, mir_needs_drop(fn->cx->module, payload));
  const MirValue some = whole ? value : mir_b_opt_some(&fn->b, value, ret);
  lower_pick_else(&fn->b, &pick, some);
  const MirValue result = lower_pick_end(&fn->b, &pick, mir_b_opt_none(&fn->b, ret));
  fn_own_if_drop(fn, result);
  return result;
}

/* ---- externs that return `T!` ---- */

/* The stdlib function named `name`, or MIR_NONE when core is not loaded. */
static uint32_t find_native_source_fn(LowerFn *fn, const char *name) {
  Lower *cx = fn->cx;
  const MsSymbolList *symbols = &cx->program->symbols;
  for (MsSymbolId id = 1; id < symbols->len; id++) {
    const MsSymbol *symbol = &symbols->ptr[id];
    if (symbol->kind == MS_SYMBOL_FN && symbol->native == MS_NATIVE_SOURCE &&
        ms_span_is_text(ms_names_span(cx->program->names, symbol->name), name)) {
      const LowerTarget target = lower_symbol_target(cx, id);
      return lower_instance(cx, &target, NULL, 0, &fn->subst);
    }
  }
  return MIR_NONE;
}

/* The `Error` an `ok_or` call that leaves its cause out answers: kind ENOENT, naming the file and line of the call. */
MirValue fn_missing_value(LowerFn *fn, MsPos at) {
  Lower *cx = fn->cx;
  const uint32_t build = find_native_source_fn(fn, "status_error_text");
  if (build == MIR_NONE) {
    return fn_fail(fn, "`ok_or` without a cause needs core's Error builder"), MIR_NONE;
  }
  const MsSpan path = cx->module->files.ptr[fn->file];
  size_t base = path.len;
  while (base > 0 && path.ptr[base - 1] != '/' && path.ptr[base - 1] != '\\') {
    base--;
  }
  MsStrBuild said = ms_strbuild_new();
  ms_strbuild_append_text(&said, "missing value at ");
  ms_strbuild_append(&said, (MsSpan){path.ptr + base, path.len - base});
  ms_strbuild_printf(&said, ":%u", at.line);
  const MirValue text = fn_clone(fn, mir_b_str_lit(&fn->b, ms_strbuild_span(&said)), MIR_STR);
  ms_strbuild_free(&said);
  const MirValue kind = fn_clone(fn, mir_b_str_cstr(&fn->b, "ENOENT"), MIR_STR);
  const MirValue dash = mir_b_str_cstr(&fn->b, "-");
  const MirValue empty = mir_b_str_cstr(&fn->b, "");
  const MirValue args[4] = {dash, kind, empty, text};
  const MirValue error = mir_b_call(&fn->b, build, args, 4);
  fn_own_result(fn, error);
  return error;
}

/* The Result alternative of `ret` and its ok payload type, or false when `ret` is not a Result. */
static bool result_alt(const LowerFn *fn, MirTy ret, uint32_t *alt, MirTy *payload) {
  const MirModule *module = fn->cx->module;
  const MirTyData *data = mir_ty_data(module, ret);
  if (data->kind != MK_ALT || module->alts.ptr[data->id].std != MSTD_RESULT) {
    return false;
  }
  const MirCaseDef *ok = &module->alts.ptr[data->id].cases[0];
  *alt = data->id;
  *payload = ok->nfields > 0 ? ok->fields[0].ty : MIR_VOID;
  return true;
}

static MirValue build_result(LowerFn *fn, uint32_t alt, uint32_t which, MirValue payload, MirTy ret) {
  return mir_b_emit1(&fn->b, MOP_AltNew, payload, mir_imm_case(alt, which), ret);
}

/* How the file that declares the native words a status: its `// ms: words NUMBER TEXT` header lines, one per line
 * of the string ("" when it has none or the native is the runtime's own). */
static MirValue status_words_text(LowerFn *fn, uint32_t module) {
  if (module >= fn->cx->program->modules.len) {
    return mir_b_str_cstr(&fn->b, "");
  }
  MsDirectives header = ms_directives_header(fn->cx->program->modules.ptr[module].source);
  MsStrBuild text = ms_strbuild_new();
  for (size_t at = 0; at < header.words.len; at++) {
    ms_strbuild_append(&text, header.words.ptr[at]);
    ms_strbuild_append_text(&text, "\n");
  }
  ms_directives_free(&header);
  MsString owned = ms_strbuild_finish(&text);
  const MirValue literal = mir_b_str_lit(&fn->b, ms_string_span(&owned));
  ms_string_release(&owned);
  return literal;
}

/* The parameter kind a bundled native takes an operand as: an optional, or a record of optionals (`JsonLimits`), is
 * presence flags with payloads; anything else is one parameter. */
static uint8_t derived_kind(LowerFn *fn, MirValue operand) {
  const MirTyData *data = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, operand));
  if (data->kind == MK_OPT) {
    return NS_HAS_RAW;
  }
  if (data->kind != MK_TYPE) {
    return NS_VALUE;
  }
  const MirTypeDef *def = &fn->cx->module->type_defs.ptr[data->id];
  for (uint32_t field = 0; field < def->nfields; field++) {
    if (mir_ty_data(fn->cx->module, def->fields[field].ty)->kind != MK_OPT) {
      return NS_VALUE;
    }
  }
  return def->nfields > 0 ? NS_HAS_RAW : NS_VALUE;
}

bool fn_optional_extern_call(LowerFn *fn, MsName name, uint32_t module, const MirValue *args, uint32_t nargs, MirTy ret, MirValue *out) {
  uint32_t alt = 0;
  MirTy payload = MIR_VOID;
  const MirTyData *data = mir_ty_data(fn->cx->module, ret);
  if (ms_native_sig_find(ms_names_span(&fn->cx->module->names, name)) != NULL || module >= fn->cx->program->modules.len ||
      ms_check_is_user_module(fn->cx->program, module) || data->kind != MK_OPT || mir_ty_data(fn->cx->module, data->elem)->kind == MK_PTR || result_alt(fn, ret, &alt, &payload) ||
      nargs + 1 > NS_MAX_PARAMS) {
    return false;
  }
  MirValue wanted[NS_MAX_PARAMS];
  for (uint32_t at = 0; at < nargs; at++) {
    wanted[at] = fn_native_scalar(fn, args[at]);
  }
  const MirValue slot = mir_b_slot(&fn->b, data->elem);
  wanted[nargs] = slot;
  fn->native_value_ty = MIR_NONE;
  *out = fn_optional_from_status(fn, name, wanted, nargs + 1, ret, slot);
  return true;
}

bool fn_status_call(LowerFn *fn, MsName name, uint32_t module, const MirValue *args, uint32_t nargs, MirTy ret,
                    MirValue *out) {
  uint32_t alt = 0;
  MirTy payload_ty = MIR_VOID;
  const MsNativeSig *sig = ms_native_sig_find(ms_names_span(&fn->cx->module->names, name));
  /* A bundled `extern fn` with no table entry is called by its declaration alone: its operands, then the out slot of
   * an ok payload, then the error string. */
  const bool derived = sig == NULL && module < fn->cx->program->modules.len && !ms_check_is_user_module(fn->cx->program, module);
  if ((sig == NULL && !derived) || (sig != NULL && !sig->status) || !result_alt(fn, ret, &alt, &payload_ty) ||
      nargs + 2 > NS_MAX_PARAMS) {
    return false;
  }
  uint32_t tree_ctor = MIR_NONE;
  if (ms_span_is_text(ms_names_span(&fn->cx->module->names, name), "msstd_json_decode") &&
      mir_json_tree_shape(fn->cx->module, payload_ty)) {
    /* The untyped tree is built by the runtime through a constructor of this layout, not read through its
     * shape; the call's last operand, `ignore_unknown_fields`, has no meaning there. */
    tree_ctor = mir_json_tree_ctor(fn->cx->module, payload_ty);
    name = mir_name(fn->cx->module, ms_span_of_text("msstd_json_parse_tree"));
    sig = ms_native_sig_find(ms_span_of_text("msstd_json_parse_tree"));
    if (tree_ctor == MIR_NONE || sig == NULL || nargs == 0) {
      return false;
    }
    nargs--;
  }
  const bool has_err = derived || (sig->count > 0 && sig->kinds[sig->count - 1] == NS_ERR_SLOT);
  /* `T?!`: the runtime writes a `T` and answers `MS_STATUS_NONE` for none. */
  const MirTy ok_ty = payload_ty;
  const bool ends = mir_ty_data(fn->cx->module, ok_ty)->kind == MK_OPT;
  if (ends) {
    payload_ty = mir_ty_data(fn->cx->module, ok_ty)->elem;
  }
  const bool has_out = payload_ty != MIR_VOID;
  bool by_shape = false;
  for (uint32_t at = 0; !derived && at < sig->count; at++) {
    by_shape = by_shape || sig->kinds[at] == NS_SHAPE;
  }
  /* A native that fills a value by shape still takes its out address when the value is `Void`: it gets a scratch slot. */
  const uint32_t err_params = has_err ? 1u : 0u;
  const bool scratch_out = !has_out && by_shape && sig->count > err_params &&
                           sig->kinds[sig->count - err_params - 1] == NS_ADDR_MUT;
  const uint32_t tail = err_params + (has_out || scratch_out ? 1u : 0u);
  if (!derived && sig->count < tail) {
    return false;
  }
  const uint32_t operands = derived ? nargs : sig->count - tail;
  const uint32_t error_function = find_native_source_fn(fn, "msstd_status_error");
  if (error_function == MIR_NONE) {
    return false;
  }
  MirValue wanted[NS_MAX_PARAMS];
  uint32_t count = 0;
  uint32_t source = 0;
  fn->native_moves = 0;
  uint32_t shape_at = NS_MAX_PARAMS;
  MirTy shape_ty = payload_ty;
  bool shape_from_operand = false;
  for (uint32_t at = 0; at < operands; at++) {
    /* Derived: an optional is a presence flag and its payload; any other operand goes through as it is. */
    const uint8_t kind = !derived ? sig->kinds[at] : derived_kind(fn, args[at]);
    if (count + 4 > NS_MAX_PARAMS) {
      return false;
    }
    if (kind == NS_SHAPE) {
      shape_at = count++;
    } else if (kind == NS_ELEM_DESC || kind == NS_KEY_DESC || kind == NS_VAL_DESC) {
      if (!descriptor_argument(fn, kind, args, nargs, &wanted[count++])) {
        return false;
      }
    } else if (kind == NS_HAS_RAW && source < nargs) {
      const MirValue operand = args[source++];
      const MirTyData *record = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, operand));
      if (record->kind != MK_TYPE) {
        if (!has_raw_pair(fn, operand, &wanted[count])) {
          return false;
        }
        count += 2;
        at += derived ? 0u : 1u;
        continue;
      }
      /* A record of optional Ints (`JsonLimits`) is one operand for one pair per field. */
      const MirTypeDef *def = &fn->cx->module->type_defs.ptr[record->id];
      for (uint32_t field = 0; field < def->nfields; field++) {
        if ((!derived && (at + 1 >= operands || sig->kinds[at] != NS_HAS_RAW)) || count + 4 > NS_MAX_PARAMS) {
          return false;
        }
        const MirValue value = mir_b_type_get(&fn->b, operand, record->id, field, def->fields[field].ty);
        if (!has_raw_pair(fn, value, &wanted[count])) {
          return false;
        }
        count += 2;
        at += derived ? 0u : 2u;
      }
      at -= derived ? 0u : 1u;
    } else if (kind == NS_ADDR_IN && by_shape && source < nargs) {
      const MirValue operand = args[source++];
      const MirTy ty = mir_b_ty(&fn->b, operand);
      if (!shape_from_operand) {
        shape_ty = ty;
        shape_from_operand = true;
      }
      wanted[count++] = mir_b_slot_with(&fn->b, ty, operand, false);
    } else if (kind == NS_VALUE_DESC && tree_ctor != MIR_NONE) {
      wanted[count++] = mir_b_type_desc(&fn->b, payload_ty);
    } else if (kind == NS_TREE_CTOR && tree_ctor != MIR_NONE) {
      wanted[count++] = fn_emit0(fn, MOP_FuncAddr, mir_imm_func(tree_ctor), MIR_PTR);
    } else if (kind == NS_VALUE_DESC) {
      return false;
    } else if (source < nargs) {
      /* An operand the declaration takes (`move handler: fn`) belongs to the runtime once the call is made. */
      if (source < 32 && (fn->native_arg_moves >> source & 1u) != 0 && count < 32 &&
          mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, args[source]))) {
        fn->native_moves |= 1u << count;
      }
      wanted[count++] = kind == NS_VALUE ? fn_native_scalar(fn, args[source]) : args[source];
      source++;
    } else {
      return false;
    }
  }
  if (source != nargs) {
    return false;
  }
  if (shape_at != NS_MAX_PARAMS) {
    wanted[shape_at] = fn_shape(fn, shape_ty);
  }
  MirValue out_slot = MIR_NONE;
  MirValue err_slot = MIR_NONE;
  if (has_out) {
    out_slot = mir_b_slot(&fn->b, payload_ty);
    wanted[count++] = out_slot;
  }
  if (scratch_out) {
    wanted[count++] = mir_b_slot(&fn->b, MIR_INT);
  }
  if (has_err) {
    err_slot = mir_b_slot(&fn->b, MIR_STR);
    mir_b_store(&fn->b, err_slot, mir_b_str_cstr(&fn->b, ""));
    wanted[count++] = err_slot;
  }
  const uint32_t external = fn_runtime_extern(fn, name, wanted, count, MIR_UINT8);
  const MirValue status = mir_b_call_rt(&fn->b, external, wanted, count);
  const MirValue zero = mir_b_emit0(&fn->b, MOP_IConst, mir_imm_int(0), MIR_UINT8);
  MirValue failed = mir_b_icmp(&fn->b, MCC_NE, status, zero);
  if (ends) {
    const MirValue end = mir_b_emit0(&fn->b, MOP_IConst, mir_imm_int(MS_STATUS_NONE), MIR_UINT8);
    const MirValue other = mir_b_icmp(&fn->b, MCC_NE, status, end);
    failed = mir_b_emit2(&fn->b, MOP_And, failed, other, mir_imm_none(), MIR_BOOL);
  }
  const MirBlock ok_block = mir_b_new_block(&fn->b);
  const MirBlock fail_block = mir_b_new_block(&fn->b);
  const MirBlock join = mir_b_new_block(&fn->b);
  const MirValue result = mir_b_add_block_param(&fn->b, join, ret, MM_MOVE);
  mir_b_cond_seal(&fn->b, failed, fail_block, ok_block);
  mir_b_switch_to(&fn->b, ok_block);
  /* The payload is read only where the native wrote it: a status that ends the stream leaves the slot empty. */
  const bool takes_payload = mir_needs_drop(fn->cx->module, payload_ty);
  MirValue success;
  if (ends) {
    const MirValue some_ok = mir_b_icmp(&fn->b, MCC_EQ, status, zero);
    const MirBlock some_block = mir_b_new_block(&fn->b);
    const MirBlock none_block = mir_b_new_block(&fn->b);
    mir_b_cond_enter(&fn->b, some_ok, some_block, none_block);
    const MirValue value = has_out ? mir_b_load_or_take(&fn->b, out_slot, payload_ty, takes_payload) : mir_b_unit(&fn->b);
    const MirValue some = mir_b_opt_some(&fn->b, value, ok_ty);
    const MirValue ok_some = build_result(fn, alt, 0, some, ret);
    mir_b_br(&fn->b, join, &ok_some, 1);
    mir_b_switch_to(&fn->b, none_block);
    const MirValue none = mir_b_opt_none(&fn->b, ok_ty);
    success = build_result(fn, alt, 0, none, ret);
  } else {
    const MirValue value = has_out ? mir_b_load_or_take(&fn->b, out_slot, payload_ty, takes_payload) : mir_b_unit(&fn->b);
    success = build_result(fn, alt, 0, value, ret);
  }
  mir_b_br(&fn->b, join, &success, 1);
  mir_b_switch_to(&fn->b, fail_block);
  const MirValue said = has_err ? mir_b_take(&fn->b, err_slot, MIR_STR)
                                : mir_b_clone(&fn->b, mir_b_str_cstr(&fn->b, ""), MIR_STR); /* an owned one: the callee takes it */
  const MirValue error_args[3] = {status, said, status_words_text(fn, module)};
  const MirValue error = mir_b_call(&fn->b, error_function, error_args, 3); /* `said` is a `move` parameter: the callee owns it */
  const MirValue failure = build_result(fn, alt, 1, error, ret);
  mir_b_br(&fn->b, join, &failure, 1);
  mir_b_enter(&fn->b, join);
  fn_own_if_drop(fn, result);
  if (sig != NULL && sig->borrows) {
    FN_PUSH(fn, fn->native_views, fn->nnative_views, fn->cnative_views, result);
  }
  *out = result;
  return true;
}

/* ---- externs that move one generic value or read one through its shape ---- */

/* A generic value `msrt_promise_put[T](id, move value: T, failed)`, `msrt_promise_take[T](id) T?`, or a shape-reading
 * extern (`msstd_test_repr`, `msstd_value_equals`): fills shape/descriptor parameters, spills address operands, and
 * converts trailing status+out optional returns. False when `sig` takes neither a value descriptor nor a shape table. */
bool fn_value_extern_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret, MirTy first_type_arg,
                          MirValue *out) {
  const MsNativeSig *sig = ms_native_sig_find(ms_names_span(&fn->cx->module->names, name));
  if (sig == NULL || sig->count > NS_MAX_PARAMS) {
    return false;
  }
  bool described = false;
  for (uint32_t at = 0; at < sig->count; at++) {
    described = described || sig->kinds[at] == NS_VALUE_DESC || sig->kinds[at] == NS_SHAPE;
  }
  if (!described) {
    return false;
  }
  const MirTyData *optional = mir_ty_data(fn->cx->module, ret);
  const bool takes_out = optional->kind == MK_OPT && sig->count > 0 && sig->kinds[sig->count - 1] == NS_ADDR_MUT;
  if (sig->status && !takes_out) {
    return false;
  }
  MirValue wanted[NS_MAX_PARAMS];
  uint32_t used = 0;
  uint32_t next = 0;
  /* `T?` of a nullable `T` is `T`: the runtime then writes the whole nullable value, not a payload inside it. */
  MirTy value_ty = takes_out ? (first_type_arg == ret ? ret : optional->elem) : MIR_NONE;
  MirValue out_slot = MIR_NONE;
  uint32_t shape_at = NS_MAX_PARAMS;
  bool has_shape = false;
  for (uint32_t at = 0; at < sig->count; at++) {
    const uint8_t kind = sig->kinds[at];
    if (kind == NS_SHAPE) {
      has_shape = true;
      if (at + 1 < sig->count && sig->kinds[at + 1] == NS_ADDR_IN && next < nargs) {
        value_ty = mir_b_ty(&fn->b, args[next]);
        wanted[used++] = fn_shape(fn, value_ty);
      } else {
        shape_at = used++; /* filled once the operand's type is known */
      }
    } else if (kind == NS_ADDR_IN && has_shape && next < nargs) {
      const MirValue arg = args[next++];
      const MirTy arg_ty = mir_b_ty(&fn->b, arg);
      if (value_ty == MIR_NONE) {
        value_ty = arg_ty;
      }
      wanted[used++] = mir_b_slot_with(&fn->b, arg_ty, arg, false);
    } else if (kind == NS_STR_MUT && has_shape && at + 1 == sig->count && ret == MIR_STR) {
      continue; /* the String result the runtime writes */
    } else if (kind == NS_VALUE_DESC) {
      if (value_ty == MIR_NONE) {
        for (uint32_t scan = at; scan < sig->count && value_ty == MIR_NONE; scan++) {
          value_ty = sig->kinds[scan] == NS_ADDR_MUT && next < nargs ? mir_b_ty(&fn->b, args[next]) : MIR_NONE;
        }
        if (value_ty == MIR_NONE && next < nargs) {
          value_ty = mir_b_ty(&fn->b, args[next]);
        }
      }
      wanted[used++] = mir_b_type_desc(&fn->b, value_ty);
    } else if (takes_out && at + 1 == sig->count) {
      out_slot = mir_b_slot(&fn->b, value_ty);
      wanted[used++] = out_slot;
    } else if (kind == NS_ADDR_MUT && next < nargs) {
      const MirTy ty = mir_b_ty(&fn->b, args[next]);
      value_ty = ty;
      wanted[used++] = mir_b_slot_with(&fn->b, ty, args[next++], mir_needs_drop(fn->cx->module, ty));
    } else if (next < nargs) {
      wanted[used++] = args[next++];
    } else {
      return false;
    }
  }
  if (next != nargs) {
    return false;
  }
  if (shape_at != NS_MAX_PARAMS) {
    if (value_ty == MIR_NONE) {
      if (nargs == 0) {
        return false;
      }
      value_ty = mir_b_ty(&fn->b, args[0]);
    }
    wanted[shape_at] = fn_shape(fn, value_ty);
  }
  if (!takes_out) {
    *out = fn_runtime_call(fn, name, wanted, used, ret);
    return true;
  }
  fn->native_value_ty = value_ty;
  *out = fn_optional_from_status(fn, name, wanted, used, ret, out_slot);
  fn->native_value_ty = MIR_NONE;
  return true;
}

/* ---- optimizer roles and twin tags for runtime functions ---- */

static MirRole string_role(MsSpan name) {
  static const struct {
    const char *name;
    MirRole role;
  } table[] = {{"msrt_bytesbuilder_append", MR_BYTES_APPEND},
               {"msrt_bytes_concat", MR_BYTES_CONCAT},
               {"msrt_list_sorted", MR_LIST_SORTED},
               {"msrt_list_sort_in_place", MR_LIST_SORT_IN_PLACE},
               {"msrt_bytes_read_word", MR_BYTES_READ_WORD},
               {"msrt_bytes_index_of_byte", MR_BYTES_INDEX_OF_BYTE},
               {"msrt_string_parse_int", MR_STRING_PARSE_INT},
               {"msrt_string_contains", MR_STRING_CONTAINS},
               {"msrt_string_eq", MR_STRING_EQ},
               {"msrt_string_compare", MR_STRING_COMPARE},
               {"msrt_string_starts_with", MR_STRING_STARTS_WITH},
               {"msrt_string_ends_with", MR_STRING_ENDS_WITH},
               {"msrt_string_slice", MR_STRING_SLICE},
               {"msrt_string_scalar_at", MR_STRING_SCALAR_AT},
               {"msrt_string_to_bytes", MR_STRING_TO_BYTES},
               {"msrt_bytesbuilder_reserve", MR_BYTES_RESERVE}};
  for (size_t at = 0; at < sizeof table / sizeof table[0]; at++) {
    if (ms_span_is_text(name, table[at].name)) {
      return table[at].role;
    }
  }
  return MR_NONE;
}

static MirRole probe_role(const MirModule *module, MsSpan name, MirTy first) {
  const bool set = ms_span_is_text(name, "msrt_set_contains");
  const bool map = ms_span_is_text(name, "msrt_map_contains") || ms_span_is_text(name, "msrt_map_get") ||
                   ms_span_is_text(name, "msrt_map_get_ptr");
  const MirTyData *data = mir_ty_data(module, first);
  if ((!set && !map) || !mir_ty_is_map_or_set(module, first) || data->nargs < (set ? 1u : 2u)) {
    return MR_NONE;
  }
  if (set) {
    if (data->nargs != 1) {
      return MR_NONE;
    }
    return data->args[0] == MIR_INT ? MR_SET_PROBE_INT : data->args[0] == MIR_STR ? MR_SET_PROBE_STR : MR_NONE;
  }
  const MirTy value = data->args[1];
  const bool reads_word = ms_span_is_text(name, "msrt_map_get");
  if (data->nargs != 2 || (reads_word && value != MIR_INT && value != MIR_FLOAT)) {
    return MR_NONE;
  }
  return data->args[0] == MIR_INT ? MR_MAP_PROBE_INT : data->args[0] == MIR_STR ? MR_MAP_PROBE_STR : MR_NONE;
}

MirRole fn_native_role(const MirModule *module, MsSpan name, MirTy first) {
  if (ms_span_is_text(name, "msrt_panic")) {
    return MR_POSTS_FAULT;
  }
  const MirRole probe = probe_role(module, name, first);
  return probe != MR_NONE ? probe : string_role(name);
}

bool fn_native_takes_dying(const struct MsNativeSig *sig) {
  if (sig == NULL || sig->count == 0 || (sig->kinds[0] != NS_VEC_IN && sig->kinds[0] != NS_STR_IN)) {
    return false;
  }
  char stack[128];
  const size_t length = __builtin_strlen(sig->name);
  const MsNativeSig *taker = NULL;
  if (length + 6 <= sizeof stack) {
    __builtin_memcpy(stack, sig->name, length);
    __builtin_memcpy(stack + length, "_take", 6);
    taker = ms_native_sig_find(ms_span_of((const uint8_t *)stack, length + 5));
  } else {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append(&text, ms_span_of((const uint8_t *)sig->name, length));
    ms_strbuild_append_text(&text, "_take");
    taker = ms_native_sig_find(ms_strbuild_span(&text));
    ms_strbuild_free(&text);
  }
  return taker != NULL && taker->count > 0 &&
         taker->kinds[0] == (sig->kinds[0] == NS_VEC_IN ? NS_VEC_MUT : NS_STR_MUT);
}

