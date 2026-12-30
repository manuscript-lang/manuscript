/* compiler/hir/hir_own_inst.c: generic resource-move checks, closure resource duplication checks, and shared ownership queries. */
#include "compiler/hir/hir_internal.h"
#include "base/alloc.h"
#include "compiler/check/methods.h"
#include "compiler/check/properties.h"
#include <string.h>

bool hir_call_is_clone(const MsCheckProgram *prog, const MsCall *call, const MsExpr *expr, MsTy dst_ty) {
  if (expr == NULL || expr->kind != MS_E_CALL || expr->u.call.callee == NULL ||
      expr->u.call.callee->kind != MS_E_MEMBER ||
      !ms_span_is_text(ms_names_span(prog->names, expr->u.call.callee->u.member.name), "clone")) {
    return false;
  }
  if (call == NULL || call->callee.kind == MS_REF_NATIVE) return true;
  if (call->arg_count != 1 || (call->args[0].flags & MS_PARAM_HOLD) != 0) return false;
  if (hir_declared_ref_result(prog, &call->callee) || hir_declared_view_result(prog, &call->callee)) return false;
  if ((call->callee.kind == MS_REF_FUNCTION || call->callee.kind == MS_REF_METHOD) &&
      (hir_result_borrow_mask((MsCheckProgram *)(uintptr_t)prog, call->callee.decl.module, call->callee.decl.node) &
       HIR_RESULT_BORROWED) != 0) {
    return false;
  }
  return dst_ty == MS_TY_NONE || !hir_is_look_or_ref((MsCheckProgram *)(uintptr_t)prog, dst_ty);
}

bool hir_is_non_escaping_text_dst(const MsCheckProgram *prog, const HirFunc *fn, HirLocal dst, MsTy ty) {
  if (fn->is_lambda || dst < fn->nparams || dst >= fn->locals.len || ty == MS_TY_NONE) return false;
  const MsTy u = ms_ty_unref(&prog->types, ty);
  const bool text_or_list = ms_ty_ref_is_itself(&prog->types, u) ||
                            (ms_ty_is(&prog->types, u, MS_BUILTIN_List) &&
                             ms_ty_arg_count(&prog->types, u) == 1 &&
                             ms_ty_ref_is_itself(&prog->types, ms_ty_args(&prog->types, u)[0]));
  if (!text_or_list) return false;
  const size_t np = fn->places.len;
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    if (bb->term.kind == HT_RETURN && bb->term.value.place < np) {
      const HirLocal rl = fn->places.ptr[bb->term.value.place].root;
      if (rl == dst) return false;
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt s = bb->stmts.ptr[si];
        if (s.kind == HS_ASSIGN && s.dst < np && s.rvalue.a.place < np && fn->places.ptr[s.dst].root == rl &&
            fn->places.ptr[s.rvalue.a.place].root == dst) {
          return false;
        }
      }
    }
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && s.dst < np && s.rvalue.a.place < np &&
          fn->places.ptr[s.rvalue.a.place].root == dst &&
          (fn->places.ptr[s.dst].proj_len > 0 || fn->places.ptr[s.dst].root < fn->nparams)) {
        return false;
      }
    }
  }
  return true;
}

void hir_check_move_of_borrowed_op(MsCheckProgram *prog, const HirFunc *fn, const uint8_t *flags, uint8_t borrowed_bit,
                                   HirOperand op, MsPos pos, bool *reported) {
  if (op.place == HIR_NO_PLACE || op.place >= fn->places.len) return;
  const HirPlace pl = fn->places.ptr[op.place];
  if (pl.root >= fn->locals.len || hir_is_copy_ty(prog, pl.ty) || hir_is_look_or_ref(prog, pl.ty) ||
      (flags[pl.root] & borrowed_bit) == 0 ||
      (pl.proj_len == 0 && ms_ty_kind(&prog->types, ms_ty_unref(&prog->types, pl.ty)) == MS_TY_VARIABLE) ||
      reported[pl.root]) {
    return;
  }
  reported[pl.root] = true;
  const MsName nm = fn->locals.ptr[pl.root].name;
  if (nm != MS_NAME_EMPTY) {
    hir_reportf(prog, fn->module, pos, MS_CHECK_TYPE,
                "cannot move borrowed value `%N` into a new owner; call `.clone()` to copy it, or mark the parameter `move`", nm);
  } else {
    hir_reportf(prog, fn->module, pos, MS_CHECK_TYPE, "cannot move a borrowed value into a new owner; call `.clone()` to copy it");
  }
  hir_attach_clone_fix(prog, fn->module, op.ast, pl.ty);
}

static bool parse_u64_lit(MsSpan raw, uint64_t *out) {
  if (raw.len == 0) return false;
  uint64_t base = 10, val = 0;
  size_t i = 0;
  if (raw.len >= 2 && raw.ptr[0] == '0') {
    if (raw.ptr[1] == 'x' || raw.ptr[1] == 'X') { base = 16; i = 2; }
    else if (raw.ptr[1] == 'b' || raw.ptr[1] == 'B') { base = 2; i = 2; }
    else if (raw.ptr[1] == 'o' || raw.ptr[1] == 'O') { base = 8; i = 2; }
  }
  bool any = false;
  for (; i < raw.len; i++) {
    const uint8_t c = raw.ptr[i];
    if (c == '_') continue;
    uint64_t d = base;
    if (c >= '0' && c <= '9') d = (uint64_t)(c - '0');
    else if (c >= 'a' && c <= 'f') d = (uint64_t)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') d = (uint64_t)(c - 'A' + 10);
    if (d >= base || val > (UINT64_MAX - d) / base) return false;
    val = val * base + d;
    any = true;
  }
  if (!any) return false;
  *out = val;
  return true;
}

static const HirRvalue *single_const_def(const HirFunc *fn, HirLocal loc) {
  for (int hop = 0; hop < 4; hop++) {
    if (loc >= fn->locals.len || (fn->locals.ptr[loc].flags & HIR_LF_VAR) != 0) return NULL;
    const HirRvalue *found = NULL;
    for (size_t bi = 0; bi < fn->blocks.len; bi++) {
      const HirBlockData *bb = &fn->blocks.ptr[bi];
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt *s = &bb->stmts.ptr[si];
        if (s->kind != HS_ASSIGN || s->dst >= fn->places.len || fn->places.ptr[s->dst].proj_len != 0 ||
            fn->places.ptr[s->dst].root != loc) continue;
        if (found != NULL) return NULL;
        found = &s->rvalue;
      }
    }
    if (found == NULL) return NULL;
    if ((found->kind == HRV_USE || found->kind == HRV_CONVERT) && found->a.place < fn->places.len &&
        fn->places.ptr[found->a.place].proj_len == 0) {
      loc = fn->places.ptr[found->a.place].root;
      continue;
    }
    return found;
  }
  return NULL;
}

static bool const_index_disjoint(const MsCheckProgram *prog, const HirFunc *fn, HirLocal la, HirLocal lb) {
  if (la == lb) return false;
  const HirRvalue *ra = single_const_def(fn, la), *rb = single_const_def(fn, lb);
  if (ra == NULL || rb == NULL || ra->kind != rb->kind) return false;
  if (ra->kind == HRV_CONST_INT) {
    uint64_t va = ra->ref_id, vb = rb->ref_id;
    if (ra->expr != NULL) {
      if (ra->expr->kind != MS_E_NUMBER || !parse_u64_lit(ms_names_span(prog->names, ra->expr->u.sym), &va)) return false;
    }
    if (rb->expr != NULL) {
      if (rb->expr->kind != MS_E_NUMBER || !parse_u64_lit(ms_names_span(prog->names, rb->expr->u.sym), &vb)) return false;
    }
    return va != vb;
  }
  if (ra->kind == HRV_CONST_BOOL) return ra->flag != rb->flag;
  if (ra->kind == HRV_CONST_TEXT && ra->expr != NULL && rb->expr != NULL && ra->expr->kind == MS_E_TEXT &&
      rb->expr->kind == MS_E_TEXT && ra->expr->u.text.len == 1 && rb->expr->u.text.len == 1 &&
      ra->expr->u.text.ptr[0].expr == NULL && rb->expr->u.text.ptr[0].expr == NULL) {
    return !ms_span_equal(ra->expr->u.text.ptr[0].lit, rb->expr->u.text.ptr[0].lit);
  }
  return false;
}

