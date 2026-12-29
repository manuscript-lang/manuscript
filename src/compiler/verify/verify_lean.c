/* compiler/verify/verify_lean.c: exact 30-op MIR -> Lean 4 module exporter and static
 * call-graph trust / loop / fault-site analyzer. */
#include "compiler/verify/verify_internal.h"

#include <string.h>

void ms_lean_ident(MsStrBuild *out, MsSpan raw) {
  if (raw.len == 0) {
    ms_strbuild_append_text(out, "ms_anon");
    return;
  }
  if ((raw.ptr[0] >= '0' && raw.ptr[0] <= '9') || raw.ptr[0] == '_') {
    ms_strbuild_append_text(out, "ms_");
  }
  for (size_t i = 0; i < raw.len; i++) {
    const uint8_t c = raw.ptr[i];
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    ms_strbuild_append_byte(out, ok ? c : (uint8_t)'_');
  }
}

void ms_lean_string(MsStrBuild *out, MsSpan text) {
  ms_strbuild_append_byte(out, '"');
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t b = text.ptr[i];
    if (b == '"' || b == '\\') {
      ms_strbuild_append_byte(out, '\\');
      ms_strbuild_append_byte(out, b);
    } else if (b == '\n') {
      ms_strbuild_append_text(out, "\\n");
    } else if (b == '\t') {
      ms_strbuild_append_text(out, "\\t");
    } else if (b == '\r') {
      ms_strbuild_append_text(out, "\\r");
    } else if (b < 0x20 || b >= 0x7f) {
      ms_strbuild_printf(out, "\\x%02x", (unsigned)b);
    } else {
      ms_strbuild_append_byte(out, b);
    }
  }
  ms_strbuild_append_byte(out, '"');
}

void ms_lean_comment_span(MsStrBuild *out, MsSpan text) {
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t c = text.ptr[i];
    ms_strbuild_append_byte(out, (c == '\n' || c == '\r') ? ' ' : c);
  }
}

static void emit_byte_list(MsStrBuild *out, MsSpan bytes) {
  ms_strbuild_append_byte(out, '[');
  for (size_t i = 0; i < bytes.len; i++) {
    if (i > 0) ms_strbuild_append_text(out, ", ");
    ms_strbuild_printf(out, "%u", (unsigned)bytes.ptr[i]);
  }
  ms_strbuild_append_byte(out, ']');
}

const char *ms_lean_ty_kind(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  switch ((MirTyKind)d->kind) {
  case MK_VOID: return ".void";
  case MK_BOOL: return ".bool";
  case MK_INT: return ".int";
  case MK_FLOAT: return ".float";
  case MK_INT8: return ".int8";
  case MK_INT16: return ".int16";
  case MK_INT32: return ".int32";
  case MK_FLOAT32: return ".float32";
  case MK_UINT8: return ".uint8";
  case MK_UINT16: return ".uint16";
  case MK_UINT32: return ".uint32";
  case MK_UINT64: return ".uint64";
  case MK_STR: return ".str";
  case MK_PTR: return ".ptr";
  case MK_TYPE: return ".type";
  case MK_ALTERNATIVE: return ".alternative";
  case MK_OBJ: return ".obj";
  case MK_FN: return ".fn";
  case MK_IFACE: return ".iface";
  case MK_ARRAY: return ".array";
  case MK_REF: return ".ref";
  case MK_VEC: return ".vec";
  }
  return ".void";
}

static const char *lean_bin_name(uint32_t k) {
  static const char *const names[MB_COUNT] = {
      [MB_ADD] = ".add",   [MB_SUB] = ".sub",   [MB_MUL] = ".mul",   [MB_AND] = ".and",
      [MB_OR] = ".or",     [MB_XOR] = ".xor",   [MB_SDIV] = ".sdiv", [MB_SREM] = ".srem",
      [MB_FDIV] = ".fdiv", [MB_SMIN] = ".smin", [MB_SMAX] = ".smax", [MB_UMIN] = ".umin",
      [MB_UMAX] = ".umax", [MB_FMIN] = ".fmin", [MB_FMAX] = ".fmax", [MB_SHL] = ".shl",
      [MB_LSHR] = ".lshr", [MB_ASHR] = ".ashr", [MB_ROTL] = ".rotl", [MB_ROTR] = ".rotr",
  };
  return k < MB_COUNT ? names[k] : ".add";
}

static const char *lean_chk_name(uint32_t k) {
  static const char *const names[MIC_COUNT] = {
      [MIC_IADD] = ".iadd",     [MIC_ISUB] = ".isub",   [MIC_IMUL] = ".imul",
      [MIC_UADD] = ".uadd",     [MIC_USUB] = ".usub",   [MIC_UMUL] = ".umul",
      [MIC_SDIV] = ".sdiv",     [MIC_SREM] = ".srem",   [MIC_UDIV] = ".udiv",
      [MIC_UREM] = ".urem",     [MIC_NARROW] = ".narrow", [MIC_BOUNDS] = ".bounds",
  };
  return k < MIC_COUNT ? names[k] : ".iadd";
}

static const char *lean_cast_name(const MirImm *imm) {
  if (imm->tag != MI_KIND) return ".plain";
  static const char *const names[MCA_COUNT] = {
      [MCA_I2F] = ".i2f",             [MCA_U2F] = ".u2f",
      [MCA_F2I_OPT] = ".f2iOpt",      [MCA_NARROW_OPT] = ".narrowOpt",
      [MCA_B2I] = ".b2i",             [MCA_FBITS] = ".fbits",
      [MCA_BITSF] = ".bitsf",         [MCA_ALT_PLAIN] = ".altPlain",
      [MCA_ALT_BORROW] = ".altBorrow",
  };
  return imm->a < MCA_COUNT ? names[imm->a] : ".plain";
}

static const char *lean_cc_name(uint32_t cc) {
  static const char *const names[] = {".eq", ".ne", ".lt", ".le", ".gt", ".ge", ".ult", ".ule", ".ugt", ".uge"};
  return cc < MS_COUNT_OF(names) ? names[cc] : ".eq";
}

static const char *lean_unary_name(uint32_t k) {
  static const char *const names[MU_COUNT] = {
      [MU_NEG] = ".neg",     [MU_SQRT] = ".sqrt",   [MU_ABS] = ".abs",
      [MU_FLOOR] = ".floor", [MU_CEIL] = ".ceil",   [MU_TRUNC] = ".trunc",
      [MU_CLZ] = ".clz",     [MU_CTZ] = ".ctz",     [MU_POPCNT] = ".popcnt",
      [MU_NOT] = ".not",
  };
  return k < MU_COUNT ? names[k] : ".not";
}

static const char *lean_word_name(uint32_t k) {
  static const char *const names[MWD_COUNT] = {
      [MWD_LEN] = ".len", [MWD_CAP] = ".cap", [MWD_DATA] = ".data", [MWD_TABLE] = ".table",
  };
  return k < MWD_COUNT ? names[k] : ".len";
}

