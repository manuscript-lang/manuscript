/* compiler/verify/verify_mir.c: MIR CFG symbolic execution engine and top-level SMT verifier driver.
 * Executes Raw MIR (from ms_lower_verify) symbolically with bounded loop unrolling (K = 16),
 * SSA const-sharing, ordered Map/Set Seq encodings, and batched child Z3 solving. */
#include "compiler/verify/verify_smt.h"

#include "base/message.h"

#include <math.h>
#include <string.h>

enum { VERIFY_LOOP_BOUND = 16, VERIFY_MAX_CALL_DEPTH = 16 };

static MsPos loc_pos(MirLoc loc, MsPos fallback) {
  if (loc.line > 0) return (MsPos){.line = loc.line, .column = loc.col};
  return fallback;
}

static const MsVerifyTypeMir *find_verified_type(const MsVerifyLowered *vl, MirTy ty) {
  ty = mir_ty_unscoped(ty);
  for (uint32_t i = 0; i < vl->ntypes; i++) {
    if (mir_ty_unscoped(vl->types[i].mir_ty) == ty) return &vl->types[i];
  }
  return NULL;
}

static MsSpan find_val_name(const MirModule *mod, const MirFunc *fn, MirValue val) {
  for (size_t i = 0; i < fn->names.len; i++) {
    if (fn->names.ptr[i].value == val) {
      return ms_names_span(&mod->names, fn->names.ptr[i].name);
    }
  }
  return (MsSpan){0};
}

void smt_emit_vc(SmtCtx *c, uint32_t mod_idx, MsPos pos, MsSpan label, MsSpan goal, bool check_vacuity) {
  MsArena *a = c->vctx->arena;
  TrackedSym *sc = NULL;
  if (c->syms.len > 0) {
    sc = MS_ARENA_NEW_ARRAY(a, TrackedSym, c->syms.len);
    memcpy(sc, c->syms.ptr, c->syms.len * sizeof(TrackedSym));
  }
  VCObligation ob = {.id = (uint32_t)c->obs.len,
                     .check_vacuity = check_vacuity,
                     .module_index = mod_idx,
                     .pos = pos,
                     .label = label,
                     .decls = ms_arena_copy(a, ms_strbuild_span(&c->decls)),
                     .asserts = ms_arena_copy(a, ms_strbuild_span(&c->asserts)),
                     .target = goal,
                     .syms = sc,
                     .nsyms = (uint32_t)c->syms.len};
  vc_obligation_list_push(&c->obs, ob);
}

void smt_emit_unsupported(SmtCtx *c, uint32_t mod_idx, MsPos pos, MsSpan label) {
  c->unsupported_reported = true;
  c->vctx->unverified_count++;
  MsSpan msg = smt_fmt(c->vctx->arena,
                       "%.*s could not be verified (unsupported runtime call or construct); simplify or test it with `test`",
                       (int)label.len, (const char *)label.ptr);
  ms_verify_add(c->vctx, "MSV009", c->vctx->program->modules.ptr[mod_idx].file, pos, msg, true);
}

void smt_reset_context(SmtCtx *c, uint32_t mod_idx, MsSpan ctx_name) {
  ms_strbuild_clear(&c->decls);
  ms_strbuild_clear(&c->asserts);
  c->syms.len = 0;
  c->nslots = 0;
  c->call_depth = 0;
  c->cur_module = mod_idx;
  c->cur_context = ctx_name;
  c->in_verify_block = false;
  c->require_as_vc = false;
  c->unsupported = false;
  c->unsupported_reported = false;
}

/* ---- Integer truncating division / remainder matching C / LLVM runtime ---- */

static MsSpan smt_trunc_div(SmtCtx *c, MsSpan a, MsSpan b) {
  MsSpan abs_a = smt_share_span(c, "Int", smt_fmt(c->vctx->arena, "(ite (< %.*s 0) (- %.*s) %.*s)",
                                                  (int)a.len, (const char *)a.ptr, (int)a.len, (const char *)a.ptr,
                                                  (int)a.len, (const char *)a.ptr));
  MsSpan abs_b = smt_share_span(c, "Int", smt_fmt(c->vctx->arena, "(ite (< %.*s 0) (- %.*s) %.*s)",
                                                  (int)b.len, (const char *)b.ptr, (int)b.len, (const char *)b.ptr,
                                                  (int)b.len, (const char *)b.ptr));
  MsSpan q = smt_share_span(c, "Int", smt_fmt(c->vctx->arena, "(div %.*s %.*s)",
                                              (int)abs_a.len, (const char *)abs_a.ptr,
                                              (int)abs_b.len, (const char *)abs_b.ptr));
  MsSpan neg = smt_fmt(c->vctx->arena, "(distinct (< %.*s 0) (< %.*s 0))",
                       (int)a.len, (const char *)a.ptr, (int)b.len, (const char *)b.ptr);
  return smt_share_span(c, "Int", smt_fmt(c->vctx->arena, "(ite %.*s (- %.*s) %.*s)",
                                          (int)neg.len, (const char *)neg.ptr,
                                          (int)q.len, (const char *)q.ptr, (int)q.len, (const char *)q.ptr));
}

static MsSpan smt_trunc_rem(SmtCtx *c, MsSpan a, MsSpan b) {
  MsSpan q = smt_trunc_div(c, a, b);
  return smt_share_span(c, "Int", smt_fmt(c->vctx->arena, "(- %.*s (* %.*s %.*s))",
                                          (int)a.len, (const char *)a.ptr,
                                          (int)b.len, (const char *)b.ptr, (int)q.len, (const char *)q.ptr));
}

/* Proves a checked division's divisor is not zero on this path (the runtime faults otherwise), then assumes it. */
static void check_divisor(SmtCtx *c, SVal divisor, MsSpan path_cond, MsPos pos) {
  const MsSpan nonzero = smt_implies(c, path_cond, smt_fmt(c->vctx->arena, "(distinct %.*s 0)", (int)divisor.expr.len,
                                                           (const char *)divisor.expr.ptr));
  smt_emit_vc(c, c->cur_module, pos, ms_span_of_text("division by zero"), nonzero, false);
  ms_strbuild_printf(&c->asserts, "(assert %.*s)\n", (int)nonzero.len, (const char *)nonzero.ptr);
}

static const char *cc_to_smt(MirCc cc, bool is_fp) {
  if (is_fp) {
    switch (cc) {
    case MCC_EQ: return "fp.eq";
    case MCC_LT: return "fp.lt";
    case MCC_LE: return "fp.leq";
    case MCC_GT: return "fp.gt";
    case MCC_GE: return "fp.geq";
    default: return NULL;
    }
  }
  switch (cc) {
  case MCC_EQ: return "=";
  case MCC_NE: return "distinct";
  case MCC_LT: return "<";
  case MCC_LE: return "<=";
  case MCC_GT: return ">";
  case MCC_GE: return ">=";
  }
  return "=";
}