bool hir_places_overlap(const MsCheckProgram *prog, const HirFunc *fn, HirPlaceId aid, HirPlaceId bid) {
  if (aid == HIR_NO_PLACE || bid == HIR_NO_PLACE || aid >= fn->places.len || bid >= fn->places.len) return false;
  const HirPlace a = fn->places.ptr[aid], b = fn->places.ptr[bid];
  if (a.root != b.root) return false;
  const uint32_t n = a.proj_len < b.proj_len ? a.proj_len : b.proj_len;
  for (uint32_t i = 0; i < n; i++) {
    const HirProj pa = fn->projs.ptr[a.proj_at + i], pb = fn->projs.ptr[b.proj_at + i];
    if (pa.kind == HP_INDEX && pb.kind == HP_INDEX) {
      if (const_index_disjoint(prog, fn, pa.idx, pb.idx)) return false;
      continue;
    }
    if (pa.kind == HP_INDEX || pb.kind == HP_INDEX) continue;
    if (pa.kind != pb.kind || pa.idx != pb.idx) return false;
  }
  return true;
}

bool hir_ref_is_mutating(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr, MsTy recv_ty) {
  if (expr == NULL) return false;
  const MsRef *ref = ms_facts_ref(facts, expr->id);
  if (ref == NULL) return false;
  if (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE) {
    const MsMethodEntry *me = ms_check_method_at(prog, ref->decl.module, ref->decl.node);
    if (me != NULL && me->source != NULL && me->source->mutating) return true;
    return me != NULL && ms_ty_kind(&prog->types, me->ty) == MS_TY_FUNCTION &&
           ms_ty_param_count(&prog->types, me->ty) > 0 &&
           (ms_ty_params(&prog->types, me->ty)[0].flags & MS_PARAM_VAR) != 0;
  }
  if (ref->kind != MS_REF_OPERATION) return false;
  const MsExpr *mem = expr->kind == MS_E_APPLY ? expr->u.apply.left : expr;
  const MsTy candidates[2] = {recv_ty, ref->owner};
  const MsDecl *decl = NULL;
  for (uint32_t c = 0; c < 2 && decl == NULL; c++) {
    if (candidates[c] == MS_TY_NONE) continue;
    const MsTy rty = ms_ty_unref(&prog->types, candidates[c]);
    const MsTyRow *row = ms_ty_row(&prog->types, rty);
    const MsDef *def = row->kind == MS_TY_CONTRACT && row->def != 0 ? ms_defs_get(&prog->defs, row->def) : NULL;
    if (def != NULL && def->symbol != 0 && prog->symbols.ptr[def->symbol].decl != NULL &&
        prog->symbols.ptr[def->symbol].decl->kind == MS_D_INTERFACE) {
      decl = prog->symbols.ptr[def->symbol].decl;
    }
  }
  if (decl == NULL && ref->decl.module < prog->modules.len) {
    const MsModule *tree = prog->modules.ptr[ref->decl.module].tree;
    for (uint32_t i = 0; tree != NULL && i < tree->ndecls && decl == NULL; i++) {
      const MsDecl *d = tree->decls[i];
      if (d->kind != MS_D_INTERFACE) continue;
      for (size_t j = 0; j < d->u.iface.methods.len; j++) {
        if (d->u.iface.methods.ptr[j]->id == ref->decl.node) {
          return d->u.iface.methods.ptr[j]->mutating;
        }
      }
    }
  }
  if (decl == NULL) return false;
  const MsMethod *m = ref->index < decl->u.iface.methods.len ? decl->u.iface.methods.ptr[ref->index] : NULL;
  if (mem != NULL && mem->kind == MS_E_MEMBER) {
    for (uint32_t i = 0; i < decl->u.iface.methods.len; i++) {
      if (decl->u.iface.methods.ptr[i]->func.name == mem->u.member.name) {
        m = decl->u.iface.methods.ptr[i];
        break;
      }
    }
  }
  return m != NULL && m->mutating;
}

static bool assign_is_owned_sink(MsCheckProgram *prog, const HirFunc *fn, HirPlaceId dst) {
  if (dst >= fn->places.len) return false;
  const HirPlace dp = fn->places.ptr[dst];
  if (dp.proj_len > 0) return true;
  if ((fn->locals.ptr[dp.root].flags & HIR_LF_VAR) == 0 || (fn->locals.ptr[dp.root].flags & HIR_LF_ALIAS) != 0) {
    return false;
  }
  const MsTy dt = fn->locals.ptr[dp.root].ty;
  return dt == MS_TY_NONE ||
         (!ms_ty_is(&prog->types, dt, MS_BUILTIN_Ref) && !ms_check_look_record(prog, dt));
}

/* ---- Generic monomorphization resource-move check (replaces ms_own_moves_instance) ---- */

#define HIR_CAP_BORROW (HIR_NO_LOCAL - 1u)

static bool src_param_is_fn(MsCheckProgram *prog, const HirFunc *root_fn, HirLocal src, const MsTy *vars,
                            const MsTy *args, uint32_t count) {
  if (src == HIR_NO_LOCAL || src == HIR_CAP_BORROW || src >= root_fn->nparams) return false;
  return ms_check_can_borrow_fn(prog, ms_ty_subst(&prog->types, root_fn->locals.ptr[src].ty, vars, args, count));
}

static bool set_inst_err(MsPos pos, MsName name, uint8_t reason, MsPos *at, MsName *who, uint8_t *reason_out) {
  *at = pos;
  *who = name;
  if (reason_out != NULL) *reason_out = reason;
  return true;
}

static bool op_moves_param_res(MsCheckProgram *prog, const HirFunc *root_fn, const HirFunc *fn, const HirLocal *bfrom,
                               const bool *res_clo, HirOperand op, bool owned_sink, const MsTy *vars, const MsTy *args,
                               uint32_t count, MsPos pos, MsPos *at, MsName *who, uint8_t *reason_out) {
  if (op.place >= fn->places.len) return false;
  const HirLocal root = fn->places.ptr[op.place].root;
  if (res_clo != NULL && res_clo[root] && op.mode != HIR_MOVE) {
    return set_inst_err(pos, fn->locals.ptr[root].name, 1, at, who, reason_out);
  }
  if (!owned_sink && op.mode != HIR_MOVE) return false;
  const HirLocal src = bfrom[root];
  if (src == HIR_NO_LOCAL && !(owned_sink && op.mode != HIR_MOVE)) return false;
  const MsTy pt = ms_ty_subst(&prog->types, fn->places.ptr[op.place].ty, vars, args, count);
  const bool fn_bor = src_param_is_fn(prog, root_fn, src, vars, args, count) && ms_check_can_borrow_fn(prog, pt);
  if (pt == MS_TY_NONE || ms_ty_is(&prog->types, pt, MS_BUILTIN_Ref) || ms_check_look_record(prog, pt) ||
      (!ms_check_holds_resource(prog, pt) && !fn_bor)) {
    return false;
  }
  const bool cap_or_dup = !fn_bor && (src == HIR_NO_LOCAL || src == HIR_CAP_BORROW);
  return set_inst_err(pos, cap_or_dup ? fn->locals.ptr[root].name : root_fn->locals.ptr[src].name,
                      fn_bor ? 2u : (cap_or_dup ? 1u : 0u), at, who, reason_out);
}

uint64_t hir_call_borrow_arg_mask(MsCheckProgram *prog, const MsCall *call, const HirFunc *fn, const HirTerm *t) {
  uint64_t cm = 0;
  if (call == NULL || t->dst >= fn->places.len) return 0;
  const MsTy dty = fn->places.ptr[t->dst].ty;
  if (hir_call_is_clone(prog, call, t->expr, dty)) return 0;
  if (call->constructor && ms_check_look_record(prog, dty)) {
    for (uint32_t k = 0; k < call->arg_count && k < 63; k++) cm |= UINT64_C(1) << k;
    return cm;
  }
  if (call->callee.kind == MS_REF_FUNCTION || call->callee.kind == MS_REF_METHOD) {
    const uint64_t rm = hir_result_borrow_mask(prog, call->callee.decl.module, call->callee.decl.node);
    if ((rm & HIR_RESULT_BORROWED) != 0) cm |= rm & ~HIR_RESULT_BORROWED;
  }
  for (uint32_t k = 0; k < call->arg_count && k < 63; k++) {
    if ((call->args[k].flags & MS_PARAM_HOLD) != 0) cm |= UINT64_C(1) << k;
  }
  return cm;
}