static const char *lean_vec_name(uint32_t k) {
  static const char *const names[MV_COUNT] = {
      [MV_SPLAT] = ".splat",     [MV_LANE] = ".lane",     [MV_ROT] = ".rot",
      [MV_ZIP_LO] = ".zipLo",    [MV_ZIP_HI] = ".zipHi",  [MV_EVEN] = ".even",
      [MV_ODD] = ".odd",         [MV_REVERSE] = ".reverse", [MV_ANY] = ".any",
      [MV_ALL] = ".all",         [MV_MASK] = ".mask",
  };
  return k < MV_COUNT ? names[k] : ".splat";
}

static void emit_int_lit(MsStrBuild *out, int64_t v) {
  if (v < 0) {
    ms_strbuild_append_text(out, "(");
    ms_strbuild_append_i64(out, v);
    ms_strbuild_append_byte(out, ')');
  } else {
    ms_strbuild_append_i64(out, v);
  }
}

static void emit_lean_op(const MirModule *m, const MirFunc *f, const MirInst *in, MsStrBuild *out) {
  const MirTy rty = in->res != MIR_NONE ? mir_value_ty(f, in->res) : MIR_VOID;
  const char *rkind = ms_lean_ty_kind(m, rty);
  switch ((MirOp)in->op) {
  case MOP_Const:
    if (in->imm.tag == MI_INT && in->imm.a == 0) {
      ms_strbuild_printf(out, ".const (.int %s ", rkind);
      if (mir_ty_data(m, mir_ty_unscoped(rty))->kind == MK_UINT64) {
        ms_strbuild_printf(out, "%llu", (unsigned long long)(uint64_t)in->imm.i);
      } else {
        emit_int_lit(out, in->imm.i);
      }
      ms_strbuild_append_byte(out, ')');
    } else if (mir_lit_bytes(in)) {
      ms_strbuild_append_text(out, ".const (.bytesBlob ");
      const MsSpan blob = (size_t)in->imm.i < m->blobs.len ? m->blobs.ptr[in->imm.i] : (MsSpan){0};
      emit_byte_list(out, blob);
      ms_strbuild_append_byte(out, ')');
    } else if (mir_lit_view(in)) {
      ms_verify_emit_const_view(m, (size_t)in->imm.i < m->list_consts.len ? &m->list_consts.ptr[in->imm.i] : NULL, out);
    } else if (in->imm.tag == MI_FLOAT) {
      const uint64_t bits = (uint64_t)in->imm.i;
      const bool is32 = mir_ty_data(m, mir_ty_unscoped(rty))->kind == MK_FLOAT32;
      ms_strbuild_printf(out, ".const (.float %s %llu (Float.ofBits %llu))",
                         is32 ? "true" : "false", (unsigned long long)bits, (unsigned long long)bits);
    } else if (in->imm.tag == MI_BOOL) {
      ms_strbuild_printf(out, ".const (.bool %s)", in->imm.a ? "true" : "false");
    } else if (in->imm.tag == MI_STR) {
      ms_strbuild_append_text(out, ".const (.str ");
      emit_byte_list(out, ms_names_span(&m->strings, in->imm.a));
      ms_strbuild_append_byte(out, ')');
    } else if (mir_const_is_undef(in)) {
      ms_strbuild_printf(out, ".const (.undef %s)", mir_const_is_undef_owned(in) ? "true" : "false");
    } else {
      ms_strbuild_append_text(out, ".const .void");
    }
    break;
  case MOP_FaultSite:
    ms_strbuild_append_text(out, ".faultSite \"fault.site\"");
    break;
  case MOP_Bin:
    ms_strbuild_printf(out, ".bin %s %s", lean_bin_name(in->imm.a), rkind);
    break;
  case MOP_Chk:
    ms_strbuild_printf(out, ".chk %s %s", lean_chk_name(in->imm.a), rkind);
    break;
  case MOP_Conv: {
    const MirTy sty = in->nargs > 0 ? mir_value_ty(f, in->args[0]) : MIR_VOID;
    ms_strbuild_printf(out, ".conv %s %s %s", lean_cast_name(&in->imm), ms_lean_ty_kind(m, sty), rkind);
    break;
  }
  case MOP_Cmp:
    ms_strbuild_printf(out, ".cmp %s", lean_cc_name(in->imm.a));
    break;
  case MOP_Unary:
    ms_strbuild_printf(out, ".unary %s %s", lean_unary_name(in->imm.a), rkind);
    break;
  case MOP_Leaf:
    ms_strbuild_printf(out, ".leaf %s", lean_word_name(in->imm.a));
    break;
  case MOP_Select:
    ms_strbuild_append_text(out, ".select");
    break;
  case MOP_Vec: {
    const MirTyData *rd = mir_ty_data(m, mir_ty_unscoped(rty));
    const uint32_t lanes = rd->kind == MK_VEC ? rd->id : 0;
    ms_strbuild_printf(out, ".vec %s ", lean_vec_name(in->imm.a));
    emit_int_lit(out, in->imm.i);
    ms_strbuild_printf(out, " %u", lanes);
    break;
  }
  case MOP_TypeNew:
    ms_strbuild_printf(out, ".typeNew %u", in->imm.a);
    break;
  case MOP_TypeGet:
    ms_strbuild_printf(out, ".typeGet %u %u", in->imm.a, in->imm.b);
    break;
  case MOP_AltNew:
    ms_strbuild_printf(out, ".altNew %u %u %s", in->imm.a, in->imm.b, mir_alt_is_view(in) ? "true" : "false");
    break;
  case MOP_AltGet:
    if (mir_alt_is_tag(in)) ms_strbuild_append_text(out, ".altTag");
    else ms_strbuild_printf(out, ".altGet %u %u %u %s", in->imm.a, in->imm.b, in->imm.c, mir_alt_is_take(in) ? "true" : "false");
    break;
  case MOP_Release:
    if (mir_release_is_forget(in)) ms_strbuild_append_text(out, ".release .forget");
    else if (mir_release_is_iface_destroy(in)) ms_strbuild_append_text(out, ".release .ifaceDestroy");
    else if (in->imm.tag == MI_TYPEMASK) ms_strbuild_printf(out, ".release (.typeMask %u [])", in->imm.a);
    else ms_strbuild_printf(out, ".release (.altMask %u %u [])", in->imm.a, in->imm.b);
    break;
  case MOP_MemCopy:
    ms_strbuild_append_text(out, ".memCopy");
    break;
  case MOP_ClosureNew:
    ms_strbuild_printf(out, ".closureNew %u", in->imm.a);
    break;
  case MOP_IfaceNew:
    if (mir_iface_is_own(in)) ms_strbuild_append_text(out, ".ifaceNew .copyToHeap");
    else if (mir_iface_is_borrow(in) || mir_iface_is_view(in)) ms_strbuild_printf(out, ".ifaceNew (.borrow %u)", in->imm.a);
    else if (mir_iface_is_is(in)) ms_strbuild_printf(out, ".ifaceNew (.isType %u)", in->imm.a);
    else ms_strbuild_printf(out, ".ifaceNew (.own %u)", in->imm.a);
    break;
  case MOP_Clone:
    ms_strbuild_append_text(out, ".clone");
    break;
  case MOP_Drop:
    ms_strbuild_printf(out, ".drop %s", mir_drop_cond(in) ? "true" : "false");
    break;
  case MOP_MoveOut:
    ms_strbuild_append_text(out, ".moveOut");
    break;
  case MOP_Slot:
    if (in->imm.tag == MI_INT) ms_strbuild_printf(out, ".slot %lld .void", (long long)(in->imm.i > 0 ? in->imm.i : 0));
    else ms_strbuild_printf(out, ".slot 0 %s", ms_lean_ty_kind(m, in->imm.a));
    break;
  case MOP_Load:
    ms_strbuild_printf(out, ".load %s %s %s", in->imm.b ? "true" : "false", mir_load_is_take(in) ? "true" : "false", rkind);
    break;
  case MOP_Store:
    ms_strbuild_printf(out, ".store %s %s", in->imm.b ? "true" : "false", mir_store_is_put(in) ? "true" : "false");
    break;
  case MOP_PtrField:
    if (in->imm.tag == MI_FIELD) ms_strbuild_printf(out, ".ptrField (.recordField %u %u)", in->imm.a, in->imm.b);
    else if (in->imm.tag == MI_IDX) ms_strbuild_printf(out, ".ptrField (.capture %u)", in->imm.a);
    else ms_strbuild_printf(out, ".ptrField (.altField %u %u %u)", in->imm.a, in->imm.b, in->imm.c);
    break;
  case MOP_PtrAdd:
    ms_strbuild_append_text(out, ".ptrAdd");
    break;
  case MOP_PtrOf:
    ms_strbuild_append_text(out, ".ptrOf");
    break;
  case MOP_Call:
    if (mir_call_fn(in)) {
      ms_strbuild_printf(out, ".call (.direct %u) %s", in->imm.a, rkind);
    } else if (mir_call_ext(in)) {
      ms_strbuild_append_text(out, ".call (.ext ");
      ms_lean_string(out, ms_names_span(&m->names, m->externs.ptr[in->imm.a].name));
      ms_strbuild_printf(out, ") %s", rkind);
    } else if (mir_call_method(in)) {
      ms_strbuild_printf(out, ".call (.method %u %u) %s", in->imm.a, in->imm.b, rkind);
    } else {
      ms_strbuild_printf(out, ".call .indirect %s", rkind);
    }
    break;
  case MOP_StaticAddr:
    if (in->imm.tag == MI_FUNC) ms_strbuild_printf(out, ".staticAddr (.func %u)", in->imm.a);
    else if (in->imm.b != 0) ms_strbuild_printf(out, ".staticAddr (.shape %u)", in->imm.a);
    else ms_strbuild_printf(out, ".staticAddr (.typeDesc %u)", in->imm.a);
    break;
  case MOP_StackNear:
    ms_strbuild_append_text(out, ".stackNear");
    break;
  default:
    ms_strbuild_append_text(out, ".const .void");
    break;
  }
}

