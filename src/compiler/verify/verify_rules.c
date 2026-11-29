/* compiler/verify/verify_rules.c: structural, purity, and encapsulation rules for static verification. */
#include "compiler/verify/verify_internal.h"

#include "base/message.h"
#include "compiler/syntax/walk.h"

MsVerifyIntrinsic ms_verify_intrinsic(const MsCheckProgram *program, const MsRef *callee) {
  if (callee == NULL || callee->kind != MS_REF_FUNCTION || callee->decl.module >= program->modules.len) {
    return MS_VI_NONE;
  }
  const MsModuleInfo *mod = &program->modules.ptr[callee->decl.module];
  const MsSpan file = ms_names_span(program->names, mod->id != MS_NAME_EMPTY ? mod->id : mod->file);
  if (!ms_span_is_text(file, "@std/test/verify.ms")) {
    return MS_VI_NONE;
  }
  for (uint32_t i = 0; i < mod->tree->ndecls; i++) {
    const MsDecl *d = mod->tree->decls[i];
    if (d->kind == MS_D_FN && d->id == callee->decl.node) {
      const MsSpan name = ms_names_span(program->names, d->u.fn.name);
      if (ms_span_is_text(name, "given")) return MS_VI_GIVEN;
      if (ms_span_is_text(name, "require")) return MS_VI_REQUIRE;
      if (ms_span_is_text(name, "prove")) return MS_VI_PROVE;
      return MS_VI_NONE;
    }
  }
  return MS_VI_NONE;
}

const MsTypeLaw *ms_verify_law_for_def(const VerifyCtx *ctx, uint32_t def) {
  if (def == 0) {
    return NULL;
  }
  for (size_t i = 0; i < ctx->laws.len; i++) {
    if (ctx->laws.ptr[i].def == def) {
      return &ctx->laws.ptr[i];
    }
  }
  return NULL;
}

const MsTypeLaw *ms_verify_law_for_ty(const VerifyCtx *ctx, MsTy ty) {
  if (ty == MS_TY_NONE) {
    return NULL;
  }
  const MsTyRow *row = ms_ty_row(&ctx->program->types, ty);
  return row->kind == MS_TY_TYPE ? ms_verify_law_for_def(ctx, row->def) : NULL;
}

bool ms_verify_is_symbolic_ty(const MsCheckProgram *program, MsTy ty, uint32_t depth) {
  if (ty == MS_TY_NONE || depth > 8) {
    return false;
  }
  const MsTyTable *t = &program->types;
  const MsTyRow *row = ms_ty_row(t, ty);
  if (ms_builtin_is_int((MsBuiltin)row->builtin) || row->builtin == MS_BUILTIN_Bool ||
      row->builtin == MS_BUILTIN_String || row->builtin == MS_BUILTIN_Float ||
      row->builtin == MS_BUILTIN_Float32 || row->builtin == MS_BUILTIN_Float64) {
    return true;
  }
  if ((row->builtin == MS_BUILTIN_Optional || row->builtin == MS_BUILTIN_List ||
       row->builtin == MS_BUILTIN_Set) &&
      row->arg_count == 1) {
    return ms_verify_is_symbolic_ty(program, ms_ty_args(t, ty)[0], depth + 1);
  }
  if (row->builtin == MS_BUILTIN_Map && row->arg_count == 2) {
    return ms_verify_is_symbolic_ty(program, ms_ty_args(t, ty)[0], depth + 1) &&
           ms_verify_is_symbolic_ty(program, ms_ty_args(t, ty)[1], depth + 1);
  }
  if (row->builtin == MS_BUILTIN_Result && row->arg_count == 2) {
    return ms_verify_is_symbolic_ty(program, ms_ty_args(t, ty)[0], depth + 1);
  }
  if (row->kind == MS_TY_ALTERNATIVE && row->def != 0) {
    const MsDef *def = ms_defs_get(&program->defs, row->def);
    for (size_t i = 0; i < def->cases.len; i++) {
      if (def->cases.ptr[i].fields.len > 0) {
        return false;
      }
    }
    return true;
  }
  if (row->kind == MS_TY_TYPE && row->def != 0) {
    const MsDef *def = ms_defs_get(&program->defs, row->def);
    for (size_t i = 0; i < def->fields.len; i++) {
      if (!ms_verify_is_symbolic_ty(program, def->fields.ptr[i].ty, depth + 1)) {
        return false;
      }
    }
    return true;
  }
  return false;
}