static uint32_t alt_field_offset(const MirAltDef *ad, uint32_t ci, uint32_t fi) {
  uint32_t off = 0;
  for (uint32_t k = 0; k < ci && k < ad->ncases; k++) off += ad->cases[k].nfields;
  return off + fi;
}

static SVal eval_inst(SmtCtx *c, const MirFunc *fn, const MirInst *inst, const SVal *vals,
                      MsSpan path_cond, MsPos fallback_pos) {
  MirTy rty = inst->res != MIR_NONE && inst->res < fn->values.len ? mir_ty_unscoped(fn->values.ptr[inst->res]) : MIR_VOID;
  const MirTyData *rtd = mir_ty_data(c->mod, rty);
  MsPos pos = loc_pos(inst->loc, fallback_pos);
  MsArena *a = c->vctx->arena;
  SVal a0 = inst->nargs > 0 ? vals[inst->args[0]] : sval_invalid();
  SVal a1 = inst->nargs > 1 ? vals[inst->args[1]] : sval_invalid();
  SVal a2 = inst->nargs > 2 ? vals[inst->args[2]] : sval_invalid();

  switch ((MirOp)inst->op) {
  case MOP_IConst: return sval_int(rty, smt_int_lit(a, inst->imm.i));
  case MOP_BConst: return sval_bool(ms_span_of_text(inst->imm.a ? "true" : "false"));
  case MOP_VoidConst: return sval_void();
  case MOP_Undef: return sval_default(c, rty);
  case MOP_FConst: {
    double d = 0.0;
    memcpy(&d, &inst->imm.i, sizeof(d));
    return (SVal){.ty = rty, .expr = smt_float_lit(a, d, rtd->kind == MK_FLOAT32), .ptr_slot = UINT32_MAX, .valid = true};
  }
  case MOP_StrLit: return sval_str(smt_str_lit(a, ms_names_span(&c->mod->strings, inst->imm.a)));

  case MOP_IAdd: case MOP_ISub: case MOP_IMul: case MOP_INeg:
  case MOP_IAddChk: case MOP_UAddChk: case MOP_ISubChk: case MOP_USubChk:
  case MOP_IMulChk: case MOP_UMulChk: case MOP_INegChk: {
    if (!a0.valid || (inst->nargs > 1 && !a1.valid)) { c->unsupported = true; return sval_invalid(); }
    const MirOp op = (MirOp)inst->op;
    MsSpan e;
    if (op == MOP_INeg || op == MOP_INegChk) {
      e = smt_fmt(a, "(- %.*s)", (int)a0.expr.len, (const char *)a0.expr.ptr);
    } else {
      const char *sym = (op == MOP_IAdd || op == MOP_IAddChk || op == MOP_UAddChk) ? "+"
                        : (op == MOP_ISub || op == MOP_ISubChk || op == MOP_USubChk) ? "-" : "*";
      e = smt_fmt(a, "(%s %.*s %.*s)", sym, (int)a0.expr.len, (const char *)a0.expr.ptr,
                  (int)a1.expr.len, (const char *)a1.expr.ptr);
    }
    if (op == MOP_IAdd || op == MOP_ISub || op == MOP_IMul || op == MOP_INeg) {
      return sval_int(rty, smt_int_wrap(c, rty, smt_share_span(c, "Int", e)));
    }
    return smt_int_checked(c, rty, e, path_cond, pos);
  }

  case MOP_SDivChk: case MOP_UDivChk:
    check_divisor(c, a1, path_cond, pos);
    return smt_int_checked(c, rty, smt_trunc_div(c, a0.expr, a1.expr), path_cond, pos);
  case MOP_SDiv:
    return sval_int(rty, smt_int_wrap(c, rty, smt_trunc_div(c, a0.expr, a1.expr)));

  case MOP_SRemChk: case MOP_URemChk:
    check_divisor(c, a1, path_cond, pos);
    /* fallthrough */
  case MOP_SRem:
    return sval_int(rty, smt_trunc_rem(c, a0.expr, a1.expr));

  case MOP_FAdd: case MOP_FSub: case MOP_FMul: case MOP_FDiv: {
    const char *op = inst->op == MOP_FAdd ? "fp.add" : inst->op == MOP_FSub ? "fp.sub"
                     : inst->op == MOP_FMul ? "fp.mul" : "fp.div";
    const char *fs = rtd->kind == MK_FLOAT32 ? "Float32" : "Float64";
    return (SVal){.ty = rty, .expr = smt_share_span(c, fs, smt_fmt(a, "(%s RNE %.*s %.*s)", op,
                                                                   (int)a0.expr.len, (const char *)a0.expr.ptr,
                                                                   (int)a1.expr.len, (const char *)a1.expr.ptr)),
                  .ptr_slot = UINT32_MAX, .valid = true};
  }
  case MOP_FNeg: case MOP_FAbs: case MOP_FSqrt: {
    const char *op = inst->op == MOP_FNeg ? "fp.neg" : inst->op == MOP_FAbs ? "fp.abs" : "fp.sqrt RNE";
    const char *fs = rtd->kind == MK_FLOAT32 ? "Float32" : "Float64";
    return (SVal){.ty = rty, .expr = smt_share_span(c, fs, smt_fmt(a, "(%s %.*s)", op, (int)a0.expr.len, (const char *)a0.expr.ptr)),
                  .ptr_slot = UINT32_MAX, .valid = true};
  }
  case MOP_I2F: case MOP_U2F: {
    const char *sort = rtd->kind == MK_FLOAT32 ? "8 24" : "11 53";
    return (SVal){.ty = rty, .expr = smt_fmt(a, "((_ to_fp %s) RNE (to_real %.*s))", sort,
                                             (int)a0.expr.len, (const char *)a0.expr.ptr),
                  .ptr_slot = UINT32_MAX, .valid = true};
  }
  case MOP_B2I:
    return sval_int(rty, smt_fmt(a, "(ite %.*s 1 0)", (int)a0.expr.len, (const char *)a0.expr.ptr));
  case MOP_NarrowChk:
    if (!a0.valid) { c->unsupported = true; return sval_invalid(); }
    return smt_int_checked(c, rty, a0.expr, path_cond, pos);
  case MOP_Conv:
    if (a0.valid && mir_ty_is_int((MirTyKind)rtd->kind)) return sval_int(rty, smt_int_wrap(c, rty, a0.expr));
    /* fallthrough */
  case MOP_F32Round:
    return (SVal){.ty = rty, .expr = a0.expr, .ptr_slot = UINT32_MAX, .valid = a0.valid};

  case MOP_Not:
    if (mir_ty_unscoped(a0.ty) == MIR_BOOL) return sval_bool(smt_not(c, a0.expr));
    c->unsupported = true; return sval_invalid();
  case MOP_And:
    if (mir_ty_unscoped(a0.ty) == MIR_BOOL) return sval_bool(smt_and(c, a0.expr, a1.expr));
    c->unsupported = true; return sval_invalid();
  case MOP_Or:
    if (mir_ty_unscoped(a0.ty) == MIR_BOOL) return sval_bool(smt_or(c, a0.expr, a1.expr));
    c->unsupported = true; return sval_invalid();
  case MOP_Xor:
    if (mir_ty_unscoped(a0.ty) == MIR_BOOL) {
      return sval_bool(smt_fmt(a, "(distinct %.*s %.*s)", (int)a0.expr.len, (const char *)a0.expr.ptr,
                               (int)a1.expr.len, (const char *)a1.expr.ptr));
    }
    c->unsupported = true; return sval_invalid();

  case MOP_ICmp: case MOP_UICmp: {
    const char *op = cc_to_smt((MirCc)inst->imm.a, false);
    MsSpan l = a0.expr.len > 0 ? a0.expr : a0.present;
    MsSpan r = a1.expr.len > 0 ? a1.expr : a1.present;
    return sval_bool(smt_share_span(c, "Bool", smt_fmt(a, "(%s %.*s %.*s)", op,
                                                       (int)l.len, (const char *)l.ptr, (int)r.len, (const char *)r.ptr)));
  }
  case MOP_FCmp: {
    MirCc cc = (MirCc)inst->imm.a;
    if (cc == MCC_NE) {
      return sval_bool(smt_not(c, smt_fmt(a, "(fp.eq %.*s %.*s)", (int)a0.expr.len, (const char *)a0.expr.ptr,
                                          (int)a1.expr.len, (const char *)a1.expr.ptr)));
    }
    const char *op = cc_to_smt(cc, true);
    return sval_bool(smt_share_span(c, "Bool", smt_fmt(a, "(%s %.*s %.*s)", op,
                                                       (int)a0.expr.len, (const char *)a0.expr.ptr,
                                                       (int)a1.expr.len, (const char *)a1.expr.ptr)));
  }
  case MOP_Select:
    return sval_ite(c, a0.expr, a1, a2);

  /* ---- Structs (MK_TYPE) ---- */
  case MOP_TypeNew: {
    SVal *fs = MS_ARENA_NEW_ARRAY(a, SVal, (size_t)inst->nargs + 1);
    for (uint32_t i = 0; i < inst->nargs; i++) fs[i] = vals[inst->args[i]];
    SVal out = {.ty = rty, .fields = fs, .nfields = inst->nargs, .ptr_slot = UINT32_MAX, .valid = true};
    const MsVerifyTypeMir *vt = find_verified_type(c->vl, rty);
    if (vt != NULL && vt->inv_fn != MIR_NONE && c->call_depth >= VERIFY_MAX_CALL_DEPTH) {
      c->unsupported = true;
    } else if (vt != NULL && vt->inv_fn != MIR_NONE) {
      SVal ok = mir_exec_func(c, vt->inv_fn, &out, 1, path_cond);
      if (ok.valid) {
        MsSpan lbl = smt_fmt(a, "`%.*s.invariant()` on construction", (int)vt->type_name.len, (const char *)vt->type_name.ptr);
        smt_emit_vc(c, c->cur_module, pos, lbl, smt_implies(c, path_cond, ok.expr), false);
      } else {
        c->unsupported = true;
      }
    }
    return out;
  }
  case MOP_TypeGet:
    return (a0.valid && inst->imm.b < a0.nfields) ? a0.fields[inst->imm.b] : sval_invalid();
  case MOP_TypeSet: case MOP_TypeFill: {
    if (!a0.valid || inst->imm.b >= a0.nfields) return sval_invalid();
    SVal out = a0;
    out.fields = MS_ARENA_NEW_ARRAY(a, SVal, a0.nfields);
    memcpy(out.fields, a0.fields, a0.nfields * sizeof(SVal));
    out.fields[inst->imm.b] = a1;
    return out;
  }

  /* ---- Tagged Unions / Enums / Results (MK_ALT) ---- */
  case MOP_AltNew: case MOP_AltView: {
    SVal out = sval_default(c, rty);
    out.present = smt_int_lit(a, (int64_t)inst->imm.b);
    if (rtd->kind == MK_ALT && rtd->id < c->mod->alts.len && inst->nargs > 0) {
      const MirAltDef *ad = &c->mod->alts.ptr[rtd->id];
      uint32_t off = alt_field_offset(ad, inst->imm.b, 0);
      for (uint32_t i = 0; i < inst->nargs && off + i < out.nfields; i++) {
        out.fields[off + i] = vals[inst->args[i]];
      }
    }
    return out;
  }
  case MOP_AltPlain: case MOP_AltBorrow: case MOP_AltOwn:
    return a0;
  case MOP_AltTag:
    return sval_int(rty, a0.present.len > 0 ? a0.present : ms_span_of_text("0"));
  case MOP_AltGet: case MOP_AltUnbox: case MOP_AltTake: {
    const MirTyData *atd = mir_ty_data(c->mod, mir_ty_unscoped(a0.ty));
    if (atd->kind == MK_ALT && atd->id < c->mod->alts.len) {
      uint32_t off = alt_field_offset(&c->mod->alts.ptr[atd->id], inst->imm.b, inst->imm.c);
      if (off < a0.nfields) return a0.fields[off];
    }
    return sval_invalid();
  }

  /* ---- Optionals (MK_OPT) ---- */
  case MOP_OptNone: case MOP_OptNoneOwned:
    return sval_default(c, rty);
  case MOP_OptSome: case MOP_OptView: {
    SVal *inner = MS_ARENA_NEW_ARRAY(a, SVal, 1);
    inner[0] = a0;
    return (SVal){.ty = rty, .present = ms_span_of_text("true"), .fields = inner, .nfields = 1, .ptr_slot = UINT32_MAX, .valid = a0.valid};
  }
  case MOP_OptIsSome:
    return sval_bool(a0.present.len > 0 ? a0.present : ms_span_of_text("false"));
  case MOP_OptUnwrap:
    smt_emit_vc(c, c->cur_module, pos, ms_span_of_text("optional unwrap on null"),
                smt_implies(c, path_cond, a0.present), false);
    /* fallthrough */
  case MOP_OptGet: case MOP_OptUnbox:
    return (a0.valid && a0.nfields >= 1) ? a0.fields[0] : sval_invalid();

  /* ---- Lists (MK_LIST) ---- */
  case MOP_ListNew:
    return sval_default(c, rty);
  case MOP_ListLit: {
    SVal out = sval_default(c, rty);
    if (!out.valid) { c->unsupported = true; return sval_invalid(); }
    MsSpan sort = mir_smt_sort(c, rty);
    for (uint32_t i = 0; i < inst->nargs; i++) {
      SVal el = vals[inst->args[i]];
      if (!el.valid) { c->unsupported = true; return sval_invalid(); }
      MsSpan u = smt_fmt(a, "(seq.unit %.*s)", (int)el.expr.len, (const char *)el.expr.ptr);
      out.expr = i == 0 ? u : smt_share_span(c, (const char *)sort.ptr,
                                             smt_fmt(a, "(seq.++ %.*s %.*s)", (int)out.expr.len, (const char *)out.expr.ptr,
                                                     (int)u.len, (const char *)u.ptr));
    }
    return out;
  }
  case MOP_ListLen: {
    /* A length is a non-negative Int; saying so keeps the solver off unbounded sequence lengths. */
    MsSpan len = smt_share_span(c, "Int", smt_fmt(a, "(seq.len %.*s)", (int)a0.expr.len, (const char *)a0.expr.ptr));
    ms_strbuild_printf(&c->asserts, "(assert %.*s)\n", (int)smt_int_in_range(c, rty, len).len,
                       (const char *)smt_int_in_range(c, rty, len).ptr);
    return sval_int(rty, len);
  }
  case MOP_ListGet: case MOP_ListGetNn:
    smt_emit_vc(c, c->cur_module, pos, ms_span_of_text("list index out of bounds"),
                smt_implies(c, path_cond, smt_fmt(a, "(and (>= %.*s 0) (< %.*s (seq.len %.*s)))",
                                                  (int)a1.expr.len, (const char *)a1.expr.ptr,
                                                  (int)a1.expr.len, (const char *)a1.expr.ptr,
                                                  (int)a0.expr.len, (const char *)a0.expr.ptr)), false);
    /* fallthrough */
  case MOP_ListGetU: case MOP_ListTake:
    return (SVal){.ty = rty, .expr = smt_fmt(a, "(seq.nth %.*s %.*s)",
                                             (int)a0.expr.len, (const char *)a0.expr.ptr,
                                             (int)a1.expr.len, (const char *)a1.expr.ptr),
                  .ptr_slot = UINT32_MAX, .valid = true};
  case MOP_ListSet: case MOP_ListSetNn:
    smt_emit_vc(c, c->cur_module, pos, ms_span_of_text("list index out of bounds"),
                smt_implies(c, path_cond, smt_fmt(a, "(and (>= %.*s 0) (< %.*s (seq.len %.*s)))",
                                                  (int)a1.expr.len, (const char *)a1.expr.ptr,
                                                  (int)a1.expr.len, (const char *)a1.expr.ptr,
                                                  (int)a0.expr.len, (const char *)a0.expr.ptr)), false);
    /* fallthrough */
  case MOP_ListSetU: case MOP_ListFill: case MOP_ListFillU: {
    MsSpan sort = mir_smt_sort(c, rty);
    return (SVal){.ty = rty, .expr = smt_share_span(c, (const char *)sort.ptr,
                                                    smt_fmt(a, "(seq.update %.*s %.*s (seq.unit %.*s))",
                                                            (int)a0.expr.len, (const char *)a0.expr.ptr,
                                                            (int)a1.expr.len, (const char *)a1.expr.ptr,
                                                            (int)a2.expr.len, (const char *)a2.expr.ptr)),
                  .ptr_slot = UINT32_MAX, .valid = true};
  }
  case MOP_ListPush: case MOP_ListPushU: {
    MsSpan sort = mir_smt_sort(c, rty);
    return (SVal){.ty = rty, .expr = smt_share_span(c, (const char *)sort.ptr,
                                                    smt_fmt(a, "(seq.++ %.*s (seq.unit %.*s))",
                                                            (int)a0.expr.len, (const char *)a0.expr.ptr,
                                                            (int)a1.expr.len, (const char *)a1.expr.ptr)),
                  .ptr_slot = UINT32_MAX, .valid = true};
  }
  case MOP_ListAddr:
    smt_emit_vc(c, c->cur_module, pos, ms_span_of_text("list index out of bounds"),
                smt_implies(c, path_cond, smt_fmt(a, "(and (>= %.*s 0) (< %.*s (seq.len %.*s)))",
                                                  (int)a1.expr.len, (const char *)a1.expr.ptr,
                                                  (int)a1.expr.len, (const char *)a1.expr.ptr,
                                                  (int)smt_slot_load(c, a0).expr.len,
                                                  (const char *)smt_slot_load(c, a0).expr.ptr)), false);
    /* fallthrough */
  case MOP_ListAddrU:
    return smt_ptr_index(c, a0, a1.expr);

  /* ---- Strings ---- */
  case MOP_StrLen: case MOP_StrAsciiLen: case MOP_StrBytes:
    return sval_int(rty, smt_fmt(a, "(str.len %.*s)", (int)a0.expr.len, (const char *)a0.expr.ptr));
  case MOP_StrEqLit: {
    MsSpan lit = smt_str_lit(a, ms_names_span(&c->mod->strings, inst->imm.a));
    return sval_bool(smt_fmt(a, "(= %.*s %.*s)", (int)a0.expr.len, (const char *)a0.expr.ptr,
                             (int)lit.len, (const char *)lit.ptr));
  }

  /* ---- Closures & Function Values ---- */
  case MOP_ClosureNew: {
    SVal *caps = inst->nargs > 0 ? MS_ARENA_NEW_ARRAY(a, SVal, inst->nargs) : NULL;
    for (uint32_t i = 0; i < inst->nargs; i++) caps[i] = vals[inst->args[i]];
    return (SVal){.ty = rty, .fields = caps, .nfields = inst->nargs, .ptr_slot = UINT32_MAX,
                  .fn_id = inst->imm.a, .valid = true};
  }
  case MOP_ClosureCap:
    return (a0.valid && inst->imm.a < a0.nfields) ? a0.fields[inst->imm.a] : sval_invalid();
  case MOP_FuncAddr:
    return (SVal){.ty = rty, .ptr_slot = UINT32_MAX, .fn_id = inst->imm.a, .valid = true};

  /* ---- Slots & Pointers ---- */
  case MOP_Slot: {
    MirTy sty = mir_ty_unscoped(inst->imm.a);
    return smt_ptr_of_slot(smt_slot_alloc(c, sty, sval_default(c, sty)));
  }
  case MOP_Load: case MOP_Take:
    return smt_slot_load(c, a0);
  case MOP_Store: case MOP_Put:
    smt_slot_store(c, a0, a1, path_cond);
    return sval_void();
  case MOP_PtrField:
    return smt_ptr_field(c, a0, inst->imm.b);
  case MOP_PtrIsNull:
    return sval_bool(ms_span_of_text(a0.ptr_slot == UINT32_MAX ? "true" : "false"));
  case MOP_PtrNull:
    return (SVal){.ty = MIR_PTR, .ptr_slot = UINT32_MAX, .valid = true};

  /* ---- Ownership & Metadata (pure value semantics) ---- */
  case MOP_Clone: case MOP_MoveOut:
    return a0;
  case MOP_Drop: case MOP_DropIf: case MOP_Forget:
  case MOP_TypeRelease: case MOP_AltRelease: case MOP_ListRelease: case MOP_Free:
  case MOP_ScopeBegin: case MOP_ScopeOwn: case MOP_ScopeEnd: case MOP_ScopeDisown:
  case MOP_ScopeUnpin: case MOP_ScopeMark: case MOP_DepthEnter: case MOP_DepthLeave:
  case MOP_IntOverflowIf:
    return sval_void();
  case MOP_FaultSite:
    return sval_bool(ms_span_of_text("false"));
  case MOP_TypeDesc: case MOP_Shape:
    return (SVal){.ty = MIR_PTR, .ptr_slot = UINT32_MAX, .meta_ty = mir_ty_unscoped(inst->imm.a), .valid = true};

  /* ---- Calls ---- */
  case MOP_CallInd: {
    if (!a0.valid || a0.fn_id >= c->mod->funcs.len || c->call_depth >= VERIFY_MAX_CALL_DEPTH) {
      c->unsupported = true;
      return sval_invalid();
    }
    /* Closure calls pass the closure value itself as arg 0, followed by call args 1..nargs-1. */
    const MirFunc *cfn = &c->mod->funcs.ptr[a0.fn_id];
    bool takes_env = (cfn->kind == MFK_CLOSURE);
    uint32_t out_n = takes_env ? inst->nargs : (inst->nargs > 0 ? inst->nargs - 1 : 0);
    SVal *cargs = MS_ARENA_NEW_ARRAY(a, SVal, (size_t)out_n + 1);
    if (takes_env) {
      cargs[0] = a0;
      for (uint32_t i = 1; i < inst->nargs; i++) cargs[i] = vals[inst->args[i]];
    } else {
      for (uint32_t i = 1; i < inst->nargs; i++) cargs[i - 1] = vals[inst->args[i]];
    }
    bool saved_req = c->require_as_vc;
    c->require_as_vc = true;
    c->call_depth++;
    SVal res = mir_exec_func(c, a0.fn_id, cargs, out_n, path_cond);
    c->call_depth--;
    c->require_as_vc = saved_req;
    return res;
  }
  case MOP_Call: {
    uint32_t cid = inst->imm.a;
    uint8_t intr = cid < c->vl->nintrinsics ? c->vl->intrinsics[cid] : MS_LVINT_NONE;
    if (intr == MS_LVINT_GIVEN) {
      MsSpan vname = find_val_name(c->mod, fn, inst->res);
      if (vname.len == 0) {
        vname = smt_fmt(a, "given@%u", pos.line);
      }
      SVal fv = sval_fresh(c, rty, "g", vname);
      const MsVerifyTypeMir *vt = find_verified_type(c->vl, rty);
      if (fv.valid && vt != NULL && vt->inv_fn != MIR_NONE) {
        SVal ok = mir_exec_func(c, vt->inv_fn, &fv, 1, path_cond);
        if (ok.valid) {
          ms_strbuild_printf(&c->asserts, "(assert %.*s)\n", (int)ok.expr.len, (const char *)ok.expr.ptr);
        }
      }
      return fv;
    }
    if (intr == MS_LVINT_REQUIRE && inst->nargs >= 1) {
      if (c->require_as_vc) {
        smt_emit_vc(c, c->cur_module, pos, ms_span_of_text("precondition `require(...)`"),
                    smt_implies(c, path_cond, a0.expr), false);
      } else if (a0.valid) {
        MsSpan imp = smt_implies(c, path_cond, a0.expr);
        if (!ms_span_is_text(imp, "true")) {
          ms_strbuild_printf(&c->asserts, "(assert %.*s)\n", (int)imp.len, (const char *)imp.ptr);
        }
      }
      return sval_void();
    }
    if (intr == MS_LVINT_PROVE && inst->nargs >= 1) {
      MsSpan lbl = smt_fmt(a, "`prove(...)` in verify \"%.*s\"",
                           (int)c->cur_context.len, (const char *)c->cur_context.ptr);
      if (!a0.valid || c->unsupported) {
        c->unsupported = true;
        smt_emit_unsupported(c, c->cur_module, pos, lbl);
      } else {
        smt_emit_vc(c, c->cur_module, pos, lbl, smt_implies(c, path_cond, a0.expr), false);
      }
      return sval_void();
    }
    if (c->call_depth >= VERIFY_MAX_CALL_DEPTH || cid >= c->mod->funcs.len) {
      c->unsupported = true;
      return sval_invalid();
    }
    SVal *cargs = MS_ARENA_NEW_ARRAY(a, SVal, (size_t)inst->nargs + 1);
    for (uint32_t i = 0; i < inst->nargs; i++) cargs[i] = vals[inst->args[i]];
    bool saved_req = c->require_as_vc;
    c->require_as_vc = true;
    c->call_depth++;
    SVal res = mir_exec_func(c, cid, cargs, inst->nargs, path_cond);
    c->call_depth--;
    c->require_as_vc = saved_req;
    return res;
  }
  case MOP_CallRt: {
    MsSpan rname = inst->imm.a < c->mod->externs.len
                       ? ms_names_span(&c->mod->names, c->mod->externs.ptr[inst->imm.a].name)
                       : (MsSpan){0};
    SVal *cargs = MS_ARENA_NEW_ARRAY(a, SVal, (size_t)inst->nargs + 1);
    for (uint32_t i = 0; i < inst->nargs; i++) cargs[i] = vals[inst->args[i]];
    return mir_eval_call_rt(c, rname, cargs, inst->nargs, rty, path_cond, pos);
  }
  default:
    c->unsupported = true;
    return sval_invalid();
  }
}