static void emit_target(const MirTarget *t, MsStrBuild *out) {
  ms_strbuild_printf(out, "{ block := %u, args := [", t->block);
  for (uint32_t i = 0; i < t->nargs; i++) {
    if (i > 0) ms_strbuild_append_text(out, ", ");
    ms_strbuild_printf(out, "%u", t->args[i]);
  }
  ms_strbuild_append_text(out, "] }");
}

static void emit_term(const MirModule *m, const MirFunc *fn, const MirTerm *t, MsStrBuild *out) {
  switch ((MirTermKind)t->kind) {
  case MT_BR:
    ms_strbuild_append_text(out, ".br ");
    emit_target(&t->a, out);
    break;
  case MT_CONDBR:
    ms_strbuild_printf(out, ".condBr %u ", t->value);
    emit_target(&t->a, out);
    ms_strbuild_append_byte(out, ' ');
    emit_target(&t->b, out);
    break;
  case MT_SWITCH: {
    const bool is_u64 = t->value < fn->values.len &&
                        mir_ty_data(m, mir_ty_unscoped(mir_value_ty(fn, t->value)))->kind == MK_UINT64;
    ms_strbuild_printf(out, ".switch %u [", t->value);
    for (uint32_t i = 0; i < t->ncases; i++) {
      if (i > 0) ms_strbuild_append_text(out, ", ");
      ms_strbuild_append_byte(out, '(');
      if (is_u64) ms_strbuild_printf(out, "%llu", (unsigned long long)(uint64_t)t->cases[i].value);
      else emit_int_lit(out, t->cases[i].value);
      ms_strbuild_append_text(out, ", ");
      emit_target(&t->cases[i].target, out);
      ms_strbuild_append_byte(out, ')');
    }
    ms_strbuild_append_text(out, "] ");
    emit_target(&t->b, out);
    break;
  }
  case MT_RET:
    if (t->value == MIR_NONE) ms_strbuild_append_text(out, ".ret none");
    else ms_strbuild_printf(out, ".ret (some %u)", t->value);
    break;
  case MT_FAULT:
    ms_strbuild_append_text(out, ".fault \"posted\"");
    break;
  case MT_UNREACHABLE:
    ms_strbuild_append_text(out, ".unreachable");
    break;
  }
}

static bool val_const_i64(const MirModule *m, const MirFunc *fn, const MirInst *const *defs, uint32_t nvals,
                          MirValue v, int64_t *out) {
  if (v >= nvals || defs[v] == NULL) return false;
  const MirInst *in = defs[v];
  if (in->op == MOP_Const && in->imm.tag == MI_INT && in->imm.a == 0) {
    if (mir_ty_data(m, mir_ty_unscoped(mir_value_ty(fn, v)))->kind == MK_UINT64 && in->imm.i < 0) return false;
    *out = in->imm.i;
    return true;
  }
  return false;
}

static bool signed_ty_bounds(MirTyKind k, int64_t *lo, int64_t *hi) {
  switch (k) {
  case MK_INT8: *lo = -128; *hi = 127; return true;
  case MK_INT16: *lo = -32768; *hi = 32767; return true;
  case MK_INT32: *lo = -2147483647LL - 1LL; *hi = 2147483647LL; return true;
  case MK_INT: *lo = (-9223372036854775807LL - 1LL); *hi = 9223372036854775807LL; return true;
  case MK_UINT8: *lo = 0; *hi = 255; return true;
  case MK_UINT16: *lo = 0; *hi = 65535; return true;
  case MK_UINT32: *lo = 0; *hi = 4294967295LL; return true;
  default: return false;
  }
}