static MsTypeLaw *ensure_law(VerifyCtx *ctx, uint32_t def, MsTy ty) {
  for (size_t i = 0; i < ctx->laws.len; i++) {
    if (ctx->laws.ptr[i].def == def) {
      return &ctx->laws.ptr[i];
    }
  }
  ms_type_law_list_push(&ctx->laws, (MsTypeLaw){.def = def, .ty = ty});
  return &ctx->laws.ptr[ctx->laws.len - 1];
}

/* Discovers `fn T.invariant() Bool` and `fn T.transition(next T) Bool` methods in user modules. */
static void collect_type_laws(VerifyCtx *ctx) {
  const MsCheckProgram *p = ctx->program;
  for (size_t i = 0; i < p->methods.len; i++) {
    const MsMethodEntry *m = &p->methods.ptr[i];
    if (m->module >= p->user_modules || m->source == NULL || m->source->func.external) {
      continue;
    }
    const MsTyRow *recv = ms_ty_row(&p->types, m->receiver);
    if (recv->kind != MS_TY_TYPE || recv->def == 0) {
      continue;
    }
    const MsFunc *fn = &m->source->func;
    if (m->source->mutating || m->source->consuming || m->source->holding) {
      continue;
    }
    if (!ms_ty_is(&p->types, ms_ty_result(&p->types, m->ty), MS_BUILTIN_Bool)) {
      continue;
    }
    const MsSpan name = ms_names_span(p->names, m->name);
    if (ms_span_is_text(name, "invariant") && fn->params.len == 0) {
      ensure_law(ctx, recv->def, m->receiver)->invariant = m;
      ctx->has_work = true;
    } else if (ms_span_is_text(name, "transition") && fn->params.len == 1 && !fn->params.ptr[0]->is_mutable &&
               !fn->params.ptr[0]->moving && ms_ty_param_count(&p->types, m->ty) == 1 &&
               ms_ty_params(&p->types, m->ty)[0].ty == m->receiver) {
      ensure_law(ctx, recv->def, m->receiver)->transition = m;
      ctx->has_work = true;
    }
  }
}

typedef struct RuleWalk {
  VerifyCtx *ctx;
  uint32_t module;
  MsName file;
  bool in_verify;
  bool in_law;
  uint32_t law_node;
  uint32_t var_method_def; /* def of T when inside `fn var T.*`, else 0 */
  bool require_allowed;    /* true at top of fn before any non-require stmt, or inside verify */
} RuleWalk;

static void check_pure_call(RuleWalk *w, const MsCall *call, MsPos pos, const char *where) {
  if (call->constructor) {
    return;
  }
  const MsVerifyIntrinsic vi = ms_verify_intrinsic(w->ctx->program, &call->callee);
  if (vi != MS_VI_NONE) {
    return;
  }
  if (call->callee.kind == MS_REF_OPERATION || call->callee.kind == MS_REF_LOCAL ||
      call->callee.kind == MS_REF_PARAM || call->callee.kind == MS_REF_NONE) {
    ms_verify_add(w->ctx, "MSV004", w->file, pos,
                  ms_message_format(w->ctx->arena,
                                    "%s cannot call a dynamic interface method or function value; use a pure "
                                    "function or generic bound instead",
                                    where),
                  true);
    return;
  }
  if (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD) {
    return;
  }
  if (w->in_law && call->callee.decl.module == w->module && call->callee.decl.node == w->law_node) {
    ms_verify_add(w->ctx, "MSV004", w->file, pos,
                  ms_message_format(w->ctx->arena,
                                    "%s cannot call itself recursively; invariants and transitions must terminate",
                                    where),
                  true);
    return;
  }
  const uint32_t idx = ms_reach_find(w->ctx->reach, call->callee.decl.module, call->callee.decl.node);
  if (idx != UINT32_MAX) {
    const MsPurity pur = w->ctx->reach->purity[idx];
    const bool user_callee = ms_check_is_user_module(w->ctx->program, call->callee.decl.module);
    if (pur == MS_PURITY_EFFECTFUL || (pur == MS_PURITY_AMBIENT_PURE && user_callee)) {
      const char *reason =
          pur == MS_PURITY_EFFECTFUL ? "reaches host or custom effects" : "invokes a capability interface or function value";
      ms_verify_add(w->ctx, "MSV004", w->file, pos,
                    ms_message_format(w->ctx->arena, "%s must be pure, but this call %s; remove the impure call",
                                      where, reason),
                    true);
    }
  }
}

