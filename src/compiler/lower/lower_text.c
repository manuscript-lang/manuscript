/* compiler/lower/lower_text.c: interpolated text. The pieces are evaluated left to right and joined by one call with
 * the role `MR_STRING_JOIN`, any number of pieces, an integer piece passed as an Int; `mir_expand` replaces it with the
 * length sum, the allocation and the copies. */
#include "compiler/lower/lower_fn.h"
#include "compiler/natives/native_sigs.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_pass.h"

enum { TEXT_MAX_PIECES = 16 }; /* pieces joined from a frame array; more come from the arena */

typedef struct TextPiece {
  MirValue value;
  bool is_int;
  bool borrowed; /* a String read in place: joining copies it, and a lone piece is cloned to be owned */
} TextPiece;

static MirValue call_join(LowerFn *fn, const char *prefix, uint32_t count, const MirTy *params, uint32_t nparams,
                          const MirValue *args, MirRole role) {
  MsStrBuild name = ms_strbuild_new();
  if (count == 0) {
    ms_strbuild_printf(&name, "%s", prefix);
  } else {
    ms_strbuild_printf(&name, "%s%u", prefix, count);
  }
  /* Each pattern of integer and string pieces is its own signature of the one runtime function. */
  MirParam *wanted = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirParam, (size_t)nparams + 1);
  for (uint32_t at = 0; at < nparams; at++) {
    wanted[at] = (MirParam){params[at], (uint8_t)MM_BORROW};
  }
  const MirExtern def = {.name = mir_name(fn->cx->module, ms_strbuild_span(&name)),
                         .params = wanted,
                         .nparams = nparams,
                         .ret = MIR_STR,
                         .fresh = true,
                         .leaf = true,
                         .role = (uint8_t)role};
  const uint32_t ext = mir_extern_intern(fn->cx->module, &def);
  ms_strbuild_free(&name);
  const MirValue result = mir_b_call_rt(&fn->b, ext, args, nparams);
  fn_own_result(fn, result);
  return result;
}

/* `left + right` on two Strings: the concat the string-growing pass recognises by its role. */
MirValue fn_string_concat(LowerFn *fn, MirValue left, MirValue right) {
  const MirTy params[2] = {MIR_STR, MIR_STR};
  const MirValue args[2] = {left, right};
  return call_join(fn, "msrt_string_concat", 0, params, 2, args, MR_STRING_CONCAT);
}

/* Joins the pieces in one call that `mir_expand` writes out: the sum of the lengths, one allocation, a copy of each
 * piece, and each Int written in decimal. Two strings stay a concat, which the append pass also recognises. */
static MirValue join_pieces(LowerFn *fn, const TextPiece *pieces, uint32_t count) {
  if (count == 1 && pieces[0].is_int) {
    const MirTy param = MIR_INT;
    return call_join(fn, "msrt_int_to_string", 0, &param, 1, &pieces[0].value, MR_INT_TO_STRING);
  }
  if (count == 1) {
    return pieces[0].borrowed ? fn_clone(fn, pieces[0].value, MIR_STR) : pieces[0].value;
  }
  MirTy params[TEXT_MAX_PIECES];
  MirValue args[TEXT_MAX_PIECES];
  bool ints = false;
  MirTy *wide = count <= TEXT_MAX_PIECES ? params : MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirTy, count);
  MirValue *values = count <= TEXT_MAX_PIECES ? args : MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, count);
  for (uint32_t index = 0; index < count; index++) {
    ints = ints || pieces[index].is_int;
    values[index] = pieces[index].value;
    wide[index] = pieces[index].is_int ? MIR_INT : MIR_STR;
  }
  if (count == 2 && !ints) {
    return call_join(fn, "msrt_string_concat", 0, wide, 2, values, MR_STRING_CONCAT);
  }
  return call_join(fn, "msrt_string_join", 0, wide, count, values, MR_STRING_JOIN);
}

/* Any other value is written by the runtime's walker over the value's shape table: the value goes into a stack
 * slot (a borrow, so nothing is dropped) and the walker reads it through the table. */
static MirValue value_shown_as(LowerFn *fn, MirValue value, MirTy ty, const char *function, MirTy ret) {
  const MirValue slot = mir_b_slot_with(&fn->b, ty, value, false);
  const MirValue table = fn_shape(fn, ty);
  return fn_rt_cstr2(fn, function, table, slot, ret);
}

