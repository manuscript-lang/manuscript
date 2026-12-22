/* compiler/verify/verify_lean.c: exact 30-op MIR -> Lean 4 module exporter and static
 * call-graph trust / loop / fault-site analyzer. */
#include "compiler/verify/verify_internal.h"

#include <string.h>

/* Matches `Manuscript.Runtime.evalExtern` in `lean/Manuscript/Runtime.lean`. */
MsVerifyTrust ms_verify_extern_trust(MsSpan name) {
  static const char *const PROVEN_EXTERNS[] = {
      "msrt_verify_given",        "msrt_verify_require",      "msrt_verify_prove",
      "msrt_post_fault",          "msrt_post_index",          "msrt_post_div_zero",
      "msrt_post_div_overflow",   "msrt_post_rem_zero",       "msrt_post_int_overflow",
      "msrt_post_int_range",      "msrt_fault_posted",        "msrt_shield_enter",
      "msrt_shield_exit",         "msrt_unwinding",           "msrt_unwinding_pause",
      "msrt_unwinding_resume",    "msrt_drop_enter",          "msrt_drop_leave",
      "msrt_drop_defer",          "msrt_ops_add",             "msrt_task_grow",
      "msrt_bits_wrapping_add",   "msrt_bits_wrapping_subtract", "msrt_bits_wrapping_multiply",
      "msrt_bits_leading_zeros",  "msrt_bits_trailing_zeros", "msrt_bits_count_ones",
      "msrt_bits_rotate_left",    "msrt_bits_rotate_right",   "msrt_hash_combine",
      "msrt_float_to_bits",       "msrt_float32_to_bits",     "msrt_float_from_bits",
      "msrt_float32_from_bits",
  };
  static const char *const ASSUMED_EXTERNS[] = {
      "msrt_panic",               "msrt_recover",             "msrt_alloc",
      "msrt_realloc",             "msrt_free",                "msrt_slot_copy",
      "msrt_slot_copy_grown",     "msrt_slot_drop",           "msrt_slot_eq",
      "msrt_slot_hash",           "msrt_obj_clone",           "msrt_obj_drop",
      "msrt_string_length",       "msrt_string_is_empty",     "msrt_string_eq",
      "msrt_string_compare",      "msrt_string_concat",       "msrt_string_append",
      "msrt_string_join",         "msrt_string_join_grow",    "msrt_string_starts_with",
      "msrt_string_ends_with",    "msrt_string_contains",     "msrt_string_clone",
      "msrt_string_borrow",       "msrt_string_view_bytes",   "msrt_string_to_bytes_take",
      "msrt_string_free",         "msrt_string_ascii_lower",  "msrt_string_lower_take",
      "msrt_string_upper_take",   "msrt_string_slice",        "msrt_string_view",
      "msrt_string_open",         "msrt_string_extend",       "msrt_string_close",
      "msrt_bytes_borrow",        "msrt_bytes_copy",          "msrt_bytes_concat",
      "msrt_bytes_concat_grow",   "msrt_bytes_hash",          "msrt_bytes_find_from",
      "msrt_bytes_index_of_byte", "msrt_bool_to_string",      "msrt_int_to_string",
      "msrt_int_format",          "msrt_uint_to_string",      "msrt_uint_format",
      "msrt_shared_new",          "msrt_shared_retain",       "msrt_shared_release",
      "msrt_shared_free_shell",   "msrt_shared_unique",       "msrt_io_write_stdout_end",
      "msrt_io_write_stderr",     "memcpy",                   "memmove",
      "memset",                   "memcmp",                   "ms_alloc",
      "ms_alloc_zeroed",          "ms_realloc",               "ms_free",
      "ms_err_take",              "msrt_native_failed",       "msstd_value_text",
      "msstd_test_repr",          "msrt_bytes_decode_utf8",   "msrt_bytes_decode_utf8_take",
      "msrt_string_to_bytes",     "msrt_string_replace",      "msrt_bytes_from_ptr",
      "msrt_spin_lock",           "msrt_spin_unlock",         "msrt_spin_free",
      "msrt_task_read_ctl",       "msrt_promise_take",        "msrt_start_nanos",
      "ms_host_hrtime",           "msstd_big_wrap",           "msstd_big_bn",
      "msstd_bigint_equal",       "msstd_bigint_hash",        "msstd_io_write_bytes_stdout",
      "msstd_io_flush_stdout",    "msstd_io_close",           "msrt_float_to_string",
      "msrt_list_join_fast",      "msrt_string_replace_take", "msrt_string_trim_by",
      "msrt_bytes_rfind",         "msrt_string_parse_int",    "msrt_string_scalar_at",
      "msrt_string_scalar_length","ms_zlib_crc32",            "msstd_os_wall_clock",
      "msrt_string_chars",        "ms_zlib_decoder_new",      "ms_zlib_encoder_new",
      "ms_zlib_encode",           "ms_zlib_decode",           "ms_zlib_decoder_free",
      "ms_zlib_encoder_free",     "ms_crypto_hasher_update",  "ms_crypto_hasher_finish",
      "ms_regex_scratch_put",     "sin",                      "cos",
      "tan",                      "asin",                     "acos",
      "atan",                     "atan2",                    "sinh",
      "cosh",                     "tanh",                     "exp",
      "exp2",                     "expm1",                    "log",
      "log2",                     "log10",                    "log1p",
      "pow",                      "sqrt",                     "cbrt",
      "hypot",                    "floor",                    "ceil",
      "round",                    "trunc",                    "fabs",
      "fmod",                     "copysign",                 "ldexp",
      "frexp",                    "fma",                      "sinf",
      "cosf",                     "tanf",                     "sqrtf",
      "floorf",                   "ceilf",                    "roundf",
      "truncf",                   "fabsf",                    "fmodf",
      "powf",                     "expf",                     "logf",
  };
  if (ms_span_starts_with(name, ms_span_of_text("msrt_verify_given"))) return MS_VT_PROVEN;
  for (size_t i = 0; i < MS_COUNT_OF(PROVEN_EXTERNS); i++) {
    if (ms_span_is_text(name, PROVEN_EXTERNS[i])) return MS_VT_PROVEN;
  }
  for (size_t i = 0; i < MS_COUNT_OF(ASSUMED_EXTERNS); i++) {
    if (ms_span_is_text(name, ASSUMED_EXTERNS[i])) return MS_VT_ASSUMED;
  }
  return MS_VT_UNVERIFIED;
}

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
      ms_strbuild_append_text(out, ".const (.constView [");
      if ((size_t)in->imm.i < m->list_consts.len) {
        const MirListConst *lc = &m->list_consts.ptr[in->imm.i];
        const uint32_t cnt = mir_const_view_count(lc);
        for (uint32_t k = 0; k < cnt && k + 1 < lc->words; k++) {
          if (k > 0) ms_strbuild_append_text(out, ", ");
          ms_strbuild_append_text(out, ".int .int ");
          emit_int_lit(out, lc->recipe[k + 1]);
        }
      }
      ms_strbuild_append_text(out, "])");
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
    else if (mir_iface_is_borrow(in)) ms_strbuild_printf(out, ".ifaceNew (.borrow %u)", in->imm.a);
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