static bool ty_is_non_clonable_res(MsCheckProgram *prog, MsTy raw, const MsTy *vars, const MsTy *args, uint32_t count) {
  const MsTy pt = raw != MS_TY_NONE ? (count > 0 ? ms_ty_subst(&prog->types, raw, vars, args, count) : raw) : MS_TY_NONE;
  return pt != MS_TY_NONE && ms_check_holds_resource(prog, pt) && !ms_check_property(prog, pt, MS_PROPERTY_CLONABLE);
}

static bool propagate_res_clo(MsCheckProgram *prog, const HirProgram *hir, const HirFunc *fn, const MsTy *vars,
                              const MsTy *args, uint32_t count, bool *res_fn) {
  const uint32_t nl = (uint32_t)fn->locals.len, np = (uint32_t)fn->places.len;
  const MsFacts *facts = &prog->modules.ptr[fn->module].facts;
  bool any = false;
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN || s.dst >= np) continue;
      const HirLocal dr = fn->places.ptr[s.dst].root;
      if (s.rvalue.kind == HRV_MAKE_CLOSURE && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *ch = &hir->funcs.ptr[s.rvalue.ref_id];
        if (ms_facts_use(facts, ch->node) != MS_USE_MOVE) continue;
        for (size_t ci = 0; ci < ch->captures.len; ci++) {
          const HirLocal ol = ch->captures.ptr[ci].outer_local;
          if (ol < nl && ch->captures.ptr[ci].moves &&
              ty_is_non_clonable_res(prog, fn->locals.ptr[ol].ty, vars, args, count)) {
            res_fn[dr] = any = true;
            break;
          }
        }
      } else if (s.rvalue.kind == HRV_REF && s.rvalue.a.place < np && s.rvalue.ref_id != 0 &&
                 ms_facts_use(facts, s.rvalue.ref_id) == MS_USE_MOVE && s.rvalue.a.mode == HIR_MOVE &&
                 ty_is_non_clonable_res(prog, fn->places.ptr[s.rvalue.a.place].ty, vars, args, count)) {
        res_fn[dr] = any = true;
      }
    }
  }
  if (!any) return false;
  for (bool chg = true; chg;) {
    chg = false;
    for (size_t bi = 0; bi < fn->blocks.len; bi++) {
      const HirBlockData *bb = &fn->blocks.ptr[bi];
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt s = bb->stmts.ptr[si];
        if (s.kind != HS_ASSIGN || s.dst >= np) continue;
        const HirLocal dr = fn->places.ptr[s.dst].root;
        if (res_fn[dr]) continue;
        if ((s.rvalue.kind == HRV_USE || s.rvalue.kind == HRV_CONVERT) && s.rvalue.a.place < np &&
            res_fn[fn->places.ptr[s.rvalue.a.place].root]) {
          res_fn[dr] = chg = true;
        } else if (s.rvalue.kind == HRV_MAKE_LIST || s.rvalue.kind == HRV_MAKE_MAP) {
          const HirOperand mops[2] = {s.rvalue.a, s.rvalue.b};
          const HirOperand *ops = s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag ? mops : s.rvalue.args;
          const uint32_t nops = ops == mops ? 2u : s.rvalue.nargs;
          for (uint32_t k = 0; k < nops; k++) {
            if (ops[k].place < np && res_fn[fn->places.ptr[ops[k].place].root]) { res_fn[dr] = chg = true; break; }
          }
        } else if (s.rvalue.kind == HRV_MAKE_CLOSURE && s.rvalue.ref_id < hir->funcs.len) {
          const HirFunc *ch = &hir->funcs.ptr[s.rvalue.ref_id];
          if (ms_facts_use(facts, ch->node) == MS_USE_MOVE) {
            for (size_t ci = 0; ci < ch->captures.len; ci++) {
              const HirLocal ol = ch->captures.ptr[ci].outer_local;
              if (ol < nl && res_fn[ol]) { res_fn[dr] = chg = true; break; }
            }
          }
        }
      }
      const HirTerm t = bb->term;
      if (t.kind == HT_CALL && t.dst < np && !res_fn[fn->places.ptr[t.dst].root]) {
        const MsCall *call = ms_facts_call(facts, t.ast);
        if (call != NULL && call->constructor) {
          for (uint32_t k = 0; k < t.nargs; k++) {
            if (t.args[k].place < np && res_fn[fn->places.ptr[t.args[k].place].root]) {
              res_fn[fn->places.ptr[t.dst].root] = chg = true;
              break;
            }
          }
        }
      }
    }
  }
  return true;
}

