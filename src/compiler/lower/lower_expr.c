/* compiler/lower/lower_expr.c: expressions, literals, arithmetic/equality, `try`, `or`, logicals, Result variants, and unlift. */
#include "base/decimal_parse.h"
#include "base/float_parse.h"
#include "compiler/lower/lower_internal.h"
#include <stdlib.h>

enum { OK_CASE = 0, ERR_CASE = 1 };

bool fn_number_bits(MsSpan text, uint64_t *out) {
  uint8_t byte_val = 0;
  if (ms_decode_byte_literal(text, &byte_val)) {
    *out = (uint64_t)byte_val;
    return true;
  }
  uint64_t radix = 10, val = 0;
  size_t at = 0;
  if (text.len > 2 && text.ptr[0] == '0' && (text.ptr[1] == 'x' || text.ptr[1] == 'b' || text.ptr[1] == 'o')) {
    radix = text.ptr[1] == 'x' ? 16 : (text.ptr[1] == 'b' ? 2 : 8);
    at = 2;
  }
  for (; at < text.len; at++) {
    const uint8_t b = (uint8_t)text.ptr[at];
    if (b == '_') continue;
    const uint64_t d = (b >= '0' && b <= '9') ? (uint64_t)(b - '0') : (b >= 'a' && b <= 'f') ? (uint64_t)(b - 'a' + 10)
                     : (b >= 'A' && b <= 'F') ? (uint64_t)(b - 'A' + 10) : radix;
    if (d >= radix || val > (UINT64_MAX - d) / radix) return false;
    val = val * radix + d;
  }
  *out = val;
  return true;
}

static MsStrBuild strip_number_text(MsSpan text, bool strip_suffix) {
  MsStrBuild out = ms_strbuild_new();
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t b = text.ptr[i];
    if (b != '_' && !(strip_suffix && i + 1 == text.len && (b == 'd' || b == 'D'))) ms_strbuild_append_byte(&out, b);
  }
  return out;
}

static MirValue lower_number(LowerFn *fn, const MsExpr *expr) {
  const MsSpan text = ms_names_span(fn->cx->program->names, expr->u.sym);
  const MirTy ty = fn_node_ty(fn, expr->id);
  if (text.len > 0 && (text.ptr[text.len - 1] == 'd' || text.ptr[text.len - 1] == 'D') && !mir_is_scalar(fn->cx->module, ty)) {
    MsStrBuild digits = strip_number_text(text, true);
    MsDecimal d = {0};
    const bool exact = ms_decimal_parse(ms_strbuild_span(&digits), &d);
    ms_strbuild_free(&digits);
    if (!exact) return fn_fail_val(fn, "a Decimal literal is not exact: more than 34 significant digits or an exponent out of range");
    /* Folded here, so running the literal builds the value from three words instead of parsing text. */
    static const MirParam make[] = {{MIR_INT, (uint8_t)MM_BORROW}, {MIR_INT, (uint8_t)MM_BORROW}, {MIR_INT, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
    const MirValue slot = mir_b_slot(&fn->b, ty), args[] = {mir_b_iconst(&fn->b, (int64_t)d.low), mir_b_iconst(&fn->b, d.high), mir_b_iconst(&fn->b, d.exponent), slot};
    (void)mir_b_call_rt(&fn->b, lower_rt_extern(fn->cx, "msstd_decimal_make", make, 4, MIR_VOID, false), args, 4);
    return mir_b_load(&fn->b, slot, ty);
  }
  if (ty == MIR_FLOAT || ty == MIR_FLOAT32) {
    MsStrBuild digits = strip_number_text(text, false);
    double val = 0;
    bool fits = ms_parse_float(ms_strbuild_span(&digits), &val) == MS_PARSE_FLOAT_OK;
    if (fits && ty == MIR_FLOAT32) {
      char buf[128];
      const MsSpan w = ms_strbuild_span(&digits);
      if ((fits = w.len < sizeof buf)) { __builtin_memcpy(buf, w.ptr, w.len); buf[w.len] = '\0'; val = (double)strtof(buf, NULL); }
    }
    ms_strbuild_free(&digits);
    if (!fits) return fn_fail_val(fn, "a number literal is not a Float that fits");
    if (ty == MIR_FLOAT32) val = (double)(float)val;
    MirImm imm = {.tag = MI_FLOAT};
    __builtin_memcpy(&imm.i, &val, sizeof val);
    return fn_emit0(fn, MOP_Const, imm, ty);
  }
  uint64_t bits = 0;
  if (!fn_number_bits(text, &bits)) return fn_fail_val(fn, "a number literal is not a whole number that fits 64 bits");
  return ty == MIR_INT ? mir_b_iconst(&fn->b, (int64_t)bits) : fn_emit0(fn, MOP_Const, mir_imm_int((int64_t)bits), ty);
}

static MirValue lower_constant(LowerFn *fn, const MsRef *ref) {
  const MsSymbolId id = fn_symbol_at(fn->cx, ref->decl);
  const MsDecl *decl = id == 0 ? NULL : fn->cx->program->symbols.ptr[id].decl;
  if (decl == NULL || decl->kind != MS_D_CONST || decl->u.konst.value == NULL) return fn_fail_val(fn, "a constant has no initializer to read");
  const MsFacts *facts = fn->facts;
  const uint32_t mod = fn->module_index, file = fn->file;
  fn->facts = &fn->cx->program->modules.ptr[ref->decl.module].facts;
  fn->module_index = ref->decl.module;
  fn->file = lower_file(fn->cx, ref->decl.module);
  const MirValue view = fn_constant_view(fn, decl->u.konst.value);
  const MirValue val = view != MIR_NONE ? view : fn_expr(fn, decl->u.konst.value, LW_BORROW);
  fn->facts = facts; fn->module_index = mod; fn->file = file;
  return val;
}

MirValue fn_name_ref(LowerFn *fn, const MsExpr *expr, const MsRef *ref) {
  MirValue cap = MIR_NONE;
  if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && fn->slots[ref->local].c_view != MIR_VOID) return fn_c_view_read(fn, ref->local);
  const MsName sym = expr != NULL && expr->kind == MS_E_NAME ? expr->u.sym : 0;
  if (fn_lambda_name(fn, expr, ref, &cap) || fn_cell_old_read(fn, ref, sym, &cap) || fn_closing_read(fn, ref, sym, &cap)) return cap;
  if (ref != NULL && ref->kind == MS_REF_PARAM && fn->default_call != NULL) {
    if (fn->default_has_self && ref->local == 0) return fn->default_self;
    const uint32_t at = fn->default_has_self && ref->local > 0 ? ref->local - 1 : ref->local;
    if (at >= fn->default_call->arg_count || fn->default_args[at] == MIR_NONE) return fn_fail_val(fn, "a default argument reads a parameter that has no value yet");
    if ((fn->default_call->args[at].flags & MS_PARAM_VAR) != 0) return mir_b_load(&fn->b, fn->default_args[at], fn_type(fn, ms_ty_params(&fn->cx->program->types, fn->default_call->callee_ty)[at].ty));
    return fn->default_args[at];
  }
  if (ref != NULL && ref->kind == MS_REF_PARAM && fn->param_vars == NULL) {
    if (fn->default_base == MIR_NONE) return fn_fail_val(fn, "a name read outside a function has no value");
    const MirTyData *d = fn_ty_data(fn, fn->default_record_ty);
    if (d->kind != MK_TYPE || ref->local >= fn->cx->module->type_defs.ptr[d->id].nfields) return fn_fail_val(fn, "a field default reads a field its record does not have");
    return fn_emit1(fn, MOP_TypeGet, mir_b_load(&fn->b, fn->default_base, fn->default_record_ty), mir_imm_field(d->id, ref->local), fn->cx->module->type_defs.ptr[d->id].fields[ref->local].ty);
  }
  if (ref != NULL && ref->kind == MS_REF_PARAM) return mir_b_use_var(&fn->b, fn->param_vars[ref->local]);
  if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && fn->slots[ref->local].var != 0) return mir_b_use_var(&fn->b, fn->slots[ref->local].var - 1);
  if (ref != NULL && (ref->kind == MS_REF_FUNCTION || ref->kind == MS_REF_NATIVE)) return fn_function_value(fn, expr, ref);
  if (ref != NULL && ref->kind == MS_REF_CONSTANT) return lower_constant(fn, ref);
  const MsTy checked = ms_facts_type(fn->facts, expr->id);
  const bool opt_hint = checked == MS_TY_NONE && fn->hint != MIR_VOID && fn_ty_data(fn, fn->hint)->is_opt && (ref == NULL || ref->kind == MS_REF_NONE || ref->kind == MS_REF_CASE);
  if (opt_hint) return mir_b_opt_none(&fn->b, fn->hint);
  if (checked != MS_TY_NONE && (ref == NULL || ref->kind == MS_REF_NONE || ref->kind == MS_REF_CASE)) {
    const MirTy ty = fn_type(fn, checked);
    const MirTyData *d = fn_ty_data(fn, ty);
    if (d->is_opt) return mir_b_opt_none(&fn->b, ty);
    if (d->kind == MK_ALT && ref != NULL) return fn_emit0(fn, MOP_AltNew, mir_imm_case(d->id, ref->index), ty);
  }
  return fn_fail_val(fn, "a name does not refer to a parameter, a local or a function (at %u:%u, reference kind %d)", expr->pos.line, expr->pos.column, ref != NULL ? (int)ref->kind : -1);
}