static void emit_term(const MirTerm *t, MsStrBuild *out) {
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
  case MT_SWITCH:
    ms_strbuild_printf(out, ".switch %u [", t->value);
    for (uint32_t i = 0; i < t->ncases; i++) {
      if (i > 0) ms_strbuild_append_text(out, ", ");
      ms_strbuild_append_byte(out, '(');
      emit_int_lit(out, t->cases[i].value);
      ms_strbuild_append_text(out, ", ");
      emit_target(&t->cases[i].target, out);
      ms_strbuild_append_byte(out, ')');
    }
    ms_strbuild_append_text(out, "] ");
    emit_target(&t->b, out);
    break;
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
    int64_t ic = 0;
    const bool idx_u_unsigned = is_unsigned_ty(m, mir_value_ty(fn, idx_u));
    const bool idx_nonneg = is_unsigned_ty(m, mir_value_ty(fn, idx)) ||
                            (val_const_i64(m, fn, defs, nvals, idx, &ic) && ic >= 0);
    if (idx_nonneg && dom_proves_lt(fn, dom, preds, defs, nvals, bi, idx, len, is_unsigned_ty(m, mir_value_ty(fn, idx)))) {
      return true;
    }
    if (idx_u_unsigned && is_unsigned_ty(m, mir_value_ty(fn, len_u)) &&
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

typedef struct CallEdge {
  uint32_t callee;
  struct CallEdge *next;
} CallEdge;

static void push_call_edge(MsArena *arena, CallEdge **edges, size_t fi, uint32_t callee) {
  CallEdge *e = MS_ARENA_NEW(arena, CallEdge);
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

static bool propagate_callee(const MirModule *m, MsVerifyFuncInfo *info, size_t fi, uint32_t cfid) {
  bool changed = false;
  const MirFunc *cfn = &m->funcs.ptr[cfid];
  const MsVerifyFuncInfo *callee = &info[cfid];
  if (callee->trust > info[fi].trust) {
    info[fi].trust = callee->trust;
    changed = true;
  }
  const bool caller_is_std = m->funcs.ptr[fi].loc.file < m->files.len &&
                             ms_span_starts_with(m->files.ptr[m->funcs.ptr[fi].loc.file], ms_span_of_text("@std/"));
  const bool callee_is_std = cfn->loc.file < m->files.len &&
                             ms_span_starts_with(m->files.ptr[cfn->loc.file], ms_span_of_text("@std/"));
  if (!callee_is_std || caller_is_std) {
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
  }
  return changed;
}

/* Analyzes loops (back-edges via dominators), fault sites, indirect calls, and transitive trust across `module`. */
static MsVerifyFuncInfo *analyze_module(const MirModule *m, MsArena *arena) {
  const size_t nf = m->funcs.len;
  MsVerifyFuncInfo *info = MS_ARENA_NEW_ARRAY(arena, MsVerifyFuncInfo, nf + 1);
  MsArena edge_arena = ms_arena_new();
  CallEdge **extra_edges = MS_ARENA_NEW_ARRAY(&edge_arena, CallEdge *, nf + 1);

  for (size_t fi = 0; fi < nf; fi++) {
    const MirFunc *fn = &m->funcs.ptr[fi];
    info[fi].trust = MS_VT_PROVEN;
    info[fi].loop_header = MIR_NONE;
    if (fn->blocks.len == 0) continue;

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
        } else if (mir_call_ext(in)) {
          info[fi].extern_count++;
          const MsVerifyTrust et = ms_verify_extern_trust(ms_names_span(&m->names, m->externs.ptr[in->imm.a].name));
          if (et > info[fi].trust) info[fi].trust = (uint8_t)et;
          if (et == MS_VT_UNVERIFIED) info[fi].unmodeled_extern_count++;
        } else if (mir_call_ind(in)) {
          const uint32_t cfid = in->nargs >= 1 ? resolve_local_closure(defs, nvals, in->args[0], nf) : MIR_NONE;
          if (cfid != MIR_NONE) push_call_edge(&edge_arena, extra_edges, fi, cfid);
          else info[fi].has_indirect = true;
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
      for (uint32_t ti = 0; ti < mir_term_ntargets(&blk->term); ti++) {
        const MirBlock dst = mir_term_target_const(&blk->term, ti)->block;
        if (dst < fn->blocks.len && mir_tree_dominates(&dom, dst, bi)) {
          info[fi].has_loops = true;
          if (info[fi].loop_header == MIR_NONE) info[fi].loop_header = dst;
        }
      }
    }
    /* Detect standard counted loop header: header has >= 1 Int block parameter and condBr on Cmp. */
    if (info[fi].has_loops && info[fi].loop_header < fn->blocks.len) {
      const MirBlockData *hdr = &fn->blocks.ptr[info[fi].loop_header];
      if (hdr->term.kind == MT_CONDBR && hdr->params.len >= 1) {
        for (size_t pi = 0; pi < hdr->params.len; pi++) {
          const MirTy pty = mir_value_ty(fn, hdr->params.ptr[pi].value);
          const MirTyKind pk = (MirTyKind)mir_ty_data(m, mir_ty_unscoped(pty))->kind;
          if (pk == MK_INT || pk == MK_UINT64 || pk == MK_INT32 || pk == MK_UINT32) {
            info[fi].counted_loop = true;
            break;
          }
        }
      }
    }
    ms_arena_free(&scratch);
  }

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
      for (const CallEdge *e = extra_edges[fi]; e != NULL; e = e->next) {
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
  MsVerifyFuncInfo *finfo = analyze_module(m, arena);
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
      emit_term(&blk->term, out);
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
