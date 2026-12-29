/* compiler/hir/hir_own_diag.c: HIR-based ownership analysis, result-borrow inference, diagnostics, and unused check. */
#include "compiler/hir/hir_internal.h"
#include <stdlib.h>
#include "base/alloc.h"
#include "base/progress.h"
#include "compiler/check/methods.h"
#include "compiler/check/properties.h"
#include "compiler/syntax/walk.h"

static void set_use_move(MsCheckProgram *prog, uint32_t mod, MsNode ast) {
  if (mod >= prog->modules.len || ast == 0) return;
  MsFacts *f = &prog->modules.ptr[mod].facts;
  if (f->uses != NULL && ast < f->node_count) f->uses[ast] = MS_USE_MOVE;
}

bool hir_ty_can_hold_error(MsCheckProgram *prog, MsTy ty, int depth) {
  if (ty == MS_TY_NONE || depth > 8) return false;
  const MsTy u = ms_ty_unref(&prog->types, ty);
  if (ms_ty_is(&prog->types, u, MS_BUILTIN_Error) || ms_ty_is(&prog->types, u, MS_BUILTIN_Result)) return true;
  const size_t na = ms_ty_arg_count(&prog->types, u);
  const MsTy *args = ms_ty_args(&prog->types, u);
  for (size_t i = 0; i < na; i++) if (hir_ty_can_hold_error(prog, args[i], depth + 1)) return true;
  const MsDef *def = ms_check_def_of(prog, u);
  if (def == NULL) return false;
  for (size_t i = 0; i < def->fields.len; i++) {
    if (hir_ty_can_hold_error(prog, ms_check_part_type(prog, u, def, def->fields.ptr[i].ty), depth + 1)) return true;
  }
  for (size_t i = 0; i < def->cases.len; i++) {
    for (size_t f = 0; f < def->cases.ptr[i].fields.len; f++) {
      if (hir_ty_can_hold_error(prog, ms_check_part_type(prog, u, def, def->cases.ptr[i].fields.ptr[f].ty), depth + 1)) return true;
    }
  }
  return false;
}

void hir_emit_parked_drops(HirFunc *fn, const HirParkedCloseList *parked) {
  if (parked == NULL || parked->len == 0) return;
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    HirBlockData *bb = &fn->blocks.ptr[bi];
    bool need = false;
    for (size_t si = 0; si < bb->stmts.len && !need; si++) {
      if (bb->stmts.ptr[si].kind != HS_STORAGE_DEAD) continue;
      for (size_t pk = 0; pk < parked->len; pk++) {
        if (parked->ptr[pk].owner != bb->stmts.ptr[si].local) continue;
        bool seen = false;
        for (size_t j = 0; j < si && !seen; j++) {
          if (bb->stmts.ptr[j].kind == HS_DROP && bb->stmts.ptr[j].dst == parked->ptr[pk].place &&
              bb->stmts.ptr[j].local == parked->ptr[pk].flag) {
            seen = true;
          }
        }
        if (!seen) { need = true; break; }
      }
    }
    if (!need) continue;
    HirStmtList out = {0};
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_STORAGE_DEAD) {
        for (size_t pk = parked->len; pk > 0; pk--) {
          const HirParkedClose pc = parked->ptr[pk - 1];
          if (pc.owner != s.local) continue;
          bool seen = false;
          for (size_t j = 0; j < si && !seen; j++) {
            if (bb->stmts.ptr[j].kind == HS_DROP && bb->stmts.ptr[j].dst == pc.place && bb->stmts.ptr[j].local == pc.flag) {
              seen = true;
            }
          }
          if (seen) continue;
          hir_stmt_list_push(&out, (HirStmt){.kind = HS_DROP, .ast = s.ast, .pos = s.pos, .dst = pc.place, .local = pc.flag});
          hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .ast = s.ast, .pos = s.pos, .local = pc.flag, .flag_val = false});
        }
      }
      hir_stmt_list_push(&out, s);
    }
    hir_stmt_list_free(&bb->stmts);
    bb->stmts = out;
  }
}

/* ---- 1. Escape marking for closures & bound methods (runs before hir_own) ---- */

static bool call_holds_fn_arg(MsCheckProgram *prog, const MsCall *call, MsTy arg_ty, MsTy dst_ty) {
  if (call == NULL || call->constructor) return false;
  if (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD) return false;
  if (arg_ty == MS_TY_NONE || ms_ty_kind(&prog->types, arg_ty) != MS_TY_FUNCTION) return false;
  if (dst_ty == MS_TY_NONE || !ms_check_holds_resource(prog, dst_ty)) return false;
  for (uint32_t k = 0; k < call->arg_count; k++) {
    if ((call->args[k].flags & MS_PARAM_VAR) != 0) return false;
  }
  const MsFunc *fn = hir_find_func(prog, &call->callee);
  return fn == NULL || !fn->external;
}

static bool call_arg_moves(const MsCall *call, HirOperand op) {
  if (op.mode == HIR_MOVE || (call != NULL && call->constructor)) return true;
  if (call == NULL) return false;
  for (uint32_t k = 0; k < call->arg_count; k++) {
    if (call->args[k].source == MS_ARG_WRITTEN && call->args[k].node.node == op.ast &&
        (call->args[k].flags & MS_PARAM_MOVE) != 0) {
      return true;
    }
  }
  return false;
}