static bool func_moves_bfrom(MsCheckProgram *prog, const HirProgram *hir, const HirFunc *root_fn, const HirFunc *fn,
                             HirLocal *bfrom, bool ret_borrowed, const MsTy *vars, const MsTy *args, uint32_t count,
                             MsPos *at, MsName *who, uint8_t *reason_out) {
  const uint32_t nl = (uint32_t)fn->locals.len, np = (uint32_t)fn->places.len;
  const MsFacts *facts = &prog->modules.ptr[fn->module].facts;
  bool *res_clo = ms_alloc_zeroed((size_t)nl + 1);
  (void)propagate_res_clo(prog, hir, fn, vars, args, count, res_clo);
  for (bool chg = true; chg;) {
    chg = false;
    for (size_t bi = 0; bi < fn->blocks.len; bi++) {
      const HirBlockData *bb = &fn->blocks.ptr[bi];
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt s = bb->stmts.ptr[si];
        if (s.kind != HS_ASSIGN || s.dst >= np || s.rvalue.a.place >= np) continue;
        if (s.rvalue.kind != HRV_USE && s.rvalue.kind != HRV_CONVERT && s.rvalue.kind != HRV_ADDR_OF &&
            s.rvalue.kind != HRV_PROBE) {
          continue;
        }
        if (assign_is_owned_sink(prog, fn, s.dst)) continue;
        const HirLocal dr = fn->places.ptr[s.dst].root;
        const HirPlace sp = fn->places.ptr[s.rvalue.a.place];
        const HirLocal src = bfrom[sp.root];
        if (src != HIR_NO_LOCAL && bfrom[dr] == HIR_NO_LOCAL) { bfrom[dr] = src; chg = true; }
        else if (src == HIR_NO_LOCAL && s.rvalue.a.mode != HIR_MOVE && sp.proj_len > 0 &&
                 (fn->locals.ptr[dr].flags & HIR_LF_TEMP) != 0 && bfrom[dr] == HIR_NO_LOCAL) {
          bfrom[dr] = HIR_CAP_BORROW;
          chg = true;
        }
      }
      const HirTerm t = bb->term;
      if (t.kind == HT_CALL && t.dst < np) {
        const MsCall *call = ms_facts_call(facts, t.ast);
        const MsTy dty = fn->places.ptr[t.dst].ty;
        const HirLocal dr = fn->places.ptr[t.dst].root;
        if (call != NULL && hir_call_is_clone(prog, call, t.expr, dty) && t.nargs > 0 && t.args[0].place < np &&
            bfrom[dr] == HIR_NO_LOCAL && dty != MS_TY_NONE &&
            ms_check_can_borrow_fn(prog, ms_ty_subst(&prog->types, dty, vars, args, count))) {
          const HirLocal src = bfrom[fn->places.ptr[t.args[0].place].root];
          if (src_param_is_fn(prog, root_fn, src, vars, args, count)) { bfrom[dr] = src; chg = true; }
        }
        const uint64_t cm = hir_call_borrow_arg_mask(prog, call, fn, &t);
        for (uint32_t k = 0; cm != 0 && k < t.nargs && bfrom[dr] == HIR_NO_LOCAL; k++) {
          const uint32_t pi = hir_call_param_index(call, t.args[k], k);
          if (pi < 63 && ((cm >> pi) & 1u) != 0 && t.args[k].place < np) {
            const HirLocal src = bfrom[fn->places.ptr[t.args[k].place].root];
            if (src != HIR_NO_LOCAL) { bfrom[dr] = src; chg = true; }
          }
        }
      }
    }
  }
  bool bad = false;
  for (size_t bi = 0; !bad && bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; !bad && si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN) continue;
      if (s.rvalue.kind == HRV_MAKE_CLOSURE && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *ch = &hir->funcs.ptr[s.rvalue.ref_id];
        const bool ch_esc = ms_facts_use(facts, ch->node) == MS_USE_MOVE;
        for (size_t ci = 0; !bad && ci < ch->captures.len; ci++) {
          const HirLocal ol = ch->captures.ptr[ci].outer_local;
          if (ol >= nl) continue;
          const bool moves = ch->captures.ptr[ci].moves;
          if (bfrom[ol] != HIR_NO_LOCAL) {
            if (!ch_esc && !moves) continue;
            const MsTy pt = ms_ty_subst(&prog->types, fn->locals.ptr[ol].ty, vars, args, count);
            const bool fn_bor = src_param_is_fn(prog, root_fn, bfrom[ol], vars, args, count) && ms_check_can_borrow_fn(prog, pt);
            if ((pt != MS_TY_NONE && ms_check_holds_resource(prog, pt)) || fn_bor) {
              const bool cap = !fn_bor && bfrom[ol] == HIR_CAP_BORROW;
              bad = set_inst_err(s.pos, cap ? fn->locals.ptr[ol].name : root_fn->locals.ptr[bfrom[ol]].name,
                                 fn_bor ? 2u : (cap ? 1u : 0u), at, who, reason_out);
            }
          } else if (ch_esc && !moves) {
            const MsTy pt = ms_ty_subst(&prog->types, fn->locals.ptr[ol].ty, vars, args, count);
            if ((pt != MS_TY_NONE && ms_check_holds_resource(prog, pt)) || res_clo[ol]) {
              bad = set_inst_err(s.pos, fn->locals.ptr[ol].name, 1, at, who, reason_out);
            }
          }
        }
        if (!bad) {
          const uint32_t cnl = (uint32_t)ch->locals.len;
          HirLocal *cbfrom = ms_alloc(((size_t)cnl + 1) * sizeof *cbfrom);
          for (uint32_t i = 0; i <= cnl; i++) cbfrom[i] = HIR_NO_LOCAL;
          for (size_t ci = 0; ci < ch->captures.len; ci++) {
            const HirLocal ol = ch->captures.ptr[ci].outer_local, il = ch->captures.ptr[ci].inner_local;
            if (ol < nl && il < cnl) cbfrom[il] = bfrom[ol] != HIR_NO_LOCAL ? bfrom[ol] : HIR_CAP_BORROW;
          }
          bad = func_moves_bfrom(prog, hir, root_fn, ch, cbfrom, false, vars, args, count, at, who, reason_out);
          ms_free(cbfrom);
        }
        continue;
      }
      if (s.rvalue.kind == HRV_MAKE_LIST || s.rvalue.kind == HRV_MAKE_MAP) {
        const HirOperand mops[2] = {s.rvalue.a, s.rvalue.b};
        const HirOperand *ops = s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag ? mops : s.rvalue.args;
        const uint32_t nops = ops == mops ? 2u : s.rvalue.nargs;
        for (uint32_t k = 0; !bad && k < nops; k++) {
          bad = op_moves_param_res(prog, root_fn, fn, bfrom, res_clo, ops[k], true, vars, args, count, s.pos, at, who,
                                   reason_out);
        }
      } else if (s.rvalue.kind == HRV_USE || s.rvalue.kind == HRV_CONVERT) {
        if (assign_is_owned_sink(prog, fn, s.dst)) {
          bad = op_moves_param_res(prog, root_fn, fn, bfrom, res_clo, s.rvalue.a, true, vars, args, count, s.pos, at,
                                   who, reason_out);
        } else if (!s.rvalue.flag && s.dst < np && s.rvalue.a.place < np) {
          const HirLocal dr = fn->places.ptr[s.dst].root;
          const HirPlace sp = fn->places.ptr[s.rvalue.a.place];
          if (res_clo[sp.root] && s.rvalue.a.mode != HIR_MOVE) {
            bad = set_inst_err(s.pos, fn->locals.ptr[sp.root].name, 1, at, who, reason_out);
          } else if ((fn->locals.ptr[dr].flags & HIR_LF_ALIAS) == 0 && bfrom[sp.root] == HIR_NO_LOCAL &&
                     s.rvalue.a.mode != HIR_MOVE && dr != sp.root &&
                     !(sp.proj_len > 0 && (fn->locals.ptr[dr].flags & HIR_LF_TEMP) != 0)) {
            const MsTy dt = fn->locals.ptr[dr].ty;
            if (dt == MS_TY_NONE || (!ms_ty_is(&prog->types, dt, MS_BUILTIN_Ref) && !ms_check_look_record(prog, dt))) {
              bad = op_moves_param_res(prog, root_fn, fn, bfrom, res_clo, s.rvalue.a, true, vars, args, count, s.pos,
                                       at, who, reason_out);
            }
          }
        }
      } else if (s.rvalue.kind == HRV_ITER_INIT) {
        bad = op_moves_param_res(prog, root_fn, fn, bfrom, res_clo, s.rvalue.a, false, vars, args, count, s.pos, at,
                                 who, reason_out);
      }
    }
    const HirTerm t = bb->term;
    if (!bad && t.kind == HT_RETURN && !ret_borrowed && t.value.place < np && t.value.ast != 0) {
      const HirLocal root = fn->places.ptr[t.value.place].root, src = bfrom[root];
      if (src != HIR_NO_LOCAL) {
        const MsTy pt = ms_ty_subst(&prog->types, fn->places.ptr[t.value.place].ty, vars, args, count);
        const bool fn_bor = src_param_is_fn(prog, root_fn, src, vars, args, count) && ms_check_can_borrow_fn(prog, pt);
        const bool need = src == HIR_CAP_BORROW ? ms_check_holds_resource(prog, pt)
                                                : (hir_ty_needs_drop(prog, pt) || ms_check_holds_resource(prog, pt));
        if (pt != MS_TY_NONE && !ms_ty_is(&prog->types, pt, MS_BUILTIN_Ref) && !ms_check_look_record(prog, pt) && need) {
          bad = set_inst_err(t.pos, src == HIR_CAP_BORROW ? fn->locals.ptr[root].name : root_fn->locals.ptr[src].name,
                             fn_bor ? 2u : (src == HIR_CAP_BORROW ? 1u : 0u), at, who, reason_out);
        }
      } else if (t.value.mode != HIR_MOVE) {
        bad = op_moves_param_res(prog, root_fn, fn, bfrom, res_clo, t.value, true, vars, args, count, t.pos, at, who,
                                 reason_out);
      }
    } else if (!bad && t.kind == HT_CALL) {
      const MsCall *call = ms_facts_call(facts, t.ast);
      const MsTy dty = t.dst < np ? fn->places.ptr[t.dst].ty : MS_TY_NONE;
      if (hir_call_is_clone(prog, call, t.expr, dty) && t.nargs > 0 && t.args[0].place < np &&
          res_clo[fn->places.ptr[t.args[0].place].root]) {
        bad = set_inst_err(t.pos, fn->locals.ptr[fn->places.ptr[t.args[0].place].root].name, 1, at, who, reason_out);
      } else {
        const bool own_ctor =
            call != NULL && call->constructor && (t.dst >= np || !ms_check_look_record(prog, fn->places.ptr[t.dst].ty));
        for (uint32_t k = 0; !bad && k < t.nargs; k++) {
          const uint32_t pi = hir_call_param_index(call, t.args[k], k);
          const bool own_arg =
              own_ctor || (call != NULL && pi < call->arg_count && (call->args[pi].flags & MS_PARAM_MOVE) != 0);
          bad = op_moves_param_res(prog, root_fn, fn, bfrom, res_clo, t.args[k], own_arg, vars, args, count, t.pos, at,
                                   who, reason_out);
        }
      }
    }
  }
  ms_free(res_clo);
  return bad;
}

bool hir_moves_instance(MsCheckProgram *prog, uint32_t module, MsNode node, const MsFunc *func, const MsTy *vars,
                        const MsTy *args, uint32_t count, MsPos *at, MsName *who, uint8_t *reason_out) {
  (void)func;
  if (reason_out != NULL) *reason_out = 0;
  HirProgram *hir = ms_hir_attach(prog);
  const HirFunc *fn = ms_hir_find_func(hir, module, node);
  if (fn == NULL) return false;
  const uint32_t nl = (uint32_t)fn->locals.len;
  HirLocal *bfrom = ms_alloc(((size_t)nl + 1) * sizeof *bfrom);
  for (uint32_t i = 0; i <= nl; i++) bfrom[i] = HIR_NO_LOCAL;
  for (uint32_t p = 0; p < fn->nparams; p++) {
    const MsTy pty = fn->locals.ptr[p].ty;
    const MsTy spty = pty != MS_TY_NONE ? ms_ty_unref(&prog->types, ms_ty_subst(&prog->types, pty, vars, args, count)) : MS_TY_NONE;
    if ((fn->locals.ptr[p].flags & (HIR_LF_MOVE | HIR_LF_VAR)) == 0 ||
        (spty != MS_TY_NONE && ms_check_look_record(prog, spty))) {
      bfrom[p] = p;
    }
  }
  const bool ret_borrowed = hir_result_is_borrowed(prog, module, node);
  const bool bad = func_moves_bfrom(prog, hir, fn, fn, bfrom, ret_borrowed, vars, args, count, at, who, reason_out);
  ms_free(bfrom);
  return bad;
}

