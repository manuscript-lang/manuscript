/* compiler/hir/hir_own_inst.c: generic resource-move checks, closure resource duplication checks, and shared ownership queries. */
#include "compiler/hir/hir_internal.h"
#include "base/alloc.h"
#include "compiler/check/methods.h"
#include "compiler/check/properties.h"

bool hir_call_is_clone(const MsCheckProgram *prog, const MsExpr *expr) {
  return expr != NULL && expr->kind == MS_E_CALL && expr->u.call.callee != NULL &&
         expr->u.call.callee->kind == MS_E_MEMBER &&
         ms_span_is_text(ms_names_span(prog->names, expr->u.call.callee->u.member.name), "clone");
}

void hir_check_fn_param_escape(MsCheckProgram *prog, const HirFunc *fn, HirLocal loc, MsPos pos, const char *how,
                               const char *tail, bool *reported) {
  if (loc >= fn->nparams || fn->locals.ptr[loc].ty == MS_TY_NONE ||
      ms_ty_kind(&prog->types, fn->locals.ptr[loc].ty) != MS_TY_FUNCTION ||
      (fn->locals.ptr[loc].flags & HIR_LF_MOVE) != 0 || reported[loc]) {
    return;
  }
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
  } else if (fallback_anon) {
    hir_reportf(prog, fn->module, pos, MS_CHECK_TYPE, "cannot bind `var` to an immutable borrow; declare the owner as `var`");
  }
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
    const MsDef *def = row->def != 0 ? ms_defs_get(&prog->defs, row->def) : NULL;
    if (def != NULL && def->symbol != 0 && prog->symbols.ptr[def->symbol].decl != NULL &&
        prog->symbols.ptr[def->symbol].decl->kind == MS_D_INTERFACE) {
      decl = prog->symbols.ptr[def->symbol].decl;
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

static bool op_moves_param_res(MsCheckProgram *prog, const HirFunc *root_fn, const HirFunc *fn, const HirLocal *bfrom,
                               HirOperand op, bool owned_sink, const MsTy *vars, const MsTy *args, uint32_t count,
                               MsPos pos, MsPos *at, MsName *who) {
  if ((!owned_sink && op.mode != HIR_MOVE) || op.place >= fn->places.len) return false;
  const HirLocal src = bfrom[fn->places.ptr[op.place].root];
  if (src == HIR_NO_LOCAL) return false;
  const MsTy pt = ms_ty_subst(&prog->types, fn->places.ptr[op.place].ty, vars, args, count);
  if (pt == MS_TY_NONE || ms_ty_is(&prog->types, pt, MS_BUILTIN_Ref) || ms_check_look_record(prog, pt) ||
      !ms_check_holds_resource(prog, pt)) {
    return false;
  }
  *at = pos;
  *who = root_fn->locals.ptr[src].name;
  return true;
}

static uint64_t call_borrow_arg_mask(MsCheckProgram *prog, const MsCall *call, const HirFunc *fn, const HirTerm *t) {
  uint64_t cm = 0;
  if (call == NULL || t->dst >= fn->places.len || hir_call_is_clone(prog, t->expr)) return 0;
  const MsTy dty = fn->places.ptr[t->dst].ty;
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

static bool func_moves_bfrom(MsCheckProgram *prog, const HirProgram *hir, const HirFunc *root_fn, const HirFunc *fn,
                             HirLocal *bfrom, bool ret_borrowed, const MsTy *vars, const MsTy *args, uint32_t count,
                             MsPos *at, MsName *who) {
  const uint32_t nl = (uint32_t)fn->locals.len, np = (uint32_t)fn->places.len;
  const MsFacts *facts = &prog->modules.ptr[fn->module].facts;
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
        const HirLocal dr = fn->places.ptr[s.dst].root, src = bfrom[fn->places.ptr[s.rvalue.a.place].root];
        if (src != HIR_NO_LOCAL && bfrom[dr] == HIR_NO_LOCAL) { bfrom[dr] = src; chg = true; }
      }
      const HirTerm t = bb->term;
      if (t.kind == HT_CALL && t.dst < np) {
        const MsCall *call = ms_facts_call(facts, t.ast);
        const uint64_t cm = call_borrow_arg_mask(prog, call, fn, &t);
        const HirLocal dr = fn->places.ptr[t.dst].root;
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
        bool any_cap = false;
        for (size_t ci = 0; !bad && ci < ch->captures.len; ci++) {
          const HirLocal ol = ch->captures.ptr[ci].outer_local;
          if (ol >= nl || bfrom[ol] == HIR_NO_LOCAL) continue;
          any_cap = true;
          if (!ch_esc && !ch->captures.ptr[ci].moves) continue;
          const MsTy pt = ms_ty_subst(&prog->types, fn->locals.ptr[ol].ty, vars, args, count);
          if (pt != MS_TY_NONE && ms_check_holds_resource(prog, pt)) {
            *at = s.pos;
            *who = root_fn->locals.ptr[bfrom[ol]].name;
            bad = true;
          }
        }
        if (!bad && !ch_esc && any_cap) {
          const uint32_t cnl = (uint32_t)ch->locals.len;
          HirLocal *cbfrom = ms_alloc(((size_t)cnl + 1) * sizeof *cbfrom);
          for (uint32_t i = 0; i <= cnl; i++) cbfrom[i] = HIR_NO_LOCAL;
          for (size_t ci = 0; ci < ch->captures.len; ci++) {
            const HirLocal ol = ch->captures.ptr[ci].outer_local, il = ch->captures.ptr[ci].inner_local;
            if (ol < nl && il < cnl && bfrom[ol] != HIR_NO_LOCAL) cbfrom[il] = bfrom[ol];
          }
          bad = func_moves_bfrom(prog, hir, root_fn, ch, cbfrom, false, vars, args, count, at, who);
          ms_free(cbfrom);
        }
        continue;
      }
      if (s.rvalue.kind == HRV_MAKE_LIST || s.rvalue.kind == HRV_MAKE_MAP) {
        const HirOperand mops[2] = {s.rvalue.a, s.rvalue.b};
        const HirOperand *ops = s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag ? mops : s.rvalue.args;
        const uint32_t nops = ops == mops ? 2u : s.rvalue.nargs;
        for (uint32_t k = 0; !bad && k < nops; k++) {
          bad = op_moves_param_res(prog, root_fn, fn, bfrom, ops[k], true, vars, args, count, s.pos, at, who);
        }
      } else if ((s.rvalue.kind == HRV_USE || s.rvalue.kind == HRV_CONVERT) && assign_is_owned_sink(prog, fn, s.dst)) {
        bad = op_moves_param_res(prog, root_fn, fn, bfrom, s.rvalue.a, true, vars, args, count, s.pos, at, who);
      } else if (s.rvalue.kind == HRV_ITER_INIT) {
        bad = op_moves_param_res(prog, root_fn, fn, bfrom, s.rvalue.a, false, vars, args, count, s.pos, at, who);
      }
    }
    const HirTerm t = bb->term;
    if (!bad && t.kind == HT_RETURN && !ret_borrowed && t.value.place < np && t.value.ast != 0) {
      const HirLocal src = bfrom[fn->places.ptr[t.value.place].root];
      if (src != HIR_NO_LOCAL) {
        const MsTy pt = ms_ty_subst(&prog->types, fn->places.ptr[t.value.place].ty, vars, args, count);
        if (pt != MS_TY_NONE && !ms_ty_is(&prog->types, pt, MS_BUILTIN_Ref) && !ms_check_look_record(prog, pt) &&
            (hir_ty_needs_drop(prog, pt) || ms_check_holds_resource(prog, pt))) {
          *at = t.pos;
          *who = root_fn->locals.ptr[src].name;
          bad = true;
        }
      }
    } else if (!bad && t.kind == HT_CALL) {
      const MsCall *call = ms_facts_call(facts, t.ast);
      const bool own_ctor =
          call != NULL && call->constructor && (t.dst >= np || !ms_check_look_record(prog, fn->places.ptr[t.dst].ty));
      for (uint32_t k = 0; !bad && k < t.nargs; k++) {
        const uint32_t pi = hir_call_param_index(call, t.args[k], k);
        const bool own_arg =
            own_ctor || (call != NULL && pi < call->arg_count && (call->args[pi].flags & MS_PARAM_MOVE) != 0);
        bad = op_moves_param_res(prog, root_fn, fn, bfrom, t.args[k], own_arg, vars, args, count, t.pos, at, who);
      }
    }
  }
  return bad;
}

