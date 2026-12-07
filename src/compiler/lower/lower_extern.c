/* compiler/lower/lower_extern.c: calls to extern declarations whose runtime function takes more than the written
 * operands: a status and an out slot (`T!`), the shape table of the value it reads, or the descriptor and address
 * of a generic value. The extern's `ms-sig` header says which. */
#include "abi/status.h"
#include "compiler/lower/lower_fn.h"
#include "compiler/check/effects_directives.h"
#include "compiler/mir/mir_json_tree.h"
#include "compiler/natives/native_sigs.h"
#include "compiler/mir/mir_analysis.h"

/* ---- externs that return `T!` ---- */

/* The stdlib function that builds the `Error` of a failed status, or MIR_NONE when core is not loaded. */
static uint32_t status_error_function(LowerFn *fn) {
  Lower *cx = fn->cx;
  const MsSymbolList *symbols = &cx->program->symbols;
  for (MsSymbolId id = 1; id < symbols->len; id++) {
    const MsSymbol *symbol = &symbols->ptr[id];
    if (symbol->kind == MS_SYMBOL_FN && symbol->native == MS_NATIVE_SOURCE &&
        ms_span_is_text(ms_names_span(cx->program->names, symbol->name), "msstd_status_error")) {
      const LowerTarget target = lower_symbol_target(cx, id);
      return lower_instance(cx, &target, NULL, 0, &fn->subst);
    }
  }
  return MIR_NONE;
}

static MirValue stack_slot(LowerFn *fn, MirTy ty) {
  const MirImm of_type = {.tag = MI_TY, .a = ty};
  return mir_b_emit(&fn->b, MOP_Slot, NULL, 0, of_type, MIR_PTR);
}

static MirValue string_span_literal(LowerFn *fn, MsSpan text) {
  const MirImm imm = {.tag = MI_STR, .a = mir_add_string(fn->cx->module, text)};
  return mir_b_emit(&fn->b, MOP_StrLit, NULL, 0, imm, MIR_STR);
}

static MirValue string_literal(LowerFn *fn, const char *text) {
  return string_span_literal(fn, ms_span_of_text(text));
}

/* The `Error` an `ok_or` call that leaves its cause out answers: kind ENOENT, naming the file and line of the call. */
MirValue fn_missing_value(LowerFn *fn, MsPos at) {
  Lower *cx = fn->cx;
  const MsSymbolList *symbols = &cx->program->symbols;
  uint32_t build = MIR_NONE;
  for (MsSymbolId id = 1; id < symbols->len && build == MIR_NONE; id++) {
    const MsSymbol *symbol = &symbols->ptr[id];
    if (symbol->kind == MS_SYMBOL_FN && symbol->native == MS_NATIVE_SOURCE &&
        ms_span_is_text(ms_names_span(cx->program->names, symbol->name), "status_error_text")) {
      const LowerTarget target = lower_symbol_target(cx, id);
      build = lower_instance(cx, &target, NULL, 0, &fn->subst);
    }
  }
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
  const MirValue text = fn_emit(fn, MOP_Clone, &(MirValue){string_span_literal(fn, ms_strbuild_span(&said))}, 1, (MirImm){0}, MIR_STR);
  ms_strbuild_free(&said);
  const MirValue kind = fn_emit(fn, MOP_Clone, &(MirValue){string_literal(fn, "ENOENT")}, 1, (MirImm){0}, MIR_STR);
  const MirValue args[4] = {string_literal(fn, "-"), kind, string_literal(fn, ""), text};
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
  const MirImm imm = {.tag = MI_CASE, .a = alt, .b = which};
  return mir_b_emit(&fn->b, MOP_AltNew, &payload, 1, imm, ret);
}

/* How the file that declares the native words a status: its `// ms: words NUMBER TEXT` header lines, one per line
 * of the string ("" when it has none or the native is the runtime's own). */
