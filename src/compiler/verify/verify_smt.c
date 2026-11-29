/* compiler/verify/verify_smt.c: statement execution (all 9 MsStmtKind including bounded while/for unrolling with
 * unwinding assertions, binding-if, destructuring, and nested place updates), function inlining, and SMT driver. */
#include "compiler/verify/verify_smt.h"

#include "base/message.h"

enum { LOOP_UNROLL_BOUND = 16 };

void smt_bind_pattern(SmtEnv *e, const MsPattern *pat, SVal val) {
  if (pat == NULL) return;
  if (pat->kind == MS_P_NAME) {
    smt_bind_local(e, pat->u.name, val);
    return;
  }
  if (pat->kind == MS_P_TYPE && val.valid && val.field_count > 0) {
    for (uint32_t i = 0; i < pat->u.fields.len; i++) {
      const int32_t fi = smt_field_index(e->ctx->program, val.ty, pat->u.fields.ptr[i].name);
      if (fi >= 0 && (uint32_t)fi < val.field_count) {
        smt_bind_pattern(e, pat->u.fields.ptr[i].pattern, val.fields[fi]);
      } else {
        e->incomplete = true;
      }
    }
    return;
  }
  if (pat->kind == MS_P_LIST && val.valid && val.atom.len > 0 &&
      ms_ty_is(&e->ctx->program->types, val.ty, MS_BUILTIN_List)) {
    const MsTy ety = ms_ty_args(&e->ctx->program->types, val.ty)[0];
    for (uint32_t i = 0; i < pat->u.list.len; i++) {
      const SVal el = {.valid = true, .ty = ety,
                       .atom = ms_message_format(e->ctx->arena, "(seq.nth %S %u)", val.atom, i)};
      smt_bind_pattern(e, pat->u.list.ptr[i], el);
    }
    return;
  }
  e->incomplete = true;
}

static void exec_while(SmtEnv *e, const MsStmt *stmt) {
  const MsSpan saved_pc = e->pc;
  const MsSpan saved_broke = e->broke;
  const MsSpan saved_cont = e->cont;
  e->broke = smt_lit("false");
  for (uint32_t iter = 0; iter < LOOP_UNROLL_BOUND; iter++) {
    e->cont = smt_lit("false");
    const SVal cond = smt_eval_expr(e, stmt->u.loop.cond);
    if (!cond.valid || cond.atom.len == 0) { e->incomplete = true; break; }
    const MsSpan enter = smt_and(e, smt_active(e), cond.atom);
    const MsSpan exit_now = smt_and(e, smt_active(e), smt_not(e, cond.atom));
    e->broke = smt_or(e, e->broke, exit_now);
    const size_t saved_locals = e->locals.len;
    e->pc = enter;
    smt_exec_stmts(e, stmt->u.loop.body);
    e->locals.len = saved_locals;
    e->pc = saved_pc;
    if (e->incomplete) break;
  }
  if (!e->incomplete) {
    /* Unwinding check: if the loop can still execute past LOOP_UNROLL_BOUND, fail cleanly instead of proving falsely. */
    e->cont = smt_lit("false");
    const SVal still = smt_eval_expr(e, stmt->u.loop.cond);
    if (still.valid && still.atom.len > 0) {
      const MsSpan exceeds = smt_and(e, smt_active(e), still.atom);
      smt_emit_vc(e, e->ctx->program->modules.ptr[e->module].file, stmt->pos,
                  smt_lit("loop bound (exceeds 16 iterations)"), exceeds, false);
    }
  }
  e->pc = saved_pc;
  e->broke = saved_broke;
  e->cont = saved_cont;
}