/* ---- RPO CFG symbolic executor with bounded loop unrolling ---- */

typedef struct BlockState {
  bool pending;
  MsSpan cond;
  SVal *params;
  SVal *vals;
  SmtSlot *slots;
  uint32_t nslots;
  uint32_t visits;
} BlockState;

static void rpo_dfs(const MirFunc *fn, uint32_t b, uint8_t *vis, uint32_t *post, uint32_t *npost) {
  if (b >= fn->blocks.len || vis[b]) return;
  vis[b] = 1;
  const MirTerm *t = &fn->blocks.ptr[b].term;
  if (t->kind == MT_BR) {
    rpo_dfs(fn, t->a.block, vis, post, npost);
  } else if (t->kind == MT_CONDBR) {
    rpo_dfs(fn, t->b.block, vis, post, npost);
    rpo_dfs(fn, t->a.block, vis, post, npost);
  } else if (t->kind == MT_SWITCH) {
    rpo_dfs(fn, t->b.block, vis, post, npost);
    for (uint32_t i = 0; i < t->ncases; i++) rpo_dfs(fn, t->cases[i].target.block, vis, post, npost);
  }
  post[(*npost)++] = b;
}

static SmtSlot *snapshot_slots(SmtCtx *c, uint32_t *out_n) {
  *out_n = c->nslots;
  if (c->nslots == 0) return NULL;
  SmtSlot *s = MS_ARENA_NEW_ARRAY(c->vctx->arena, SmtSlot, c->nslots);
  memcpy(s, c->slots, c->nslots * sizeof(SmtSlot));
  return s;
}