static void mark_escaping_func(MsCheckProgram *prog, HirProgram *hir, const HirFunc *fn) {
  const uint32_t nl = (uint32_t)fn->locals.len;
  const uint32_t np = (uint32_t)fn->places.len;
  if (nl == 0 || fn->blocks.len == 0) return;
  const MsFacts *facts = &prog->modules.ptr[fn->module].facts;
  uint8_t stack_esc[64] = {0};
  uint8_t *esc = nl < 64 ? stack_esc : ms_alloc_zeroed(nl + 1);
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN) continue;
      if (s.rvalue.kind == HRV_MAKE_LIST || s.rvalue.kind == HRV_MAKE_MAP) {
        const HirOperand mops[2] = {s.rvalue.a, s.rvalue.b};
        const HirOperand *ops = s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag ? mops : s.rvalue.args;
        const uint32_t nops = s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag ? 2u : s.rvalue.nargs;
        for (uint32_t i = 0; i < nops; i++) {
          if (ops[i].place < np) esc[fn->places.ptr[ops[i].place].root] = 1;
        }
      } else if (s.dst < np && fn->places.ptr[s.dst].proj_len > 0 && s.rvalue.a.place < np) {
        esc[fn->places.ptr[s.rvalue.a.place].root] = 1;
      } else if (s.dst < np && (fn->locals.ptr[fn->places.ptr[s.dst].root].flags & HIR_LF_VAR) != 0 &&
                 s.rvalue.a.place < np) {
        const MsTy dt = fn->places.ptr[s.dst].ty;
        if (dt != MS_TY_NONE &&
            (ms_check_holds_resource(prog, dt) || ms_ty_kind(&prog->types, dt) == MS_TY_FUNCTION)) {
          esc[fn->places.ptr[s.rvalue.a.place].root] = 1;
        }
      }
    }
    const HirTerm t = bb->term;
    if (t.kind == HT_RETURN && t.value.place < np) {
      esc[fn->places.ptr[t.value.place].root] = 1;
    } else if (t.kind == HT_CALL) {
      const MsCall *call = ms_facts_call(facts, t.ast);
      const MsTy dst_ty = t.dst < np ? fn->places.ptr[t.dst].ty : MS_TY_NONE;
      for (uint32_t i = 0; i < t.nargs; i++) {
        if (t.args[i].place >= np || !call_arg_moves(call, t.args[i])) continue;
        if (call_holds_fn_arg(prog, call, fn->places.ptr[t.args[i].place].ty, dst_ty)) continue;
        esc[fn->places.ptr[t.args[i].place].root] = 1;
      }
    }
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t bi = 0; bi < fn->blocks.len; bi++) {
      const HirBlockData *bb = &fn->blocks.ptr[bi];
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt s = bb->stmts.ptr[si];
        if (s.kind != HS_ASSIGN || s.dst >= np) continue;
        const HirLocal dr = fn->places.ptr[s.dst].root;
        if (!esc[dr]) continue;
        if ((s.rvalue.kind == HRV_USE || s.rvalue.kind == HRV_CONVERT) && s.rvalue.a.place < np) {
          const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
          if (!esc[sr]) { esc[sr] = 1; changed = true; }
        } else if (s.rvalue.kind == HRV_MAKE_CLOSURE && s.rvalue.ref_id < hir->funcs.len) {
          const HirFunc *ch = &hir->funcs.ptr[s.rvalue.ref_id];
          for (size_t ci = 0; ci < ch->captures.len; ci++) {
            const HirLocal ol = ch->captures.ptr[ci].outer_local;
            if (ol < nl && !esc[ol]) { esc[ol] = 1; changed = true; }
          }
        }
      }
      const HirTerm t = bb->term;
      if (t.kind == HT_CALL && t.dst < np && esc[fn->places.ptr[t.dst].root]) {
        const MsCall *call = ms_facts_call(facts, t.ast);
        const MsTy dst_ty = fn->places.ptr[t.dst].ty;
        if (hir_call_is_clone(prog, call, t.expr, dst_ty) && t.nargs > 0 && t.args[0].place < np) {
          const HirLocal sr = fn->places.ptr[t.args[0].place].root;
          if (!esc[sr]) { esc[sr] = 1; changed = true; }
        }
        for (uint32_t i = 0; i < t.nargs; i++) {
          if (t.args[i].place >= np || !call_arg_moves(call, t.args[i])) continue;
          if (!call_holds_fn_arg(prog, call, fn->places.ptr[t.args[i].place].ty, dst_ty)) continue;
          const HirLocal sr = fn->places.ptr[t.args[i].place].root;
          if (!esc[sr]) { esc[sr] = 1; changed = true; }
        }
      }
    }
  }
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN || s.dst >= np || !esc[fn->places.ptr[s.dst].root]) continue;
      if (s.rvalue.kind == HRV_MAKE_CLOSURE && s.rvalue.ref_id < hir->funcs.len) {
        set_use_move(prog, fn->module, hir->funcs.ptr[s.rvalue.ref_id].node);
      } else if (s.rvalue.kind == HRV_REF && s.rvalue.ref_id != 0) {
        set_use_move(prog, fn->module, s.rvalue.ref_id);
      }
    }
  }
  if (esc != stack_esc) ms_free(esc);
}

static void hir_mark_escaping_values(MsCheckProgram *prog, HirProgram *hir) {
  if (hir == NULL) return;
  for (size_t i = 0; i < hir->funcs.len; i++) mark_escaping_func(prog, hir, &hir->funcs.ptr[i]);
}

/* ---- 2. Result-borrow computation (replaces own/result_borrows.c) ---- */

static uint64_t declared_result_mask(const MsCheckProgram *prog, const MsFunc *fn, const MsMethod *meth) {
  uint64_t mask = 0;
  const bool ref_res = hir_type_ref_has_ref(fn->result);
  if (ref_res) {
    mask |= HIR_RESULT_BORROWED;
    if (meth != NULL && meth->holding) mask |= UINT64_C(1);
    for (uint32_t i = 0; i < fn->params.len; i++) {
      if (fn->params.ptr[i]->holding) {
        const uint32_t at = i + (meth != NULL ? 1u : 0u);
        if (at < 63) mask |= UINT64_C(1) << at;
      }
    }
    if (meth != NULL && (mask & ~HIR_RESULT_BORROWED) == 0) mask |= UINT64_C(1);
  }
  (void)prog;
  return mask;
}

static void seed_declared_result_borrows(MsCheckProgram *prog) {
  for (uint32_t m = 0; m < prog->modules.len; m++) {
    const MsModule *tree = prog->modules.ptr[m].tree;
    MsFacts *facts = &prog->modules.ptr[m].facts;
    if (tree == NULL || facts->result_borrows == NULL) continue;
    for (uint32_t i = 0; i < tree->ndecls; i++) {
      const MsDecl *d = tree->decls[i];
      if (d->kind == MS_D_FN && d->id < facts->node_count) {
        facts->result_borrows[d->id] |= declared_result_mask(prog, &d->u.fn, NULL);
      } else if (d->kind == MS_D_IMPL || d->kind == MS_D_INTERFACE) {
        MsMethod *const *ms = d->kind == MS_D_IMPL ? d->u.impl.methods.ptr : d->u.iface.methods.ptr;
        const uint32_t n = d->kind == MS_D_IMPL ? d->u.impl.methods.len : d->u.iface.methods.len;
        for (uint32_t k = 0; k < n; k++) {
          if (ms[k]->id < facts->node_count) {
            facts->result_borrows[ms[k]->id] |= declared_result_mask(prog, &ms[k]->func, ms[k]);
          }
        }
      }
    }
  }
}