static void exec_for(SmtEnv *e, const MsStmt *stmt) {
  const MsExpr *iter = stmt->u.each.iter;
  const MsFacts *facts = &e->ctx->program->modules.ptr[e->module].facts;
  const MsSpan saved_pc = e->pc;
  const MsSpan saved_broke = e->broke;
  const MsSpan saved_cont = e->cont;
  e->broke = smt_lit("false");

  /* Case 1: `for i in start..end` (desugared by parser into `..(start, end)`). */
  if (iter->kind == MS_E_CALL && iter->u.call.callee->kind == MS_E_NAME &&
      (ms_span_is_text(ms_names_span(e->ctx->program->names, iter->u.call.callee->u.sym), "..") ||
       ms_span_is_text(ms_names_span(e->ctx->program->names, iter->u.call.callee->u.sym), "range")) &&
      iter->u.call.args.len == 2) {
    const SVal start = smt_eval_expr(e, iter->u.call.args.ptr[0].value);
    const SVal end = smt_eval_expr(e, iter->u.call.args.ptr[1].value);
    if (!start.valid || !end.valid || start.atom.len == 0 || end.atom.len == 0) {
      e->incomplete = true;
      e->broke = saved_broke; e->cont = saved_cont;
      return;
    }
    for (uint32_t k = 0; k < LOOP_UNROLL_BOUND; k++) {
      e->cont = smt_lit("false");
      const MsSpan cur_i = k == 0 ? start.atom : ms_message_format(e->ctx->arena, "(+ %S %u)", start.atom, k);
      const MsSpan cond = ms_message_format(e->ctx->arena, "(< %S %S)", cur_i, end.atom);
      const MsSpan enter = smt_and(e, smt_active(e), cond);
      e->broke = smt_or(e, e->broke, smt_and(e, smt_active(e), smt_not(e, cond)));
      const size_t saved_locals = e->locals.len;
      e->pc = enter;
      smt_bind_local(e, stmt->u.each.name, (SVal){.valid = true, .ty = start.ty, .atom = cur_i});
      smt_exec_stmts(e, stmt->u.each.body);
      e->locals.len = saved_locals;
      e->pc = saved_pc;
      if (e->incomplete) break;
    }
    if (!e->incomplete) {
      e->cont = smt_lit("false");
      const MsSpan exceeds = smt_and(e, smt_active(e),
                                     ms_message_format(e->ctx->arena, "(< (+ %S %u) %S)", start.atom, (unsigned)LOOP_UNROLL_BOUND, end.atom));
      smt_emit_vc(e, e->ctx->program->modules.ptr[e->module].file, stmt->pos,
                  smt_lit("for-range bound (exceeds 16 iterations)"), exceeds, false);
    }
    e->pc = saved_pc; e->broke = saved_broke; e->cont = saved_cont;
    return;
  }

  /* Case 2: `for item in list`. */
  const MsTy iter_ty = iter->id < facts->node_count ? ms_facts_type(facts, iter->id) : MS_TY_NONE;
  if (iter_ty != MS_TY_NONE && ms_ty_is(&e->ctx->program->types, iter_ty, MS_BUILTIN_List)) {
    const SVal list = smt_eval_expr(e, iter);
    if (!list.valid || list.atom.len == 0) {
      e->incomplete = true;
      e->broke = saved_broke; e->cont = saved_cont;
      return;
    }
    const MsTy ety = ms_ty_args(&e->ctx->program->types, iter_ty)[0];
    for (uint32_t k = 0; k < LOOP_UNROLL_BOUND; k++) {
      e->cont = smt_lit("false");
      const MsSpan cond = ms_message_format(e->ctx->arena, "(< %u (seq.len %S))", k, list.atom);
      const MsSpan enter = smt_and(e, smt_active(e), cond);
      e->broke = smt_or(e, e->broke, smt_and(e, smt_active(e), smt_not(e, cond)));
      const size_t saved_locals = e->locals.len;
      e->pc = enter;
      smt_bind_local(e, stmt->u.each.name,
                     (SVal){.valid = true, .ty = ety, .atom = ms_message_format(e->ctx->arena, "(seq.nth %S %u)", list.atom, k)});
      smt_exec_stmts(e, stmt->u.each.body);
      e->locals.len = saved_locals;
      e->pc = saved_pc;
      if (e->incomplete) break;
    }
    if (!e->incomplete) {
      e->cont = smt_lit("false");
      const MsSpan exceeds = smt_and(e, smt_active(e),
                                     ms_message_format(e->ctx->arena, "(> (seq.len %S) %u)", list.atom, (unsigned)LOOP_UNROLL_BOUND));
      smt_emit_vc(e, e->ctx->program->modules.ptr[e->module].file, stmt->pos,
                  smt_lit("for-list bound (exceeds 16 elements)"), exceeds, false);
    }
    e->pc = saved_pc; e->broke = saved_broke; e->cont = saved_cont;
    return;
  }

  e->incomplete = true;
  e->pc = saved_pc; e->broke = saved_broke; e->cont = saved_cont;
}