static bool safe_i64_op(MirIChk ck, int64_t a, int64_t b, int64_t *out) {
  const int64_t lo = -9223372036854775807LL - 1LL;
  const int64_t hi = 9223372036854775807LL;
  if (ck == MIC_IADD || ck == MIC_UADD) {
    if ((b > 0 && a > hi - b) || (b < 0 && a < lo - b)) return false;
    *out = a + b;
    return true;
  }
  if (ck == MIC_ISUB || ck == MIC_USUB) {
    if ((b < 0 && a > hi + b) || (b > 0 && a < lo + b)) return false;
    *out = a - b;
    return true;
  }
  if (ck == MIC_IMUL || ck == MIC_UMUL) {
    if (a == 0 || b == 0) { *out = 0; return true; }
    if (a == -1 && b == lo) return false;
    if (b == -1 && a == lo) return false;
    if (a > 0 && b > 0 && a > hi / b) return false;
    if (a > 0 && b < 0 && b < lo / a) return false;
    if (a < 0 && b > 0 && a < lo / b) return false;
    if (a < 0 && b < 0 && a < hi / b) return false;
    *out = a * b;
    return true;
  }
  return false;
}

static MirValue strip_int_conv(const MirInst *const *defs, uint32_t nvals, MirValue v) {
  if (v < nvals && defs[v] != NULL && defs[v]->op == MOP_Conv && defs[v]->imm.tag == MI_NONE && defs[v]->nargs >= 1) {
    return defs[v]->args[0];
  }
  return v;
}

static bool is_unsigned_ty(const MirModule *m, MirTy ty) {
  const MirTyKind k = (MirTyKind)mir_ty_data(m, mir_ty_unscoped(ty))->kind;
  return k == MK_UINT8 || k == MK_UINT16 || k == MK_UINT32 || k == MK_UINT64;
}

static bool dom_proves_nonzero(const MirModule *m, const MirFunc *fn, const MirDomTree *dom, const MirPreds *preds,
                               const MirInst *const *defs, uint32_t nvals, MirBlock bi, MirValue v) {
  MirBlock cur = bi;
  while (cur != MIR_NONE && cur < fn->blocks.len) {
    const MirBlock d = dom->idom[cur];
    if (d == MIR_NONE || d == cur || d >= fn->blocks.len) break;
    const MirTerm *t = &fn->blocks.ptr[d].term;
    if (t->kind == MT_CONDBR && t->value < nvals && defs[t->value] != NULL && defs[t->value]->op == MOP_Cmp) {
      const bool on_true = t->a.block == cur && mir_preds_count(preds, cur) == 1 && t->b.block != cur;
      const bool on_false = t->b.block == cur && mir_preds_count(preds, cur) == 1 && t->a.block != cur;
      if (on_true || on_false) {
        const MirInst *cmp = defs[t->value];
        const MirCc cc = (MirCc)cmp->imm.a;
        int64_t c0 = 0, c1 = 0;
        const bool l0 = val_const_i64(m, fn, defs, nvals, cmp->args[0], &c0);
        const bool r0 = val_const_i64(m, fn, defs, nvals, cmp->args[1], &c1);
        if (cmp->args[0] == v && r0 && c1 == 0) {
          if (on_true && (cc == MCC_NE || cc == MCC_GT || cc == MCC_UGT || cc == MCC_LT)) return true;
          if (on_false && (cc == MCC_EQ || cc == MCC_LE || cc == MCC_ULE)) return true;
        }
        if (cmp->args[1] == v && l0 && c0 == 0) {
          if (on_true && (cc == MCC_NE || cc == MCC_LT || cc == MCC_ULT || cc == MCC_GT)) return true;
          if (on_false && (cc == MCC_EQ || cc == MCC_GE || cc == MCC_UGE)) return true;
        }
      }
    }
    cur = d;
  }
  return false;
}

static bool dom_proves_lt(const MirFunc *fn, const MirDomTree *dom, const MirPreds *preds,
                          const MirInst *const *defs, uint32_t nvals, MirBlock bi, MirValue lhs, MirValue rhs,
                          bool unsigned_only) {
  MirBlock cur = bi;
  while (cur != MIR_NONE && cur < fn->blocks.len) {
    const MirBlock d = dom->idom[cur];
    if (d == MIR_NONE || d == cur || d >= fn->blocks.len) break;
    const MirTerm *t = &fn->blocks.ptr[d].term;
    if (t->kind == MT_CONDBR && t->value < nvals && defs[t->value] != NULL && defs[t->value]->op == MOP_Cmp) {
      const bool on_true = t->a.block == cur && mir_preds_count(preds, cur) == 1 && t->b.block != cur;
      const bool on_false = t->b.block == cur && mir_preds_count(preds, cur) == 1 && t->a.block != cur;
      if (on_true || on_false) {
        const MirInst *cmp = defs[t->value];
        const MirCc cc = (MirCc)cmp->imm.a;
        if (cmp->args[0] == lhs && cmp->args[1] == rhs) {
          if (on_true && (cc == MCC_ULT || (!unsigned_only && cc == MCC_LT))) return true;
          if (on_false && (cc == MCC_UGE || (!unsigned_only && cc == MCC_GE))) return true;
        }
        if (cmp->args[0] == rhs && cmp->args[1] == lhs) {
          if (on_true && (cc == MCC_UGT || (!unsigned_only && cc == MCC_GT))) return true;
          if (on_false && (cc == MCC_ULE || (!unsigned_only && cc == MCC_LE))) return true;
        }
      }
    }
    cur = d;
  }
  return false;
}

static bool unsigned_fits_ty(const MirModule *m, MirTy src_ty, MirTy dst_ty) {
  const MirTyKind sk = (MirTyKind)mir_ty_data(m, mir_ty_unscoped(src_ty))->kind;
  const MirTyKind dk = (MirTyKind)mir_ty_data(m, mir_ty_unscoped(dst_ty))->kind;
  if (sk == MK_UINT8) return dk == MK_UINT8 || dk == MK_UINT16 || dk == MK_UINT32 || dk == MK_UINT64 || dk == MK_INT16 || dk == MK_INT32 || dk == MK_INT;
  if (sk == MK_UINT16) return dk == MK_UINT16 || dk == MK_UINT32 || dk == MK_UINT64 || dk == MK_INT32 || dk == MK_INT;
  if (sk == MK_UINT32) return dk == MK_UINT32 || dk == MK_UINT64 || dk == MK_INT;
  return sk == MK_UINT64 && dk == MK_UINT64;
}

