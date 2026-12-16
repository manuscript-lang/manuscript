/* compiler/hir/hir_own_diag.c: HIR-based ownership analysis, result-borrow inference, diagnostics, and unused check. */
#include "compiler/hir/hir_internal.h"
#include "base/alloc.h"
#include "compiler/check/methods.h"
#include "compiler/check/properties.h"
#include "compiler/syntax/walk.h"

#define is_copy_ty hir_is_copy_ty

static bool type_ref_has_ref_rec(const MsTypeRef *t) {
  if (t == NULL) return false;
  if (t->is_ref) return true;
  for (uint32_t i = 0; t->kind == MS_TYPE_NAMED && i < t->args.len; i++) {
    if (type_ref_has_ref_rec(t->args.ptr[i])) return true;
  }
  return false;
}

static void reportf(MsCheckProgram *prog, uint32_t mod, MsPos pos, MsCode code, const char *fmt, ...) {
  MsStrBuild text = ms_strbuild_new();
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(prog, &text, NULL, fmt, &ap);
  va_end(ap);
  ms_check_report(prog, mod, pos, code, ms_strbuild_finish(&text));
}

static void set_use_move(MsCheckProgram *prog, uint32_t mod, MsNode ast) {
  if (mod >= prog->modules.len || ast == 0) return;
  MsFacts *f = &prog->modules.ptr[mod].facts;
  if (f->uses != NULL && ast < f->node_count) f->uses[ast] = MS_USE_MOVE;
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
  uint8_t *esc = ms_alloc_zeroed(nl + 1);
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN) continue;
      if (s.rvalue.kind == HRV_MAKE_LIST || s.rvalue.kind == HRV_MAKE_MAP) {
        for (uint32_t i = 0; i < s.rvalue.nargs; i++) {
          if (s.rvalue.args[i].place < np) esc[fn->places.ptr[s.rvalue.args[i].place].root] = 1;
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
        }
      }
      const HirTerm t = bb->term;
      if (t.kind == HT_CALL && t.dst < np && esc[fn->places.ptr[t.dst].root]) {
        const MsCall *call = ms_facts_call(facts, t.ast);
        const MsTy dst_ty = fn->places.ptr[t.dst].ty;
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
  ms_free(esc);
}

static void hir_mark_escaping_values(MsCheckProgram *prog, HirProgram *hir) {
  if (hir == NULL) return;
  for (size_t i = 0; i < hir->funcs.len; i++) mark_escaping_func(prog, hir, &hir->funcs.ptr[i]);
}

/* ---- 2. Result-borrow computation (replaces own/result_borrows.c) ---- */