static void exec_stmt(SmtEnv *e, const MsStmt *stmt) {
  const MsFacts *facts = &e->ctx->program->modules.ptr[e->module].facts;
  switch ((MsStmtKind)stmt->kind) {
  case MS_S_BIND: {
    if (stmt->u.bind.pattern->kind == MS_P_NAME && stmt->u.bind.value->kind == MS_E_CALL &&
        stmt->u.bind.value->id < facts->node_count) {
      const MsCall *call = ms_facts_call(facts, stmt->u.bind.value->id);
      if (call != NULL && ms_verify_intrinsic(e->ctx->program, &call->callee) == MS_VI_GIVEN) {
        const MsSpan label = ms_names_span(e->ctx->program->names, stmt->u.bind.pattern->u.name);
        smt_bind_local(e, stmt->u.bind.pattern->u.name, sval_fresh(e, ms_facts_type(facts, stmt->u.bind.value->id), label, true, 0));
        break;
      }
    }
    smt_bind_pattern(e, stmt->u.bind.pattern, smt_eval_expr(e, stmt->u.bind.value));
    break;
  }
  case MS_S_ASSIGN: {
    /* parse_bind.c already desugars `x op= e` so `stmt->u.assign.value` IS `x op e`. */
    const SVal rhs = smt_eval_expr(e, stmt->u.assign.value);
    if (!rhs.valid) { e->incomplete = true; break; }
    if (!stmt->u.assign.member_target) {
      Binding *b = smt_find_local(e, stmt->u.assign.name);
      if (b == NULL || !b->val.valid) { e->incomplete = true; break; }
      b->val = sval_ite(e, smt_active(e), rhs, b->val);
    } else if (!smt_update_place(e, stmt->u.assign.target, rhs)) {
      e->incomplete = true;
    }
    break;
  }
  case MS_S_CALL:
    (void)smt_eval_expr(e, stmt->u.expr);
    break;
  case MS_S_RETURN: {
    const MsSpan act = smt_active(e);
    if (stmt->u.expr != NULL) {
      const SVal val = smt_eval_expr(e, stmt->u.expr);
      if (val.valid) {
        e->ret_val = e->has_ret ? sval_ite(e, act, val, e->ret_val) : val;
        e->has_ret = true;
      } else { e->incomplete = true; }
    }
    e->returned = smt_or(e, e->returned, act);
    break;
  }
  case MS_S_BREAK:
    e->broke = smt_or(e, e->broke, smt_active(e));
    break;
  case MS_S_CONTINUE:
    e->cont = smt_or(e, e->cont, smt_active(e));
    break;
  case MS_S_IF: {
    const SVal cond = smt_eval_expr(e, stmt->u.branch.cond);
    const MsSpan saved_pc = e->pc;
    const size_t saved_locals = e->locals.len;
    if (stmt->u.branch.binding != NULL) {
      if (!cond.valid || cond.present.len == 0 || cond.inner == NULL) { e->incomplete = true; break; }
      e->pc = smt_and(e, saved_pc, cond.present);
      smt_bind_pattern(e, stmt->u.branch.binding, *cond.inner);
      smt_exec_stmts(e, stmt->u.branch.body);
      e->locals.len = saved_locals;
      if (stmt->u.branch.else_body.len > 0) {
        e->pc = smt_and(e, saved_pc, smt_not(e, cond.present));
        smt_exec_stmts(e, stmt->u.branch.else_body);
        e->locals.len = saved_locals;
      }
      e->pc = saved_pc;
      break;
    }
    if (!cond.valid || cond.atom.len == 0) { e->incomplete = true; break; }
    e->pc = smt_and(e, saved_pc, cond.atom);
    smt_exec_stmts(e, stmt->u.branch.body);
    e->locals.len = saved_locals;
    if (stmt->u.branch.else_body.len > 0) {
      e->pc = smt_and(e, saved_pc, smt_not(e, cond.atom));
      smt_exec_stmts(e, stmt->u.branch.else_body);
      e->locals.len = saved_locals;
    }
    e->pc = saved_pc;
    break;
  }
  case MS_S_WHILE: exec_while(e, stmt); break;
  case MS_S_FOR: exec_for(e, stmt); break;
  }
}