/* ---- Resource-owning closure duplication check ---- */

static bool check_res_fn_copy(MsCheckProgram *prog, const HirFunc *fn, const bool *res_fn, HirOperand op, MsPos pos) {
  if (op.place >= fn->places.len || op.mode == HIR_MOVE) return false;
  if (!res_fn[fn->places.ptr[op.place].root]) return false;
  hir_reportf(prog, fn->module, pos, MS_CHECK_TYPE,
              "closure owns a resource and cannot be copied; move it at its last use");
  return true;
}

void hir_check_res_closure_dups(MsCheckProgram *prog, const HirProgram *hir, const HirFunc *fn) {
  const uint32_t nl = (uint32_t)fn->locals.len, np = (uint32_t)fn->places.len;
  if (nl == 0 || fn->blocks.len == 0) return;
  const MsFacts *facts = &prog->modules.ptr[fn->module].facts;
  bool *res_fn = ms_alloc_zeroed((size_t)nl + 1);
  if (!propagate_res_clo(prog, hir, fn, NULL, NULL, 0, res_fn)) { ms_free(res_fn); return; }
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN) continue;
      if (s.rvalue.kind == HRV_MAKE_LIST || s.rvalue.kind == HRV_MAKE_MAP) {
        const HirOperand mops[2] = {s.rvalue.a, s.rvalue.b};
        const HirOperand *ops = s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag ? mops : s.rvalue.args;
        const uint32_t nops = ops == mops ? 2u : s.rvalue.nargs;
        for (uint32_t k = 0; k < nops; k++) (void)check_res_fn_copy(prog, fn, res_fn, ops[k], s.pos);
      } else if ((s.rvalue.kind == HRV_USE || s.rvalue.kind == HRV_CONVERT) &&
                 (assign_is_owned_sink(prog, fn, s.dst) || !s.rvalue.flag)) {
        (void)check_res_fn_copy(prog, fn, res_fn, s.rvalue.a, s.pos);
      } else if (s.rvalue.kind == HRV_MAKE_CLOSURE && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *ch = &hir->funcs.ptr[s.rvalue.ref_id];
        if (ms_facts_use(facts, ch->node) == MS_USE_MOVE) {
          for (size_t ci = 0; ci < ch->captures.len; ci++) {
            const HirLocal ol = ch->captures.ptr[ci].outer_local;
            if (ol < nl && res_fn[ol] && !ch->captures.ptr[ci].moves) {
              hir_reportf(prog, fn->module, s.pos, MS_CHECK_TYPE,
                          "closure owns a resource and cannot be copied; move it at its last use");
            }
          }
        }
      }
    }
    const HirTerm t = bb->term;
    if (t.kind == HT_CALL) {
      const MsCall *call = ms_facts_call(facts, t.ast);
      const MsTy dty = t.dst < np ? fn->places.ptr[t.dst].ty : MS_TY_NONE;
      if (hir_call_is_clone(prog, call, t.expr, dty) && t.nargs > 0 && t.args[0].place < np &&
          res_fn[fn->places.ptr[t.args[0].place].root]) {
        hir_reportf(prog, fn->module, t.pos, MS_CHECK_TYPE, "closure owns a resource and cannot be cloned");
      } else if (call != NULL) {
        for (uint32_t k = 0; k < t.nargs; k++) {
          const uint32_t pi = hir_call_param_index(call, t.args[k], k);
          if (call->constructor || (pi < call->arg_count && (call->args[pi].flags & MS_PARAM_MOVE) != 0)) {
            (void)check_res_fn_copy(prog, fn, res_fn, t.args[k], t.pos);
          }
        }
      }
    } else if (t.kind == HT_RETURN) {
      (void)check_res_fn_copy(prog, fn, res_fn, t.value, t.pos);
    }
  }
  ms_free(res_fn);
}

static bool ty_has_custom_clone_seen(const MsCheckProgram *prog, MsTy ty, MsTyList *seen) {
  if (prog == NULL || ty == MS_TY_NONE) return false;
  const MsTyTable *t = &prog->types;
  const MsTyKind k = ms_ty_kind(t, ty);
  if (k == MS_TY_PRIMITIVE || k == MS_TY_INVALID || ms_ty_is_plain_scalar(t, ty)) return false;
  if (ms_ty_is(t, ty, MS_BUILTIN_Ref) || ms_ty_is(t, ty, MS_BUILTIN_Ptr) ||
      ms_ty_is(t, ty, MS_BUILTIN_ConstPtr) || ms_ty_is(t, ty, MS_BUILTIN_Simd)) {
    return false;
  }
  if (ms_ty_is(t, ty, MS_BUILTIN_Nullable) && ms_ty_arg_count(t, ty) > 0) {
    return ty_has_custom_clone_seen(prog, ms_ty_args(t, ty)[0], seen);
  }
  for (size_t i = 0; i < seen->len; i++) {
    if (seen->ptr[i] == ty) return false;
  }
  ms_ty_list_push(seen, ty);
  bool found = false;
  if (k == MS_TY_ALTERNATIVE) {
    const MsDef *def = ms_check_def_of(prog, ty);
    if (def != NULL) {
      if (ms_check_decided_by_method((MsCheckProgram *)(uintptr_t)prog, ty, MS_PROPERTY_CLONABLE)) found = true;
      for (size_t i = 0; !found && i < def->cases.len; i++) {
        for (size_t f = 0; !found && f < def->cases.ptr[i].fields.len; f++) {
          const MsTy ft = ms_check_part_type((MsCheckProgram *)(uintptr_t)prog, ty, def, def->cases.ptr[i].fields.ptr[f].ty);
          found = ty_has_custom_clone_seen(prog, ft, seen);
        }
      }
    }
  } else if (k == MS_TY_TYPE) {
    const MsDef *def = ms_check_def_of(prog, ty);
    if (def != NULL && (ms_ty_builtin(t, ty) == MS_BUILTIN_NONE || def->fields.len > 0)) {
      if (ms_check_decided_by_method((MsCheckProgram *)(uintptr_t)prog, ty, MS_PROPERTY_CLONABLE)) found = true;
      for (size_t i = 0; !found && i < def->fields.len; i++) {
        const MsTy ft = ms_check_part_type((MsCheckProgram *)(uintptr_t)prog, ty, def, def->fields.ptr[i].ty);
        found = ty_has_custom_clone_seen(prog, ft, seen);
      }
    }
  } else if (k == MS_TY_VARIABLE) {
    const MsTyVariable *tv = ms_ty_variable((MsTyTable *)(uintptr_t)t, ty);
    for (size_t i = 0; tv != NULL && i < tv->bounds.len; i++) {
      const MsTy b = tv->bounds.ptr[i];
      if (!ms_ty_is(t, b, MS_BUILTIN_TypeSet) || ms_ty_arg_count(t, b) == 0) continue;
      const MsTy *members = ms_ty_args(t, b);
      for (size_t j = 0; !found && j < ms_ty_arg_count(t, b); j++) {
        found = ty_has_custom_clone_seen(prog, members[j], seen);
      }
    }
  }
  seen->len--;
  return found;
}

bool hir_ty_needs_clone(const MsCheckProgram *prog, MsTy ty) {
  if (hir_ty_needs_drop(prog, ty)) return true;
  MsTyList seen = {0};
  const bool custom = ty_has_custom_clone_seen(prog, ty, &seen);
  ms_ty_list_free(&seen);
  return custom;
}

enum { FZ_FIELD_OK = 1u << 0, FZ_ONLY_VAR_ALIAS = 1u << 1, FZ_MAP_VAL_ONLY = 1u << 2, FZ_MOVE = 1u << 3 };