static MirValue lower_member(LowerFn *fn, const MsExpr *expr) {
  const bool taking = fn->taking_member == expr;
  const MsRef *ref = ms_facts_ref(fn->facts, expr->id);
  if (ref != NULL && (ref->kind == MS_REF_CASE || ms_ref_is_namespace_target(ref))) return fn_name_ref(fn, expr, ref);
  if (ref != NULL && (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE || ref->kind == MS_REF_OPERATION)) return fn_bound_method(fn, expr, ref, expr);
  MsRef late = {0};
  if ((ref == NULL || ref->kind == MS_REF_NONE) && fn_late_field(fn, expr, &late)) ref = &late;
  if (ref == NULL || ref->kind != MS_REF_FIELD) return fn_fail_val(fn, "this member is not a record field (reference kind %d at %u:%u)", ref == NULL ? -1 : (int)ref->kind, expr->pos.line, expr->pos.column);
  if (fn_is_c_place(fn, expr)) return fn_c_place_read(fn, expr);
  MirValue in_place = MIR_NONE;
  if (late.kind != MS_REF_FIELD && (fn_read_field_in_place(fn, expr, &in_place) || fn_take_field_out(fn, expr, &in_place))) return in_place;
  const MsExpr *left = expr->u.member.left;
  const MsTy member_ty = fn_node_checked(fn, expr->id);
  const bool has_res = fn_drops(fn, fn_type(fn, member_ty)) || ms_check_holds_resource(fn->cx->program, member_ty);
  const bool leaves = left->kind == MS_E_NAME && fn_is_narrowed(fn, left) && fn_is_last(fn, expr->id) &&
                      fn->placing_member != expr && taking && ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE && has_res && !fn_scope_var_masked(fn, left);
  const bool or_take = taking && left->kind == MS_E_BINARY && left->op == MS_B_OR && fn->placing_member != expr && ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE && has_res;
  fn->narrow_take = leaves || or_take ? left : NULL;
  fn->or_view = left->kind == MS_E_BINARY && !leaves && !or_take ? left : NULL;
  const MirValue read = fn_expr(fn, left, leaves ? LW_MOVE : LW_BORROW);
  fn->narrow_take = NULL; fn->or_view = NULL;
  if (read == MIR_NONE) return MIR_NONE;
  const MirValue base = fn_closing_expr(fn, expr, read, LOWER_CLOSE_BASE);
  const MirTyData *data = fn_ty_data(fn, fn_val_ty(fn, base));
  if (data->kind != MK_TYPE) return fn_fail_val(fn, "a field is read from a record (found MIR kind %d)", (int)data->kind);
  if (fn->cx->module->type_defs.ptr[data->id].c_union) return fn_c_union_get(fn, base, fn_node_ty(fn, expr->id));
  const MirValue field = fn_emit1(fn, MOP_TypeGet, base, mir_imm_field(data->id, ref->index),
                                  fn->cx->module->type_defs.ptr[data->id].fields[ref->index].ty);
  const bool taken_at_last = taking && (fn_is_last(fn, expr->id) || left->kind == MS_E_CALL || left->kind == MS_E_BINARY);
  const bool moves = fn->placing_member != expr && (ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE || taken_at_last) && (leaves || fn_val_drops(fn, field) || ms_check_holds_resource(fn->cx->program, member_ty));
  if (moves && !leaves && fn_move_field(fn, expr, ref->index)) return fn_val_drops(fn, field) ? fn_move_out(fn, field, fn_val_ty(fn, field)) : field;
  const bool plain = !fn_val_drops(fn, base), fresh = fn_fresh_owner(fn, base);
  const bool last_field = moves && left->kind == MS_E_NAME && (leaves || fn_is_last(fn, expr->id));
  if (moves && (left->kind == MS_E_CALL || left->kind == MS_E_BINARY || last_field) && (plain || fresh)) {
    const MirValue taken = fn_val_drops(fn, field) ? fn_move_out(fn, field, fn_val_ty(fn, field)) : field;
    const MirImm mask = fn_close_rest(fn, expr, base, data->id, ref->index);
    if (!fresh) return taken;
    mir_b_disown(&fn->b, base);
    (void)mir_b_emit1(&fn->b, MOP_Release, base, mask, MIR_NONE);
    return taken;
  }
  return field;
}

typedef struct BinOpInfo { MsBinaryOp ms; MirOp sop, uop, fop; MirFBin fk; MirCc cc; bool compare; } BinOpInfo;
static const BinOpInfo BIN_OPS[] = {
  {MS_B_ADD, MOP_IAddChk, MOP_UAddChk, MOP_FBin, MFB_ADD, MCC_EQ, false},
  {MS_B_SUB, MOP_ISubChk, MOP_USubChk, MOP_FBin, MFB_SUB, MCC_EQ, false},
  {MS_B_MUL, MOP_IMulChk, MOP_UMulChk, MOP_FBin, MFB_MUL, MCC_EQ, false},
  {MS_B_DIV, MOP_SDivChk, MOP_UDivChk, MOP_FBin, MFB_DIV, MCC_EQ, false},
  {MS_B_REM, MOP_SRemChk, MOP_URemChk, 0, 0, MCC_EQ, false},
  {MS_B_EQ, MOP_ICmp, MOP_ICmp, MOP_FCmp, 0, MCC_EQ, true},
  {MS_B_NE, MOP_ICmp, MOP_ICmp, MOP_FCmp, 0, MCC_NE, true},
  {MS_B_LT, MOP_ICmp, MOP_ICmp, MOP_FCmp, 0, MCC_LT, true},
  {MS_B_GT, MOP_ICmp, MOP_ICmp, MOP_FCmp, 0, MCC_GT, true},
  {MS_B_LE, MOP_ICmp, MOP_ICmp, MOP_FCmp, 0, MCC_LE, true},
  {MS_B_GE, MOP_ICmp, MOP_ICmp, MOP_FCmp, 0, MCC_GE, true},
};

static const BinOpInfo *find_bin_op(MsBinaryOp op) {
  for (size_t i = 0; i < MS_COUNT_OF(BIN_OPS); i++) if (BIN_OPS[i].ms == op) return &BIN_OPS[i];
  return NULL;
}

static MirValue structural_equality(LowerFn *fn, MirValue left, MirValue right, MirTy ty) {
  const MirValue desc = mir_b_type_desc(&fn->b, ty), ls = mir_b_slot(&fn->b, ty), rs = mir_b_slot(&fn->b, ty);
  mir_b_store(&fn->b, ls, left); mir_b_store(&fn->b, rs, right);
  return fn_rt_cstr3(fn, "msrt_slot_eq", desc, ls, rs, MIR_BOOL);
}

static MirValue record_fields_equal(LowerFn *fn, MirValue left, MirValue right, MirTy ty) {
  const uint32_t id = fn_ty_data(fn, ty)->id;
  const MirTypeDef *def = &fn->cx->module->type_defs.ptr[id];
  MirValue all = mir_b_bconst(&fn->b, true);
  for (uint32_t f = 0; f < def->nfields; f++) {
    const MirValue same = fn_compare_values(fn, MS_B_EQ, mir_b_type_get(&fn->b, left, id, f, def->fields[f].ty), mir_b_type_get(&fn->b, right, id, f, def->fields[f].ty));
    if (same == MIR_NONE) return MIR_NONE;
    all = mir_b_emit2(&fn->b, MOP_And, all, same, mir_imm_none(), MIR_BOOL);
  }
  return all;
}