static void hir_compute_result_borrows(MsCheckProgram *prog, HirProgram *hir) {
  seed_declared_result_borrows(prog);
  if (hir == NULL) return;
  uint32_t max_nl = 0;
  for (size_t fi = 0; fi < hir->funcs.len; fi++) {
    if (hir->funcs.ptr[fi].locals.len > max_nl) max_nl = (uint32_t)hir->funcs.ptr[fi].locals.len;
  }
  uint64_t *orig = ms_alloc(((size_t)max_nl + 1) * sizeof *orig);
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t fi = 0; fi < hir->funcs.len; fi++) {
      const HirFunc *fn = &hir->funcs.ptr[fi];
      if (fn->is_lambda || fn->blocks.len == 0) continue;
      MsFacts *facts = &prog->modules.ptr[fn->module].facts;
      if (facts->result_borrows == NULL || fn->node >= facts->node_count) continue;
      if (fn->ret == MS_TY_NONE || hir_is_copy_ty(prog, fn->ret)) continue;
      const uint32_t nl = (uint32_t)fn->locals.len, np = (uint32_t)fn->places.len;
      __builtin_memset(orig, 0, ((size_t)nl + 1) * sizeof *orig);
      for (uint32_t p = 0; p < fn->nparams && p < 63; p++) {
        const MsTy pty = fn->locals.ptr[p].ty;
        if ((fn->locals.ptr[p].flags & HIR_LF_MOVE) == 0 || ms_check_look_record(prog, pty) || ms_ty_is(&prog->types, pty, MS_BUILTIN_Ref))
          orig[p] = HIR_RESULT_BORROWED | (UINT64_C(1) << p);
      }
      for (bool lchg = true; lchg;) {
        lchg = false;
        for (size_t bi = 0; bi < fn->blocks.len; bi++) {
          const HirBlockData *bb = &fn->blocks.ptr[bi];
          for (size_t si = 0; si < bb->stmts.len; si++) {
            const HirStmt s = bb->stmts.ptr[si];
            if (s.kind != HS_ASSIGN || s.dst >= np) continue;
            const HirLocal dr = fn->places.ptr[s.dst].root;
            uint64_t m = 0;
            if ((s.rvalue.kind == HRV_USE || s.rvalue.kind == HRV_CONVERT || s.rvalue.kind == HRV_ADDR_OF ||
                 s.rvalue.kind == HRV_PROBE) && s.rvalue.a.place < np) {
              m = orig[fn->places.ptr[s.rvalue.a.place].root];
            } else if (s.rvalue.kind == HRV_MAKE_LIST || s.rvalue.kind == HRV_MAKE_MAP) {
              const HirOperand mops[2] = {s.rvalue.a, s.rvalue.b};
              const HirOperand *ops = s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag ? mops : s.rvalue.args;
              const uint32_t nops = s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag ? 2u : s.rvalue.nargs;
              for (uint32_t k = 0; k < nops; k++) {
                if (ops[k].place < np && ms_check_look_record(prog, fn->places.ptr[ops[k].place].ty)) {
                  m |= orig[fn->places.ptr[ops[k].place].root];
                }
              }
            }
            if ((orig[dr] | m) != orig[dr]) { orig[dr] |= m; lchg = true; }
          }
          const HirTerm t = bb->term;
          if (t.kind == HT_CALL && t.dst < np) {
            const MsCall *call = ms_facts_call(facts, t.ast);
            uint64_t m = 0;
            if (call != NULL) {
              if (call->constructor && ms_check_look_record(prog, fn->places.ptr[t.dst].ty)) {
                for (uint32_t k = 0; k < t.nargs; k++) {
                  if (t.args[k].place < np) m |= orig[fn->places.ptr[t.args[k].place].root];
                }
              } else if (call->callee.kind == MS_REF_FUNCTION || call->callee.kind == MS_REF_METHOD) {
                const uint64_t cm = hir_result_borrow_mask(prog, call->callee.decl.module, call->callee.decl.node);
                if ((cm & HIR_RESULT_BORROWED) != 0) {
                  for (uint32_t k = 0; k < t.nargs && k < 63; k++) {
                    if (((cm >> k) & 1u) != 0 && t.args[k].place < np) {
                      m |= orig[fn->places.ptr[t.args[k].place].root];
                    }
                  }
                }
              }
            }
            const HirLocal dr = fn->places.ptr[t.dst].root;
            if ((orig[dr] | m) != orig[dr]) { orig[dr] |= m; lchg = true; }
          }
        }
      }
      uint64_t rmask = facts->result_borrows[fn->node];
      bool has_hold = false, has_ref = false, ret_wrap = false;
      const uint64_t dmask = hir_declared_hold_mask(prog, fn, &has_hold, &has_ref, &ret_wrap, NULL);
      if (has_ref && dmask != 0) rmask |= HIR_RESULT_BORROWED | dmask;
      const bool declared_ref = (rmask & HIR_RESULT_BORROWED) != 0 || has_ref;
      for (size_t bi = 0; bi < fn->blocks.len; bi++) {
        const HirTerm t = fn->blocks.ptr[bi].term;
        if (t.kind == HT_RETURN && t.value.place < np) {
          const uint64_t om = orig[fn->places.ptr[t.value.place].root];
          if ((om & HIR_RESULT_BORROWED) != 0 && (declared_ref || ms_check_look_record(prog, fn->ret))) rmask |= om;
        }
      }
      if (rmask != facts->result_borrows[fn->node]) {
        facts->result_borrows[fn->node] = rmask;
        changed = true;
      }
    }
  }
  ms_free(orig);
}

/* ---- 3. Sync HIR_MOVE operands to facts->uses ---- */

static void sync_op_move(MsCheckProgram *prog, const HirFunc *fn, HirOperand op) {
  if (op.mode != HIR_MOVE || op.ast == 0 || op.place >= fn->places.len) return;
  if ((fn->locals.ptr[fn->places.ptr[op.place].root].flags & HIR_LF_TEMP) != 0) return;
  set_use_move(prog, fn->module, op.ast);
}

static void hir_sync_move_uses(MsCheckProgram *prog, const HirProgram *hir) {
  if (hir == NULL) return;
  for (size_t fi = 0; fi < hir->funcs.len; fi++) {
    const HirFunc *fn = &hir->funcs.ptr[fi];
    for (size_t bi = 0; bi < fn->blocks.len; bi++) {
      const HirBlockData *bb = &fn->blocks.ptr[bi];
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt s = bb->stmts.ptr[si];
        if (s.kind != HS_ASSIGN) continue;
        sync_op_move(prog, fn, s.rvalue.a);
        sync_op_move(prog, fn, s.rvalue.b);
        for (uint32_t i = 0; i < s.rvalue.nargs; i++) sync_op_move(prog, fn, s.rvalue.args[i]);
      }
      const HirTerm t = bb->term;
      sync_op_move(prog, fn, t.value);
      for (uint32_t i = 0; i < t.nargs; i++) sync_op_move(prog, fn, t.args[i]);
    }
  }
}

/* ---- 4. Generic monomorphization resource-move check lives in hir_own_inst.c ---- */

/* ---- 5. Plain-borrow `&` marks on copy types ---- */

static void check_plain_params(MsCheckProgram *prog, uint32_t mod, MsParams params, const MsTyParam *rparams,
                               uint32_t rlen, const MsTy *types, uint32_t n) {
  for (uint32_t i = 0; i < params.len; i++) {
    const MsParam *p = params.ptr[i];
    if (p->ty == NULL) continue;
    MsTy ty = (rparams != NULL && i < rlen) ? rparams[i].ty : MS_TY_NONE;
    if (ty == MS_TY_NONE && p->id < n) ty = types[p->id];
    if (ty == MS_TY_NONE && p->ty->id < n) ty = types[p->ty->id];
    const MsTyKind tk = ty != MS_TY_NONE ? ms_ty_kind(&prog->types, ty) : MS_TY_INVALID;
    bool tag_enum = tk == MS_TY_ALTERNATIVE && !ms_ty_is(&prog->types, ty, MS_BUILTIN_Nullable) &&
                    !ms_ty_is(&prog->types, ty, MS_BUILTIN_Result);
    if (tag_enum) {
      const MsDef *def = ms_check_def_of(prog, ty);
      for (size_t ci = 0; def != NULL && ci < def->cases.len; ci++) {
        if (def->cases.ptr[ci].fields.len > 0) { tag_enum = false; break; }
      }
    }
    const bool plain_ty = ty != MS_TY_NONE && !ms_ty_has_variable(&prog->types, ty) &&
                          (tk == MS_TY_PRIMITIVE || tag_enum) && hir_is_copy_ty(prog, ty);
    if (p->borrowing && !p->is_mutable && plain_ty) {
      const MsSpan nm = ms_names_span(prog->names, p->name);
      if (nm.len == 0 || (nm.len > 1 && nm.ptr[0] == '_' && nm.ptr[1] >= '0' && nm.ptr[1] <= '9')) {
        hir_reportf(prog, mod, p->ty->pos, MS_CHECK_TYPE,
                "a plain value copies, so there is nothing to borrow; delete the `&`");
      } else {
        hir_reportf(prog, mod, p->ty->pos, MS_CHECK_TYPE,
                "`%N` is a plain value that copies, so there is nothing to borrow; delete the `&`", p->name);
      }
    }
    if (p->ty->kind == MS_TYPE_FN && ty != MS_TY_NONE && ms_ty_kind(&prog->types, ty) == MS_TY_FUNCTION) {
      check_plain_params(prog, mod, p->ty->params, ms_ty_params(&prog->types, ty),
                         (uint32_t)ms_ty_param_count(&prog->types, ty), types, n);
    }
  }
}