static bool is_guarded_chk(const MirModule *m, const MirFunc *fn, const MirDomTree *dom, const MirPreds *preds,
                           const MirInst *const *defs, uint32_t nvals, MirBlock bi, const MirInst *in) {
  const MirIChk ck = (MirIChk)in->imm.a;
  if (ck == MIC_UDIV || ck == MIC_UREM) {
    int64_t d = 0;
    if (val_const_i64(m, fn, defs, nvals, in->args[1], &d) && d != 0) return true;
    return dom_proves_nonzero(m, fn, dom, preds, defs, nvals, bi, in->args[1]);
  }
  if (ck == MIC_SDIV || ck == MIC_SREM) {
    int64_t d = 0;
    return val_const_i64(m, fn, defs, nvals, in->args[1], &d) && d != 0 && d != -1;
  }
  if (ck == MIC_BOUNDS) {
    const MirValue idx = in->args[0], len = in->args[1];
    const MirValue idx_u = strip_int_conv(defs, nvals, idx);
    const MirValue len_u = strip_int_conv(defs, nvals, len);
    const MirTy idx_ty = mir_value_ty(fn, idx), len_ty = mir_value_ty(fn, len);
    int64_t ic = 0;
    const bool idx_nonneg = is_unsigned_ty(m, idx_ty) || (val_const_i64(m, fn, defs, nvals, idx, &ic) && ic >= 0);
    if (idx_nonneg && dom_proves_lt(fn, dom, preds, defs, nvals, bi, idx, len, is_unsigned_ty(m, idx_ty))) {
      return true;
    }
    if (unsigned_fits_ty(m, mir_value_ty(fn, idx_u), idx_ty) &&
        unsigned_fits_ty(m, mir_value_ty(fn, len_u), len_ty) &&
        dom_proves_lt(fn, dom, preds, defs, nvals, bi, idx_u, len_u, true)) {
      return true;
    }
    return false;
  }
  if (in->res != MIR_NONE) {
    const MirTyKind rk = (MirTyKind)mir_ty_data(m, mir_ty_unscoped(mir_value_ty(fn, in->res)))->kind;
    int64_t lo = 0, hi = 0;
    int64_t a = 0, b = 0, res = 0;
    if (rk == MK_UINT64) {
      if (ck == MIC_NARROW && val_const_i64(m, fn, defs, nvals, in->args[0], &a)) return a >= 0;
      if (in->nargs >= 2 && val_const_i64(m, fn, defs, nvals, in->args[0], &a) &&
          val_const_i64(m, fn, defs, nvals, in->args[1], &b) && a >= 0 && b >= 0) {
        return safe_i64_op(ck, a, b, &res) && res >= 0;
      }
      return false;
    }
    if (!signed_ty_bounds(rk, &lo, &hi)) return false;
    if (ck == MIC_NARROW && val_const_i64(m, fn, defs, nvals, in->args[0], &a)) return a >= lo && a <= hi;
    if (in->nargs >= 2 && val_const_i64(m, fn, defs, nvals, in->args[0], &a) &&
        val_const_i64(m, fn, defs, nvals, in->args[1], &b)) {
      return safe_i64_op(ck, a, b, &res) && res >= lo && res <= hi;
    }
  }
  return false;
}

static void push_call_edge(MsArena *arena, MsVerifyCallEdge **edges, size_t fi, uint32_t callee) {
  MsVerifyCallEdge *e = MS_ARENA_NEW(arena, MsVerifyCallEdge);
  e->callee = callee;
  e->next = edges[fi];
  edges[fi] = e;
}

static uint32_t resolve_local_closure(const MirInst *const *defs, uint32_t nvals, MirValue v, size_t nf) {
  for (uint32_t steps = 0; v < nvals && defs[v] != NULL && steps < nvals; steps++) {
    const MirInst *d = defs[v];
    if (d->op == MOP_Clone && d->nargs >= 1 && d->args[0] != v) {
      v = d->args[0];
      continue;
    }
    if (d->op == MOP_ClosureNew && d->imm.tag == MI_FUNC && d->imm.a < nf) return d->imm.a;
    break;
  }
  return MIR_NONE;
}

static uint32_t resolve_local_vtable(const MirModule *m, const MirInst *const *defs, uint32_t nvals, MirValue v,
                                     uint32_t slot) {
  for (uint32_t steps = 0; v < nvals && defs[v] != NULL && steps < nvals; steps++) {
    const MirInst *d = defs[v];
    if ((d->op == MOP_Clone || (d->op == MOP_IfaceNew && mir_iface_is_own(d))) && d->nargs >= 1 && d->args[0] != v) {
      v = d->args[0];
      continue;
    }
    if (d->op == MOP_IfaceNew && !mir_iface_is_is(d) && d->imm.tag == MI_VTABLE && d->imm.a < m->vtables.len) {
      const MirVtable *vt = &m->vtables.ptr[d->imm.a];
      if (slot < vt->nmethods && vt->methods[slot] < m->funcs.len) {
        const uint32_t unwrapped = ms_verify_unwrap_vtable_thunk(m, vt->methods[slot]);
        return unwrapped != MIR_NONE ? unwrapped : vt->methods[slot];
      }
    }
    break;
  }
  return MIR_NONE;
}

static bool is_closed_world_method(const MirModule *m, uint32_t iid, uint32_t slot) {
  if (iid >= m->ifaces.len) return false;
  uint32_t count = 0;
  for (size_t vi = 0; vi < m->vtables.len; vi++) {
    const MirVtable *vt = &m->vtables.ptr[vi];
    if (vt->iface != iid) continue;
    if (slot >= vt->nmethods || vt->methods[slot] >= m->funcs.len) return false;
    count++;
  }
  return count > 0;
}

static bool slot_mutated_in_func(const MirFunc *fn, const MirInst *const *defs, uint32_t nvals, MirValue slot_ptr) {
  const bool is_local_slot = slot_ptr < nvals && defs[slot_ptr] != NULL && defs[slot_ptr]->op == MOP_Slot;
  bool saw_load = false;
  uint32_t stores = 0;
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const MirBlockData *blk = &fn->blocks.ptr[bi];
    for (size_t ii = 0; ii < blk->insts.len; ii++) {
      const MirInst *in = &blk->insts.ptr[ii];
      if (in->op == MOP_Load && in->nargs >= 1 && in->args[0] == slot_ptr) { saw_load = true; continue; }
      if (in->op == MOP_Store && in->nargs >= 2 && in->args[0] == slot_ptr && in->args[1] != slot_ptr) {
        if (!is_local_slot || bi != 0 || saw_load || ++stores > 1) return true;
        continue;
      }
      for (uint32_t ai = 0; ai < in->nargs; ai++) if (in->args[ai] == slot_ptr) return true;
    }
    const MirTerm *t = &blk->term;
    if (t->value == slot_ptr) return true;
    for (uint32_t ti = 0; ti < mir_term_ntargets(t); ti++) {
      const MirTarget *tg = mir_term_target_const(t, ti);
      for (uint32_t ai = 0; ai < tg->nargs; ai++) if (tg->args[ai] == slot_ptr) return true;
    }
  }
  return false;
}