static MirValue alt_equality_cases(LowerFn *fn, MirValue left, MirValue right, MirTy ty) {
  const uint32_t id = fn_ty_data(fn, ty)->id;
  const MirAltDef *alt = &fn->cx->module->alts.ptr[id];
  const MirValue ltag = mir_b_alt_tag(&fn->b, left);
  const LowerPick same_tag = lower_pick_begin(&fn->b, mir_b_icmp(&fn->b, MCC_NE, ltag, mir_b_alt_tag(&fn->b, right)), MIR_BOOL, MM_BORROW);
  lower_pick_else(&fn->b, &same_tag, mir_b_bconst(&fn->b, false));
  for (uint32_t k = 0; k < alt->ncases; k++) {
    const MirBlock here = mir_b_new_block(&fn->b), next = mir_b_new_block(&fn->b);
    mir_b_cond_enter(&fn->b, mir_b_icmp(&fn->b, MCC_EQ, ltag, mir_b_iconst(&fn->b, k)), here, next);
    MirValue all = mir_b_bconst(&fn->b, true);
    for (uint32_t at = 0; at < alt->cases[k].nfields; at++) {
      const MirTy fty = alt->cases[k].fields[at].ty;
      if (fty == MIR_VOID) continue;
      const MirValue same = fn_compare_values(fn, MS_B_EQ, mir_b_alt_get(&fn->b, left, id, k, at, fty), mir_b_alt_get(&fn->b, right, id, k, at, fty));
      if (same == MIR_NONE) return MIR_NONE;
      all = mir_b_emit2(&fn->b, MOP_And, all, same, mir_imm_none(), MIR_BOOL);
    }
    mir_b_br(&fn->b, same_tag.join, &all, 1);
    mir_b_switch_to(&fn->b, next);
  }
  return lower_pick_end(&fn->b, &same_tag, mir_b_bconst(&fn->b, true));
}

static MirValue equal_values(LowerFn *fn, MirValue left, MirValue right, MirTy op_ty, uint8_t kind) {
  if (op_ty == MIR_VOID) return mir_b_bconst(&fn->b, true);
  if (fn_ty_data(fn, op_ty)->is_opt) {
    const MirValue ls = mir_b_opt_is_some(&fn->b, left), rs = mir_b_opt_is_some(&fn->b, right);
    const LowerPick match = lower_pick_begin(&fn->b, mir_b_icmp(&fn->b, MCC_NE, ls, rs), MIR_BOOL, MM_BORROW);
    lower_pick_else(&fn->b, &match, mir_b_bconst(&fn->b, false));
    const LowerPick pres = lower_pick_begin(&fn->b, ls, MIR_BOOL, MM_BORROW);
    const MirTy pty = fn_ty_data(fn, op_ty)->elem;
    const MirValue p_eq = fn_compare_values(fn, MS_B_EQ, mir_b_opt_get(&fn->b, left, pty), mir_b_opt_get(&fn->b, right, pty));
    lower_pick_else(&fn->b, &pres, p_eq);
    return lower_pick_end(&fn->b, &match, lower_pick_end(&fn->b, &pres, mir_b_bconst(&fn->b, true)));
  }
  if (kind == MK_TYPE || kind == MK_ALT) {
    for (uint32_t i = 0; i < fn->ncomparing; i++) if (fn->comparing[i] == op_ty) return structural_equality(fn, left, right, op_ty);
    if (fn->ncomparing == MS_COUNT_OF(fn->comparing)) return structural_equality(fn, left, right, op_ty);
    fn->comparing[fn->ncomparing++] = op_ty;
    const MirValue res = kind == MK_TYPE ? record_fields_equal(fn, left, right, op_ty) : alt_equality_cases(fn, left, right, op_ty);
    fn->ncomparing--;
    return res;
  }
  return structural_equality(fn, left, right, op_ty);
}

/* Compares two strings in the runtime. The call is a leaf: it cannot fault or park, so no unwinding check follows it. */
static MirValue string_order(LowerFn *fn, const char *name, MirValue left, MirValue right, MirTy ret, MirRole role) {
  MirParam params[2] = {{MIR_STR, MM_BORROW}, {MIR_STR, MM_BORROW}};
  const uint32_t callee = mir_extern_intern(fn->cx->module, &(const MirExtern){.name = fn_rt_name(fn, name), .params = params, .nparams = 2, .ret = ret, .leaf = true, .role = (uint8_t)role});
  return mir_b_call_rt(&fn->b, callee, (const MirValue[2]){left, right}, 2);
}

MirValue fn_compare_values(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right) {
  const BinOpInfo *info = find_bin_op(op);
  if (info == NULL) return fn_fail_val(fn, "this binary operator is not lowered yet");
  const MirTy operand = fn_val_ty(fn, left);
  if (info->compare && operand == MIR_STR) {
    if (info->cc == MCC_EQ || info->cc == MCC_NE) {
      const MirValue same = string_order(fn, "msrt_string_eq", left, right, MIR_BOOL, MR_NONE);
      return info->cc == MCC_EQ ? same : mir_b_not(&fn->b, same);
    }
    const MirValue ord = string_order(fn, "msrt_string_compare", left, right, MIR_INT, MR_NONE);
    return ord == MIR_NONE ? ord : mir_b_icmp(&fn->b, info->cc, ord, mir_b_iconst(&fn->b, 0));
  }
  MirValue obj;
  if (fn_object_binary(fn, op, left, right, &obj)) return obj;
  const uint8_t kind = fn_ty_data(fn, operand)->kind;
  if (kind == MK_REF) { /* two stored borrows compare as the values behind them */
    const MirTy held = fn_ty_data(fn, operand)->elem;
    return fn_compare_values(fn, op, mir_b_load(&fn->b, left, held), mir_b_load(&fn->b, right, held));
  }
  if (kind == MK_ARRAY && (op == MS_B_EQ || op == MS_B_NE)) {
    const MirValue same = fn_array_equal(fn, left, right, operand);
    return op == MS_B_NE && same != MIR_NONE ? mir_b_not(&fn->b, same) : same;
  }
  const bool eq = op == MS_B_EQ || op == MS_B_NE;
  if (eq && operand == fn_val_ty(fn, right)) {
    const MsTy checked = lower_source_type(fn->cx, operand);
    const uint32_t method = checked == MS_TY_NONE ? MIR_NONE : lower_own_method(fn->cx, checked, MS_PROPERTY_EQUAL);
    if (method != MIR_NONE && (fn->ncomparing > 0 || fn->b.func.name != fn->cx->module->funcs.ptr[method].name)) {
      const MirValue same = mir_b_call2(&fn->b, method, left, right);
      return op == MS_B_NE ? mir_b_not(&fn->b, same) : same;
    }
  }
  const bool struct_eq = eq && (operand == MIR_VOID || kind == MK_TYPE || kind == MK_ALT ||
                                (kind == MK_OBJ && fn_ty_data(fn, operand)->obj_class == MIR_OBJ_COLLECTION));
  if (struct_eq) {
    const MirValue same = equal_values(fn, left, right, operand, kind);
    return op == MS_B_NE && same != MIR_NONE ? mir_b_not(&fn->b, same) : same;
  }
  if (operand == MIR_FLOAT || operand == MIR_FLOAT32) {
    if (info->fop == 0) return fn_fail_val(fn, "this operator is not defined on Float");
    return info->compare ? fn_emit2(fn, MOP_FCmp, left, right, mir_imm_cc(info->cc), MIR_BOOL) : fn_emit2(fn, info->fop, left, right, mir_imm_kind(info->fk), operand);
  }
  if (operand == MIR_UINT64) {
    if (info->uop == 0) return fn_fail_val(fn, "this operator is not lowered for UInt64 yet");
    return info->compare ? fn_emit2(fn, MOP_ICmp, left, right, mir_imm_cc(mir_cc_unsigned(info->cc)), MIR_BOOL) : fn_emit2(fn, info->uop, left, right, mir_imm_none(), MIR_UINT64);
  }
  return info->compare ? mir_b_icmp(&fn->b, info->cc, left, right) : fn_checked_emit2(fn, info->sop, left, right, mir_imm_none(), operand);
}

/* ---- Result variants, `try`, `or`, logicals & optional unlift (from lower_result.c + lower_funcval.c) ---- */

static MirValue build_case(LowerFn *fn, uint32_t alt, uint32_t which, MirValue payload, MirTy ty) {
  const bool has_field = fn->cx->module->alts.ptr[alt].cases[which].nfields > 0;
  if (payload == MIR_NONE && has_field) payload = mir_b_unit(&fn->b);
  const bool view = has_field && (fn->cx->module->alts.ptr[alt].borrowed >> which & 1u) != 0;
  return fn_emit(fn, view ? MOP_AltView : MOP_AltNew, &payload, payload == MIR_NONE ? 0 : 1, mir_imm_case(alt, which), ty);
}

MirValue fn_view_as_plain(LowerFn *fn, MirValue result, MirTy plain) {
  if (result == MIR_NONE || fn_val_ty(fn, result) == plain || !mir_tydata_is_alt(fn_ty_data(fn, plain)) ||
      fn->cx->module->alts.ptr[fn_ty_data(fn, fn_val_ty(fn, result))->id].borrowed == 0) return result;
  const MirValue read = mir_b_emit1(&fn->b, MOP_AltPlain, result, mir_imm_none(), plain);
  FN_PUSH(fn, fn->viewed, fn->nviewed, fn->cviewed, ((struct LowerViewed){read, result}));
  return read;
}