static void walk_expr_rules(void *context, const MsExpr *expr) {
  RuleWalk *w = context;
  const MsFacts *facts = &w->ctx->program->modules.ptr[w->module].facts;
  if (expr->id >= facts->node_count || expr->kind != MS_E_CALL) {
    return;
  }
  const MsCall *call = ms_facts_call(facts, expr->id);
  if (call == NULL) {
    return;
  }
  const MsVerifyIntrinsic vi = ms_verify_intrinsic(w->ctx->program, &call->callee);
  if (vi == MS_VI_GIVEN) {
    w->ctx->has_work = true;
    if (!w->in_verify) {
      ms_verify_add(w->ctx, "MSV001", w->file, expr->pos,
                    ms_span_of_text("`given[T]()` is only valid inside a `verify` block; move it into `verify \"...\" { ... }`"),
                    true);
    } else if (call->type_arg_count == 1 && !ms_verify_is_symbolic_ty(w->ctx->program, call->type_args[0], 0)) {
      MsStrBuild ty_text = ms_strbuild_new();
      ms_ty_show(&ty_text, w->ctx->program->names, &w->ctx->program->types, call->type_args[0]);
      ms_verify_add(w->ctx, "MSV006", w->file, expr->pos,
                    ms_message_format(w->ctx->arena,
                                      "`given[%S]()` cannot synthesize non-data type `%S`; use Int, Bool, String, "
                                      "plain enums, Optionals, Results, or data structs",
                                      ms_strbuild_span(&ty_text), ms_strbuild_span(&ty_text)),
                    true);
      ms_strbuild_free(&ty_text);
    }
    return;
  }
  if (vi == MS_VI_PROVE) {
    w->ctx->has_work = true;
    if (!w->in_verify) {
      ms_verify_add(w->ctx, "MSV002", w->file, expr->pos,
                    ms_span_of_text("`prove(...)` is only valid inside a `verify` block; move it into `verify \"...\" { ... }`"),
                    true);
    }
    return;
  }
  if (vi == MS_VI_REQUIRE) {
    w->ctx->has_work = true;
    if (!w->in_verify && !w->require_allowed) {
      ms_verify_add(w->ctx, "MSV003", w->file, expr->pos,
                    ms_span_of_text("`require(...)` in a function must appear at the top as a precondition before "
                                    "other statements; move it to the top of the function or into a `verify` block"),
                    true);
    }
    return;
  }
  if (w->in_verify) {
    check_pure_call(w, call, expr->pos, "a `verify` block");
  } else if (w->in_law) {
    check_pure_call(w, call, expr->pos, "an `invariant` or `transition` method");
  }
}

static bool is_require_stmt(const VerifyCtx *ctx, uint32_t module, const MsStmt *stmt) {
  if (stmt->kind != MS_S_CALL || stmt->u.expr == NULL || stmt->u.expr->kind != MS_E_CALL) {
    return false;
  }
  const MsFacts *facts = &ctx->program->modules.ptr[module].facts;
  if (stmt->u.expr->id >= facts->node_count) {
    return false;
  }
  const MsCall *call = ms_facts_call(facts, stmt->u.expr->id);
  return call != NULL && ms_verify_intrinsic(ctx->program, &call->callee) == MS_VI_REQUIRE;
}