static uint64_t declared_result_mask(const MsCheckProgram *prog, const MsFunc *fn, const MsMethod *meth) {
  uint64_t mask = 0;
  const bool ref_res = type_ref_has_ref_rec(fn->result);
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
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t fi = 0; fi < hir->funcs.len; fi++) {
      const HirFunc *fn = &hir->funcs.ptr[fi];
      if (fn->is_lambda || fn->blocks.len == 0) continue;
      MsFacts *facts = &prog->modules.ptr[fn->module].facts;
      if (facts->result_borrows == NULL || fn->node >= facts->node_count) continue;
      if (fn->ret == MS_TY_NONE || is_copy_ty(prog, fn->ret)) continue;
      const uint32_t nl = (uint32_t)fn->locals.len;
      const uint32_t np = (uint32_t)fn->places.len;
      uint64_t *orig = ms_alloc_zeroed((nl + 1) * sizeof *orig);
      for (uint32_t p = 0; p < fn->nparams && p < 63; p++) {
        if ((fn->locals.ptr[p].flags & HIR_LF_MOVE) == 0) orig[p] = HIR_RESULT_BORROWED | (UINT64_C(1) << p);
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
              for (uint32_t k = 0; k < s.rvalue.nargs; k++) {
                if (s.rvalue.args[k].place < np && ms_check_look_record(prog, fn->places.ptr[s.rvalue.args[k].place].ty)) {
                  m |= orig[fn->places.ptr[s.rvalue.args[k].place].root];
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
      const uint64_t dmask = hir_declared_hold_mask(prog, fn, &has_hold, &has_ref, &ret_wrap);
      if (has_ref && dmask != 0) rmask |= HIR_RESULT_BORROWED | dmask;
      const bool declared_ref = (rmask & HIR_RESULT_BORROWED) != 0 || has_ref;
      for (size_t bi = 0; bi < fn->blocks.len; bi++) {
        const HirTerm t = fn->blocks.ptr[bi].term;
        if (t.kind == HT_RETURN && t.value.place < np) {
          const uint64_t om = orig[fn->places.ptr[t.value.place].root];
          if ((om & HIR_RESULT_BORROWED) != 0 && (declared_ref || ms_check_look_record(prog, fn->ret))) {
            rmask |= om;
          }
        }
      }
      if (rmask != facts->result_borrows[fn->node]) {
        facts->result_borrows[fn->node] = rmask;
        changed = true;
      }
      ms_free(orig);
    }
  }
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

/* ---- 4. Generic monomorphization resource-move check (replaces ms_own_moves_instance) ---- */

bool hir_moves_instance(MsCheckProgram *prog, uint32_t module, MsNode node, const MsFunc *func, const MsTy *vars,
                        const MsTy *args, uint32_t count, MsPos *at, MsName *who) {
  (void)func;
  HirProgram *hir = ms_hir_attach(prog);
  const HirFunc *fn = ms_hir_find_func(hir, module, node);
  if (fn == NULL || hir_result_is_borrowed(prog, module, node)) return false;
  const uint32_t np = (uint32_t)fn->places.len;
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN) continue;
      const HirOperand ops[2] = {s.rvalue.a, s.rvalue.b};
      for (uint32_t k = 0; k < 2; k++) {
        if (ops[k].mode != HIR_MOVE || ops[k].place >= np) continue;
        const HirLocal root = fn->places.ptr[ops[k].place].root;
        if (root >= fn->nparams || (fn->locals.ptr[root].flags & (HIR_LF_MOVE | HIR_LF_VAR)) != 0) continue;
        const MsTy pt = ms_ty_subst(&prog->types, fn->places.ptr[ops[k].place].ty, vars, args, count);
        if (pt != MS_TY_NONE && ms_check_holds_resource(prog, pt)) {
          *at = s.pos; *who = fn->locals.ptr[root].name; return true;
        }
      }
      for (uint32_t k = 0; k < s.rvalue.nargs; k++) {
        const HirOperand op = s.rvalue.args[k];
        if (op.mode != HIR_MOVE || op.place >= np) continue;
        const HirLocal root = fn->places.ptr[op.place].root;
        if (root >= fn->nparams || (fn->locals.ptr[root].flags & (HIR_LF_MOVE | HIR_LF_VAR)) != 0) continue;
        const MsTy pt = ms_ty_subst(&prog->types, fn->places.ptr[op.place].ty, vars, args, count);
        if (pt != MS_TY_NONE && ms_check_holds_resource(prog, pt)) {
          *at = s.pos; *who = fn->locals.ptr[root].name; return true;
        }
      }
    }
    const HirTerm t = bb->term;
    if (t.kind == HT_RETURN && t.value.place < np) {
      const HirLocal root = fn->places.ptr[t.value.place].root;
      if (root < fn->nparams && (fn->locals.ptr[root].flags & (HIR_LF_MOVE | HIR_LF_VAR)) == 0) {
        const MsTy pt = ms_ty_subst(&prog->types, fn->places.ptr[t.value.place].ty, vars, args, count);
        if (pt != MS_TY_NONE && !ms_ty_is(&prog->types, pt, MS_BUILTIN_Ref) && hir_ty_needs_drop(prog, pt)) {
          *at = t.pos; *who = fn->locals.ptr[root].name; return true;
        }
      }
    } else if (t.kind == HT_CALL) {
      for (uint32_t k = 0; k < t.nargs; k++) {
        const HirOperand op = t.args[k];
        if (op.mode != HIR_MOVE || op.place >= np) continue;
        const HirLocal root = fn->places.ptr[op.place].root;
        if (root >= fn->nparams || (fn->locals.ptr[root].flags & (HIR_LF_MOVE | HIR_LF_VAR)) != 0) continue;
        const MsTy pt = ms_ty_subst(&prog->types, fn->places.ptr[op.place].ty, vars, args, count);
        if (pt != MS_TY_NONE && ms_check_holds_resource(prog, pt)) {
          *at = t.pos; *who = fn->locals.ptr[root].name; return true;
        }
      }
    }
  }
  return false;
}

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
                          (tk == MS_TY_PRIMITIVE || tag_enum) && is_copy_ty(prog, ty);
    if (p->borrowing && !p->is_mutable && plain_ty) {
      const MsSpan nm = ms_names_span(prog->names, p->name);
      if (nm.len == 0 || (nm.len > 1 && nm.ptr[0] == '_' && nm.ptr[1] >= '0' && nm.ptr[1] <= '9')) {
        reportf(prog, mod, p->ty->pos, MS_CHECK_TYPE,
                "a plain value copies, so there is nothing to borrow; delete the `&`");
      } else {
        reportf(prog, mod, p->ty->pos, MS_CHECK_TYPE,
                "`%N` is a plain value that copies, so there is nothing to borrow; delete the `&`", p->name);
      }
    }
    if (p->ty->kind == MS_TYPE_FN && ty != MS_TY_NONE && ms_ty_kind(&prog->types, ty) == MS_TY_FUNCTION) {
      check_plain_params(prog, mod, p->ty->params, ms_ty_params(&prog->types, ty),
                         (uint32_t)ms_ty_param_count(&prog->types, ty), types, n);
    }
  }
}