bool fn_return_view(LowerFn *fn, const MsExpr *expr, MirValue *out) {
  if (fn->default_exit != NULL) return false;
  const MsCall *call = expr->kind == MS_E_CALL ? ms_facts_call(fn->facts, expr->id) : NULL;
  if (call != NULL && call->callee.kind == MS_REF_CASE && call->arg_count == 1 && expr->u.call.args.len == 1) {
    const uint32_t which = call->callee.index == OK_CASE ? OK_CASE : ERR_CASE;
    const MsExpr *w = expr->u.call.args.ptr[0].value;
    const bool borrowed = (w->kind == MS_E_NAME || w->kind == MS_E_MEMBER) && ms_facts_use(fn->facts, w->id) != MS_USE_MOVE && !fn_leaves_binding(fn, w);
    const MirValue p = fn_expr(fn, w, which == OK_CASE || borrowed ? LW_BORROW : LW_MOVE);
    if (p == MIR_NONE) { *out = MIR_NONE; return true; }
    uint32_t alt = 0;
    (void)lower_result_def(fn->cx->module, fn->ret, &alt);
    const bool held = which == ERR_CASE && fn_val_drops(fn, p) && !fn_fresh_owner(fn, p) && borrowed;
    *out = build_case(fn, alt, held ? ERR_CASE + 1 : which, p, fn->ret);
    return true;
  }
  const MirValue handed = fn_expr(fn, expr, LW_BORROW), owner = fn_view_owner(fn, handed);
  if (owner != MIR_NONE) { *out = owner; return true; }
  if (handed != MIR_NONE && mir_tydata_is_alt(fn_ty_data(fn, fn_val_ty(fn, handed)))) { *out = fn_emit1(fn, MOP_AltBorrow, handed, mir_imm_none(), fn->ret); return true; }
  *out = MIR_NONE;
  return !fn->failed;
}

MirValue fn_result_wrap(LowerFn *fn, MirValue value) {
  uint32_t alt = 0;
  if (!lower_result_def(fn->cx->module, fn->ret, &alt) || (value != MIR_NONE && fn_val_ty(fn, value) == fn->ret)) return value;
  const MirCaseDef *ok = &fn->cx->module->alts.ptr[alt].cases[OK_CASE];
  const MirTy ok_ty = ok->nfields > 0 ? ok->fields[0].ty : MIR_VOID;
  const bool is_ok = value == MIR_NONE || ok_ty == MIR_VOID || fn_val_ty(fn, value) == ok_ty;
  const MirValue wrapped = build_case(fn, alt, is_ok ? OK_CASE : ERR_CASE, is_ok && ok_ty == MIR_VOID ? MIR_NONE : value, fn->ret);
  mir_b_disown(&fn->b, wrapped);
  return wrapped;
}

MirValue fn_take_payload(LowerFn *fn, MirValue value, MirTy *ty) {
  const MirTyData *d = fn_ty_data(fn, fn_val_ty(fn, value));
  mir_b_disown(&fn->b, value);
  if (d->is_opt) { *ty = d->elem; return mir_b_opt_unbox(&fn->b, value, *ty); }
  *ty = fn->cx->module->alts.ptr[d->id].cases[OK_CASE].fields[0].ty;
  const MirValue p = mir_b_alt_take(&fn->b, value, d->id, OK_CASE, 0, *ty);
  mir_b_alt_release(&fn->b, value, d->id, OK_CASE, 1);
  return p;
}

static bool relay_error(LowerFn *fn, MirValue err, uint32_t ret_alt, MirTy ret, bool borrows_out, const DefaultExit *leaves) {
  const MirValue failed = build_case(fn, ret_alt, borrows_out ? ERR_CASE + 1 : ERR_CASE, err, ret);
  mir_b_disown(&fn->b, failed);
  fn_scope_unwind(fn, leaves != NULL ? leaves->keep : 0);
  if (leaves != NULL) mir_b_br(&fn->b, leaves->join, &failed, 1); else mir_b_ret(&fn->b, failed);
  return true;
}

bool fn_return_error(LowerFn *fn, MirValue value) {
  uint32_t alt = 0, ret_alt = 0;
  const DefaultExit *leaves = fn->default_exit;
  const MirTy ret = leaves != NULL ? leaves->ret : fn->ret;
  if (!lower_result_def(fn->cx->module, fn_val_ty(fn, value), &alt) || !lower_result_def(fn->cx->module, ret, &ret_alt) ||
      fn->cx->module->alts.ptr[alt].cases[ERR_CASE].nfields == 0) return fn_fail(fn, "`try` needs a Result operand in a function that returns a Result");
  const MirTy ety = fn->cx->module->alts.ptr[alt].cases[ERR_CASE].fields[0].ty;
  const bool drops = fn_drops(fn, ety), owned = drops && fn_fresh_owner(fn, value), borrows_out = drops && !owned && leaves == NULL && fn_returns_view(fn);
  const MirValue variant = drops && !owned ? fn_view_owner(fn, value) : MIR_NONE;
  if (variant != MIR_NONE) {
    const uint32_t vid = fn_ty_data(fn, fn_val_ty(fn, variant))->id;
    const MirBlock own_b = mir_b_new_block(&fn->b), held_b = mir_b_new_block(&fn->b);
    mir_b_cond_enter(&fn->b, mir_b_icmp(&fn->b, MCC_EQ, mir_b_alt_tag(&fn->b, variant), mir_b_iconst(&fn->b, ERR_CASE)), own_b, held_b);
    if (!relay_error(fn, mir_b_alt_take(&fn->b, variant, vid, ERR_CASE, 0, ety), ret_alt, ret, false, leaves)) return false;
    mir_b_switch_to(&fn->b, held_b);
    const MirValue borrowed = mir_b_alt_get(&fn->b, variant, vid, ERR_CASE + 1, 0, ety);
    return relay_error(fn, borrows_out ? borrowed : fn_relay_clone(fn, borrowed), ret_alt, ret, borrows_out, leaves);
  }
  MirValue err = mir_b_alt_load_or_take(&fn->b, value, alt, ERR_CASE, 0, ety, owned);
  if (drops && !owned && !borrows_out) err = fn_relay_clone(fn, err);
  return relay_error(fn, err, ret_alt, ret, borrows_out, leaves);
}

static MirValue lower_try(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  const MsExpr *operand = expr->u.bin.left;
  const bool hands_on = want == LW_MOVE && operand->kind == MS_E_NAME && fn_is_last(fn, operand->id) && fn_is_narrowed(fn, operand);
  MirValue value = fn_expr(fn, operand, hands_on ? LW_MOVE : LW_BORROW);
  if (value == MIR_NONE) return MIR_NONE;
  if (operand->kind == MS_E_CALL && fn_is_borrowed_view(fn, value)) {
    const MirValue ans = fn_take_from_temporary(fn, operand, value);
    if (ans != MIR_NONE && want != LW_MOVE) fn_own(fn, fn_scope(fn), ans);
    if (ans != MIR_NONE) value = ans;
  }
  if (fn_ty_data(fn, fn_val_ty(fn, value))->is_opt) {
    if (!fn_can_try_opt(fn)) return fn_fail_val(fn, "`?` on a nullable needs a function that returns a nullable or nothing");
    mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
    const MirBlock some = lower_branch_fail(&fn->b, mir_b_opt_is_some(&fn->b, value), false, false);
    MirValue abs = fn_ty_data(fn, fn->ret)->is_opt ? mir_b_opt_none(&fn->b, fn->ret) : fn_default_result(fn);
    if (abs != MIR_NONE) mir_b_disown(&fn->b, abs);
    fn_scope_unwind(fn, 0);
    mir_b_ret(&fn->b, abs);
    mir_b_switch_to(&fn->b, some);
    return mir_b_opt_get(&fn->b, value, fn_ty_data(fn, fn_val_ty(fn, value))->elem);
  }
  uint32_t alt = 0;
  if (!lower_result_def(fn->cx->module, fn_val_ty(fn, value), &alt)) return fn_fail_val(fn, "`try` needs a Result operand in a function that returns a Result");
  const bool fresh = want == LW_MOVE && fn_fresh_owner(fn, value);
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  const MirBlock ok_b = lower_branch_fail(&fn->b, mir_b_icmp(&fn->b, MCC_EQ, mir_b_alt_tag(&fn->b, value), mir_b_iconst(&fn->b, OK_CASE)), false, false);
  if (!fn_return_error(fn, value)) return MIR_NONE;
  mir_b_switch_to(&fn->b, ok_b);
  const MirCaseDef *ok = &fn->cx->module->alts.ptr[alt].cases[OK_CASE];
  if (ok->nfields == 0) return mir_b_unit(&fn->b);
  const bool takes = fresh && fn_drops(fn, ok->fields[0].ty);
  const MirValue p = fn_emit1(fn, takes ? MOP_AltTake : MOP_AltGet, value, mir_imm_altfield(alt, OK_CASE, 0), ok->fields[0].ty);
  if (fresh) mir_b_alt_release(&fn->b, value, alt, OK_CASE, 1);
  return p;
}