void smt_exec_stmts(SmtEnv *e, MsStmts stmts) {
  for (uint32_t i = 0; i < stmts.len; i++) exec_stmt(e, stmts.ptr[i]);
}

SVal smt_invoke_inline(SmtEnv *e, uint32_t callee_mod, const MsFunc *fn, SVal *self_io, bool mutating_self,
                       bool check_requires, const SVal *args, uint32_t arg_count, MsTy ret_ty) {
  if (e->call_depth >= 6) { e->incomplete = true; return (SVal){0}; }
  const uint32_t saved_mod = e->module;
  const MsSpan saved_pc = e->pc;
  const MsSpan saved_ret = e->returned;
  const MsSpan saved_broke = e->broke;
  const MsSpan saved_cont = e->cont;
  const SVal saved_ret_val = e->ret_val;
  const MsTy saved_ret_ty = e->ret_ty;
  const bool saved_has_ret = e->has_ret;
  const bool saved_in_verify = e->in_verify;
  const bool saved_check_req = e->check_requires;
  const BindingList saved_locals = e->locals;

  e->module = callee_mod;
  e->pc = smt_lit("true");
  e->returned = smt_lit("false");
  e->broke = smt_lit("false");
  e->cont = smt_lit("false");
  e->ret_val = (SVal){0};
  e->ret_ty = ret_ty;
  e->has_ret = false;
  e->in_verify = false;
  e->check_requires = check_requires;
  e->locals = (BindingList){0};
  e->call_depth++;

  if (self_io != NULL) {
    MsName self_name = MS_NAME_EMPTY;
    if (ms_names_find(e->ctx->program->names, ms_span_of_text("self"), &self_name)) smt_bind_local(e, self_name, *self_io);
  }
  for (uint32_t i = 0; i < fn->params.len && i < arg_count; i++) smt_bind_local(e, fn->params.ptr[i]->name, args[i]);
  smt_exec_stmts(e, fn->body);

  SVal result = e->has_ret ? e->ret_val : (SVal){.valid = true, .ty = ret_ty, .atom = smt_lit("0")};
  if (ms_ty_is(&e->ctx->program->types, ret_ty, MS_BUILTIN_Result)) {
    SVal ok_void = {.valid = true, .ty = ret_ty, .present = smt_lit("true"), .inner = MS_ARENA_NEW(e->ctx->arena, SVal)};
    *ok_void.inner = (SVal){.valid = true, .atom = smt_lit("0")};
    result = e->has_ret ? sval_ite(e, e->returned, e->ret_val, ok_void) : ok_void;
  }
  if (self_io != NULL && mutating_self) {
    MsName self_name = MS_NAME_EMPTY;
    if (ms_names_find(e->ctx->program->names, ms_span_of_text("self"), &self_name)) {
      Binding *sb = smt_find_local(e, self_name);
      if (sb != NULL) *self_io = sb->val;
    }
  }

  binding_list_free(&e->locals);
  e->locals = saved_locals;
  e->module = saved_mod;
  e->pc = saved_pc;
  e->returned = saved_ret;
  e->broke = saved_broke;
  e->cont = saved_cont;
  e->ret_val = saved_ret_val;
  e->ret_ty = saved_ret_ty;
  e->has_ret = saved_has_ret;
  e->in_verify = saved_in_verify;
  e->check_requires = saved_check_req;
  e->call_depth--;
  return result;
}