static void report_plain_borrows(MsCheckProgram *prog, uint32_t m) {
  const MsModule *tree = prog->modules.ptr[m].tree;
  const MsFacts *facts = &prog->modules.ptr[m].facts;
  if (tree == NULL || facts->types == NULL) return;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    const MsDecl *d = tree->decls[i];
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
}

/* ---- 6. Unused local bindings ---- */

typedef struct UnCand { MsName name; MsPos pos; int64_t reads; bool fed; uint32_t open_feed; } UnCand;
typedef struct UnFeed { uint32_t end, below; } UnFeed;
typedef struct UnPlain { MsSpan lit; MsPos pos; } UnPlain;
MS_LIST_DEFINE(UnCandList, un_cand_list, UnCand)
MS_LIST_DEFINE(UnFeedList, un_feed_list, UnFeed)
MS_LIST_DEFINE(UnPlainList, un_plain_list, UnPlain)
typedef struct Unused {
  MsCheckProgram *program;
  uint32_t module;
  const MsFacts *facts;
  uint32_t *by_node;
  UnCandList cands;
  UnFeedList feeds;
  UnPlainList plains;
  bool check_res;
} Unused;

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

static void un_add(Unused *p, MsNode node, MsName name, MsPos pos) {
  if (node >= p->facts->node_count || ms_span_is_text(ms_names_span(p->program->names, name), "_")) return;
  un_cand_list_push(&p->cands, (UnCand){.name = name, .pos = pos});
  p->by_node[node] = (uint32_t)p->cands.len;
}

static void un_pat_name(void *ctx, const MsPattern *pat) {
  Unused *p = ctx;
  if (!p->check_res || !ms_check_holds_resource(p->program, ms_facts_type(p->facts, pat->id))) {
    un_add(p, pat->id, pat->u.name, pat->pos);
  }
}

static UnCand *cand_of_ref(Unused *p, const MsRef *ref) {
  if (ref == NULL || ref->kind != MS_REF_LOCAL || ref->decl.module != p->module ||
      ref->decl.node >= p->facts->node_count) {
    return NULL;
  }
  return p->by_node[ref->decl.node] != 0 ? &p->cands.ptr[p->by_node[ref->decl.node] - 1] : NULL;
}