static MirValue status_words_text(LowerFn *fn, uint32_t module) {
  if (module >= fn->cx->program->modules.len) {
    return string_literal(fn, "");
  }
  MsDirectives header = ms_directives_header(fn->cx->program->modules.ptr[module].source);
  MsStrBuild text = ms_strbuild_new();
  for (size_t at = 0; at < header.words.len; at++) {
    ms_strbuild_append(&text, header.words.ptr[at]);
    ms_strbuild_append_text(&text, "\n");
  }
  ms_directives_free(&header);
  MsString owned = ms_strbuild_finish(&text);
  const MirValue literal = string_span_literal(fn, ms_string_span(&owned));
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
  const uint32_t error_function = status_error_function(fn);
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
      if (!fn_descriptor_argument(fn, kind, args, nargs, &wanted[count++])) {
        return false;
      }
    } else if (kind == NS_HAS_RAW && source < nargs) {
      const MirValue operand = args[source++];
      const MirTyData *record = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, operand));
      if (record->kind != MK_TYPE) {
        if (!fn_has_raw_pair(fn, operand, &wanted[count])) {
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
        const MirImm imm = {.tag = MI_FIELD, .a = record->id, .b = field};
        const MirValue value = mir_b_emit(&fn->b, MOP_TypeGet, &operand, 1, imm, def->fields[field].ty);
        if (!fn_has_raw_pair(fn, value, &wanted[count])) {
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
      const MirImm of_type = {.tag = MI_TY, .a = ty};
      const MirValue slot = mir_b_emit(&fn->b, MOP_Slot, NULL, 0, of_type, MIR_PTR);
      const MirValue store[2] = {slot, operand};
      (void)mir_b_emit(&fn->b, MOP_Store, store, 2, (MirImm){0}, MIR_NONE);
      wanted[count++] = slot;
    } else if (kind == NS_VALUE_DESC && tree_ctor != MIR_NONE) {
      wanted[count++] = fn_emit(fn, MOP_TypeDesc, NULL, 0, (MirImm){.tag = MI_TY, .a = payload_ty}, MIR_PTR);
    } else if (kind == NS_TREE_CTOR && tree_ctor != MIR_NONE) {
      wanted[count++] = fn_emit(fn, MOP_FuncAddr, NULL, 0, (MirImm){.tag = MI_FUNC, .a = tree_ctor}, MIR_PTR);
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
    const MirImm of_type = {.tag = MI_TY, .a = shape_ty};
    wanted[shape_at] = fn_shape(fn, of_type.a);
  }
  MirValue out_slot = MIR_NONE;
  MirValue err_slot = MIR_NONE;
  if (has_out) {
    out_slot = stack_slot(fn, payload_ty);
    wanted[count++] = out_slot;
  }
  if (scratch_out) {
    wanted[count++] = stack_slot(fn, MIR_INT);
  }
  if (has_err) {
    err_slot = stack_slot(fn, MIR_STR);
    const MirValue empty = string_literal(fn, "");
    const MirValue store[2] = {err_slot, empty};
    (void)mir_b_emit(&fn->b, MOP_Store, store, 2, (MirImm){0}, MIR_NONE);
    wanted[count++] = err_slot;
  }
  const uint32_t external = fn_runtime_extern(fn, name, wanted, count, MIR_UINT8);
  const MirValue status = mir_b_call_rt(&fn->b, external, wanted, count);
  const MirValue zero = mir_b_emit(&fn->b, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = 0}, MIR_UINT8);
  MirValue failed = mir_b_icmp(&fn->b, MCC_NE, status, zero);
  if (ends) {
    const MirValue end = mir_b_emit(&fn->b, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = MS_STATUS_NONE}, MIR_UINT8);
    const MirValue other = mir_b_icmp(&fn->b, MCC_NE, status, end);
    const MirValue pair[2] = {failed, other};
    failed = mir_b_emit(&fn->b, MOP_And, pair, 2, (MirImm){0}, MIR_BOOL);
  }
  const MirBlock ok_block = mir_b_new_block(&fn->b);
  const MirBlock fail_block = mir_b_new_block(&fn->b);
  const MirBlock join = mir_b_new_block(&fn->b);
  const MirValue result = mir_b_add_block_param(&fn->b, join, ret, MM_MOVE);
  mir_b_br_if(&fn->b, failed, fail_block, NULL, 0, ok_block, NULL, 0);
  mir_b_seal_block(&fn->b, ok_block);
  mir_b_seal_block(&fn->b, fail_block);
  mir_b_switch_to(&fn->b, ok_block);
  /* The payload is read only where the native wrote it: a status that ends the stream leaves the slot empty. */
  const MirImm payload_imm = {.tag = MI_TY, .a = payload_ty};
  const MirOp read_op = mir_needs_drop(fn->cx->module, payload_ty) ? MOP_Take : MOP_Load;
  MirValue success;
  if (ends) {
    const MirValue some_ok = mir_b_icmp(&fn->b, MCC_EQ, status, zero);
    const MirBlock some_block = mir_b_new_block(&fn->b);
    const MirBlock none_block = mir_b_new_block(&fn->b);
    mir_b_br_if(&fn->b, some_ok, some_block, NULL, 0, none_block, NULL, 0);
    mir_b_seal_block(&fn->b, some_block);
    mir_b_seal_block(&fn->b, none_block);
    mir_b_switch_to(&fn->b, some_block);
    const MirValue value = has_out ? mir_b_emit(&fn->b, read_op, &out_slot, 1, payload_imm, payload_ty) : mir_b_unit(&fn->b);
    const MirValue some = mir_b_emit(&fn->b, MOP_OptSome, &value, 1, (MirImm){0}, ok_ty);
    const MirValue ok_some = build_result(fn, alt, 0, some, ret);
    mir_b_br(&fn->b, join, &ok_some, 1);
    mir_b_switch_to(&fn->b, none_block);
    const MirValue none = mir_b_emit(&fn->b, MOP_OptNone, NULL, 0, (MirImm){0}, ok_ty);
    success = build_result(fn, alt, 0, none, ret);
  } else {
    const MirValue value = has_out ? mir_b_emit(&fn->b, read_op, &out_slot, 1, payload_imm, payload_ty) : mir_b_unit(&fn->b);
    success = build_result(fn, alt, 0, value, ret);
  }
  mir_b_br(&fn->b, join, &success, 1);
  mir_b_switch_to(&fn->b, fail_block);
  MirValue said = MIR_NONE;
  if (has_err) {
    const MirImm of_type = {.tag = MI_TY, .a = MIR_STR};
    said = mir_b_emit(&fn->b, MOP_Take, &err_slot, 1, of_type, MIR_STR);
  } else {
    const MirValue empty = string_literal(fn, "");
    said = mir_b_emit(&fn->b, MOP_Clone, &empty, 1, (MirImm){0}, MIR_STR); /* an owned one: the callee takes it */
  }
  const MirValue error_args[3] = {status, said, status_words_text(fn, module)};
  const MirValue error = mir_b_call(&fn->b, error_function, error_args, 3); /* `said` is a `move` parameter: the callee owns it */
  const MirValue failure = build_result(fn, alt, 1, error, ret);
  mir_b_br(&fn->b, join, &failure, 1);
  mir_b_seal_block(&fn->b, join);
  mir_b_switch_to(&fn->b, join);
  if (mir_needs_drop(fn->cx->module, ret)) {
    fn_own(fn, fn_scope(fn), result);
  }
  if (sig != NULL && sig->borrows) {
    fn->native_views = fn_grow(fn, fn->native_views, &fn->cnative_views, fn->nnative_views, sizeof(MirValue));
    fn->native_views[fn->nnative_views++] = result;
  }
  *out = result;
  return true;
}