static void merge_slots(SmtCtx *c, SmtSlot **dst, uint32_t *ndst, MsSpan edge_cond, const SmtSlot *src, uint32_t nsrc) {
  if (nsrc == 0) return;
  if (*ndst == 0) {
    *dst = MS_ARENA_NEW_ARRAY(c->vctx->arena, SmtSlot, nsrc);
    memcpy(*dst, src, nsrc * sizeof(SmtSlot));
    *ndst = nsrc;
    return;
  }
  uint32_t n = nsrc > *ndst ? nsrc : *ndst;
  SmtSlot *merged = MS_ARENA_NEW_ARRAY(c->vctx->arena, SmtSlot, n);
  for (uint32_t i = 0; i < n; i++) {
    if (i < *ndst && i < nsrc) {
      merged[i] = (SmtSlot){src[i].ty, sval_ite(c, edge_cond, src[i].val, (*dst)[i].val)};
    } else if (i < nsrc) {
      merged[i] = src[i];
    } else {
      merged[i] = (*dst)[i];
    }
  }
  *dst = merged;
  *ndst = n;
}

static void queue_edge(SmtCtx *c, const MirFunc *fn, BlockState *states, const uint32_t *rpo_pos,
                       uint32_t src_b, const MirTarget *tgt, MsSpan edge_cond, const SVal *vals, MsPos pos) {
  if (ms_span_is_text(edge_cond, "false") || tgt->block >= fn->blocks.len) return;
  BlockState *st = &states[tgt->block];
  if (rpo_pos[tgt->block] <= rpo_pos[src_b] && st->visits >= VERIFY_LOOP_BOUND) {
    smt_emit_vc(c, c->cur_module, pos, ms_span_of_text("loop bound (exceeds 16 iterations)"),
                smt_not(c, edge_cond), false);
    return;
  }
  uint32_t np = (uint32_t)fn->blocks.ptr[tgt->block].params.len;
  uint32_t nv = (uint32_t)fn->values.len;
  if (!st->pending) {
    st->pending = true;
    st->cond = edge_cond;
    st->params = np > 0 ? MS_ARENA_NEW_ARRAY(c->vctx->arena, SVal, np) : NULL;
    for (uint32_t i = 0; i < np && i < tgt->nargs; i++) st->params[i] = vals[tgt->args[i]];
    st->vals = nv > 0 ? MS_ARENA_NEW_ARRAY(c->vctx->arena, SVal, nv) : NULL;
    if (nv > 0) memcpy(st->vals, vals, nv * sizeof(SVal));
    st->slots = snapshot_slots(c, &st->nslots);
  } else {
    st->cond = smt_or(c, st->cond, edge_cond);
    for (uint32_t i = 0; i < np && i < tgt->nargs; i++) {
      st->params[i] = sval_ite(c, edge_cond, vals[tgt->args[i]], st->params[i]);
    }
    for (uint32_t i = 0; i < nv; i++) {
      if (vals[i].valid && st->vals[i].valid) {
        st->vals[i] = sval_ite(c, edge_cond, vals[i], st->vals[i]);
      } else if (vals[i].valid) {
        st->vals[i] = vals[i];
      }
    }
    merge_slots(c, &st->slots, &st->nslots, edge_cond, c->slots, c->nslots);
  }
}