static MirValue value_shown(LowerFn *fn, MirValue value, MirTy ty, const char *function) {
  return value_shown_as(fn, value, ty, function, MIR_STR);
}

/* A bench body's last value goes to the runtime's sink, which the compiler cannot see into: the work that computed
 * it stays in the program. */
void fn_bench_sink(LowerFn *fn, MirValue value) {
  (void)value_shown_as(fn, value, mir_b_ty(&fn->b, value), "msstd_bench_sink", MIR_VOID);
}

/* An interface value is written by its payload's type: the vtable carries a text slot after the declared methods. */
MirValue fn_value_text(LowerFn *fn, MirValue value, MirTy ty) {
  const MirTyData *data = mir_ty_data(fn->cx->module, ty);
  if (data->kind == MK_IFACE) {
    return fn_emit1(fn, MOP_CallMethod, value,
                    (MirImm){.tag = MI_METHOD, .a = data->id, .b = fn->cx->module->ifaces.ptr[data->id].nmethods - 1},
                    MIR_STR);
  }
  /* A scalar is written by its own runtime function: the shape walker would build the text three times over. A
   * narrow integer widens to an Int first, as its text is the same. */
  const bool narrow = ty == MIR_INT8 || ty == MIR_INT16 || ty == MIR_INT32 || ty == MIR_UINT8 || ty == MIR_UINT16 ||
                      ty == MIR_UINT32;
  const char *scalar = ty == MIR_FLOAT ? "msrt_float_to_string"
                       : ty == MIR_FLOAT32 ? "msrt_float32_to_string"
                       : ty == MIR_BOOL    ? "msrt_bool_to_string"
                       : ty == MIR_UINT64  ? "msrt_uint_to_string"
                       : narrow            ? "msrt_int_to_string"
                                           : NULL;
  if (scalar != NULL) {
    MirValue operand = value;
    if (ty == MIR_FLOAT32 || narrow) {
      operand = fn_emit1(fn, MOP_Conv, value, mir_imm_none(), narrow ? MIR_INT : MIR_FLOAT);
    }
    return fn_rt_cstr1(fn, scalar, operand, MIR_STR);
  }
  return value_shown(fn, value, ty, "msstd_value_text");
}

/* The quoted form a fault message shows (a String in quotes). */
MirValue fn_value_repr(LowerFn *fn, MirValue value, MirTy ty) {
  return value_shown(fn, value, ty, "msstd_test_repr");
}

static bool piece_of(LowerFn *fn, const MsTextPart *part, TextPiece *out) {
  if (part->expr == NULL) {
    const MirImm imm = {.tag = MI_STR, .a = mir_add_string(fn->cx->module, part->lit)};
    *out = (TextPiece){mir_b_emit(&fn->b, MOP_StrLit, NULL, 0, imm, MIR_STR), false, false};
    return true;
  }
  const MirValue value = fn_expr(fn, part->expr, LW_BORROW);
  if (value == MIR_NONE) {
    return false;
  }
  const MirTy ty = mir_b_ty(&fn->b, value);
  const MsTy source = fn_subst(fn, ms_facts_type(fn->facts, part->expr->id));
  if (ty == MIR_INT || ty == MIR_STR) { /* a String is its own text: written in place, never copied */
    *out = (TextPiece){value, ty == MIR_INT, ty == MIR_STR};
    return true;
  }
  const uint32_t own = lower_named_method(fn->cx, source, MS_HOOK_TO_STRING);
  if (own != MIR_NONE && fn->cx->module->funcs.ptr[own].ret == MIR_STR) { /* a type with its own text-valued `to_string` is written by it */
    const MirValue text = mir_b_call1(&fn->b, own, value);
    fn_own_result(fn, text);
    *out = (TextPiece){text, false, false};
    return text != MIR_NONE;
  }
  const MirValue text = fn_value_text(fn, value, ty);
  *out = (TextPiece){text, false, false};
  return text != MIR_NONE;
}