/* ---- externs that read a value through its shape ---- */

/* `msstd_test_repr[T](value)`: a native whose first parameter is the shape table gets the table of its first
 * operand's type, and an operand it reads through an address goes into a slot (a borrow). False when `sig` does not
 * take a shape table. */
bool fn_shape_extern_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret, MirValue *out) {
  const MsNativeSig *sig = ms_native_sig_find(ms_names_span(&fn->cx->module->names, name));
  if (sig == NULL || sig->status || sig->count == 0 || sig->kinds[0] != NS_SHAPE || nargs == 0 || nargs + 2 > NS_MAX_PARAMS) {
    return false;
  }
  const MirTy shape_ty = mir_b_ty(&fn->b, args[0]);
  const MirImm shape_type = {.tag = MI_TY, .a = shape_ty};
  MirValue wanted[NS_MAX_PARAMS];
  uint32_t count = 0;
  wanted[count++] = fn_shape(fn, shape_type.a);
  for (uint32_t source = 0; source < nargs; source++) {
    const MirTy ty = mir_b_ty(&fn->b, args[source]);
    if (count < sig->count && sig->kinds[count] == NS_ADDR_IN) {
      const MirImm of_type = {.tag = MI_TY, .a = ty};
      const MirValue slot = mir_b_emit(&fn->b, MOP_Slot, NULL, 0, of_type, MIR_PTR);
      const MirValue store[2] = {slot, args[source]};
      (void)mir_b_emit(&fn->b, MOP_Store, store, 2, (MirImm){0}, MIR_NONE);
      wanted[count++] = slot;
    } else {
      wanted[count++] = args[source];
    }
  }
  *out = fn_runtime_call(fn, name, wanted, count, ret);
  return true;
}

/* ---- externs that move one value of a generic type in or out ---- */