static MirValue eval_scoped(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  const bool saved = fn->temps;
  fn->temps = saved || fn_expr_has_temporary(fn, expr);
  const MirValue v = fn_expr(fn, expr, want);
  fn->temps = saved;
  return v;
}

static MirValue emit_opt_view_fallback(LowerFn *fn, MirValue opt, const MsExpr *fallback, MirTy opt_ty, MirTy elem_ty, bool is_unlift) {
  const MirBlock some_blk = mir_b_new_block(&fn->b), none_blk = mir_b_new_block(&fn->b), join = mir_b_new_block(&fn->b);
  const MirVar either = mir_b_declare_var(&fn->b, opt_ty, MM_BORROW), holder = mir_b_declare_var(&fn->b, opt_ty, MM_MOVE);
  mir_b_cond_enter(&fn->b, mir_b_opt_is_some(&fn->b, opt), some_blk, none_blk);
  mir_b_def_var(&fn->b, either, opt);
  mir_b_def_var(&fn->b, holder, mir_b_opt_none(&fn->b, opt_ty));
  mir_b_jmp(&fn->b, join);
  mir_b_switch_to(&fn->b, none_blk);
  const MirTy saved_hint = fn->hint;
  if (is_unlift) fn->hint = elem_ty;
  (void)fn_scope_begin(fn);
  const bool place = !is_unlift && fallback != NULL && fallback->kind == MS_E_NAME;
  const MirValue other = fallback != NULL ? eval_scoped(fn, fallback, place ? LW_BORROW : LW_MOVE) : MIR_NONE;
  fn->hint = saved_hint;
  if (other == MIR_NONE) return MIR_NONE;
  if (!place) mir_b_disown(&fn->b, other);
  const MirValue held = place ? mir_b_opt_view(&fn->b, other, opt_ty) : mir_b_opt_some(&fn->b, other, opt_ty);
  mir_b_def_var(&fn->b, either, held);
  mir_b_def_var(&fn->b, holder, place ? mir_b_opt_none(&fn->b, opt_ty) : held);
  fn_scope_end(fn);
  mir_b_jmp_enter(&fn->b, join);
  fn_own(fn, fn_scope(fn), mir_b_use_var(&fn->b, holder));
  return mir_b_opt_get(&fn->b, mir_b_use_var(&fn->b, either), elem_ty);
}

MirValue fn_unlift(LowerFn *fn, MirValue opt, const MsExpr *fallback, MirTy elem, MirMode mode) {
  if (mode != MM_MOVE && fn_drops(fn, elem)) return emit_opt_view_fallback(fn, opt, fallback, fn_val_ty(fn, opt), elem, true);
  const LowerPick p = lower_pick_begin(&fn->b, mir_b_opt_is_some(&fn->b, opt), elem, MM_MOVE);
  const bool owns = fn_drops(fn, elem);
  MirValue val = mir_b_opt_get(&fn->b, opt, elem);
  if (owns) val = fn_implicit_clone(fn, val, false);
  lower_pick_else(&fn->b, &p, val);
  const MirTy saved_hint = fn->hint;
  fn->hint = elem;
  (void)fn_scope_begin(fn);
  MirValue other = fallback != NULL ? fn_expr(fn, fallback, LW_MOVE) : MIR_NONE;
  fn->hint = saved_hint;
  if (other == MIR_NONE) return MIR_NONE;
  if (owns) other = fn_move_out_of_scope(fn, other);
  fn_scope_end(fn);
  const MirValue res = lower_pick_end(&fn->b, &p, other);
  if (owns) fn_own(fn, fn_scope(fn), res);
  return res;
}

bool fn_call_views_argument(const LowerFn *fn, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(fn->facts, call->id);
  for (uint32_t pos = 0; fact != NULL && pos <= fact->arg_count; pos++) if (ms_own_call_borrows(fn->cx->program, fact, pos)) return true;
  return false;
}

static MirValue lower_or_null(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  const MirTy result_ty = fn_node_ty(fn, expr->id);
  const MsExpr *named = expr->u.bin.left, *rhs = expr->u.bin.right;
  const bool unwrapped = want == LW_MOVE && named->kind == MS_E_UNARY && named->op == MS_U_TRY;
  const bool nullable_view = want == LW_BORROW && rhs->kind == MS_E_NAME && ms_facts_type(fn->facts, expr->id) == ms_facts_type(fn->facts, named->id);
  const bool never_rhs = ms_ty_is(&fn->cx->program->types, ms_facts_type(fn->facts, rhs->id), MS_BUILTIN_Never);
  const bool probe_view = fn->or_view == expr && never_rhs;
  const MsRef *nref = named->kind == MS_E_NAME ? ms_facts_ref(fn->facts, named->id) : NULL;
  const bool view_named = nref != NULL && nref->kind == MS_REF_LOCAL && fn->slots != NULL && nref->local < fn->nvars && fn->slots[nref->local].owns == 2;
  const bool moving = !nullable_view && !probe_view && (unwrapped || (named->kind == MS_E_CALL && ms_facts_use(fn->facts, named->id) == MS_USE_MOVE) ||
                      (named->kind == MS_E_NAME && (fn->narrow_take == expr || ms_facts_use(fn->facts, named->id) == MS_USE_MOVE ||
                       ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE || (!view_named && fn_is_last(fn, named->id)))));
  const bool entry_read = want == LW_BORROW && !moving && named->kind == MS_E_CALL && ms_own_native_get(fn->cx->program, fn->facts, named) == MS_NATIVE_GET_MAP &&
                          ms_ty_arg_count(&fn->cx->program->types, ms_facts_type(fn->facts, named->id)) == 1;
  const MirValue entry = entry_read ? fn_map_entry_view(fn, named) : MIR_NONE;
  MirValue left = entry != MIR_NONE ? entry : fn_expr(fn, named, moving ? LW_MOVE : LW_BORROW);
  if (left == MIR_NONE || result_ty == MIR_VOID) return MIR_NONE;
  /* A nullable borrow with a plain default: read the value the borrow points at, which this never owns. */
  const bool through = fn_ty_data(fn, fn_ty_data(fn, fn_val_ty(fn, left))->elem)->kind == MK_REF && fn_ty_data(fn, result_ty)->kind != MK_REF &&
                       result_ty != fn_val_ty(fn, left);
  if (through) left = lower_opt_view_through(&fn->b, left, mir_ty_opt(fn->cx->module, result_ty));
  const MirTy opt_ty = fn_val_ty(fn, left);
  const bool fresh_left = entry == MIR_NONE && !through && (fn_fresh_owner(fn, left) || (named->kind == MS_E_CALL && !fn_call_views_argument(fn, named) && fn_owns_result(fn, left)));
  const bool place = named->kind == MS_E_NAME || named->kind == MS_E_MEMBER || named->kind == MS_E_INDEX;
  const bool owns = !through && ((fresh_left && (named->kind != MS_E_NAME || moving)) || (named->kind == MS_E_CALL && moving) || (!place && named->kind != MS_E_CALL && fresh_left));
  const bool view_only = !owns && (fn->or_view == expr || want == LW_BORROW) && never_rhs && ms_facts_use(fn->facts, expr->id) != MS_USE_MOVE;
  if (!owns && !view_only && want == LW_BORROW && !never_rhs && fn_ty_data(fn, opt_ty)->elem == result_ty &&
      fn_drops(fn, result_ty) && !ms_check_holds_resource(fn->cx->program, ms_facts_type(fn->facts, expr->id))) {
    return emit_opt_view_fallback(fn, left, rhs, opt_ty, result_ty, false);
  }
  if (!view_only && want == LW_BORROW && !never_rhs && result_ty == opt_ty && fn_drops(fn, opt_ty) && rhs->kind == MS_E_NAME) {
    const MirBlock some = mir_b_new_block(&fn->b), none = mir_b_new_block(&fn->b), join = mir_b_new_block(&fn->b);
    const MirVar either = mir_b_declare_var(&fn->b, opt_ty, MM_BORROW);
    mir_b_cond_enter(&fn->b, mir_b_opt_is_some(&fn->b, left), some, none);
    mir_b_def_var(&fn->b, either, left);
    mir_b_jmp(&fn->b, join);
    mir_b_switch_to(&fn->b, none);
    const MirValue other = fn_expr(fn, rhs, LW_BORROW);
    if (other == MIR_NONE) return MIR_NONE;
    mir_b_def_var(&fn->b, either, other);
    mir_b_jmp_enter(&fn->b, join);
    return mir_b_use_var(&fn->b, either);
  }
  const MirVar result = mir_b_declare_var(&fn->b, result_ty, MM_MOVE);
  const MirBlock some = mir_b_new_block(&fn->b), none = mir_b_new_block(&fn->b), join = mir_b_new_block(&fn->b);
  mir_b_cond_enter(&fn->b, mir_b_opt_is_some(&fn->b, left), some, none);
  MirTy pty = MIR_VOID;
  MirValue payload = owns ? fn_take_payload(fn, left, &pty) : mir_b_opt_get(&fn->b, left, (pty = fn_ty_data(fn, opt_ty)->elem));
  if (!owns && fn_drops(fn, pty) && !view_only && (payload = fn_implicit_clone(fn, payload, true)) == MIR_NONE) return MIR_NONE;
  if (fn_val_ty(fn, payload) != result_ty) payload = mir_b_opt_some(&fn->b, payload, result_ty);
  if (fn_val_drops(fn, payload) && !view_only) mir_b_disown(&fn->b, payload);
  mir_b_def_var(&fn->b, result, payload);
  mir_b_jmp(&fn->b, join);
  mir_b_switch_to(&fn->b, none);
  (void)fn_scope_begin(fn);
  MirValue other = eval_scoped(fn, rhs, LW_MOVE);
  if (fn->terminated) {
    fn_scope_finish(fn);
    fn->terminated = false;
    mir_b_enter(&fn->b, join);
    const MirValue only = mir_b_use_var(&fn->b, result);
    if (!view_only) fn_own_if_drop(fn, only);
    return only;
  }
  if (other == MIR_NONE) return MIR_NONE;
  if (fn_val_ty(fn, other) != result_ty) other = mir_b_opt_some(&fn->b, other, result_ty);
  fn_disown_if_drop(fn, other);
  mir_b_def_var(&fn->b, result, other);
  fn_scope_finish(fn);
  mir_b_jmp_enter(&fn->b, join);
  const MirValue joined = mir_b_use_var(&fn->b, result);
  fn_own_if_drop(fn, joined);
  return joined;
}