bool hir_moves_instance(MsCheckProgram *prog, uint32_t module, MsNode node, const MsFunc *func, const MsTy *vars,
                        const MsTy *args, uint32_t count, MsPos *at, MsName *who) {
  (void)func;
  HirProgram *hir = ms_hir_attach(prog);
  const HirFunc *fn = ms_hir_find_func(hir, module, node);
  if (fn == NULL) return false;
  const uint32_t nl = (uint32_t)fn->locals.len;
  HirLocal *bfrom = ms_alloc(((size_t)nl + 1) * sizeof *bfrom);
  for (uint32_t i = 0; i <= nl; i++) bfrom[i] = HIR_NO_LOCAL;
  for (uint32_t p = 0; p < fn->nparams; p++) {
    if ((fn->locals.ptr[p].flags & (HIR_LF_MOVE | HIR_LF_VAR)) == 0) bfrom[p] = p;
  }
  const bool ret_borrowed = hir_result_is_borrowed(prog, module, node);
  const bool bad = func_moves_bfrom(prog, hir, fn, fn, bfrom, ret_borrowed, vars, args, count, at, who);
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
          if (ol >= nl || !ch->captures.ptr[ci].moves) continue;
          const MsTy oty = fn->locals.ptr[ol].ty;
          if (oty != MS_TY_NONE && ms_check_holds_resource(prog, oty) &&
              !ms_check_property(prog, oty, MS_PROPERTY_CLONABLE)) {
            res_fn[dr] = any = true;
            break;
          }
        }
      } else if (s.rvalue.kind == HRV_REF && s.rvalue.a.place < np && s.rvalue.ref_id != 0 &&
                 ms_facts_use(facts, s.rvalue.ref_id) == MS_USE_MOVE && s.rvalue.a.mode == HIR_MOVE) {
        const MsTy sty = fn->places.ptr[s.rvalue.a.place].ty;
        if (sty != MS_TY_NONE && ms_check_holds_resource(prog, sty) &&
            !ms_check_property(prog, sty, MS_PROPERTY_CLONABLE)) {
          res_fn[dr] = any = true;
        }
      }
    }
  }
  if (!any) { ms_free(res_fn); return; }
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
      } else if ((s.rvalue.kind == HRV_USE || s.rvalue.kind == HRV_CONVERT) && assign_is_owned_sink(prog, fn, s.dst)) {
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
      if (hir_call_is_clone(prog, t.expr) && t.nargs > 0 && t.args[0].place < np &&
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