static void check_decl_plain_borrows(MsCheckProgram *prog, uint32_t m, const MsFacts *facts, const MsDecl *d) {
  const MsSymbolId sid = ms_check_decl_symbol(prog, m, d->id);
  const MsTy sty = sid < prog->symbols.len ? prog->symbols.ptr[sid].ty : MS_TY_NONE;
  if (d->kind == MS_D_FN) {
    const bool fn = sty != MS_TY_NONE && ms_ty_kind(&prog->types, sty) == MS_TY_FUNCTION;
    check_plain_params(prog, m, d->u.fn.params, fn ? ms_ty_params(&prog->types, sty) : NULL,
                       fn ? (uint32_t)ms_ty_param_count(&prog->types, sty) : 0, facts->types, facts->node_count);
  } else if (d->kind == MS_D_ALIAS && d->u.alias.targets.len == 1 &&
             d->u.alias.targets.ptr[0]->kind == MS_TYPE_FN && sty != MS_TY_NONE &&
             ms_ty_kind(&prog->types, sty) == MS_TY_FUNCTION) {
    check_plain_params(prog, m, d->u.alias.targets.ptr[0]->params, ms_ty_params(&prog->types, sty),
                       (uint32_t)ms_ty_param_count(&prog->types, sty), facts->types, facts->node_count);
  } else if (d->kind == MS_D_TYPE) {
    const MsDef *def = sty != MS_TY_NONE ? ms_check_def_of(prog, sty) : NULL;
    check_plain_params(prog, m, d->u.type.fields, def != NULL ? def->fields.ptr : NULL,
                       def != NULL ? (uint32_t)def->fields.len : 0, facts->types, facts->node_count);
  } else if (d->kind == MS_D_ENUM) {
    const MsDef *def = sty != MS_TY_NONE ? ms_check_def_of(prog, sty) : NULL;
    for (uint32_t k = 0; k < d->u.enumeration.cases.len; k++) {
      const MsTyParam *rf = (def != NULL && k < def->cases.len) ? def->cases.ptr[k].fields.ptr : NULL;
      const uint32_t rl = (def != NULL && k < def->cases.len) ? (uint32_t)def->cases.ptr[k].fields.len : 0;
      check_plain_params(prog, m, d->u.enumeration.cases.ptr[k]->fields, rf, rl, facts->types, facts->node_count);
    }
  } else if (d->kind == MS_D_IMPL || d->kind == MS_D_INTERFACE) {
    MsMethod *const *ms = d->kind == MS_D_IMPL ? d->u.impl.methods.ptr : d->u.iface.methods.ptr;
    const uint32_t len = d->kind == MS_D_IMPL ? d->u.impl.methods.len : d->u.iface.methods.len;
    const MsDef *def = (d->kind == MS_D_INTERFACE && sty != MS_TY_NONE) ? ms_check_def_of(prog, sty) : NULL;
    for (uint32_t k = 0; k < len; k++) {
      MsTy mty = ms[k]->id < facts->node_count ? facts->types[ms[k]->id] : MS_TY_NONE;
      if (mty == MS_TY_NONE && def != NULL && k < def->operations.len) mty = def->operations.ptr[k].ty;
      const bool fn = mty != MS_TY_NONE && ms_ty_kind(&prog->types, mty) == MS_TY_FUNCTION;
      const uint32_t off = (fn && ms_ty_param_count(&prog->types, mty) == ms[k]->func.params.len + 1) ? 1u : 0u;
      check_plain_params(prog, m, ms[k]->func.params, fn ? ms_ty_params(&prog->types, mty) + off : NULL,
                         fn ? (uint32_t)ms_ty_param_count(&prog->types, mty) - off : 0, facts->types,
                         facts->node_count);
    }
  }
}

/* ---- 6. Single-pass per-module AST checks (if-var, plain borrows, unused locals) ---- */

typedef struct UnCand { MsName name; MsPos pos; uint32_t reads; uint32_t feed_end; } UnCand;
MS_LIST_DEFINE(UnCandList, un_cand_list, UnCand)
typedef struct ModAudit {
  MsCheckProgram *program;
  uint32_t module;
  const MsFacts *facts;
  uint32_t *by_node;
  UnCandList cands;
  bool check_res;
  bool check_unused;
  uint32_t iv_base;
  MsName iv_name;
} ModAudit;

static bool is_case_name(const MsCheckProgram *p, MsName name) {
  for (size_t m = 0; m < p->modules.len; m++) {
    const MsModule *tree = p->modules.ptr[m].tree;
    for (uint32_t i = 0; tree != NULL && i < tree->ndecls; i++) {
      for (uint32_t at = 0; tree->decls[i]->kind == MS_D_ENUM && at < tree->decls[i]->u.enumeration.cases.len; at++) {
        if (tree->decls[i]->u.enumeration.cases.ptr[at]->name == name) return true;
      }
    }
  }
  return false;
}

static void un_add(ModAudit *p, MsNode node, MsName name, MsPos pos) {
  if (!p->check_unused || node >= p->facts->node_count ||
      ms_span_is_text(ms_names_span(p->program->names, name), "_")) return;
  un_cand_list_push(&p->cands, (UnCand){.name = name, .pos = pos});
  p->by_node[node] = (uint32_t)p->cands.len;
}

static void un_pat_name(void *ctx, const MsPattern *pat) {
  ModAudit *p = ctx;
  if (!p->check_res || !ms_check_holds_resource(p->program, ms_facts_type(p->facts, pat->id))) {
    un_add(p, pat->id, pat->u.name, pat->pos);
  }
}

static UnCand *cand_of_ref(ModAudit *p, const MsRef *ref) {
  if (ref == NULL || ref->kind != MS_REF_LOCAL || ref->decl.module != p->module ||
      ref->decl.node >= p->facts->node_count) {
    return NULL;
  }
  return p->by_node[ref->decl.node] != 0 ? &p->cands.ptr[p->by_node[ref->decl.node] - 1] : NULL;
}

static bool audit_if_var_write(void *ctx, const MsStmt *stmt) {
  ModAudit *p = ctx;
  if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.target != NULL && stmt->u.assign.target->kind == MS_E_INDEX &&
      stmt->u.assign.target->u.bin.left != NULL && stmt->u.assign.target->u.bin.left->kind == MS_E_NAME) {
    const MsRef *r = ms_facts_ref(p->facts, stmt->u.assign.target->u.bin.left->id);
    if (r != NULL && r->kind == MS_REF_LOCAL && r->local == p->iv_base) {
      hir_reportf(p->program, p->module, stmt->pos, MS_CHECK_TYPE,
                  "cannot write back into `%N` inside `if var`; mutate the `if var` alias in place", p->iv_name);
    }
  }
  return false;
}