static bool fz_bit_get(const uint64_t *bits, HirLocal l) { return ((bits[l / 64] >> (l % 64)) & 1u) != 0; }
static void fz_bit_clr(uint64_t *bits, HirLocal l) { bits[l / 64] &= ~(UINT64_C(1) << (l % 64)); }
static bool fz_os_has(const HirOwnState *st, HirLocal l, uint8_t bit) { return (st->f[l] & bit) != 0; }
static MsName fz_local_name(const HirFunc *fn, HirLocal loc) {
  return loc < fn->locals.len ? fn->locals.ptr[loc].name : MS_NAME_EMPTY;
}
static bool fz_borrows_from(const HirOwnState *st, HirLocal h, HirLocal o) {
  return h != o && fz_os_has(st, h, OS_CARRIES) &&
         ((st->orig_locals[h] != NULL && fz_bit_get(st->orig_locals[h], o)) ||
          (o < 60 && ((st->orig_params[h] >> o) & 1u) != 0));
}
static bool fz_place_disjoint(const MsCheckProgram *prog, const HirFunc *fn, const HirOwnState *st, HirLocal h,
                              HirPlaceId ap) {
  return st->alias_place[h] < fn->places.len && ap < fn->places.len &&
         fn->places.ptr[st->alias_place[h]].root == fn->places.ptr[ap].root &&
         !hir_places_overlap(prog, fn, ap, st->alias_place[h]);
}
static void fz_report_one(MsCheckProgram *prog, const HirFunc *fn, const HirOwnState *st, const HirLiveSet *lv,
                          const uint64_t *cur, const HirLocal *carriers, uint32_t ncarriers, HirLocal owner,
                          HirLocal skip_holder, HirLocal skip_alias, HirPlaceId access_place, uint8_t mode, MsPos pos,
                          bool *reported) {
  if (ncarriers == 0 || owner >= fn->locals.len || reported[owner]) return;
  const bool field_ok = (mode & FZ_FIELD_OK) != 0, only_var_alias = (mode & FZ_ONLY_VAR_ALIAS) != 0;
  const bool map_val_only = (mode & FZ_MAP_VAL_ONLY) != 0, is_move = (mode & FZ_MOVE) != 0;
  for (uint32_t ci = 0; ci < ncarriers; ci++) {
    const HirLocal h = carriers[ci];
    if (h == owner || h == skip_holder || h == skip_alias || (skip_alias < fn->locals.len && fz_borrows_from(st, skip_alias, h))) continue;
    const uint32_t slot = lv->slot[h];
    if (slot == UINT32_MAX || !hir_live_bit(cur, slot) || !fz_borrows_from(st, h, owner)) continue;
    if (map_val_only && !fz_os_has(st, h, OS_FULL_BORROW)) continue;
    if (is_move && fz_os_has(st, h, OS_CLONED_CAP)) continue;
    const bool is_var_alias = (fn->locals.ptr[h].flags & (HIR_LF_VAR | HIR_LF_ALIAS)) == (HIR_LF_VAR | HIR_LF_ALIAS);
    const bool disjoint = is_var_alias && fz_os_has(st, h, OS_FIELD_ALIAS) && fz_place_disjoint(prog, fn, st, h, access_place);
    if ((only_var_alias && (!is_var_alias || disjoint)) || (field_ok && disjoint)) continue;
    reported[owner] = true;
    const MsName onm = fz_local_name(fn, owner);
    if (only_var_alias) {
      hir_reportf(prog, fn->module, pos, MS_CHECK_TYPE,
                  "cannot borrow `%N` while a mutable `var` alias of it is still live; finish using the `var` alias first", onm);
    } else if (is_move && onm != MS_NAME_EMPTY) {
      hir_reportf(prog, fn->module, pos, MS_CHECK_TYPE,
                  "cannot move `%N` while a borrow of it is still live; finish using the borrow first, or clone before moving", onm);
    } else if (is_move) {
      hir_reportf(prog, fn->module, pos, MS_CHECK_TYPE, "cannot move a value while a borrow of it is still live; finish using the borrow first");
    } else if (onm != MS_NAME_EMPTY) {
      hir_reportf(prog, fn->module, pos, MS_CHECK_TYPE,
                  "cannot mutate `%N` while a borrow of it is still live; finish using the borrow first, or clone before mutating", onm);
    } else {
      hir_reportf(prog, fn->module, pos, MS_CHECK_TYPE, "cannot mutate a value while a borrow of it is still live; finish using the borrow first");
    }
    return;
  }
}

static void fz_report(MsCheckProgram *prog, const HirFunc *fn, const HirOwnState *st, const HirLiveSet *lv,
                      const uint64_t *cur, const HirLocal *carriers, uint32_t ncarriers, HirLocal owner,
                      HirLocal skip_holder, HirPlaceId access_place, uint8_t mode, MsPos pos, bool *reported) {
  fz_report_one(prog, fn, st, lv, cur, carriers, ncarriers, owner, skip_holder, HIR_NO_LOCAL, access_place, mode, pos, reported);
  if (owner >= fn->locals.len || (mode & FZ_MOVE) != 0 || !fz_os_has(st, owner, OS_CARRIES)) return;
  const uint16_t of = fn->locals.ptr[owner].flags;
  const HirPlaceId ap = st->alias_place[owner];
  const bool mat_own = (of & (HIR_LF_TEMP | HIR_LF_BY_REF)) == (HIR_LF_TEMP | HIR_LF_BY_REF) && st->alias_src[owner] < fn->locals.len && (st->alias_src[owner] < fn->nparams || !fz_os_has(st, st->alias_src[owner], OS_CARRIES));
  if ((of & HIR_LF_ALIAS) == 0 || ((mode & FZ_ONLY_VAR_ALIAS) == 0 && (of & HIR_LF_VAR) == 0 && !mat_own)) return;
  const HirLocal sh = skip_holder != HIR_NO_LOCAL ? skip_holder : st->alias_src[owner];
  for (uint32_t p = 0; p < fn->nparams && p < 60; p++) {
    if (((st->orig_params[owner] >> p) & 1u) == 0) continue;
    const bool has_ap = ap < fn->places.len && fn->places.ptr[ap].root == p;
    const uint8_t omode = (uint8_t)(mode | (has_ap && fn->places.ptr[ap].proj_len > 0 ? FZ_FIELD_OK : 0));
    fz_report_one(prog, fn, st, lv, cur, carriers, ncarriers, p, sh, owner, has_ap ? ap : HIR_NO_PLACE, omode, pos, reported);
  }
  const uint64_t *ol = st->orig_locals[owner];
  for (uint32_t w = 0; ol != NULL && w < st->nw; w++) for (uint64_t bits = ol[w]; bits != 0; bits &= bits - 1) {
      const uint32_t u = w * 64u + (uint32_t)__builtin_ctzll(bits);
      if (u >= fn->locals.len) continue;
      const bool has_ap = ap < fn->places.len && fn->places.ptr[ap].root == u;
      const uint8_t omode = (uint8_t)(mode | (has_ap && fn->places.ptr[ap].proj_len > 0 ? FZ_FIELD_OK : 0));
      fz_report_one(prog, fn, st, lv, cur, carriers, ncarriers, u, sh, owner, has_ap ? ap : HIR_NO_PLACE, omode, pos, reported);
    }
}

static void fz_check_move_op(MsCheckProgram *prog, const HirFunc *fn, const HirOwnState *st, const HirLiveSet *lv,
                             const uint64_t *cur, const HirLocal *carriers, uint32_t ncarriers, HirOperand op,
                             HirLocal skip_holder, MsPos pos, bool *reported) {
  if (op.mode != HIR_MOVE || op.place >= fn->places.len) return;
  const HirPlace p = fn->places.ptr[op.place];
  if (!hir_is_copy_ty(prog, p.ty)) {
    const uint8_t mode = (uint8_t)(FZ_MOVE | (p.proj_len > 0 ? FZ_FIELD_OK : 0));
    fz_report_one(prog, fn, st, lv, cur, carriers, ncarriers, p.root, skip_holder, HIR_NO_LOCAL,
                  p.proj_len > 0 ? op.place : HIR_NO_PLACE, mode, pos, reported);
  }
}