SVal mir_exec_func(SmtCtx *c, uint32_t func_id, const SVal *args, uint32_t nargs, MsSpan entry_cond) {
  const MirFunc *fn = &c->mod->funcs.ptr[func_id];
  uint32_t nb = (uint32_t)fn->blocks.len;
  if (nb == 0) return sval_void();
  MsArena *a = c->vctx->arena;

  uint8_t *vis = MS_ARENA_NEW_ARRAY(a, uint8_t, nb);
  uint32_t *post = MS_ARENA_NEW_ARRAY(a, uint32_t, nb);
  uint32_t npost = 0;
  rpo_dfs(fn, 0, vis, post, &npost);
  uint32_t *rpo = MS_ARENA_NEW_ARRAY(a, uint32_t, nb);
  uint32_t *rpo_pos = MS_ARENA_NEW_ARRAY(a, uint32_t, nb);
  for (uint32_t i = 0; i < nb; i++) rpo_pos[i] = UINT32_MAX;
  for (uint32_t i = 0; i < npost; i++) {
    uint32_t b = post[npost - 1 - i];
    rpo[i] = b;
    rpo_pos[b] = i;
  }

  BlockState *states = MS_ARENA_NEW_ARRAY(a, BlockState, nb);
  SVal *vals = MS_ARENA_NEW_ARRAY(a, SVal, (size_t)fn->values.len + 1);
  for (size_t i = 0; i < fn->values.len; i++) vals[i] = sval_invalid();

  states[0].pending = true;
  states[0].cond = entry_cond;
  uint32_t p0 = (uint32_t)fn->blocks.ptr[0].params.len;
  states[0].params = p0 > 0 ? MS_ARENA_NEW_ARRAY(a, SVal, p0) : NULL;
  for (uint32_t i = 0; i < p0 && i < nargs; i++) states[0].params[i] = args[i];
  states[0].vals = fn->values.len > 0 ? MS_ARENA_NEW_ARRAY(a, SVal, fn->values.len) : NULL;
  if (fn->values.len > 0) memcpy(states[0].vals, vals, fn->values.len * sizeof(SVal));
  states[0].slots = snapshot_slots(c, &states[0].nslots);

  SVal ret_val = sval_void();
  bool has_ret = false;
  SmtSlot *ret_slots = NULL;
  uint32_t nret_slots = 0;
  MsPos fn_pos = loc_pos(fn->loc, (MsPos){.line = 1, .column = 1});

  for (;;) {
    uint32_t pick = UINT32_MAX;
    for (uint32_t i = 0; i < npost; i++) {
      if (states[rpo[i]].pending) { pick = rpo[i]; break; }
    }
    if (pick == UINT32_MAX) break;

    BlockState st = states[pick];
    states[pick].pending = false;
    states[pick].vals = NULL;
    states[pick].slots = NULL;
    states[pick].nslots = 0;
    states[pick].visits++;

    if (st.vals != NULL && fn->values.len > 0) {
      memcpy(vals, st.vals, fn->values.len * sizeof(SVal));
    }
    /* Restore slot state at block entry. */
    if (st.nslots > 0) {
      if (st.nslots > c->nslots) c->nslots = st.nslots;
      memcpy(c->slots, st.slots, st.nslots * sizeof(SmtSlot));
    }

    const MirBlockData *blk = &fn->blocks.ptr[pick];
    for (size_t i = 0; i < blk->params.len; i++) {
      vals[blk->params.ptr[i].value] = st.params[i];
    }

    for (size_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      SVal r = eval_inst(c, fn, inst, vals, st.cond, fn_pos);
      if (inst->res != MIR_NONE && inst->res < fn->values.len) {
        vals[inst->res] = r;
      }
    }

    const MirTerm *t = &blk->term;
    MsPos tpos = loc_pos(blk->term_loc, fn_pos);
    if (t->kind == MT_BR) {
      queue_edge(c, fn, states, rpo_pos, pick, &t->a, st.cond, vals, tpos);
    } else if (t->kind == MT_CONDBR) {
      SVal cv = vals[t->value];
      if (!cv.valid) { c->unsupported = true; continue; }
      queue_edge(c, fn, states, rpo_pos, pick, &t->a, smt_and(c, st.cond, cv.expr), vals, tpos);
      queue_edge(c, fn, states, rpo_pos, pick, &t->b, smt_and(c, st.cond, smt_not(c, cv.expr)), vals, tpos);
    } else if (t->kind == MT_SWITCH) {
      SVal sv = vals[t->value];
      MsSpan se = sv.expr.len > 0 ? sv.expr : sv.present;
      MsSpan rem = st.cond;
      for (uint32_t ci = 0; ci < t->ncases; ci++) {
        MsSpan eq = smt_fmt(a, "(= %.*s %.*s)", (int)se.len, (const char *)se.ptr,
                            (int)smt_int_lit(a, t->cases[ci].value).len,
                            (const char *)smt_int_lit(a, t->cases[ci].value).ptr);
        queue_edge(c, fn, states, rpo_pos, pick, &t->cases[ci].target, smt_and(c, st.cond, eq), vals, tpos);
        rem = smt_and(c, rem, smt_not(c, eq));
      }
      queue_edge(c, fn, states, rpo_pos, pick, &t->b, rem, vals, tpos);
    } else if (t->kind == MT_RET) {
      SVal rv = t->value != MIR_NONE ? vals[t->value] : sval_void();
      ret_val = has_ret ? sval_ite(c, st.cond, rv, ret_val) : rv;
      merge_slots(c, &ret_slots, &nret_slots, st.cond, c->slots, c->nslots);
      has_ret = true;
    } else if (t->kind == MT_FAULT) {
      smt_emit_vc(c, c->cur_module, tpos, ms_span_of_text("runtime fault reachable"), smt_not(c, st.cond), false);
    }
  }

  if (nret_slots > 0) {
    memcpy(c->slots, ret_slots, nret_slots * sizeof(SmtSlot));
  }
  return ret_val;
}