static void audit_stmt(void *ctx, const MsStmt *s) {
  ModAudit *p = ctx;
  if (s->kind == MS_S_IF && s->u.branch.is_mutable && s->u.branch.cond != NULL) {
    const MsExpr *c = s->u.branch.cond;
    if (c->kind != MS_E_PROBE && c->kind != MS_E_CALL) {
      hir_reportf(p->program, p->module, c->pos, MS_CHECK_TYPE,
                  "`if var` borrows an entry from `place[key]?` or `map.get(key)`; test `if value != null` and write back instead");
    } else if (c->kind == MS_E_PROBE && c->u.bin.left != NULL && c->u.bin.left->kind == MS_E_NAME) {
      const MsRef *r = ms_facts_ref(p->facts, c->u.bin.left->id);
      if (r != NULL && r->kind == MS_REF_LOCAL) {
        p->iv_base = r->local;
        p->iv_name = c->u.bin.left->u.sym;
        ms_walk_block(&(MsVisitor){.ctx = p, .enter_stmt = audit_if_var_write}, s->u.branch.body);
      }
    }
  }
  if (!p->check_unused) return;
  if (s->kind == MS_S_BIND) { p->check_res = true; ms_walk_pattern(s->u.bind.pattern, un_pat_name, p); }
  else if (s->kind == MS_S_IF && s->u.branch.binding != NULL && !s->u.branch.is_mutable) {
    p->check_res = false;
    ms_walk_pattern(s->u.branch.binding, un_pat_name, p);
  } else if (s->kind == MS_S_ASSIGN && s->u.assign.target == NULL) {
    UnCand *c = cand_of_ref(p, ms_facts_ref(p->facts, s->id));
    if (c != NULL && s->u.assign.value->end.offset > c->feed_end) c->feed_end = s->u.assign.value->end.offset;
  }
}

static void audit_expr(void *ctx, const MsExpr *e) {
  ModAudit *p = ctx;
  if (!p->check_unused) return;
  if (e->kind == MS_E_NAME) {
    UnCand *c = cand_of_ref(p, ms_facts_ref(p->facts, e->id));
    if (c != NULL && e->pos.offset >= c->feed_end) c->reads++;
  } else if (e->kind == MS_E_MATCH) {
    for (uint32_t i = 0; i < e->u.match.arms.len; i++) {
      for (uint32_t at = 0; at < e->u.match.arms.ptr[i]->bindings.len; at++) {
        const MsArmBinding b = e->u.match.arms.ptr[i]->bindings.ptr[at];
        const MsRef *ref = ms_facts_ref(p->facts, b.id);
        if ((ref == NULL || ref->kind != MS_REF_TYPE) && !ms_scope_has(&p->program->modules.ptr[p->module].scope, b.name) &&
            ms_facts_type(p->facts, b.id) != MS_TY_NONE && !is_case_name(p->program, b.name)) un_add(p, b.id, b.name, b.pos);
      }
    }
  }
}

static void check_module_ast(MsCheckProgram *program, uint32_t m) {
  const MsModule *tree = program->modules.ptr[m].tree;
  const MsFacts *facts = &program->modules.ptr[m].facts;
  if (tree == NULL) return;
  const bool do_unused = program->diagnostics.len == 0 && m < program->user_modules && ms_check_is_user_module(program, m);
  ModAudit p = {
      .program = program,
      .module = m,
      .facts = facts,
      .by_node = do_unused ? ms_alloc_zeroed(((size_t)facts->node_count + 1) * sizeof *p.by_node) : NULL,
      .check_unused = do_unused,
  };
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (facts->types != NULL) check_decl_plain_borrows(program, m, facts, tree->decls[i]);
    ms_walk_decl(&(MsVisitor){.ctx = &p, .stmt = audit_stmt, .expr = audit_expr}, tree->decls[i]);
  }
  if (do_unused && program->diagnostics.len == 0) {
    for (size_t i = 0; i < p.cands.len; i++) {
      if (p.cands.ptr[i].reads == 0) {
        hir_reportf(program, m, p.cands.ptr[i].pos, MS_CODE(3000, 1),
                    "local binding %N is never read; remove it, use it, or write '_' to ignore it",
                    p.cands.ptr[i].name);
      }
    }
  }
  ms_free(p.by_node);
  un_cand_list_free(&p.cands);
}

/* ---- 7. Translate HIR ownership diagnostics ---- */

static void emit_hir_diags(MsCheckProgram *prog, const HirFunc *fn, const HirDiagList *diags) {
  if (fn->module >= prog->user_modules) return;
  for (size_t i = 0; i < diags->len; i++) {
    const HirDiag d = diags->ptr[i];
    if (d.module >= prog->user_modules) continue;
    const MsName nm = d.place < fn->places.len ? fn->locals.ptr[fn->places.ptr[d.place].root].name : MS_NAME_EMPTY;
    switch (d.kind) {
    case HDIAG_USE_AFTER_MOVE:
      if (nm != MS_NAME_EMPTY) {
        hir_reportf(prog, d.module, d.pos, MS_CHECK_TYPE,
                    "`%N` was already moved; clone it before moving, borrow it instead, or stop using it after the move", nm);
      } else {
        hir_reportf(prog, d.module, d.pos, MS_CHECK_TYPE,
                    "value was already moved; clone it before moving or borrow it instead");
      }
      break;
    case HDIAG_PARTIAL_MOVE:
      hir_reportf(prog, d.module, d.pos, MS_CHECK_TYPE,
                  "`%N` was partially moved; use remaining fields individually or clone before moving a field", nm);
      break;
    case HDIAG_MUTATE_WHILE_BORROWED:
      hir_reportf(prog, d.module, d.pos, MS_CHECK_TYPE,
                  "cannot mutate or move `%N` while it is borrowed (at %u:%u); finish using the borrow first, or clone before mutating",
                  nm, d.conflict_pos.line, d.conflict_pos.column);
      break;
    case HDIAG_BORROW_CONFLICT:
      hir_reportf(prog, d.module, d.pos, MS_CHECK_TYPE,
                  "cannot borrow `%N` mutably while another borrow is active (at %u:%u); finish using the earlier borrow first",
                  nm, d.conflict_pos.line, d.conflict_pos.column);
      break;
    }
  }
}

/* ---- Entry point (replaces ms_own_check) ---- */

typedef struct ResLoopScan {
  MsCheckProgram *prog;
  uint32_t mod;
  const MsFacts *facts;
  const MsDecl *cur_decl;
  uint32_t local_id;
  uint32_t after_off;
  bool found;
  uint32_t loop_depth;
} ResLoopScan;

static void res_loop_check_use(void *ctx, const MsExpr *e) {
  ResLoopScan *s = ctx;
  if (s->found || e->kind != MS_E_NAME || e->pos.offset <= s->after_off) return;
  const MsRef *r = ms_facts_ref(s->facts, e->id);
  if (r != NULL && r->kind == MS_REF_LOCAL && r->local == s->local_id) s->found = true;
}