void hir_check_active_borrow_freezes(MsArena *scratch, MsCheckProgram *prog, const HirProgram *hir,
                                     const HirFunc *fn, const HirOwnState *st, const HirLiveSet *lv,
                                     const HirLocal *carriers, uint32_t ncarriers) {
  const uint32_t nl = (uint32_t)fn->locals.len, nb = (uint32_t)fn->blocks.len, np = (uint32_t)fn->places.len;
  const MsFacts *facts = &prog->modules.ptr[fn->module].facts;
  uint64_t *cur = (ncarriers > 0 && lv->nw > 0) ? MS_ARENA_NEW_ARRAY(scratch, uint64_t, lv->nw) : NULL;
  bool *reported = MS_ARENA_NEW_ARRAY(scratch, bool, (size_t)nl + 1);
  for (uint32_t bi = 0; bi < nb; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    if (cur != NULL) memcpy(cur, lv->live_out + (size_t)bi * lv->nw, lv->nw * sizeof *cur);
    const HirTerm t = bb->term;
    if (t.kind == HT_CALL) {
      const MsCall *call = ms_facts_call(facts, t.ast);
      const HirLocal dst_r = t.dst < np ? fn->places.ptr[t.dst].root : HIR_NO_LOCAL;
      const MsTy dst_ty = t.dst < np ? fn->places.ptr[t.dst].ty : MS_TY_NONE;
      if (cur != NULL && dst_r != HIR_NO_LOCAL && fn->places.ptr[t.dst].proj_len == 0 && lv->slot[dst_r] != UINT32_MAX) fz_bit_clr(cur, lv->slot[dst_r]);
      for (uint32_t k = 0; k < t.nargs; k++) {
        if (t.args[k].place >= np) continue;
        const HirPlace ap = fn->places.ptr[t.args[k].place];
        const HirLocal ar = ap.root;
        const uint32_t pk = hir_call_param_index(call, t.args[k], k);
        const uint16_t arf = fn->locals.ptr[ar].flags;
        const bool mutates = call != NULL && pk < call->arg_count && (call->args[pk].flags & MS_PARAM_VAR) != 0 &&
                             ((arf & HIR_LF_VAR) != 0 || (arf & (HIR_LF_TEMP | HIR_LF_BY_REF)) == (HIR_LF_TEMP | HIR_LF_BY_REF));
        const MsMethodEntry *rme =
            k == 0 && call != NULL && call->callee.kind == MS_REF_METHOD
                ? ms_check_method_at(prog, call->callee.decl.module, call->callee.decl.node)
                : NULL;
        const bool res_take = rme != NULL && ms_ty_result_ref(&prog->types, rme->ty) &&
                              ms_ty_is(&prog->types, ap.ty, MS_BUILTIN_Result);
        const bool consumes = call != NULL && pk < call->arg_count &&
                              ((call->args[pk].flags & MS_PARAM_MOVE) != 0 ||
                               (call->constructor && !hir_is_look_or_ref(prog, dst_ty)) || res_take);
        const bool moves = !mutates && consumes && t.args[k].mode == HIR_MOVE && !hir_is_copy_ty(prog, ap.ty);
        const bool map_val_only = mutates && ap.proj_len > 0 && ms_ty_is(&prog->types, ms_ty_unref(&prog->types, fn->locals.ptr[ar].ty), MS_BUILTIN_Map);
        const uint8_t fmode = (uint8_t)((mutates ? (ap.proj_len > 0 ? FZ_FIELD_OK : 0) : moves ? FZ_MOVE : FZ_ONLY_VAR_ALIAS) | (map_val_only ? FZ_MAP_VAL_ONLY : 0));
        if (cur != NULL) fz_report(prog, fn, st, lv, cur, carriers, ncarriers, ar, dst_r, t.args[k].place, fmode, t.pos, reported);
        if (mutates && !reported[ar] && (fz_local_name(fn, ar) != MS_NAME_EMPTY || (fn->is_method && ar == 0) || (arf & HIR_LF_ALIAS) != 0)) {
          for (uint32_t j = 0; j < t.nargs && !reported[ar]; j++) {
            if (j == k || t.args[j].place >= np) continue;
            const HirPlace jp = fn->places.ptr[t.args[j].place];
            const uint32_t pj = hir_call_param_index(call, t.args[j], j);
            const bool jm = call != NULL && pj < call->arg_count && (call->args[pj].flags & MS_PARAM_VAR) != 0 && (fn->locals.ptr[jp.root].flags & HIR_LF_VAR) != 0;
            const HirPlaceId kp = ar != jp.root && st->alias_place[ar] < np ? st->alias_place[ar] : t.args[k].place;
            const HirPlaceId je = ar != jp.root && st->alias_place[jp.root] < np ? st->alias_place[jp.root] : t.args[j].place;
            const HirLocal kr = fn->places.ptr[kp].root;
            const bool ov = ((jm || !hir_is_copy_ty(prog, jp.ty) || ms_ty_is(&prog->types, jp.ty, MS_BUILTIN_Ref)) && hir_places_overlap(prog, fn, kp, je)) ||
                            (fz_borrows_from(st, jp.root, kr) && (!hir_is_copy_ty(prog, jp.ty) || fz_os_has(st, jp.root, OS_BORROWED)) && !fz_place_disjoint(prog, fn, st, jp.root, kp)) ||
                            ((arf & HIR_LF_ALIAS) != 0 && fz_borrows_from(st, ar, jp.root) && !fz_place_disjoint(prog, fn, st, ar, je));
            if (ov) {
              reported[ar] = true;
              const MsName dnm = fz_local_name(fn, kr);
              if (dnm != MS_NAME_EMPTY) hir_reportf(prog, fn->module, t.pos, MS_CHECK_TYPE, "argument overlaps with mutated `%N` in the same call; avoid borrowing and mutating `%N` together", dnm, dnm);
              else if (fn->is_method && kr == 0) hir_reportf(prog, fn->module, t.pos, MS_CHECK_TYPE, "argument overlaps with mutated `self` in the same call; avoid borrowing and mutating `self` together");
              else hir_reportf(prog, fn->module, t.pos, MS_CHECK_TYPE, "argument overlaps with a mutated value in the same call; avoid borrowing and mutating the same value together");
            }
          }
        }
      }
      if (t.value.place < np) {
        const HirLocal cal_r = fn->places.ptr[t.value.place].root;
        for (uint32_t k = 0; k < t.nargs; k++) {
          if (t.args[k].place >= np) continue;
          const HirLocal ar = fn->places.ptr[t.args[k].place].root;
          const uint32_t pk = hir_call_param_index(call, t.args[k], k);
          if (call != NULL && pk < call->arg_count && (call->args[pk].flags & MS_PARAM_VAR) != 0 && fz_borrows_from(st, cal_r, ar) && !reported[ar]) {
            reported[ar] = true;
            hir_reportf(prog, fn->module, t.pos, MS_CHECK_TYPE,
                        "cannot pass `%N` as `var` to a callable that also borrows `%N`; finish using one borrow first",
                        fz_local_name(fn, ar), fz_local_name(fn, ar));
          }
          if (call != NULL && call->callee_ty != MS_TY_NONE && ms_ty_kind(&prog->types, call->callee_ty) == MS_TY_FUNCTION &&
              pk < ms_ty_param_count(&prog->types, call->callee_ty) &&
              ms_ty_is(&prog->types, ms_ty_params(&prog->types, call->callee_ty)[pk].ty, MS_BUILTIN_Ref) &&
              !reported[ar]) {
            reported[ar] = true;
            hir_reportf(prog, fn->module, t.pos, MS_CHECK_TYPE,
                        "cannot store a borrow of `%N` through a function value; call the function or method by name", fz_local_name(fn, ar));
          }
        }
      }
    }
    if (cur == NULL) continue;
    hir_add_op_live(fn, t.value, lv->slot, cur);
    for (uint32_t k = 0; k < t.nargs; k++) hir_add_op_live(fn, t.args[k], lv->slot, cur);
    for (size_t si = bb->stmts.len; si-- > 0;) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_STORAGE_DEAD && s.local < nl && s.local >= fn->nparams) {
        const HirLocal ret_r = t.kind == HT_RETURN && t.value.place < np ? fn->places.ptr[t.value.place].root : HIR_NO_LOCAL;
        for (uint32_t ci = 0; ci < ncarriers; ci++) {
          const HirLocal h = carriers[ci]; const uint32_t slot = lv->slot[h];
          const uint16_t hf = fn->locals.ptr[h].flags; const MsTy hty = fn->locals.ptr[h].ty;
          if (h == s.local || h == ret_r || slot == UINT32_MAX || !hir_live_bit(cur, slot) || !fz_borrows_from(st, h, s.local) || reported[h] ||
              ((hf & HIR_LF_TEMP) != 0 && (hf & (HIR_LF_ALIAS | HIR_LF_BY_REF)) == 0 && !hir_is_look_or_ref(prog, hty) &&
               (hty == MS_TY_NONE || ms_ty_kind(&prog->types, ms_ty_unref(&prog->types, hty)) != MS_TY_FUNCTION))) continue;
          reported[h] = true; const MsName hnm = fz_local_name(fn, h), snm = fz_local_name(fn, s.local);
          if (hnm != MS_NAME_EMPTY) {
            hir_reportf(prog, fn->module, s.pos, MS_CHECK_TYPE,
                        "borrow `%N` outlives its owner `%N`; declare `%N` in an outer scope or clone before storing", hnm, snm, snm);
          } else {
            hir_reportf(prog, fn->module, s.pos, MS_CHECK_TYPE,
                        "borrow outlives its owner `%N`; declare `%N` in an outer scope or clone before storing", snm, snm);
          }
        }
      } else if (s.kind == HS_ASSIGN && s.dst < np) {
        const HirPlace dp = fn->places.ptr[s.dst];
        const HirLocal dr = dp.root;
        if (s.rvalue.kind == HRV_ADDR_OF && s.rvalue.flag && s.rvalue.a.place < np) {
          fz_report(prog, fn, st, lv, cur, carriers, ncarriers, fn->places.ptr[s.rvalue.a.place].root, dr, s.rvalue.a.place, FZ_FIELD_OK, s.pos, reported);
        } else if (s.rvalue.kind == HRV_ADDR_OF && !s.rvalue.flag && s.rvalue.a.place < np) {
          fz_report(prog, fn, st, lv, cur, carriers, ncarriers, fn->places.ptr[s.rvalue.a.place].root, dr, s.rvalue.a.place, FZ_ONLY_VAR_ALIAS, s.pos, reported);
        } else if (dp.proj_len > 0 || (fn->locals.ptr[dr].flags & HIR_LF_VAR) != 0) {
          fz_report(prog, fn, st, lv, cur, carriers, ncarriers, dr, HIR_NO_LOCAL, s.dst, dp.proj_len > 0 ? FZ_FIELD_OK : 0, s.pos, reported);
          if (dp.proj_len > 0 && s.rvalue.a.place < np &&
              fz_borrows_from(st, fn->places.ptr[s.rvalue.a.place].root, dr) && !reported[dr]) {
            reported[dr] = true;
            hir_reportf(prog, fn->module, s.pos, MS_CHECK_TYPE,
                        "cannot mutate `%N` while a borrow of it is still live; finish using the borrow first", fz_local_name(fn, dr));
          }
        }
        if ((s.rvalue.kind == HRV_USE || s.rvalue.kind == HRV_CONVERT || s.rvalue.kind == HRV_PROBE) &&
            s.rvalue.a.place < np) {
          fz_report(prog, fn, st, lv, cur, carriers, ncarriers, fn->places.ptr[s.rvalue.a.place].root, dr, s.rvalue.a.place, FZ_ONLY_VAR_ALIAS, s.pos, reported);
        }
        if (s.rvalue.kind == HRV_MAKE_CLOSURE && hir != NULL && s.rvalue.ref_id < hir->funcs.len) {
          const HirFunc *ch = &hir->funcs.ptr[s.rvalue.ref_id];
          for (size_t ci = 0; ci < ch->captures.len; ci++) {
            const HirLocal ol = ch->captures.ptr[ci].outer_local;
            if (ch->captures.ptr[ci].moves && ol < nl && !hir_is_copy_ty(prog, fn->locals.ptr[ol].ty))
              fz_report_one(prog, fn, st, lv, cur, carriers, ncarriers, ol, dr, HIR_NO_LOCAL, HIR_NO_PLACE, FZ_MOVE, s.pos, reported);
          }
        } else if (s.rvalue.kind != HRV_USE || dp.proj_len > 0 ||
                   (fn->locals.ptr[dr].flags & HIR_LF_ALIAS) == 0) {
          fz_check_move_op(prog, fn, st, lv, cur, carriers, ncarriers, s.rvalue.a, dr, s.pos, reported);
          fz_check_move_op(prog, fn, st, lv, cur, carriers, ncarriers, s.rvalue.b, dr, s.pos, reported);
          for (uint32_t k = 0; k < s.rvalue.nargs; k++)
            fz_check_move_op(prog, fn, st, lv, cur, carriers, ncarriers, s.rvalue.args[k], dr, s.pos, reported);
        }
        hir_live_assign_step(hir, fn, s, lv->slot, cur);
      }
    }
  }
}