static MirValue lower_unary(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  if (expr->op == MS_U_TRY) return lower_try(fn, expr, want);
  const MsExpr *inner = expr->u.bin.left;
  uint64_t bits = 0;
  if (expr->op == MS_U_NEG && inner->kind == MS_E_NUMBER && fn_node_ty(fn, inner->id) == MIR_INT &&
      fn_number_bits(ms_names_span(fn->cx->program->names, inner->u.sym), &bits)) return mir_b_iconst(&fn->b, (int64_t)(0 - bits));
  const MirValue op = fn_expr(fn, inner, LW_BORROW);
  if (op == MIR_NONE || expr->op == MS_U_PLUS) return op;
  const MirTy ty = fn_val_ty(fn, op);
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  MirValue vector = MIR_NONE;
  if (fn_ty_data(fn, ty)->kind == MK_VEC && fn_simd_unary(fn, (MsUnaryOp)expr->op, op, &vector)) return vector;
  if (expr->op == MS_U_BITNOT) return fn_bitwise_not(fn, op);
  if (expr->op == MS_U_NOT) return mir_b_not(&fn->b, op);
  if (ty == MIR_FLOAT || ty == MIR_FLOAT32) return mir_b_emit1(&fn->b, MOP_FUn, op, mir_imm_kind(MFU_NEG), ty);
  MirValue neg;
  return expr->op == MS_U_NEG && fn_object_negate(fn, op, &neg) ? neg : fn_emit2(fn, MOP_ISubChk, fn_emit0(fn, MOP_Const, mir_imm_int(0), ty), op, mir_imm_none(), ty);
}

static MirValue lower_binary(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  if (expr->op == MS_B_OR && ms_ty_is(&fn->cx->program->types, ms_facts_type(fn->facts, expr->u.bin.left->id), MS_BUILTIN_Nullable)) {
    return lower_or_null(fn, expr, want);
  }
  if (expr->op == MS_B_AND || expr->op == MS_B_OR) {
    const bool is_and = expr->op == MS_B_AND;
    const MirValue left = fn_expr(fn, expr->u.bin.left, LW_BORROW);
    if (left == MIR_NONE) return MIR_NONE;
    const MirBlock rhs_b = mir_b_new_block(&fn->b), dec_b = mir_b_new_block(&fn->b), join_b = mir_b_new_block(&fn->b);
    const MirValue result = mir_b_add_block_param(&fn->b, join_b, MIR_BOOL, MM_BORROW);
    mir_b_cond_seal(&fn->b, left, is_and ? rhs_b : dec_b, is_and ? dec_b : rhs_b);
    mir_b_switch_to(&fn->b, dec_b);
    mir_b_br(&fn->b, join_b, &(const MirValue){mir_b_bconst(&fn->b, !is_and)}, 1);
    mir_b_switch_to(&fn->b, rhs_b);
    (void)fn_scope_begin(fn);
    const MirValue right = eval_scoped(fn, expr->u.bin.right, LW_BORROW);
    fn_scope_end(fn);
    if (right == MIR_NONE) return MIR_NONE;
    mir_b_br(&fn->b, join_b, &right, 1);
    mir_b_enter(&fn->b, join_b);
    return result;
  }
  if (ms_ty_is(&fn->cx->program->types, ms_facts_type(fn->facts, expr->u.bin.left->id), MS_BUILTIN_Simd)) {
    const MirValue left = fn_expr(fn, expr->u.bin.left, LW_BORROW);
    const MirValue right = left == MIR_NONE ? MIR_NONE : fn_expr(fn, expr->u.bin.right, LW_BORROW);
    MirValue result = MIR_NONE;
    if (right == MIR_NONE) return MIR_NONE;
    mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
    return fn_simd_operator(fn, (MsBinaryOp)expr->op, left, right, &result) ? result : fn_fail_val(fn, "this operator is not defined on a Simd");
  }
  if (fn_is_bitwise_op((MsBinaryOp)expr->op)) {
    const MirValue left = fn_expr(fn, expr->u.bin.left, LW_BORROW);
    const MirValue right = left == MIR_NONE ? MIR_NONE : fn_expr(fn, expr->u.bin.right, LW_BORROW);
    if (right == MIR_NONE) return MIR_NONE;
    mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
    return fn_bitwise_binary(fn, (MsBinaryOp)expr->op, left, right);
  }
  const BinOpInfo *info = find_bin_op((MsBinaryOp)expr->op);
  if (info == NULL) return fn_fail_val(fn, "this binary operator is not lowered yet");
  if (expr->op == MS_B_EQ || expr->op == MS_B_NE) {
    const bool nl = expr->u.bin.left->kind == MS_E_NAME && lower_name_is(fn->cx, expr->u.bin.left->u.sym, "null");
    const bool nr = expr->u.bin.right->kind == MS_E_NAME && lower_name_is(fn->cx, expr->u.bin.right->u.sym, "null");
    if (nl != nr) {
      const MsExpr *tested = nr ? expr->u.bin.left : expr->u.bin.right;
      const MirValue v = fn_expr(fn, tested, LW_BORROW);
      if (v == MIR_NONE) return MIR_NONE;
      const MirValue pres = mir_b_opt_is_some(&fn->b, fn_closing_expr(fn, tested, v, LOWER_CLOSE_OPERAND));
      return expr->op == MS_B_NE ? pres : mir_b_not(&fn->b, pres);
    }
  }
  MirValue left = fn_expr(fn, expr->u.bin.left, LW_BORROW);
  if (left == MIR_NONE) return MIR_NONE;
  if (expr->op == MS_B_ADD && fn_val_ty(fn, left) == MIR_STR && expr->u.bin.right->kind == MS_E_TEXT && !fn_is_text_literal(expr->u.bin.right)) {
    return fn_text_append(fn, left, expr->u.bin.right);
  }
  MirValue right = fn_expr(fn, expr->u.bin.right, LW_BORROW);
  if (right == MIR_NONE) return MIR_NONE;
  if (expr->op == MS_B_EQ || expr->op == MS_B_NE) {
    left = fn_closing_expr(fn, expr->u.bin.left, left, LOWER_CLOSE_OPERAND);
    right = fn_closing_expr(fn, expr->u.bin.right, right, LOWER_CLOSE_OPERAND);
  }
  if (expr->op == MS_B_ADD && fn_val_ty(fn, left) == MIR_STR) return fn_string_concat(fn, left, right);
  if (expr->op == MS_B_EQ || expr->op == MS_B_NE) {
    const MsTy checked = lower_source_type(fn->cx, fn_val_ty(fn, left));
    const uint32_t method = checked == MS_TY_NONE || fn_val_ty(fn, left) != fn_val_ty(fn, right) ? MIR_NONE : lower_own_method(fn->cx, checked, MS_PROPERTY_EQUAL);
    if (method != MIR_NONE) { const MirValue s = mir_b_call2(&fn->b, method, left, right); return expr->op == MS_B_NE ? mir_b_not(&fn->b, s) : s; }
  }
  MirValue declared = MIR_NONE;
  return fn_record_operator(fn, (MsBinaryOp)expr->op, left, right, info->cc, &declared) ? declared : fn_compare_values(fn, (MsBinaryOp)expr->op, left, right);
}