static bool same_coll_source(const MirFunc *fn, const MirInst *const *defs, uint32_t nvals, MirValue a, MirValue b) {
  a = strip_int_conv(defs, nvals, a);
  b = strip_int_conv(defs, nvals, b);
  for (uint32_t s = 0; s < nvals && a < nvals && defs[a] != NULL && defs[a]->op == MOP_Clone && defs[a]->nargs >= 1 && defs[a]->args[0] != a; s++) {
    a = defs[a]->args[0];
  }
  for (uint32_t s = 0; s < nvals && b < nvals && defs[b] != NULL && defs[b]->op == MOP_Clone && defs[b]->nargs >= 1 && defs[b]->args[0] != b; s++) {
    b = defs[b]->args[0];
  }
  if (a == b) return true;
  if (a < nvals && b < nvals && defs[a] != NULL && defs[b] != NULL &&
      defs[a]->op == MOP_Load && defs[b]->op == MOP_Load &&
      defs[a]->nargs >= 1 && defs[b]->nargs >= 1) {
    return defs[a]->args[0] == defs[b]->args[0] && !slot_mutated_in_func(fn, defs, nvals, defs[a]->args[0]);
  }
  return false;
}

static bool is_guarded_coll_index(const MirModule *m, const MirFunc *fn, const MirDomTree *dom,
                                  const MirPreds *preds, const MirInst *const *defs, uint32_t nvals,
                                  MirBlock bi, const MirInst *call_in) {
  if (call_in->nargs < 2) return false;
  const MirValue coll = call_in->args[0];
  const MirValue idx = call_in->args[1];
  const MirValue idx_u = strip_int_conv(defs, nvals, idx);
  const MirTy idx_ty = mir_value_ty(fn, idx);
  const MirTy idx_u_ty = mir_value_ty(fn, idx_u);
  const bool idx_unsigned = is_unsigned_ty(m, idx_ty);
  const bool idx_u_fits = unsigned_fits_ty(m, idx_u_ty, idx_ty);
  int64_t ic = 0;
  const bool idx_nonneg = idx_unsigned || idx_u_fits || (val_const_i64(m, fn, defs, nvals, idx, &ic) && ic >= 0);
  if (!idx_nonneg) return false;
  for (uint32_t lv = 0; lv < nvals; lv++) {
    const MirInst *ld = defs[lv];
    if (ld == NULL || !mir_call_fn(ld) || ld->imm.a >= m->funcs.len || ld->nargs < 1) continue;
    const MirFunc *lfn = &m->funcs.ptr[ld->imm.a];
    const MsSpan dname = lfn->display != MS_NAME_EMPTY ? ms_names_span(&m->names, lfn->display)
                                                       : ms_names_span(&m->names, lfn->name);
    if (!ms_span_is_text(dname, "Bytes.length") && !ms_span_is_text(dname, "List.length")) continue;
    if (!same_coll_source(fn, defs, nvals, ld->args[0], coll)) continue;
    if (dom_proves_lt(fn, dom, preds, defs, nvals, bi, idx, lv, idx_unsigned)) return true;
    if (idx_u_fits && dom_proves_lt(fn, dom, preds, defs, nvals, bi, idx_u, lv, true)) return true;
  }
  return false;
}

static bool propagate_callee(const MirModule *m, MsVerifyFuncInfo *info, size_t fi, uint32_t cfid) {
  bool changed = false;
  const MsVerifyFuncInfo *callee = &info[cfid];
  if (callee->trust > info[fi].trust) {
    info[fi].trust = callee->trust;
    changed = true;
  }
  const bool caller_is_std = m->funcs.ptr[fi].loc.file < m->files.len &&
                             ms_span_starts_with(m->files.ptr[m->funcs.ptr[fi].loc.file], ms_span_of_text("@std/"));
  bool modeled_may_fault = false;
  const bool modeled_std = ms_verify_is_modeled_std_fn(m, cfid, &modeled_may_fault);
  if (!modeled_std || caller_is_std) {
    if (callee->trans_has_fault_sites && !info[fi].trans_has_fault_sites) {
      info[fi].trans_has_fault_sites = true;
      changed = true;
    }
    if (callee->trans_has_loops && !info[fi].trans_has_loops) {
      info[fi].trans_has_loops = true;
      changed = true;
    }
    if (callee->trans_has_uncounted_loop && !info[fi].trans_has_uncounted_loop) {
      info[fi].trans_has_uncounted_loop = true;
      changed = true;
    }
    if (callee->trans_has_indirect && !info[fi].trans_has_indirect) {
      info[fi].trans_has_indirect = true;
      changed = true;
    }
  } else if ((callee->trans_has_loops || callee->trans_has_fault_sites || callee->trans_has_indirect) &&
             info[fi].trust < MS_VT_ASSUMED) {
    info[fi].trust = MS_VT_ASSUMED;
    changed = true;
  }
  return changed;
}

static bool is_verify_block_fid(const MsVerifyLowered *low, size_t fi) {
  if (low == NULL) return false;
  for (uint32_t i = 0; i < low->nblocks; i++) {
    if (low->blocks[i].func == fi) return true;
  }
  return false;
}