static MirValue lower_text_pieces(LowerFn *fn, const MsExpr *expr, MirValue prefix) {
  const uint32_t count = expr->u.text.len;
  const uint32_t has_prefix = prefix != MIR_NONE ? 1u : 0u;
  if (count == 0 && !has_prefix) {
    return mir_b_str_cstr(&fn->b, "");
  }
  TextPiece *pieces = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, TextPiece, (size_t)count + has_prefix);
  if (has_prefix) {
    pieces[0] = (TextPiece){prefix, false, true};
  }
  for (uint32_t index = 0; index < count; index++) {
    if (!piece_of(fn, &expr->u.text.ptr[index], &pieces[index + has_prefix])) {
      return MIR_NONE;
    }
  }
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  return join_pieces(fn, pieces, count + has_prefix);
}

MirValue fn_text(LowerFn *fn, const MsExpr *expr) {
  return lower_text_pieces(fn, expr, MIR_NONE);
}

/* `prefix + f"..."`: joins `prefix` and the interpolated pieces in one `MR_STRING_JOIN`, so `s += f"..."`
 * fuses directly into `MR_STRING_JOIN_GROW` without materializing a temporary string. */
MirValue fn_text_append(LowerFn *fn, MirValue prefix, const MsExpr *expr) {
  return lower_text_pieces(fn, expr, prefix);
}

/* An interface operation the type has no method for, done by the runtime's walker over the type's shape
 * (`msstd_value_<operation>`, when the runtime has one): the operands go into stack slots, borrowed, and the
 * walker reads them through the shape table of the first. MIR_NONE when there is no such walker. `equals` is the
 * comparison `==` makes. */
MirValue fn_value_operation(LowerFn *fn, MsSpan operation, const MirValue *args, uint32_t nargs, MirTy ret) {
  if (nargs == 0 || nargs > 4) {
    return MIR_NONE;
  }
  if (nargs == 2 && ret == MIR_BOOL && ms_span_is_text(operation, "equals")) {
    return fn_compare_values(fn, MS_B_EQ, args[0], args[1]);
  }
  const MirTy receiver = mir_b_ty(&fn->b, args[0]);
  if (nargs == 1 && ms_span_is_text(operation, "to_string") && mir_ty_data(fn->cx->module, receiver)->kind == MK_IFACE) {
    return fn_value_text(fn, args[0], receiver);
  }
  if (nargs == 1 && ms_span_is_text(operation, "to_string") && receiver == MIR_STR) {
    /* the text of a String is a copy of it; as a plain clone, `copyelim` can drop it where only a read follows */
    return fn_clone(fn, args[0], MIR_STR);
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "msstd_value_");
  ms_strbuild_append(&text, operation);
  const MsName name = mir_name(fn->cx->module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  if (ms_native_sig_find(ms_names_span(&fn->cx->module->names, name)) == NULL) {
    return MIR_NONE;
  }
  const MirTy ty = mir_b_ty(&fn->b, args[0]);
  MirValue operands[5];
  operands[0] = fn_shape(fn, ty);
  for (uint32_t at = 0; at < nargs; at++) {
    operands[at + 1] = mir_b_slot_with(&fn->b, ty, args[at], false);
  }
  return fn_runtime_call(fn, name, operands, nargs + 1, ret);
}

/* ---- operators of value objects (`BigInt`, inline native records) ---- */

typedef struct ObjectOp {
  const char *word;
  const char *fallback;
  MirCc cc;
  bool compare;
} ObjectOp;

static bool object_op(MsBinaryOp op, ObjectOp *out) {
  switch (op) {
    case MS_B_ADD: *out = (ObjectOp){"add", NULL, MCC_EQ, false}; return true;
    case MS_B_SUB: *out = (ObjectOp){"subtract", NULL, MCC_EQ, false}; return true;
    case MS_B_MUL: *out = (ObjectOp){"multiply", NULL, MCC_EQ, false}; return true;
    case MS_B_DIV: *out = (ObjectOp){"quotient", "divide", MCC_EQ, false}; return true;
    case MS_B_REM: *out = (ObjectOp){"modulo", "remainder", MCC_EQ, false}; return true;
    case MS_B_EQ: *out = (ObjectOp){"equal", "compare", MCC_EQ, false}; return true;
    case MS_B_NE: *out = (ObjectOp){"equal", "compare", MCC_NE, false}; return true;
    case MS_B_LT: *out = (ObjectOp){"compare", NULL, MCC_LT, true}; return true;
    case MS_B_GT: *out = (ObjectOp){"compare", NULL, MCC_GT, true}; return true;
    case MS_B_LE: *out = (ObjectOp){"compare", NULL, MCC_LE, true}; return true;
    case MS_B_GE: *out = (ObjectOp){"compare", NULL, MCC_GE, true}; return true;
    default: return false;
  }
}

static MsName object_function(LowerFn *fn, MsName type, const char *word) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "msstd_");
  const MsSpan type_name = ms_names_span(&fn->cx->module->names, type);
  for (size_t at = 0; at < type_name.len; at++) {
    const uint8_t byte = type_name.ptr[at];
    ms_strbuild_append_byte(&text, byte >= 'A' && byte <= 'Z' ? (uint8_t)(byte - 'A' + 'a') : byte);
  }
  ms_strbuild_append_byte(&text, '_');
  ms_strbuild_append_text(&text, word);
  const MsName name = mir_name(fn->cx->module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return name;
}