/* ---- Top-level MIR SMT verification driver ---- */

/* Ends one verification context: anything it could not model makes the whole context unverified (MSV009), since a
 * branch or call it could not follow may hide a failing obligation. */
static void finish_context(SmtCtx *c, uint32_t mod_idx, MsPos pos, MsSpan label) {
  if (c->unsupported && !c->unsupported_reported) {
    smt_emit_unsupported(c, mod_idx, pos, label);
  }
}

/* Fresh symbolic arguments for a verified function's parameters; a law-bearing argument satisfies its invariant. */
static SVal *fresh_params(SmtCtx *c, const MirFunc *mfn, uint32_t first, SVal *args) {
  for (uint32_t p = first; p < mfn->nparams; p++) {
    MirValue pv = p < mfn->blocks.ptr[0].params.len ? mfn->blocks.ptr[0].params.ptr[p].value : MIR_NONE;
    args[p] = sval_fresh(c, mfn->params[p].ty, "arg", find_val_name(c->mod, mfn, pv));
    const MsVerifyTypeMir *vt = find_verified_type(c->vl, mfn->params[p].ty);
    if (args[p].valid && vt != NULL && vt->inv_fn != MIR_NONE) {
      SVal ok = mir_exec_func(c, vt->inv_fn, &args[p], 1, ms_span_of_text("true"));
      if (ok.valid) {
        ms_strbuild_printf(&c->asserts, "(assert %.*s)\n", (int)ok.expr.len, (const char *)ok.expr.ptr);
      }
    }
  }
  return args;
}