static bool res_loop_enter(void *ctx, const MsStmt *stmt) {
  ResLoopScan *s = ctx;
  if (stmt->kind != MS_S_FOR && stmt->kind != MS_S_WHILE) return false;
  if (stmt->kind == MS_S_FOR) {
    const MsExpr *it = stmt->u.each.iter;
    const MsTy ety = ms_facts_type(s->facts, stmt->id);
    const MsTy ity = ms_ty_unref(&s->prog->types, ms_facts_type(s->facts, it->id));
    if (ety != MS_TY_NONE && ity != MS_TY_NONE && ms_ty_is(&s->prog->types, ity, MS_BUILTIN_List) &&
        ms_check_holds_resource(s->prog, ety)) {
      if (it->kind != MS_E_NAME && it->kind != MS_E_MEMBER && it->kind != MS_E_INDEX) {
        const MsCall *ic = it->kind == MS_E_CALL ? ms_facts_call(s->facts, it->id) : NULL;
        const bool borrow_call = it->kind == MS_E_CALL &&
                                 (hir_call_place(s->prog, s->facts, it) != HIR_PLACE_NONE ||
                                  (ic != NULL && ic->callee_ty != MS_TY_NONE &&
                                   ms_ty_kind(&s->prog->types, ic->callee_ty) == MS_TY_FUNCTION &&
                                   ms_ty_result_ref(&s->prog->types, ic->callee_ty)));
        if (!borrow_call) set_use_move(s->prog, s->mod, it->id);
      } else if (it->kind == MS_E_NAME && s->loop_depth == 0) {
        const MsRef *r = ms_facts_ref(s->facts, it->id);
        if (r != NULL && r->kind == MS_REF_LOCAL) {
          s->local_id = r->local;
          s->after_off = it->end.offset;
          s->found = false;
          ms_walk_decl(&(MsVisitor){.ctx = s, .expr = res_loop_check_use}, s->cur_decl);
          if (!s->found) set_use_move(s->prog, s->mod, it->id);
        }
      }
    }
  }
  s->loop_depth++;
  const MsVisitor v = {.ctx = s, .enter_stmt = res_loop_enter};
  ms_walk_block(&v, stmt->kind == MS_S_WHILE ? stmt->u.loop.body : stmt->u.each.body);
  s->loop_depth--;
  return true;
}

static void mark_owned_resource_loops(MsCheckProgram *prog) {
  for (uint32_t m = 0; m < prog->modules.len; m++) {
    const MsModule *tree = prog->modules.ptr[m].tree;
    if (tree == NULL || prog->modules.ptr[m].facts.uses == NULL) continue;
    ResLoopScan s = {.prog = prog, .mod = m, .facts = &prog->modules.ptr[m].facts};
    for (uint32_t i = 0; i < tree->ndecls; i++) {
      s.cur_decl = tree->decls[i];
      ms_walk_decl(&(MsVisitor){.ctx = &s, .enter_stmt = res_loop_enter}, tree->decls[i]);
    }
  }
}

void ms_hir_check(MsCheckProgram *program) {
  if (program == NULL) return;
  const bool checked_clean = program->diagnostics.len == 0;
  if (checked_clean) {
    for (size_t i = 0; i < program->ownership.len; i++) {
      ms_check_diag_list_push(&program->diagnostics, program->ownership.ptr[i]);
    }
    program->ownership.len = 0;
  }
  if (program->hir == NULL) {
    mark_owned_resource_loops(program);
    HirProgram *hir = ms_hir_build_program(program);
    hir_mark_escaping_values(program, hir);
    hir_compute_result_borrows(program, hir);
    for (size_t i = 0; i < hir->funcs.len; i++) {
      ms_progress_items("Checking ownership", "functions", (uint32_t)(i + 1), (uint32_t)hir->funcs.len, 0);
      HirDiagList diags = {0};
      (void)hir_own_func_in(program, hir, &hir->funcs.ptr[i], NULL,
                            checked_clean && hir->funcs.ptr[i].module < program->user_modules ? &diags : NULL);
      if (checked_clean && diags.len > 0) emit_hir_diags(program, &hir->funcs.ptr[i], &diags);
      if (checked_clean && hir->funcs.ptr[i].module < program->user_modules) {
        hir_check_func_ownership(program, hir, &hir->funcs.ptr[i]);
      }
      hir_diag_list_free(&diags);
    }
    hir_sync_move_uses(program, hir);
    program->hir = hir;
    program->hir_free = hir_program_free_cb;
  }
  if (checked_clean) {
    for (uint32_t m = 0; m < program->user_modules; m++) check_module_ast(program, m);
  }
}

static bool promote_alias_in_block(HirFunc *fn, HirBlockData *blk, HirPlaceId match_dst, HirLocal match_root,
                                   uint32_t nplaces, bool require_by_ref) {
  for (size_t k = 0; k < blk->stmts.len; k++) {
    HirStmt *ns = &blk->stmts.ptr[k];
    if (ns->kind != HS_ASSIGN || ns->rvalue.kind != HRV_USE || ns->rvalue.a.place >= nplaces || ns->dst >= nplaces ||
        fn->places.ptr[ns->dst].proj_len != 0) continue;
    const bool hit = match_dst != HIR_NO_PLACE ? ns->rvalue.a.place == match_dst : fn->places.ptr[ns->rvalue.a.place].root == match_root;
    if (!hit) continue;
    const HirLocal al = fn->places.ptr[ns->dst].root;
    if (!require_by_ref || (fn->locals.ptr[al].flags & HIR_LF_BY_REF) != 0) {
      fn->locals.ptr[al].flags &= (uint16_t)~(HIR_LF_ALIAS | HIR_LF_BY_REF);
      ns->rvalue.flag = false;
      ns->rvalue.a.mode = HIR_MOVE;
    }
    return true;
  }
  return false;
}

/* When a dying Result owner is moved into .get()/.err(), promote the destination
 * and its direct `var` alias from by-ref alias to owned so the payload is dropped once. */
void hir_promote_dying_result_alias(HirFunc *fn, const HirTerm *t, uint32_t nplaces) {
  const HirLocal tmp = fn->places.ptr[t->dst].root;
  fn->locals.ptr[tmp].flags &= (uint16_t)~(HIR_LF_ALIAS | HIR_LF_BY_REF);
  if (t->target >= fn->blocks.len) return;
  HirBlockData *tb = &fn->blocks.ptr[t->target];
  if (promote_alias_in_block(fn, tb, t->dst, tmp, nplaces, true)) return;
  if (tb->term.kind == HT_BRANCH && tb->term.target < fn->blocks.len) {
    (void)promote_alias_in_block(fn, &fn->blocks.ptr[tb->term.target], HIR_NO_PLACE, tmp, nplaces, false);
  }
}

static int cmp_u32_desc(const void *a, const void *b) {
  const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
  return x < y ? 1 : (x > y ? -1 : 0);
}

void hir_collect_unwind_drops(HirProgram *hir, const HirFunc *fn, const uint8_t *unwind_cand, const uint8_t *st,
                              const uint32_t *active, uint32_t n_active, HirPlaceId exclude_root,
                              HirLocal **out_drops, uint32_t *out_n) {
  uint32_t stack_buf[32];
  uint32_t nd = 0;
  for (uint32_t i = 0; i < n_active; i++) {
    const uint32_t p = active[i];
    if (p != exclude_root && st[p] == HSTATE_LIVE && unwind_cand[p]) nd++;
  }
  if (nd == 0) return;
  uint32_t *pids = nd <= 32 ? stack_buf : ms_alloc(nd * sizeof *pids);
  uint32_t at = 0;
  for (uint32_t i = 0; i < n_active; i++) {
    const uint32_t p = active[i];
    if (p != exclude_root && st[p] == HSTATE_LIVE && unwind_cand[p]) pids[at++] = p;
  }
  if (nd <= 32) {
    for (uint32_t i = 1; i < nd; i++) {
      const uint32_t v = pids[i];
      uint32_t j = i;
      while (j > 0 && pids[j - 1] < v) { pids[j] = pids[j - 1]; j--; }
      pids[j] = v;
    }
  } else {
    qsort(pids, nd, sizeof *pids, cmp_u32_desc);
  }
  HirLocal *ud = MS_ARENA_NEW_ARRAY(&hir->arena, HirLocal, nd);
  for (uint32_t i = 0; i < nd; i++) ud[i] = fn->places.ptr[pids[i]].root;
  if (pids != stack_buf) ms_free(pids);
  *out_drops = ud;
  *out_n = nd;
}