/* Analyzes loops (back-edges via dominators), call cycles, fault sites, indirect calls, and transitive trust. */
static MsVerifyFuncInfo *analyze_module(const MirModule *m, const MsVerifyLowered *low, MsArena *arena) {
  const size_t nf = m->funcs.len;
  MsVerifyFuncInfo *info = MS_ARENA_NEW_ARRAY(arena, MsVerifyFuncInfo, nf + 1);
  MsArena edge_arena = ms_arena_new();
  MsVerifyCallEdge **extra_edges = MS_ARENA_NEW_ARRAY(&edge_arena, MsVerifyCallEdge *, nf + 1);

  for (size_t fi = 0; fi < nf; fi++) {
    const MirFunc *fn = &m->funcs.ptr[fi];
    info[fi].trust = MS_VT_PROVEN;
    info[fi].loop_header = MIR_NONE;
    if (fn->blocks.len == 0) continue;
    const bool is_vb = is_verify_block_fid(low, fi);

    /* Dominator back-edge detection for loops and sound dominator-guard verification for checks. */
    MsArena scratch = ms_arena_new();
    MirBlock *rpo = NULL;
    const uint32_t nrpo = mir_rpo(&scratch, fn, &rpo);
    const MirPreds preds = mir_preds(&scratch, fn);
    const MirDomTree dom = mir_dom_tree(&scratch, fn, rpo, nrpo, mir_dominators(&scratch, fn, rpo, nrpo, &preds));
    const uint32_t nvals = (uint32_t)fn->values.len;
    const MirInst **defs = MS_ARENA_NEW_ARRAY(&scratch, const MirInst *, nvals + 1);
    for (uint32_t bi = 0; bi < fn->blocks.len; bi++) {
      const MirBlockData *blk = &fn->blocks.ptr[bi];
      for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
        const MirInst *in = &blk->insts.ptr[ii];
        if (in->res < nvals) defs[in->res] = in;
      }
    }

    for (uint32_t bi = 0; bi < fn->blocks.len; bi++) {
      const MirBlockData *blk = &fn->blocks.ptr[bi];
      for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
        const MirInst *in = &blk->insts.ptr[ii];
        if (in->op == MOP_Chk) {
          if (!is_guarded_chk(m, fn, &dom, &preds, defs, nvals, bi, in)) {
            info[fi].has_fault_sites = true;
            info[fi].chk_count++;
          }
        } else if (mir_call_fn(in) && in->imm.a < nf) {
          bool may_fault = false;
          if (ms_verify_is_modeled_std_fn(m, in->imm.a, &may_fault) && may_fault &&
              !is_guarded_coll_index(m, fn, &dom, &preds, defs, nvals, bi, in)) {
            info[fi].has_fault_sites = true;
            info[fi].chk_count++;
          }
        } else if (mir_call_ext(in)) {
          info[fi].extern_count++;
          const MsSpan ename = ms_names_span(&m->names, m->externs.ptr[in->imm.a].name);
          const MsVerifyTrust et = ms_verify_extern_trust(ename);
          if (et > info[fi].trust) info[fi].trust = (uint8_t)et;
          if (et == MS_VT_UNVERIFIED) info[fi].unmodeled_extern_count++;
          if (ms_span_is_text(ename, "msrt_panic") || ms_span_starts_with(ename, ms_span_of_text("msrt_post_")) ||
              (!is_vb && (ms_span_is_text(ename, "msrt_verify_require") || ms_span_is_text(ename, "msrt_verify_prove")))) {
            info[fi].has_fault_sites = true;
            info[fi].fault_term_count++;
          }
        } else if (mir_call_ind(in)) {
          const uint32_t cfid = in->nargs >= 1 ? resolve_local_closure(defs, nvals, in->args[0], nf) : MIR_NONE;
          if (cfid != MIR_NONE) push_call_edge(&edge_arena, extra_edges, fi, cfid);
          else info[fi].has_indirect = true;
        } else if (in->op == MOP_Clone && in->res != MIR_NONE && !mir_clone_is_pure(m, mir_value_ty(fn, in->res))) {
          const MirTyData *cd = mir_ty_data(m, mir_ty_unscoped(mir_value_ty(fn, in->res)));
          const uint32_t cfn1 = cd == NULL ? 0
                                : cd->kind == MK_TYPE ? m->type_defs.ptr[cd->id].clone_fn1
                                : (cd->kind == MK_ALTERNATIVE && !cd->is_opt) ? m->alts.ptr[cd->id].clone_fn1
                                : 0;
          if (cfn1 != 0 && cfn1 - 1 < nf) {
            push_call_edge(&edge_arena, extra_edges, fi, cfn1 - 1);
          } else {
            info[fi].has_fault_sites = true;
          }
        } else if (mir_call_method(in)) {
          const uint32_t target =
              in->nargs >= 1 ? resolve_local_vtable(m, defs, nvals, in->args[0], in->imm.b) : MIR_NONE;
          if (target != MIR_NONE) {
            push_call_edge(&edge_arena, extra_edges, fi, target);
          } else if (is_closed_world_method(m, in->imm.a, in->imm.b)) {
            for (size_t vi = 0; vi < m->vtables.len; vi++) {
              const MirVtable *vt = &m->vtables.ptr[vi];
              if (vt->iface != in->imm.a) continue;
              const uint32_t raw_fid = vt->methods[in->imm.b];
              const uint32_t unwrapped = ms_verify_unwrap_vtable_thunk(m, raw_fid);
              push_call_edge(&edge_arena, extra_edges, fi, unwrapped != MIR_NONE ? unwrapped : raw_fid);
            }
          } else {
            info[fi].has_indirect = true;
          }
        }
      }
      if (blk->term.kind == MT_FAULT) {
        info[fi].has_fault_sites = true;
        info[fi].fault_term_count++;
      }
    }
    uint8_t *is_hdr = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, fn->blocks.len + 1);
    for (uint32_t bi = 0; bi < fn->blocks.len; bi++) {
      const MirBlockData *blk = &fn->blocks.ptr[bi];
      for (uint32_t ti = 0; ti < mir_term_ntargets(&blk->term); ti++) {
        const MirBlock dst = mir_term_target_const(&blk->term, ti)->block;
        if (dst < fn->blocks.len && mir_tree_dominates(&dom, dst, bi)) {
          info[fi].has_loops = true;
          is_hdr[dst] = 1;
          if (info[fi].loop_header == MIR_NONE) info[fi].loop_header = dst;
        }
      }
    }
    /* Every loop header must have an invariant bound and strictly monotonic counter on all back-edges. */
    if (info[fi].has_loops) {
      bool all_counted = true;
      for (uint32_t hi = 0; all_counted && hi < fn->blocks.len; hi++) {
        if (is_hdr[hi] == 0) continue;
        if (!ms_verify_is_counted_loop_header(m, fn, &dom, &preds, defs, hi)) all_counted = false;
      }
      info[fi].counted_loop = all_counted;
    }
    ms_arena_free(&scratch);
  }

  ms_verify_mark_call_cycles(m, (const MsVerifyCallEdge *const *)extra_edges, info);

  for (size_t fi = 0; fi < nf; fi++) {
    info[fi].trans_has_fault_sites = info[fi].has_fault_sites;
    info[fi].trans_has_loops = info[fi].has_loops;
    info[fi].trans_has_uncounted_loop = info[fi].has_loops && !info[fi].counted_loop;
    info[fi].trans_has_indirect = info[fi].has_indirect;
  }

  /* Fixpoint propagate transitive trust (all callees) and fault/loop/indirect flags (non-@std/ callees). */
  bool changed = true;
  while (changed) {
    changed = false;
    for (size_t fi = 0; fi < nf; fi++) {
      const MirFunc *fn = &m->funcs.ptr[fi];
      for (uint32_t bi = 0; bi < fn->blocks.len; bi++) {
        const MirBlockData *blk = &fn->blocks.ptr[bi];
        for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
          const MirInst *in = &blk->insts.ptr[ii];
          if (mir_call_fn(in) && in->imm.a < nf) {
            if (propagate_callee(m, info, fi, in->imm.a)) changed = true;
          }
        }
      }
      for (const MsVerifyCallEdge *e = extra_edges[fi]; e != NULL; e = e->next) {
        if (propagate_callee(m, info, fi, e->callee)) changed = true;
      }
    }
  }
  ms_arena_free(&edge_arena);
  return info;
}