static MirValue expr_value(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  switch ((MsExprKind)expr->kind) {
  case MS_E_NUMBER: return lower_number(fn, expr);
  case MS_E_BOOL: return mir_b_bconst(&fn->b, expr->u.flag);
  case MS_E_VOID: return mir_b_unit(&fn->b);
  case MS_E_TEXT: return (expr->u.text.len > 1 || (expr->u.text.len == 1 && expr->u.text.ptr[0].expr != NULL))
                           ? fn_text(fn, expr)
                           : mir_b_str_lit(&fn->b, expr->u.text.len == 0 ? ms_span_of_text("") : expr->u.text.ptr[0].lit);
  case MS_E_NAME: {
    const MsRef *named = ms_facts_ref(fn->facts, expr->id);
    if (named == NULL || named->kind == MS_REF_NONE) {
      if (lower_name_is(fn->cx, expr->u.sym, "__LINE__")) return mir_b_iconst(&fn->b, (int64_t)expr->pos.line);
      if (lower_name_is(fn->cx, expr->u.sym, "__FILE__")) return mir_b_str_lit(&fn->b, ms_names_span(fn->cx->program->names, fn->cx->program->modules.ptr[fn->module_index].file));
    }
    return fn_name_ref(fn, expr, named);
  }
  case MS_E_MEMBER: fn->taking_member = want == LW_MOVE ? expr : NULL; return lower_member(fn, expr);
  case MS_E_MAP: return fn_map_literal(fn, expr);
  case MS_E_BINARY: return lower_binary(fn, expr, want);
  case MS_E_CALL: {
    const MirValue view = want == LW_BORROW ? fn_map_get_view(fn, expr) : MIR_NONE;
    return view != MIR_NONE ? view : fn_call(fn, expr, want);
  }
  case MS_E_MATCH: return fn_match(fn, expr, want);
  case MS_E_LIST: return fn_list(fn, expr);
  case MS_E_INDEX:
  case MS_E_APPLY: {
    const MsRef *named = expr->kind == MS_E_APPLY && expr->u.apply.types.len != 0 ? ms_facts_ref(fn->facts, expr->id) : NULL;
    const MsTy left_ty = expr->kind == MS_E_APPLY ? ms_facts_type(fn->facts, expr->u.apply.left->id) : MS_TY_NONE;
    if (named != NULL && expr->u.apply.left->kind == MS_E_MEMBER && left_ty != MS_TY_NONE &&
        ms_ty_kind(&fn->cx->program->types, left_ty) == MS_TY_FUNCTION &&
        (named->kind == MS_REF_METHOD || (named->kind == MS_REF_NATIVE && named->owner != MS_TY_NONE) || named->kind == MS_REF_OPERATION)) return fn_bound_method(fn, expr->u.apply.left, named, expr);
    return named != NULL && named->kind == MS_REF_FUNCTION ? fn_function_value(fn, expr, named) : fn_index(fn, expr, want);
  }
  case MS_E_LAMBDA: return fn_lambda(fn, expr);
  case MS_E_UNARY: return lower_unary(fn, expr, want);
  default: return fn_fail_val(fn, "this expression (kind %d) is not lowered yet at %u:%u", (int)expr->kind, expr->pos.line, expr->pos.column);
  }
}

bool fn_names_borrowed_place(LowerFn *fn, const MsExpr *expr) {
  expr = fn_place_root(expr, true, false);
  const MsRef *ref = fn_name_fact(fn, expr);
  const uint32_t param_at = ref != NULL ? ref->local + (fn->lambda != NULL ? 1u : 0u) : 0;
  MirVar pvar = 0;
  return ref != NULL && ref->kind == MS_REF_PARAM && param_at < fn->b.func.nparams &&
         fn->b.func.params[param_at].mode != MM_MOVE && !(expr->kind == MS_E_NAME && fn_owned_local(fn, expr, &pvar));
}

static bool native_answers_view(const LowerFn *fn, const MsExpr *expr, MirValue value) {
  const MirInst *made = fn_just_made(fn, value);
  const MsCall *call = ms_facts_call(fn->facts, expr->id);
  if (made == NULL || !mir_call_ext(made) || call == NULL || fn->cx->module->externs.ptr[made->imm.a].role != MR_VIEW_RESULT) return false;
  const MsFunc *callee = ms_own_find_func(fn->cx->program, &call->callee);
  return callee != NULL && callee->result != NULL && callee->result->is_ref;
}

static MirValue take_ownership(LowerFn *fn, const MsExpr *expr, MirValue value, LowerWant want) {
  if (want != LW_MOVE || value == MIR_NONE) return value;
  MirValue taken = MIR_NONE;
  if (fn_is_text_literal(expr)) return fn_clone(fn, value, fn_val_ty(fn, value));
  if (expr->kind == MS_E_NAME && fn_leaves_binding(fn, expr) && fn_closing_take(fn, ms_facts_ref(fn->facts, expr->id), value, &taken)) return taken;
  if (expr->kind == MS_E_CALL && fn_val_drops(fn, value)) {
    if (fn_is_native_view(fn, value) || native_answers_view(fn, expr, value)) return fn_implicit_clone(fn, value, true);
    if (fn_is_borrowed_view(fn, value)) {
      const MirValue owned = fn_take_from_temporary(fn, expr, value);
      return owned != MIR_NONE ? owned : fn_implicit_clone(fn, value, true);
    }
  }
  const MsRef *ref = ms_facts_ref(fn->facts, expr->id);
  const bool place = (expr->kind == MS_E_NAME && ref != NULL && (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM || ref->kind == MS_REF_CONSTANT)) ||
                     (expr->kind == MS_E_MEMBER && (ref == NULL || (ref->kind != MS_REF_CASE && ref->kind != MS_REF_METHOD && ref->kind != MS_REF_NATIVE && ref->kind != MS_REF_OPERATION && ref->kind != MS_REF_FUNCTION && ref->kind != MS_REF_TYPE)));
  if (!place) return value;
  if (!fn_val_drops(fn, value)) {
    if (expr->kind == MS_E_MEMBER && fn->moving_field == expr && fn_temp_closes(fn, ms_facts_type(fn->facts, expr->id))) {
      FN_PUSH(fn, fn->moved_fields, fn->nmoved_fields, fn->moved_fields_cap, expr);
    }
    return value;
  }
  if (ref != NULL && ref->kind == MS_REF_CONSTANT && !fn_fresh_owner(fn, value)) return fn_clone(fn, value, fn_val_ty(fn, value)); /* static data is only borrowed; a constant is a fresh value to its owner, so this copy is not hidden */
  MirVar pvar = 0;
  const bool borrowed_param = ref != NULL && ref->kind == MS_REF_PARAM && ref->local + (fn->lambda != NULL ? 1u : 0u) < fn->b.func.nparams &&
                              fn->b.func.params[ref->local + (fn->lambda != NULL ? 1u : 0u)].mode != MM_MOVE && !(expr->kind == MS_E_NAME && fn_owned_local(fn, expr, &pvar));
  const MsExpr *root = fn_member_root(expr);
  const MsRef *rref = fn_name_fact(fn, root);
  const uint32_t rpat = rref != NULL ? rref->local + (fn->lambda != NULL ? 1u : 0u) : 0;
  const bool root_is_param = rref != NULL && rref->kind == MS_REF_PARAM && rpat < fn->b.func.nparams;
  const bool moved_param = root_is_param && fn->b.func.params[rpat].mode == MM_MOVE;
  MirVar rvar; MirValue rcell;
  const bool in_var_rec = expr->kind == MS_E_MEMBER && !moved_param && root->kind == MS_E_NAME &&
                          (fn_owned_local(fn, root, &rvar) || fn_closing_param(fn, root, &rcell, &rvar) ||
                           (fn->lambda != NULL && rref != NULL && rref->kind == MS_REF_PARAM && fn_closing_at(fn, rref, root->u.sym) != UINT32_MAX));
  const bool borrowed_root = expr->kind == MS_E_MEMBER && root_is_param && !moved_param && !in_var_rec;
  const bool view_local = expr->kind == MS_E_NAME && ref != NULL && ref->kind == MS_REF_LOCAL && fn->slots != NULL && ref->local < fn->nvars && fn->slots[ref->local].owns == 2;
  for (uint32_t at = 0; expr->kind == MS_E_NAME && ref != NULL && ref->kind == MS_REF_PARAM && at < fn->nvar_params; at++) {
    if (fn->var_params[at].var != fn->param_vars[ref->local]) continue;
    if (fn->refilling_var != fn->param_vars[ref->local] + 1) return fn_implicit_clone(fn, value, true);
    /* `b = f(b)`: the value leaves for good, so the binding holds the hole until the assignment refills it. An
     * exit that unwinds in between writes the hole back to the caller's storage, never the value `f` consumed. */
    const MirTy ty = fn_val_ty(fn, value);
    fn_own(fn, fn_scope(fn), value);
    fn->refill_hole = fn_hole(fn, ty);
    mir_b_def_var(&fn->b, fn->var_params[at].var, fn->refill_hole);
    return value;
  }
  if (in_var_rec && fn->moving_field == expr && !borrowed_param) {
    FN_PUSH(fn, fn->moved_fields, fn->nmoved_fields, fn->moved_fields_cap, expr);
    MirBlock def_blk = MIR_NONE;
    const MirInst *def = mir_b_def_inst(&fn->b, value, &def_blk);
    return def != NULL && def_blk == fn->b.cur && def->op == MOP_MoveOut ? value : fn_move_out(fn, value, fn_val_ty(fn, value));
  }
  if (!borrowed_param && !borrowed_root && !in_var_rec && !view_local && fn_leaves_binding(fn, expr)) {
    if (expr->kind == MS_E_NAME) FN_PUSH(fn, fn->moved_names, fn->nmoved_names, fn->moved_names_cap, value);
    return value;
  }
  if (expr->kind == MS_E_MEMBER && (ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE || fn_is_last(fn, expr->id) || expr->u.member.left->kind == MS_E_CALL) && fn_fresh_owner(fn, value)) {
    return value;
  }
  return fn_implicit_clone(fn, value, true);
}