void hir_attach_drop_unwinds(const MsCheckProgram *prog, HirProgram *hir, const HirFunc *fn, const uint8_t *unwind_cand,
                             const uint8_t *st, const uint32_t *active, uint32_t n_active, HirPlaceId exclude_root,
                             HirStmtList *out, size_t from) {
  if (hir == NULL) return;
  for (size_t i = from; i < out->len; i++) {
    HirStmt *s = &out->ptr[i];
    if (s->kind != HS_DROP || s->dst >= fn->places.len) continue;
    const MsTy ty = fn->places.ptr[s->dst].ty;
    if (ty == MS_TY_NONE ||
        (!ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, ty) && !ms_ty_has_variable(&prog->types, ty))) {
      continue;
    }
    const HirPlaceId excl =
        exclude_root != HIR_NO_PLACE ? exclude_root : (fn->places.ptr[s->dst].proj_len == 0 ? s->dst : HIR_NO_PLACE);
    hir_collect_unwind_drops(hir, fn, unwind_cand, st, active, n_active, excl, &s->unwind_drops, &s->nunwind_drops);
  }
}

bool ms_hir_own_program(const MsCheckProgram *prog, HirProgram *hir, HirOwnStats *stats, HirDiagList *diags) {
  if (hir == NULL) return true;
  bool ok = true;
  for (size_t i = 0; i < hir->funcs.len; i++) {
    if (!hir_own_func_in(prog, hir, &hir->funcs.ptr[i], stats, diags)) ok = false;
  }
  return ok;
}

void hir_check_var_param_refill(const MsCheckProgram *prog, const HirFunc *fn, const HirPlaceId *roots,
                                const uint8_t *proj_moved, uint32_t nlocals, uint32_t nplaces, const uint8_t *st,
                                MsPos pos, HirDiagList *diags) {
  if (diags == NULL) return;
  for (uint32_t p = 0; p < fn->nparams && p < nlocals; p++) {
    const uint16_t pf = fn->locals.ptr[p].flags;
    const HirPlaceId pr = roots[p];
    if ((pf & (HIR_LF_VAR | HIR_LF_MOVE)) != HIR_LF_VAR || (proj_moved[p] & 2) == 0 || pr == HIR_NO_PLACE ||
        (st[pr] != HSTATE_MOVED && st[pr] != HSTATE_MAYBE)) continue;
    bool dup = false;
    for (size_t d = 0; d < diags->len && !dup; d++) dup = diags->ptr[d].place == pr;
    if (dup) continue;
    for (uint32_t j = 0; j < nplaces && j < fn->places.len; j++) {
      const HirPlace pl = fn->places.ptr[j];
      if (pl.root == p && pl.proj_len > 0 && (st[j] == HSTATE_MOVED || st[j] == HSTATE_MAYBE) &&
          ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, pl.ty)) {
        hir_diag_list_push(diags, (HirDiag){.kind = HDIAG_USE_AFTER_MOVE, .module = fn->module, .place = pr, .pos = pos});
        break;
      }
    }
  }
}

bool hir_place_can_implicit_move(const MsCheckProgram *prog, const HirFunc *fn, const uint32_t *first,
                                 const uint32_t *next, uint32_t nlocals, HirPlaceId pid) {
  const HirPlace p = fn->places.ptr[pid];
  const uint16_t flags = fn->locals.ptr[p.root].flags;
  if ((flags & HIR_LF_ALIAS) != 0 || hir_local_is_captured(fn, p.root)) return false;
  if ((flags & HIR_LF_PARAM) != 0 && (flags & HIR_LF_MOVE) == 0 &&
      !((flags & HIR_LF_VAR) != 0 && p.proj_len > 0 &&
        ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, p.ty))) {
    return false;
  }
  bool has_case = false;
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const uint8_t pk = fn->projs.ptr[p.proj_at + k].kind;
    if (pk == HP_INDEX || pk == HP_CONST_INDEX || pk == HP_DEREF || pk == HP_SET_FIELD) return false;
    if (pk == HP_CASE) has_case = true;
  }
  if (has_case && p.ty != MS_TY_NONE && !ms_ty_is(&prog->types, fn->locals.ptr[p.root].ty, MS_BUILTIN_Nullable)) {
    if (hir_ty_references_def(prog, p.ty, ms_check_def_of(prog, fn->locals.ptr[p.root].ty))) return false;
    for (uint32_t i = p.root < nlocals ? first[p.root] : HIR_NO_PLACE; i != HIR_NO_PLACE; i = next[i]) {
      if (hir_place_is_strict_ancestor(fn, i, pid) &&
          hir_ty_references_def(prog, p.ty, ms_check_def_of(prog, fn->places.ptr[i].ty))) return false;
    }
  }
  if (p.proj_len > 0 && !((flags & HIR_LF_PARAM) != 0 && (flags & HIR_LF_VAR) != 0) &&
      !hir_ty_has_own_cleanup(prog, p.ty)) {
    if (hir_ty_has_own_cleanup(prog, fn->locals.ptr[p.root].ty)) return false;
    for (uint32_t i = p.root < nlocals ? first[p.root] : HIR_NO_PLACE; i != HIR_NO_PLACE; i = next[i]) {
      if (hir_place_is_strict_ancestor(fn, i, pid) && hir_ty_has_own_cleanup(prog, fn->places.ptr[i].ty)) return false;
    }
  }
  return true;
}

bool hir_is_whole_case_move(const MsCheckProgram *prog, const HirFunc *fn, HirPlace p) {
  if (p.proj_len < 2 || (p.proj_len % 2u) != 0) return false;
  MsTy cur_ty = fn->locals.ptr[p.root].ty;
  for (uint32_t k = 0; k < p.proj_len; k += 2) {
    const HirProj cp = fn->projs.ptr[p.proj_at + k], fp = fn->projs.ptr[p.proj_at + k + 1];
    if (cp.kind != HP_CASE || fp.kind != HP_FIELD) return false;
    if (ms_ty_is(&prog->types, cur_ty, MS_BUILTIN_Nullable)) cur_ty = ms_ty_unwrap_nullable(&prog->types, cur_ty);
    else if (ms_ty_is(&prog->types, cur_ty, MS_BUILTIN_Result))
      cur_ty = cp.idx == 0 ? ms_ty_unwrap_result(&prog->types, cur_ty) : MS_TY_NONE;
    else {
      const MsDef *def = ms_check_def_of(prog, cur_ty);
      if (def != NULL && cp.idx < def->cases.len && def->cases.ptr[cp.idx].fields.len == 1)
        cur_ty = def->cases.ptr[cp.idx].fields.ptr[0].ty;
      else return false;
    }
  }
  return true;
}