static MsSpan method_label(MsArena *a, MsSpan type_name, MsSpan name) {
  return smt_fmt(a, "`%.*s.%.*s`", (int)type_name.len, (const char *)type_name.ptr, (int)name.len, (const char *)name.ptr);
}

/* A law the lowering left out (on a generic type) is reported, never silently skipped. */
static void report_unlowered_laws(VerifyCtx *vctx) {
  for (size_t i = 0; i < vctx->laws.len; i++) {
    const MsTypeLaw *law = &vctx->laws.ptr[i];
    const MsMethodEntry *m = law->invariant != NULL ? law->invariant : law->transition;
    if (m->variables.len == 0) continue;
    ms_verify_add(vctx, "MSV009", vctx->program->modules.ptr[m->module].file, m->source->pos,
                  ms_span_of_text("laws on a generic type are not verified yet; declare them on a concrete type"), true);
    vctx->unverified_count++;
  }
}

void ms_verify_run_smt(VerifyCtx *vctx) {
  MirModule mod;
  mir_module_init(&mod);
  MsStrBuild err = ms_strbuild_new();
  MsVerifyLowered vl = {0};
  report_unlowered_laws(vctx);

  if (!ms_lower_verify(vctx->program, &mod, vctx->builders.ptr, (uint32_t)vctx->builders.len, &vl, &err)) {
    const MsModuleInfo *first = &vctx->program->modules.ptr[0];
    ms_verify_add(vctx, "MSV009", first->file, (MsPos){.line = 1, .column = 1},
                  ms_message_format(vctx->arena, "static verification could not lower the program: %S",
                                    ms_strbuild_span(&err)),
                  true);
    vctx->unverified_count++;
    ms_strbuild_free(&err);
    mir_module_free(&mod);
    return;
  }
  if (vl.nblocks == 0 && vl.ntypes == 0 && vl.nbuilders == 0) {
    ms_strbuild_free(&err);
    mir_module_free(&mod);
    return;
  }

  SmtCtx ctx = {.vctx = vctx, .mod = &mod, .vl = &vl,
                .decls = ms_strbuild_new(), .asserts = ms_strbuild_new()};
  MsArena *a = vctx->arena;
  const MsSpan yes = ms_span_of_text("true");

  /* 1. Check vacuity of every T.invariant(). */
  for (uint32_t i = 0; i < vl.ntypes; i++) {
    const MsVerifyTypeMir *vt = &vl.types[i];
    if (vt->inv_fn == MIR_NONE) continue;
    smt_reset_context(&ctx, vt->module_index, vt->type_name);
    SVal self = sval_fresh(&ctx, vt->mir_ty, "self", ms_span_of_text("self"));
    SVal ok = mir_exec_func(&ctx, vt->inv_fn, &self, 1, yes);
    MsSpan lbl = smt_fmt(a, "`%.*s.invariant()`", (int)vt->type_name.len, (const char *)vt->type_name.ptr);
    if (ok.valid && !ctx.unsupported) {
      ms_strbuild_printf(&ctx.asserts, "(assert %.*s)\n", (int)ok.expr.len, (const char *)ok.expr.ptr);
      smt_emit_vc(&ctx, vt->module_index, vt->inv_pos, lbl, yes, true);
    }
    if (!ok.valid) ctx.unsupported = true;
    finish_context(&ctx, vt->module_index, vt->inv_pos, lbl);
  }

  /* 2. Check every fn var T.* method preserves invariant() and transition(next). */
  for (uint32_t i = 0; i < vl.nmut_methods; i++) {
    const MsVerifyMutMethodMir *mm = &vl.mut_methods[i];
    const MsVerifyTypeMir *vt = &vl.types[mm->type_idx];
    const MirFunc *mfn = &mod.funcs.ptr[mm->func_id];
    const MsSpan lbl = method_label(a, vt->type_name, mm->name);
    smt_reset_context(&ctx, mm->module_index, mm->name);
    SVal pre_self = sval_fresh(&ctx, vt->mir_ty, "self", ms_span_of_text("self"));
    if (vt->inv_fn != MIR_NONE) {
      SVal pre_ok = mir_exec_func(&ctx, vt->inv_fn, &pre_self, 1, yes);
      if (pre_ok.valid) {
        ms_strbuild_printf(&ctx.asserts, "(assert %.*s)\n", (int)pre_ok.expr.len, (const char *)pre_ok.expr.ptr);
      }
    }
    uint32_t self_slot = smt_slot_alloc(&ctx, vt->mir_ty, pre_self);
    SVal *margs = MS_ARENA_NEW_ARRAY(a, SVal, (size_t)mfn->nparams + 1);
    margs[0] = smt_ptr_of_slot(self_slot);
    fresh_params(&ctx, mfn, 1, margs);
    (void)mir_exec_func(&ctx, mm->func_id, margs, mfn->nparams, yes);
    SVal post_self = ctx.slots[self_slot].val;
    if (vt->inv_fn != MIR_NONE && !ctx.unsupported) {
      SVal post_ok = mir_exec_func(&ctx, vt->inv_fn, &post_self, 1, yes);
      if (post_ok.valid) {
        MsSpan l = smt_fmt(a, "`%.*s.invariant()` on exit of %.*s", (int)vt->type_name.len,
                           (const char *)vt->type_name.ptr, (int)lbl.len, (const char *)lbl.ptr);
        smt_emit_vc(&ctx, mm->module_index, mm->pos, l, post_ok.expr, false);
      } else {
        ctx.unsupported = true;
      }
    }
    if (vt->trans_fn != MIR_NONE && !ctx.unsupported) {
      SVal targs[2] = {pre_self, post_self};
      SVal tr_ok = mir_exec_func(&ctx, vt->trans_fn, targs, 2, yes);
      if (tr_ok.valid) {
        MsSpan l = smt_fmt(a, "`%.*s.transition(next)` on exit of %.*s", (int)vt->type_name.len,
                           (const char *)vt->type_name.ptr, (int)lbl.len, (const char *)lbl.ptr);
        smt_emit_vc(&ctx, mm->module_index, mm->pos, l, tr_ok.expr, false);
      } else {
        ctx.unsupported = true;
      }
    }
    finish_context(&ctx, mm->module_index, mm->pos, lbl);
  }

  /* 3. Prove the invariant of every value a constructor function builds, under its `require(...)` preconditions. */
  for (uint32_t i = 0; i < vl.nbuilders; i++) {
    const MsVerifyMutMethodMir *bm = &vl.builders[i];
    const MsSpan lbl = smt_fmt(a, "`%.*s`, which builds a value whose type has an `invariant()`,", (int)bm->name.len, (const char *)bm->name.ptr);
    smt_reset_context(&ctx, bm->module_index, bm->name);
    if (bm->func_id == MIR_NONE) {
      smt_emit_unsupported(&ctx, bm->module_index, bm->pos, lbl);
      continue;
    }
    const MirFunc *bfn = &mod.funcs.ptr[bm->func_id];
    SVal *bargs = MS_ARENA_NEW_ARRAY(a, SVal, (size_t)bfn->nparams + 1);
    fresh_params(&ctx, bfn, 0, bargs);
    (void)mir_exec_func(&ctx, bm->func_id, bargs, bfn->nparams, yes);
    finish_context(&ctx, bm->module_index, bm->pos, lbl);
  }

  /* 4. Execute every user `verify "name" { ... }` block. */
  for (uint32_t i = 0; i < vl.nblocks; i++) {
    const MsVerifyBlockMir *vb = &vl.blocks[i];
    MsSpan lbl = smt_fmt(a, "verify \"%.*s\"", (int)vb->name.len, (const char *)vb->name.ptr);
    smt_reset_context(&ctx, vb->module_index, vb->name);
    ctx.in_verify_block = true;
    (void)mir_exec_func(&ctx, vb->func_id, NULL, 0, yes);
    if (ms_strbuild_span(&ctx.asserts).len > 0) {
      smt_emit_vc(&ctx, vb->module_index, vb->pos, lbl, yes, true);
    }
    finish_context(&ctx, vb->module_index, vb->pos, lbl);
  }

  if (ctx.obs.len > 0) {
    verify_z3_solve_all(vctx, ctx.obs.ptr, (uint32_t)ctx.obs.len);
  }

  vc_obligation_list_free(&ctx.obs);
  tracked_sym_list_free(&ctx.syms);
  ms_strbuild_free(&ctx.decls);
  ms_strbuild_free(&ctx.asserts);
  ms_strbuild_free(&err);
  mir_module_free(&mod);
}