static void un_stmt(void *ctx, const MsStmt *s) {
  Unused *p = ctx;
  if (s->kind == MS_S_BIND) { p->check_res = true; ms_walk_pattern(s->u.bind.pattern, un_pat_name, p); }
  else if (s->kind == MS_S_IF && s->u.branch.binding != NULL && !s->u.branch.is_mutable) {
    p->check_res = false;
    ms_walk_pattern(s->u.branch.binding, un_pat_name, p);
  } else if (s->kind == MS_S_ASSIGN && s->u.assign.target == NULL) {
    UnCand *c = cand_of_ref(p, ms_facts_ref(p->facts, s->id));
    if (c != NULL) {
      un_feed_list_push(&p->feeds, (UnFeed){s->u.assign.value->end.offset, c->open_feed});
      c->open_feed = (uint32_t)p->feeds.len;
    }
  }
}

static void un_expr(void *ctx, const MsExpr *e) {
  Unused *p = ctx;
  if (e->kind == MS_E_NAME) {
    UnCand *c = cand_of_ref(p, ms_facts_ref(p->facts, e->id));
    if (c == NULL) return;
    while (c->open_feed != 0 && p->feeds.ptr[c->open_feed - 1].end <= e->pos.offset) {
      c->open_feed = p->feeds.ptr[c->open_feed - 1].below;
    }
    if (c->open_feed != 0) c->fed = true;
    else c->reads++;
  } else if (e->kind == MS_E_MATCH) {
    for (uint32_t i = 0; i < e->u.match.arms.len; i++) {
      for (uint32_t at = 0; at < e->u.match.arms.ptr[i]->bindings.len; at++) {
        const MsArmBinding b = e->u.match.arms.ptr[i]->bindings.ptr[at];
        if (!ms_scope_has(&p->program->modules.ptr[p->module].scope, b.name) &&
            ms_facts_type(p->facts, b.id) != MS_TY_NONE && !is_case_name(p->program, b.name)) {
          un_add(p, b.id, b.name, b.pos);
        }
      }
    }
  } else if (e->kind == MS_E_TEXT) {
    const MsSpan src = p->program->modules.ptr[p->module].source;
    if (e->pos.offset < src.len && src.ptr[e->pos.offset] == '"') {
      for (uint32_t at = 0; at < e->u.text.len; at++) {
        un_plain_list_push(&p->plains, (UnPlain){e->u.text.ptr[at].lit, e->pos});
      }
    }
  }
}

static void report_unused(MsCheckProgram *program, uint32_t m) {
  if (program->diagnostics.len != 0 || m >= program->user_modules || !ms_check_is_user_module(program, m)) return;
  const MsFacts *facts = &program->modules.ptr[m].facts;
  Unused p = {.program = program, .module = m, .facts = facts,
              .by_node = ms_alloc_zeroed(((size_t)facts->node_count + 1) * sizeof *p.by_node)};
  const MsModule *tree = program->modules.ptr[m].tree;
  for (uint32_t i = 0; tree != NULL && i < tree->ndecls; i++) {
    ms_walk_decl(&(MsVisitor){.ctx = &p, .stmt = un_stmt, .expr = un_expr}, tree->decls[i]);
  }
  for (size_t i = 0; i < p.cands.len; i++) {
    const UnCand *c = &p.cands.ptr[i];
    if (c->reads != 0) continue;
    const MsSpan name = ms_names_span(program->names, c->name);
    const UnPlain *plain = NULL;
    for (size_t j = 0; plain == NULL && j < p.plains.len; j++) {
      const UnPlain *pl = &p.plains.ptr[j];
      for (size_t at = 0; pl->pos.offset > c->pos.offset && at + name.len + 2 <= pl->lit.len; at++) {
        if (pl->lit.ptr[at] == '{' && pl->lit.ptr[at + name.len + 1] == '}' &&
            ms_span_equal(ms_span_of(pl->lit.ptr + at + 1, name.len), name)) {
          plain = pl;
          break;
        }
      }
    }
    if (plain != NULL) {
      reportf(program, m, c->pos, MS_CODE(3000, 1),
              "local binding %N is never read: the string on line %u writes {%N} as text, but only an f\"...\" string interpolates",
              c->name, plain->pos.line, c->name);
    } else if (c->fed) {
      reportf(program, m, c->pos, MS_CODE(3000, 1),
              "local binding %N is never read: it is only read to compute its own next value, so nothing observes it; remove it, use it elsewhere, or write '_' to ignore it",
              c->name);
    } else {
      reportf(program, m, c->pos, MS_CODE(3000, 1),
              "local binding %N is never read; remove it, use it, or write '_' to ignore it", c->name);
    }
  }
  ms_free(p.by_node);
  un_cand_list_free(&p.cands);
  un_feed_list_free(&p.feeds);
  un_plain_list_free(&p.plains);
}