HirPlaceIndex hir_place_index_build(MsArena *arena, const MsCheckProgram *prog, const HirFunc *fn, uint32_t nplaces) {
  const uint32_t nlocals = (uint32_t)fn->locals.len;
  HirPlaceIndex pix = {
      .first = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, nlocals + 1),
      .root = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, nlocals + 1),
      .next = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, nplaces + 1),
      .proj_moved = MS_ARENA_NEW_ARRAY(arena, uint8_t, nlocals + 1),
      .needs_drop = MS_ARENA_NEW_ARRAY(arena, uint8_t, nplaces + 1),
      .needs_clone = MS_ARENA_NEW_ARRAY(arena, uint8_t, nplaces + 1),
      .track_move = MS_ARENA_NEW_ARRAY(arena, uint8_t, nplaces + 1),
      .unwind_cand = MS_ARENA_NEW_ARRAY(arena, uint8_t, nplaces + 1),
      .nlocals = nlocals,
  };
  for (uint32_t l = 0; l < nlocals; l++) pix.first[l] = pix.root[l] = HIR_NO_PLACE;
  for (uint32_t p = nplaces; p > 0; p--) {
    const uint32_t pid = p - 1;
    const HirPlace pl = fn->places.ptr[pid];
    if (pl.root < nlocals) {
      pix.next[pid] = pix.first[pl.root];
      pix.first[pl.root] = pid;
      if (pl.proj_len == 0) pix.root[pl.root] = pid;
    } else {
      pix.next[pid] = HIR_NO_PLACE;
    }
    const bool nd = hir_ty_needs_drop(prog, pl.ty);
    pix.needs_drop[pid] = nd ? 1u : 0u;
    pix.needs_clone[pid] = (nd || hir_ty_needs_clone(prog, pl.ty)) ? 1u : 0u;
    if (nd && pl.proj_len == 0 && pl.root < nlocals &&
        (fn->locals.ptr[pl.root].flags & (HIR_LF_ALIAS | HIR_LF_FLAG | HIR_LF_INT)) == 0 &&
        !ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, pl.ty)) {
      pix.unwind_cand[pid] = 1u;
    }
  }
  for (uint32_t pid = 0; pid < nplaces; pid++) {
    const HirLocal root = fn->places.ptr[pid].root;
    const HirPlaceId rp = root < nlocals ? pix.root[root] : HIR_NO_PLACE;
    if (pix.needs_drop[pid] || (rp < nplaces && pix.needs_drop[rp]) ||
        (root < nlocals && fn->locals.ptr[root].ty == MS_TY_NONE && (fn->locals.ptr[root].flags & HIR_LF_VAR) != 0)) {
      pix.track_move[pid] = 1u;
    }
  }
  return pix;
}

void hir_own_prepend_flag_inits(HirFunc *fn, const HirLocal *flags, uint32_t nplaces,
                                const HirParkedCloseList *parked) {
  HirStmtList init_flags = {0};
  for (uint32_t p = 0; p < nplaces; p++)
    if (flags[p] != HIR_NO_LOCAL)
      hir_stmt_list_push(&init_flags, (HirStmt){.kind = HS_SET_FLAG, .flag_val = fn->places.ptr[p].root < fn->nparams, .local = flags[p]});
  for (size_t pk = 0; pk < parked->len; pk++)
    hir_stmt_list_push(&init_flags, (HirStmt){.kind = HS_SET_FLAG, .flag_val = false, .local = parked->ptr[pk].flag});
  if (init_flags.len > 0) {
    HirBlockData *entry = &fn->blocks.ptr[0];
    for (size_t i = 0; i < entry->stmts.len; i++) hir_stmt_list_push(&init_flags, entry->stmts.ptr[i]);
    hir_stmt_list_free(&entry->stmts);
    entry->stmts = init_flags;
  }
}

void hir_check_fn_param_escape(MsCheckProgram *prog, const HirFunc *fn, HirLocal loc, MsPos pos, const char *how,
                               const char *tail, bool *reported) {
  if (loc >= fn->nparams || fn->locals.ptr[loc].ty == MS_TY_NONE ||
      ms_ty_kind(&prog->types, fn->locals.ptr[loc].ty) != MS_TY_FUNCTION ||
      (fn->locals.ptr[loc].flags & HIR_LF_MOVE) != 0 || reported[loc]) return;
  reported[loc] = true;
  hir_reportf(prog, fn->module, pos, MS_CHECK_TYPE, "function parameter `%N` is %s; mark it `move %N`%s",
              fn->locals.ptr[loc].name, how, fn->locals.ptr[loc].name, tail);
}

void hir_report_imm_borrow_at(MsCheckProgram *prog, const HirFunc *fn, HirLocal imm, MsPos pos, bool fallback_anon) {
  const MsName nm = imm < fn->locals.len ? fn->locals.ptr[imm].name : MS_NAME_EMPTY;
  if (imm != HIR_NO_LOCAL && nm != MS_NAME_EMPTY) {
    const bool sh = imm < fn->locals.len && ms_ty_is(&prog->types, ms_ty_unref(&prog->types, fn->locals.ptr[imm].ty), MS_BUILTIN_Shared);
    hir_reportf(prog, fn->module, pos, MS_CHECK_TYPE,
                sh ? "cannot mutate through shared borrow `%N`; call `%N.edit()` first to modify a copy-on-write borrow"
                   : "cannot mutate or bind `var` to immutable borrow `%N`; declare `%N` as `var` or pass `var`",
                nm, nm);
  } else if (fn->is_method && imm == 0) {
    hir_reportf(prog, fn->module, pos, MS_CHECK_TYPE, "cannot mutate immutable `self`; write `fn var` in the method declaration");
  } else if (fallback_anon) {
    hir_reportf(prog, fn->module, pos, MS_CHECK_TYPE, "cannot bind `var` to an immutable borrow; declare the owner as `var`");
  }
}

static bool param_borrows_fn(MsCheckProgram *prog, const HirFunc *fn, HirLocal p) {
  const MsTy ty = fn->locals.ptr[p].ty;
  return ((fn->locals.ptr[p].flags & HIR_LF_MOVE) == 0 || (ty != MS_TY_NONE && ms_check_look_record(prog, ms_ty_unref(&prog->types, ty)))) && ms_check_can_borrow_fn(prog, ty);
}

bool hir_local_is_borrowed_fn(MsCheckProgram *prog, const HirFunc *fn, const HirOwnState *st, HirLocal sr) {
  if (sr >= fn->locals.len) return false;
  if (sr < fn->nparams && param_borrows_fn(prog, fn, sr)) return true;
  if ((st->f[sr] & OS_CARRIES) == 0) return false;
  for (uint32_t p = 0; p < fn->nparams && p < 60; p++) if (((st->orig_params[sr] >> p) & 1u) != 0 && param_borrows_fn(prog, fn, p)) return true;
  if (((st->f[sr] & OS_ORIG_TEMP) != 0 || (st->orig_local[sr] != HIR_NO_LOCAL && (st->f[sr] & OS_BORROWED) == 0)) && ms_check_can_borrow_fn(prog, fn->locals.ptr[sr].ty)) return true;
  for (uint32_t w = 0; st->orig_locals[sr] != NULL && w < st->nw; w++)
    for (uint64_t b = st->orig_locals[sr][w]; b != 0; b &= b - 1) {
      const HirLocal l = w * 64u + (uint32_t)__builtin_ctzll(b);
      if (l < fn->locals.len && (st->f[l] & OS_CARRIES) != 0 && ms_check_can_borrow_fn(prog, fn->locals.ptr[l].ty)) return true;
    }
  return false;
}