static void reset_scope(SmtEnv *e, uint32_t module) {
  e->module = module;
  e->locals.len = 0;
  e->models.len = 0;
  e->pc = smt_lit("true");
  e->returned = smt_lit("false");
  e->broke = smt_lit("false");
  e->cont = smt_lit("false");
  e->ret_val = (SVal){0};
  e->ret_ty = MS_TY_NONE;
  e->has_ret = false;
  e->check_requires = false;
  e->incomplete = false;
}

static void encode_verify_block(SmtEnv *e, uint32_t module, const MsDecl *decl) {
  ms_strbuild_append_text(&e->script, "(push 1)\n");
  reset_scope(e, module);
  e->in_verify = true;
  e->verify_name = decl->u.test.name;
  smt_exec_stmts(e, decl->u.test.body);
  const MsSpan vac_label = ms_message_format(e->ctx->arena, "verify \"%S\"", decl->u.test.name);
  smt_emit_vc(e, e->ctx->program->modules.ptr[module].file, decl->pos, vac_label, smt_lit("true"), true);
  ms_strbuild_append_text(&e->script, "(pop 1)\n");
}

static void encode_type_laws(SmtEnv *e, const MsTypeLaw *law) {
  const MsCheckProgram *p = e->ctx->program;
  MsStrBuild ty_name = ms_strbuild_new();
  ms_ty_show(&ty_name, p->names, &p->types, law->ty);
  const MsSpan tname = ms_arena_copy(e->ctx->arena, ms_strbuild_span(&ty_name));
  ms_strbuild_free(&ty_name);

  if (law->invariant != NULL) {
    ms_strbuild_append_text(&e->script, "(push 1)\n");
    reset_scope(e, law->invariant->module);
    SVal s = sval_fresh(e, law->ty, smt_lit("self"), false, 0);
    const MsName inv_file = p->modules.ptr[law->invariant->module].file;
    const MsSpan inv_lbl = ms_message_format(e->ctx->arena, "`%S.invariant()`", tname);
    if (s.valid) {
      const SVal inv = smt_invoke_inline(e, law->invariant->module, &law->invariant->source->func, &s, false, false,
                                         NULL, 0, ms_ty_result(&p->types, law->invariant->ty));
      if (!e->incomplete && inv.valid && inv.atom.len > 0) {
        ms_strbuild_printf(&e->script, "(assert %.*s)\n", (int)inv.atom.len, inv.atom.ptr);
        smt_emit_vc(e, inv_file, law->invariant->source->pos, inv_lbl, smt_lit("true"), true);
      } else { smt_report_unverified(e, inv_file, law->invariant->source->pos, inv_lbl); }
    } else { smt_report_unverified(e, inv_file, law->invariant->source->pos, inv_lbl); }
    ms_strbuild_append_text(&e->script, "(pop 1)\n");
  }

  for (size_t i = 0; i < p->methods.len; i++) {
    const MsMethodEntry *m = &p->methods.ptr[i];
    if (m->module >= p->user_modules || m->source == NULL || !m->source->mutating || m->source->func.external) continue;
    const MsTyRow *recv = ms_ty_row(&p->types, m->receiver);
    if (recv->kind != MS_TY_TYPE || recv->def != law->def) continue;
    ms_strbuild_append_text(&e->script, "(push 1)\n");
    reset_scope(e, m->module);
    const MsName mfile = p->modules.ptr[m->module].file;
    const MsSpan mname = ms_names_span(p->names, m->name);
    const MsSpan m_lbl = ms_message_format(e->ctx->arena, "`%S.%S`", tname, mname);
    SVal self_in = sval_fresh(e, law->ty, smt_lit("self"), true, 0);
    if (!self_in.valid) {
      smt_report_unverified(e, mfile, m->source->pos, m_lbl);
      ms_strbuild_append_text(&e->script, "(pop 1)\n");
      continue;
    }
    if (law->invariant != NULL) {
      SVal tmp = self_in;
      const SVal inv_in = smt_invoke_inline(e, law->invariant->module, &law->invariant->source->func, &tmp, false,
                                            false, NULL, 0, ms_ty_result(&p->types, law->invariant->ty));
      if (inv_in.valid && inv_in.atom.len > 0) ms_strbuild_printf(&e->script, "(assert %.*s)\n", (int)inv_in.atom.len, inv_in.atom.ptr);
    }
    const uint32_t np = m->source->func.params.len;
    SVal *args = MS_ARENA_NEW_ARRAY(e->ctx->arena, SVal, np + 1);
    bool args_ok = true;
    for (uint32_t k = 0; k < np; k++) {
      const MsParam *param = m->source->func.params.ptr[k];
      const MsTy pty = k < ms_ty_param_count(&p->types, m->ty) ? ms_ty_params(&p->types, m->ty)[k].ty : MS_TY_NONE;
      args[k] = sval_fresh(e, pty, ms_names_span(p->names, param->name), true, 0);
      if (!args[k].valid) args_ok = false;
    }
    if (!args_ok) {
      smt_report_unverified(e, mfile, m->source->pos, m_lbl);
      ms_strbuild_append_text(&e->script, "(pop 1)\n");
      continue;
    }
    SVal self_out = self_in;
    (void)smt_invoke_inline(e, m->module, &m->source->func, &self_out, true, false, args, np, ms_ty_result(&p->types, m->ty));
    if (!e->incomplete) {
      if (law->invariant != NULL) {
        SVal tmp = self_out;
        const MsSpan lbl = ms_message_format(e->ctx->arena, "`%S.invariant()` on exit of `%S.%S`", tname, tname, mname);
        const SVal inv_out = smt_invoke_inline(e, law->invariant->module, &law->invariant->source->func, &tmp, false,
                                               false, NULL, 0, ms_ty_result(&p->types, law->invariant->ty));
        if (!e->incomplete && inv_out.valid && inv_out.atom.len > 0) smt_emit_vc(e, mfile, m->source->pos, lbl, smt_not(e, inv_out.atom), false);
        else smt_report_unverified(e, mfile, m->source->pos, lbl);
      }
      if (law->transition != NULL) {
        SVal tmp_in = self_in;
        const MsSpan lbl = ms_message_format(e->ctx->arena, "`%S.transition(next)` on exit of `%S.%S`", tname, tname, mname);
        const SVal trans = smt_invoke_inline(e, law->transition->module, &law->transition->source->func, &tmp_in, false,
                                             false, &self_out, 1, ms_ty_result(&p->types, law->transition->ty));
        if (!e->incomplete && trans.valid && trans.atom.len > 0) smt_emit_vc(e, mfile, m->source->pos, lbl, smt_not(e, trans.atom), false);
        else smt_report_unverified(e, mfile, m->source->pos, lbl);
      }
    } else { smt_report_unverified(e, mfile, m->source->pos, m_lbl); }
    ms_strbuild_append_text(&e->script, "(pop 1)\n");
  }
}

void ms_verify_run_smt(VerifyCtx *ctx) {
  SmtEnv e = {.ctx = ctx, .script = ms_strbuild_new()};
  ms_strbuild_append_text(&e.script, "(set-option :rlimit 2000000)\n");
  for (size_t i = 0; i < ctx->laws.len; i++) encode_type_laws(&e, &ctx->laws.ptr[i]);
  for (uint32_t m = 0; m < ctx->program->user_modules; m++) {
    const MsModule *tree = ctx->program->modules.ptr[m].tree;
    for (uint32_t d = 0; d < tree->ndecls; d++) {
      if (tree->decls[d]->kind == MS_D_TEST && tree->decls[d]->u.test.verify) encode_verify_block(&e, m, tree->decls[d]);
    }
  }
  ms_verify_execute_z3(ctx, ms_strbuild_span(&e.script), e.vcs.ptr, (uint32_t)e.vcs.len);
  ms_strbuild_free(&e.script);
  binding_list_free(&e.locals);
  model_list_free(&e.models);
  vc_list_free(&e.vcs);
}