void hir_unwind_drops_append(HirProgram *hir, HirLocal extra, HirLocal **drops, uint32_t *n) {
  HirLocal *nd = MS_ARENA_NEW_ARRAY(&hir->arena, HirLocal, (size_t)*n + 1u);
  for (uint32_t i = 0; i < *n; i++) nd[i] = (*drops)[i];
  nd[*n] = extra;
  *drops = nd;
  (*n)++;
}

HirPlaceId hir_find_case_parent(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId mp) {
  const HirPlace p = fn->places.ptr[mp];
  uint32_t case_at = UINT32_MAX;
  for (uint32_t k = p.proj_len; k > 0; k--) {
    if (fn->projs.ptr[p.proj_at + k - 1u].kind == HP_CASE) { case_at = k - 1u; break; }
  }
  if (case_at == UINT32_MAX || p.root >= pix->nlocals) return HIR_NO_PLACE;
  for (uint32_t i = pix->first[p.root]; i != HIR_NO_PLACE; i = pix->next[i]) {
    if (fn->places.ptr[i].proj_len == case_at && hir_place_is_strict_ancestor(fn, i, mp)) return i;
  }
  return HIR_NO_PLACE;
}

static bool op_uses_place(const HirFunc *fn, HirOperand op, HirPlaceId target, HirLocal loc) {
  return op.place != HIR_NO_PLACE &&
         (hir_place_overlaps(fn, op.place, target) || hir_place_index_uses_local(fn, op.place, loc));
}

bool hir_place_used_from(const HirProgram *hir, const HirFunc *fn, const HirPlaceIndex *pix, HirBlock bi,
                         uint32_t from_si, HirPlaceId target, const uint64_t *live_out_bi, const uint32_t *pslot,
                         uint32_t nplaces, bool include_writes) {
  const HirLocal loc = fn->places.ptr[target].root;
  if (live_out_bi != NULL && loc < pix->nlocals) {
    for (uint32_t p = pix->first[loc]; p != HIR_NO_PLACE; p = pix->next[p]) {
      const uint32_t k = pslot[p];
      if (k != UINT32_MAX && hir_place_overlaps(fn, target, p) && ((live_out_bi[k >> 6] >> (k & 63u)) & 1u) != 0)
        return true;
    }
  }
  const HirBlockData *bb = &fn->blocks.ptr[bi];
  for (uint32_t si = from_si; si < (uint32_t)bb->stmts.len; si++) {
    const HirStmt s = bb->stmts.ptr[si];
    if (s.kind == HS_ASSIGN) {
      if (s.rvalue.kind == HRV_MAKE_CLOSURE && hir != NULL && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *child = &hir->funcs.ptr[s.rvalue.ref_id];
        for (size_t k = 0; k < child->captures.len; k++) if (child->captures.ptr[k].outer_local == loc) return true;
      } else {
        if (op_uses_place(fn, s.rvalue.a, target, loc) || op_uses_place(fn, s.rvalue.b, target, loc)) return true;
        for (uint32_t i = 0; i < s.rvalue.nargs; i++) if (op_uses_place(fn, s.rvalue.args[i], target, loc)) return true;
      }
      if (hir_place_index_uses_local(fn, s.dst, loc)) return true;
      if (s.dst < nplaces && (s.dst == target || hir_place_is_strict_ancestor(fn, s.dst, target))) return include_writes;
    } else if (s.kind == HS_STORAGE_DEAD && s.local == loc) {
      return false;
    }
  }
  const HirTerm *t = &bb->term;
  if ((t->kind == HT_BRANCH || t->kind == HT_SWITCH || t->kind == HT_RETURN || t->kind == HT_CALL) &&
      op_uses_place(fn, t->value, target, loc)) return true;
  if (t->kind == HT_CALL && hir_place_index_uses_local(fn, t->dst, loc)) return true;
  for (uint32_t i = 0; i < t->nargs; i++) if (op_uses_place(fn, t->args[i], target, loc)) return true;
  if (!include_writes) return false;
  HirBlock cur = bi;
  uint32_t start = from_si;
  for (size_t hops = 0; hops < fn->blocks.len && cur < fn->blocks.len; hops++) {
    const HirBlockData *cb = &fn->blocks.ptr[cur];
    for (uint32_t si = start; si < (uint32_t)cb->stmts.len; si++) {
      const HirStmt s = cb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && s.dst < nplaces && hir_place_overlaps(fn, s.dst, target)) return true;
      if (s.kind == HS_STORAGE_DEAD && s.local == loc) return false;
    }
    if ((cb->term.kind == HT_CALL || cb->term.kind == HT_GOTO) && cb->term.target != cur &&
        cb->term.target < fn->blocks.len) {
      cur = cb->term.target;
      start = 0;
    } else {
      break;
    }
  }
  return false;
}