/* A generic value `msrt_promise_put[T](id, move value: T, failed)` hands the runtime the address of an owned slot
 * holding the value and the descriptor of its type; `msrt_promise_take[T](id) T?` gets a slot of the payload type
 * and answers whether it filled it. Returns false when `sig` takes no value descriptor. */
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
  MirValue wanted[NS_MAX_PARAMS];
  uint32_t used = 0;
  uint32_t next = 0;
  /* `T?` of a nullable `T` is `T`: the runtime then writes the whole nullable value, not a payload inside it. */
  MirTy value_ty = takes_out ? (first_type_arg == ret ? ret : optional->elem) : MIR_NONE;
  MirValue out_slot = MIR_NONE;
  uint32_t shape_at = NS_MAX_PARAMS;
  for (uint32_t at = 0; at < sig->count; at++) {
    const uint8_t kind = sig->kinds[at];
    if (kind == NS_SHAPE) {
      shape_at = used++; /* the table of the value the next address operand holds, filled once its type is known */
    } else if (kind == NS_ADDR_IN && shape_at != NS_MAX_PARAMS && next < nargs) {
      /* A borrowed value read through the shape table: it goes into a slot of its own. */
      value_ty = mir_b_ty(&fn->b, args[next]);
      const MirValue slot = stack_slot(fn, value_ty);
      const MirValue stored[2] = {slot, args[next++]};
      (void)mir_b_emit(&fn->b, MOP_Store, stored, 2, (MirImm){0}, MIR_NONE);
      wanted[used++] = slot;
    } else if (kind == NS_STR_MUT && shape_at != NS_MAX_PARAMS && at + 1 == sig->count && ret == MIR_STR) {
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
      const MirImm imm = {.tag = MI_TY, .a = value_ty};
      wanted[used++] = mir_b_emit(&fn->b, MOP_TypeDesc, NULL, 0, imm, MIR_PTR);
    } else if (takes_out && at + 1 == sig->count) {
      out_slot = stack_slot(fn, value_ty);
      wanted[used++] = out_slot;
    } else if (kind == NS_ADDR_MUT && next < nargs) {
      const MirTy ty = mir_b_ty(&fn->b, args[next]);
      value_ty = ty;
      const MirImm of_type = {.tag = MI_TY, .a = ty};
      const MirValue slot = mir_b_emit(&fn->b, MOP_Slot, NULL, 0, of_type, MIR_PTR);
      const MirValue stored[2] = {slot, args[next++]};
      (void)mir_b_emit(&fn->b, mir_needs_drop(fn->cx->module, ty) ? MOP_Put : MOP_Store, stored, 2, (MirImm){0}, MIR_NONE);
      wanted[used++] = slot;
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
    const MirImm of_type = {.tag = MI_TY, .a = value_ty};
    wanted[shape_at] = fn_shape(fn, of_type.a);
  }
  if (!takes_out) {
    *out = fn_runtime_call(fn, name, wanted, used, ret);
    return true;
  }
  const uint32_t external = fn_runtime_extern(fn, name, wanted, used, MIR_UINT8);
  const MirValue status = mir_b_call_rt(&fn->b, external, wanted, used);
  const MirValue zero = mir_b_emit(&fn->b, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = 0}, MIR_UINT8);
  const MirValue present = mir_b_icmp(&fn->b, MCC_NE, status, zero);
  const MirBlock some_block = mir_b_new_block(&fn->b);
  const MirBlock none_block = mir_b_new_block(&fn->b);
  const MirBlock join = mir_b_new_block(&fn->b);
  const MirValue result = mir_b_add_block_param(&fn->b, join, ret, MM_MOVE);
  mir_b_br_if(&fn->b, present, some_block, NULL, 0, none_block, NULL, 0);
  mir_b_seal_block(&fn->b, some_block);
  mir_b_seal_block(&fn->b, none_block);
  mir_b_switch_to(&fn->b, some_block);
  const MirImm of_type = {.tag = MI_TY, .a = value_ty};
  const MirValue value = mir_b_emit(&fn->b, mir_needs_drop(fn->cx->module, value_ty) ? MOP_Take : MOP_Load, &out_slot, 1,
                                    of_type, value_ty);
  /* A nullable payload (`T?` of `T = Int?`) is its own optional: the value read is the answer. */
  const MirValue some = value_ty == ret ? value : mir_b_emit(&fn->b, MOP_OptSome, &value, 1, (MirImm){0}, ret);
  mir_b_br(&fn->b, join, &some, 1);
  mir_b_switch_to(&fn->b, none_block);
  const MirValue none = mir_b_emit(&fn->b, MOP_OptNone, NULL, 0, (MirImm){0}, ret);
  mir_b_br(&fn->b, join, &none, 1);
  mir_b_seal_block(&fn->b, join);
  mir_b_switch_to(&fn->b, join);
  if (mir_needs_drop(fn->cx->module, ret)) {
    fn_own(fn, fn_scope(fn), result);
  }
  *out = result;
  return true;
}