void ms_verify_emit_lean_ir(const MirModule *m, const MsVerifyLowered *lowered,
                            MsSpan only_filter, MsArena *arena, MsVerifyLeanMeta *meta_out,
                            MsStrBuild *out) {
  MsVerifyFuncInfo *finfo = analyze_module(m, lowered, arena);
  *meta_out = (MsVerifyLeanMeta){
      .module = m,
      .lowered = lowered,
      .finfo = finfo,
      .only_filter = only_filter,
  };

  ms_strbuild_append_text(out, "/-\n  Auto-generated by Manuscript MIR -> Lean 4 verifier.\n");
  ms_strbuild_append_text(out, "  Covers all 30 MIR ops, 6 terminators, vtables, closures, and verification obligations.\n-/\n");
  ms_strbuild_append_text(out, "import Manuscript\n\nset_option linter.unusedVariables false\nset_option linter.unusedSimpArgs false\n\nopen Manuscript\n\nnamespace ManuscriptGen\n\n");

  /* Emit per-function `MirFunc` definitions for clean, fast Lean elaboration. */
  for (size_t fi = 0; fi < m->funcs.len; fi++) {
    const MirFunc *fn = &m->funcs.ptr[fi];
    const MsSpan fname = ms_names_span(&m->names, fn->name);
    const MsSpan dname = fn->display != MS_NAME_EMPTY ? ms_names_span(&m->names, fn->display) : fname;
    const MsSpan file = fn->loc.file < m->files.len ? m->files.ptr[fn->loc.file] : (MsSpan){0};
    ms_strbuild_printf(out, "def mirFunc_%zu : MirFunc := {\n", fi);
    ms_strbuild_printf(out, "  id := %zu, name := ", fi);
    ms_lean_string(out, fname);
    ms_strbuild_append_text(out, ", display := ");
    ms_lean_string(out, dname);
    ms_strbuild_append_text(out, ",\n  file := ");
    ms_lean_string(out, file);
    ms_strbuild_printf(out, ", line := %u, isGlue := %s,\n  paramTypes := [", fn->loc.line, fn->glue ? "true" : "false");
    for (uint32_t p = 0; p < fn->nparams; p++) {
      if (p > 0) ms_strbuild_append_text(out, ", ");
      ms_strbuild_append_text(out, ms_lean_ty_kind(m, fn->params[p].ty));
    }
    ms_strbuild_printf(out, "], retType := %s,\n  blocks := [\n", ms_lean_ty_kind(m, fn->ret));
    for (size_t bi = 0; bi < fn->blocks.len; bi++) {
      const MirBlockData *blk = &fn->blocks.ptr[bi];
      ms_strbuild_printf(out, "    { id := %zu, cold := %s, params := [", bi, blk->cold ? "true" : "false");
      for (size_t pi = 0; pi < blk->params.len; pi++) {
        if (pi > 0) ms_strbuild_append_text(out, ", ");
        ms_strbuild_printf(out, "%u", blk->params.ptr[pi].value);
      }
      ms_strbuild_append_text(out, "],\n      insts := [\n");
      for (size_t ii = 0; ii < blk->insts.len; ii++) {
        const MirInst *in = &blk->insts.ptr[ii];
        ms_strbuild_append_text(out, "        { res := ");
        if (in->res == MIR_NONE) ms_strbuild_append_text(out, "none");
        else ms_strbuild_printf(out, "some %u", in->res);
        ms_strbuild_append_text(out, ", op := ");
        emit_lean_op(m, fn, in, out);
        ms_strbuild_append_text(out, ", args := [");
        for (uint32_t a = 0; a < in->nargs; a++) {
          if (a > 0) ms_strbuild_append_text(out, ", ");
          ms_strbuild_printf(out, "%u", in->args[a]);
        }
        ms_strbuild_printf(out, "], line := %u }%s\n", in->loc.line, ii + 1 < blk->insts.len ? "," : "");
      }
      ms_strbuild_append_text(out, "      ],\n      term := ");
      emit_term(m, fn, &blk->term, out);
      ms_strbuild_printf(out, " }%s\n", bi + 1 < fn->blocks.len ? "," : "");
    }
    ms_strbuild_append_text(out, "  ]\n}\n\n");
  }

  /* Emit `def module : MirModule`. */
  ms_strbuild_append_text(out, "def module : MirModule := {\n  name := ");
  ms_lean_string(out, ms_names_span(&m->names, m->name));
  ms_strbuild_append_text(out, ",\n  types := [\n");
  for (size_t i = 0; i < m->type_defs.len; i++) {
    const MirTypeDef *td = &m->type_defs.ptr[i];
    ms_strbuild_printf(out, "    { id := %zu, name := ", i);
    ms_lean_string(out, ms_names_span(&m->names, td->name));
    ms_strbuild_printf(out, ", isList := %s, isMap := %s, isSet := %s, isBytes := %s, fields := [",
                       td->seq_elem1 ? "true" : "false",
                       (td->map_key1 && td->map_val1) ? "true" : "false",
                       (td->map_key1 && !td->map_val1) ? "true" : "false",
                       td->bytes ? "true" : "false");
    for (uint32_t f = 0; f < td->nfields; f++) {
      if (f > 0) ms_strbuild_append_text(out, ", ");
      ms_strbuild_append_byte(out, '(');
      ms_lean_string(out, ms_names_span(&m->names, td->fields[f].name));
      ms_strbuild_printf(out, ", %s)", ms_lean_ty_kind(m, td->fields[f].ty));
    }
    ms_strbuild_printf(out, "] }%s\n", i + 1 < m->type_defs.len ? "," : "");
  }
  ms_strbuild_append_text(out, "  ],\n  alts := [\n");
  for (size_t i = 0; i < m->alts.len; i++) {
    const MirAltDef *ad = &m->alts.ptr[i];
    ms_strbuild_printf(out, "    { id := %zu, name := ", i);
    ms_lean_string(out, ms_names_span(&m->names, ad->name));
    ms_strbuild_printf(out, ", isOption := %s, isResult := %s, cases := [",
                       ad->std == MSTD_OPTION ? "true" : "false",
                       ad->std == MSTD_RESULT ? "true" : "false");
    for (uint32_t c = 0; c < ad->ncases; c++) {
      if (c > 0) ms_strbuild_append_text(out, ", ");
      ms_strbuild_append_byte(out, '(');
      ms_lean_string(out, ms_names_span(&m->names, ad->cases[c].name));
      ms_strbuild_printf(out, ", %u)", ad->cases[c].nfields);
    }
    ms_strbuild_printf(out, "] }%s\n", i + 1 < m->alts.len ? "," : "");
  }
  ms_strbuild_append_text(out, "  ],\n  vtables := [\n");
  for (size_t i = 0; i < m->vtables.len; i++) {
    const MirVtable *vt = &m->vtables.ptr[i];
    ms_strbuild_printf(out, "    { id := %zu, name := ", i);
    ms_lean_string(out, ms_names_span(&m->names, vt->name));
    ms_strbuild_printf(out, ", ifaceId := %u, methods := [", vt->iface);
    for (uint32_t k = 0; k < vt->nmethods; k++) {
      if (k > 0) ms_strbuild_append_text(out, ", ");
      ms_strbuild_printf(out, "%u", vt->methods[k]);
    }
    ms_strbuild_printf(out, "] }%s\n", i + 1 < m->vtables.len ? "," : "");
  }
  ms_strbuild_append_text(out, "  ],\n  funcs := [");
  for (size_t fi = 0; fi < m->funcs.len; fi++) {
    if (fi > 0) ms_strbuild_append_text(out, ", ");
    ms_strbuild_printf(out, "mirFunc_%zu", fi);
  }
  ms_strbuild_append_text(out, "],\n  entry := ");
  if (m->entry == MIR_NONE) ms_strbuild_append_text(out, "none\n}\n\n");
  else ms_strbuild_printf(out, "some %u\n}\n\n", m->entry);
}