static void walk_stmt_rules(void *context, const MsStmt *stmt) {
  RuleWalk *w = context;
  const MsFacts *facts = &w->ctx->program->modules.ptr[w->module].facts;
  if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.member_target && stmt->u.assign.target != NULL &&
      stmt->u.assign.target->kind == MS_E_MEMBER && stmt->u.assign.target->u.member.left != NULL) {
    const MsExpr *recv = stmt->u.assign.target->u.member.left;
    if (recv->id < facts->node_count) {
      const MsTy recv_ty = ms_facts_type(facts, recv->id);
      const MsTypeLaw *law = ms_verify_law_for_ty(w->ctx, recv_ty);
      const bool is_self = recv->kind == MS_E_NAME &&
                           ms_span_is_text(ms_names_span(w->ctx->program->names, recv->u.sym), "self");
      if (law != NULL && law->transition != NULL && (law->def != w->var_method_def || !is_self)) {
        MsStrBuild ty_text = ms_strbuild_new();
        ms_ty_show(&ty_text, w->ctx->program->names, &w->ctx->program->types, recv_ty);
        ms_verify_add(w->ctx, "MSV005", w->file, stmt->pos,
                      ms_message_format(w->ctx->arena,
                                        "cannot assign a field of `%S` directly because `%S` defines `transition`; "
                                        "mutate it through a `fn var %S.*` method instead",
                                        ms_strbuild_span(&ty_text), ms_strbuild_span(&ty_text),
                                        ms_strbuild_span(&ty_text)),
                      true);
        ms_strbuild_free(&ty_text);
      }
    }
  }
}

static void walk_body_rules(RuleWalk *w, MsStmts body) {
  const MsVisitor visitor = {.ctx = w, .expr = walk_expr_rules, .stmt = walk_stmt_rules};
  bool top = !w->in_verify;
  for (uint32_t i = 0; i < body.len; i++) {
    const MsStmt *s = body.ptr[i];
    if (top && !is_require_stmt(w->ctx, w->module, s)) {
      top = false;
    }
    w->require_allowed = w->in_verify || top;
    ms_walk_stmt(&visitor, s);
  }
}

void ms_verify_check_rules(VerifyCtx *ctx) {
  collect_type_laws(ctx);
  for (uint32_t m = 0; m < ctx->program->user_modules; m++) {
    const MsModuleInfo *mod = &ctx->program->modules.ptr[m];
    const MsModule *tree = mod->tree;
    for (uint32_t d = 0; d < tree->ndecls; d++) {
      const MsDecl *decl = tree->decls[d];
      if (decl->kind == MS_D_TEST && decl->u.test.verify) {
        ctx->has_work = true;
        RuleWalk w = {.ctx = ctx, .module = m, .file = mod->file, .in_verify = true, .require_allowed = true};
        walk_body_rules(&w, decl->u.test.body);
      } else if (decl->kind == MS_D_FN && !decl->u.fn.external) {
        RuleWalk w = {.ctx = ctx, .module = m, .file = mod->file};
        walk_body_rules(&w, decl->u.fn.body);
      } else if (decl->kind == MS_D_IMPL) {
        for (uint32_t k = 0; k < decl->u.impl.methods.len; k++) {
          const MsMethod *method = decl->u.impl.methods.ptr[k];
          if (method->func.external) {
            continue;
          }
          const MsMethodEntry *entry = ms_check_method_at(ctx->program, m, method->id);
          const MsTyRow *recv = entry != NULL ? ms_ty_row(&ctx->program->types, entry->receiver) : NULL;
          const MsTypeLaw *law = recv != NULL && recv->kind == MS_TY_TYPE ? ms_verify_law_for_def(ctx, recv->def) : NULL;
          const bool is_law = law != NULL && (law->invariant == entry || law->transition == entry);
          RuleWalk w = {.ctx = ctx,
                        .module = m,
                        .file = mod->file,
                        .in_law = is_law,
                        .law_node = method->id,
                        .var_method_def = (method->mutating && recv != NULL && recv->kind == MS_TY_TYPE) ? recv->def : 0};
          walk_body_rules(&w, method->func.body);
        }
      }
    }
  }
}