/* ---- 7. Translate HIR ownership diagnostics ---- */

static void emit_hir_diags(MsCheckProgram *prog, const HirFunc *fn, const HirDiagList *diags) {
  if (fn->module >= prog->user_modules) return;
  for (size_t i = 0; i < diags->len; i++) {
    const HirDiag d = diags->ptr[i];
    if (d.module >= prog->user_modules) continue;
    const MsName nm = d.place < fn->places.len ? fn->locals.ptr[fn->places.ptr[d.place].root].name : MS_NAME_EMPTY;
    if (d.kind == HDIAG_USE_AFTER_MOVE) {
      if (nm != MS_NAME_EMPTY) {
        reportf(prog, d.module, d.pos, MS_CHECK_TYPE,
                "`%N` was already moved; clone it before moving, borrow it instead, or stop using it after the move", nm);
      } else {
        reportf(prog, d.module, d.pos, MS_CHECK_TYPE,
                "value was already moved; clone it before moving or borrow it instead");
      }
    } else if (d.kind == HDIAG_PARTIAL_MOVE) {
      reportf(prog, d.module, d.pos, MS_CHECK_TYPE,
              "`%N` was partially moved; use remaining fields individually or clone before moving a field", nm);
    } else if (d.kind == HDIAG_MUTATE_WHILE_BORROWED) {
      reportf(prog, d.module, d.pos, MS_CHECK_TYPE,
              "cannot mutate or move `%N` while it is borrowed (at %u:%u); finish using the borrow first, or clone before mutating",
              nm, d.conflict_pos.line, d.conflict_pos.column);
    } else if (d.kind == HDIAG_BORROW_CONFLICT) {
      reportf(prog, d.module, d.pos, MS_CHECK_TYPE,
              "cannot borrow `%N` mutably while another borrow is active (at %u:%u); finish using the earlier borrow first",
              nm, d.conflict_pos.line, d.conflict_pos.column);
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
      HirDiagList diags = {0};
      (void)hir_own_func_in(program, hir, &hir->funcs.ptr[i], NULL,
                            checked_clean && hir->funcs.ptr[i].module < program->user_modules ? &diags : NULL);
      if (checked_clean && diags.len > 0) emit_hir_diags(program, &hir->funcs.ptr[i], &diags);
      if (checked_clean && hir->funcs.ptr[i].module < program->user_modules) {
        hir_check_func_ownership(program, hir, &hir->funcs.ptr[i]);
        hir_check_extra_rules(program, hir, &hir->funcs.ptr[i]);
      }
      hir_diag_list_free(&diags);
    }
    hir_sync_move_uses(program, hir);
    program->hir = hir;
    program->hir_free = hir_program_free_cb;
  }
  if (checked_clean) {
    for (uint32_t m = 0; m < program->user_modules; m++) {
      hir_check_if_var(program, m);
      report_plain_borrows(program, m);
      report_unused(program, m);
    }
  }
}