static bool object_function_declared(const LowerFn *fn, MsName name) {
  const MsSpan wanted = ms_names_span(&fn->cx->module->names, name);
  if (ms_native_sig_find(wanted) != NULL) {
    return true;
  }
  const MsSymbolList *symbols = &fn->cx->program->symbols;
  for (size_t at = 0; at < symbols->len; at++) {
    const MsSymbol *symbol = &symbols->ptr[at];
    if (symbol->decl != NULL && symbol->decl->kind == MS_D_FN && symbol->decl->u.fn.external &&
        !ms_check_is_user_module(fn->cx->program, symbol->module) &&
        ms_span_equal(ms_names_span(fn->cx->program->names, symbol->name), wanted)) {
      return true;
    }
  }
  return false;
}

static bool value_type_name(const LowerFn *fn, MirTy type, MsName *name) {
  const MirTyData *data = mir_ty_data(fn->cx->module, type);
  if (data->kind == MK_OBJ && data->obj_class == MIR_OBJ_VALUE) {
    *name = data->name;
    return true;
  }
  if (data->kind == MK_TYPE && fn->cx->module->type_defs.ptr[data->id].native) {
    *name = fn->cx->module->type_defs.ptr[data->id].name;
    return true;
  }
  return false;
}

bool fn_object_negate(LowerFn *fn, MirValue operand, MirValue *out) {
  MsName type = MS_NAME_EMPTY;
  if (!value_type_name(fn, mir_b_ty(&fn->b, operand), &type)) {
    return false;
  }
  const MsName name = object_function(fn, type, "negate");
  if (!object_function_declared(fn, name)) {
    return false;
  }
  *out = fn_runtime_call(fn, name, &operand, 1, mir_b_ty(&fn->b, operand));
  return true;
}

bool fn_object_binary(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right, MirValue *out) {
  MsName type = MS_NAME_EMPTY;
  ObjectOp info;
  if (!value_type_name(fn, mir_b_ty(&fn->b, left), &type) || !object_op(op, &info)) {
    return false;
  }
  MsName name = object_function(fn, type, info.word);
  if (!object_function_declared(fn, name)) {
    if (info.fallback == NULL) {
      return false;
    }
    name = object_function(fn, type, info.fallback);
    if (!object_function_declared(fn, name)) {
      return false;
    }
    if (op == MS_B_EQ || op == MS_B_NE) {
      info.compare = true;
    }
  }
  const MirValue operands[2] = {left, right};
  const bool equality = !info.compare && (op == MS_B_EQ || op == MS_B_NE);
  const MirTy ret = info.compare ? MIR_INT : (equality ? MIR_BOOL : mir_b_ty(&fn->b, left));
  const MirValue result = fn_runtime_call(fn, name, operands, 2, ret);
  if (result == MIR_NONE) {
    *out = MIR_NONE;
  } else if (info.compare) {
    *out = mir_b_icmp(&fn->b, info.cc, result, mir_b_iconst(&fn->b, 0));
  } else if (op == MS_B_NE) {
    *out = mir_b_icmp(&fn->b, MCC_EQ, result, mir_b_bconst(&fn->b, false));
  } else {
    *out = result;
  }
  return true;
}