/* The value of `expr` before the conversion `stop`, or after them all when `stop` is NULL. */
static MirValue expr_until(LowerFn *fn, const MsExpr *expr, LowerWant want, const MsConversion *stop) {
  const MirValue made = expr_value(fn, expr, want);
  if (expr->kind == MS_E_CALL || ((expr->kind == MS_E_BINARY || expr->kind == MS_E_UNARY) && fn_made_by_call(fn, made))) fn_unwind_site(fn, made);
  else if (made != MIR_NONE) fn_fault_site(fn, made);
  const MirValue value = take_ownership(fn, expr, made, want);
  fn->read_moves = want == LW_MOVE;
  const MirValue converted = fn_convert_until(fn, expr, value, stop);
  fn->read_moves = false;
  return converted;
}

/* `expr` stored as a borrow (MS_CONV_REF): the address of the place it names. A borrow read out of one store and
 * put in another is the same address; anything else that is no place only lives for the call it is passed to. */
static MirValue stored_borrow(LowerFn *fn, const MsExpr *expr, const MsConversion *stored) {
  const MirTy to = fn_type(fn, stored->to);
  const MsConversion *read = fn_conversion(fn, expr, MS_CONV_DEREF);
  if (read != NULL && fn_type(fn, read->from) == to) return expr_until(fn, expr, LW_BORROW, read);
  MirValue addr = MIR_NONE;
  /* A narrowed Shared[T]? stored into &T already unboxes through fn_stored_place_address, not mir_b_ptr_alt. */
  const MsConversion *narrow = fn_conversion(fn, expr, MS_CONV_SHARED_BORROW) != NULL ? NULL : fn_conversion(fn, expr, MS_CONV_NARROW);
  const MirTyData *held = narrow != NULL && expr->kind != MS_E_CALL && expr->kind != MS_E_BINARY ? fn_ty_data(fn, fn_type(fn, narrow->from)) : NULL;
  if (held != NULL && held->is_opt && !fn_ty_data(fn, fn_ty_data(fn, to)->elem)->is_opt && fn_mutable_place_address(fn, expr, true, true, &addr)) {
    addr = mir_b_ptr_alt(&fn->b, addr, held->id, MIR_OPT_SOME, 0);
  } else if (!fn->failed && !fn_borrow_address(fn, expr, &addr)) {
    if (fn->failed) return MIR_NONE;
    /* A name for a part of another local has to give that part's address: a copy made here would not outlive
     * this statement's turn of a loop. A borrowed parameter cannot change during the call, so a copy of it reads
     * the same as the value the caller keeps (a parameter that the callee's result or a `var` keeps is held by
     * address instead, `lower_held_by_address`). */
    const MsRef *named = fn_name_fact(fn, fn_place_root(expr, true, false));
    if (named != NULL && named->kind == MS_REF_LOCAL) {
      (void)fn_fail(fn, "the borrow stored at %u:%u is of a value with no address here; bind the value it is a part of to a name and borrow from that", expr->pos.line, expr->pos.column);
      return MIR_NONE;
    }
    const MirValue value = expr_until(fn, expr, LW_BORROW, stored);
    if (value == MIR_NONE) return MIR_NONE;
    addr = mir_b_slot_with(&fn->b, fn_val_ty(fn, value), value, false);
  }
  if (fn_val_ty(fn, addr) == to) return addr; /* a name bound to a stored borrow is that borrow */
  if (fn_val_kind(fn, addr) == MK_REF) addr = mir_b_emit1(&fn->b, MOP_Conv, addr, mir_imm_none(), MIR_PTR);
  return mir_b_emit1(&fn->b, MOP_Conv, addr, mir_imm_none(), to);
}

bool fn_stored_place_address(LowerFn *fn, const MsExpr *place, MirValue *addr) {
  const MsConversion *shared = fn_conversion(fn, place, MS_CONV_SHARED_BORROW);
  if (shared != NULL) {
    const MirValue held = expr_until(fn, place, LW_BORROW, shared);
    if (held == MIR_NONE) return false;
    const MirTyData *sd = fn_ty_data(fn, fn_val_ty(fn, held));
    const MirTy cell_ty = fn->cx->module->type_defs.ptr[sd->id].fields[0].ty;
    MirValue cell = fn_emit1(fn, MOP_TypeGet, held, mir_imm_field(sd->id, 0), cell_ty);
    if (fn_ty_data(fn, cell_ty)->is_opt) cell = mir_b_opt_get(&fn->b, cell, MIR_PTR);
    *addr = cell;
    return true;
  }
  const MsConversion *read = fn_conversion(fn, place, MS_CONV_DEREF);
  if (read != NULL && fn_ty_data(fn, fn_type(fn, read->from))->kind == MK_REF) {
    const MirValue held = expr_until(fn, place, LW_BORROW, read);
    if (held == MIR_NONE) return false;
    *addr = mir_b_emit1(&fn->b, MOP_Conv, held, mir_imm_none(), MIR_PTR);
    return true;
  }
  /* An owner that is never changed and has a borrow of it stored: its cell. */
  const MsRef *owner = place->kind == MS_E_NAME ? fn_name_fact(fn, place) : NULL;
  if (owner != NULL && owner->kind == MS_REF_LOCAL && owner->local < fn->nvars && fn->slots != NULL && fn->slots[owner->local].closing != MIR_NONE &&
      !fn->slots[owner->local].closing_var && fn_borrow_stored(fn, owner->local)) {
    *addr = fn->slots[owner->local].closing;
    return true;
  }
  const MsRef *ref = place->kind == MS_E_MEMBER ? ms_facts_ref(fn->facts, place->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_FIELD) return false;
  const MirTyData *d = fn_ty_data(fn, fn_type(fn, fn_read_type(fn, place->u.member.left)));
  if (d->kind != MK_TYPE || fn->cx->module->type_defs.ptr[d->id].c_union || !fn_stored_place_address(fn, place->u.member.left, addr)) return false;
  *addr = mir_b_ptr_field(&fn->b, *addr, d->id, ref->index);
  return true;
}

MirValue fn_expr(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  for (uint32_t at = 0; at < fn->npresolved; at++) if (fn->presolved[at].expr == expr) return fn->presolved[at].value;
  /* Stored as a borrow where the borrow is a pointer here: a borrow of a text or interface is the value itself. */
  const MsConversion *stored = fn_conversion(fn, expr, MS_CONV_REF);
  if (stored != NULL && fn_ty_data(fn, fn_type(fn, stored->to))->kind != MK_REF) {
    const MirValue value = expr_until(fn, expr, LW_BORROW, stored);
    const uint8_t kind = value != MIR_NONE ? fn_val_kind(fn, value) : MK_VOID;
    if (value == MIR_NONE || fn_fresh_owner(fn, value)) return value;
    /* A text or bytes value has a form that owns nothing; an interface value has none, so it is copied. */
    const bool is_bytes = kind == MK_TYPE && fn->cx->module->type_defs.ptr[fn_ty_data(fn, fn_val_ty(fn, value))->id].bytes;
    if (kind == MK_STR || is_bytes) return fn_runtime_call(fn, fn_rt_name(fn, kind == MK_STR ? "msrt_string_borrow" : "msrt_bytes_borrow"), &value, 1, fn_val_ty(fn, value));
    return fn_drops(fn, fn_val_ty(fn, value)) ? fn_clone(fn, value, fn_val_ty(fn, value)) : value;
  }
  return stored != NULL ? stored_borrow(fn, expr, stored) : expr_until(fn, expr, want, NULL);
}
