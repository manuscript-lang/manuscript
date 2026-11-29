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
  uint32_t method_def;     /* def of the receiver type inside any `fn T.*`, else 0 */
  MsTy result;             /* the enclosing function's result type, or MS_TY_NONE */
  bool *builds_law;        /* set when the function builds a law-bearing value the verifier must prove */
  bool require_allowed;    /* true at top of fn before any non-require stmt, or inside verify */
} RuleWalk;

static MsSpan law_kind(const MsTypeLaw *law) {
  if (law->invariant != NULL && law->transition != NULL) {
    return ms_span_of_text("`invariant` and `transition`");
  }
  return ms_span_of_text(law->invariant != NULL ? "`invariant`" : "`transition`");
}

static bool is_self_name(const RuleWalk *w, const MsExpr *e) {
  return e->kind == MS_E_NAME && ms_span_is_text(ms_names_span(w->ctx->program->names, e->u.sym), "self");
}

/* The receiver of a member or index expression, or NULL for any other expression. */
static const MsExpr *place_left(const MsExpr *e) {
  MsExpr *left = NULL, *index = NULL;
  if (e->kind == MS_E_MEMBER) {
    return e->u.member.left;
  }
  return ms_expr_index(e, &left, &index) ? left : NULL;
}

/* A write to, or a `var` borrow of, `place` changes every value it is a part of. A value whose type has laws changes
 * only through its own `fn var T.*` methods, where the verifier proves the laws on exit, so a change to a strict part
 * of it is allowed only through `self` there (MSV005). Changing a law-bearing value as a whole, through its methods,
 * stays allowed. */
static void check_part_change(RuleWalk *w, const MsExpr *place, MsPos pos) {
  if (w->in_verify) {
    return; /* a `verify` block runs every call it makes on the state it actually has, so it assumes no law */
  }
  const MsFacts *facts = &w->ctx->program->modules.ptr[w->module].facts;
  for (const MsExpr *part = place_left(place); part != NULL; part = place_left(part)) {
    if (part->id >= facts->node_count) {
      return;
    }
    const MsTy ty = ms_facts_type(facts, part->id);
    const MsTypeLaw *law = ms_verify_law_for_ty(w->ctx, ty);
    if (law == NULL || (law->def == w->var_method_def && is_self_name(w, part))) {
      continue;
    }
    MsStrBuild ty_text = ms_strbuild_new();
    ms_ty_show(&ty_text, w->ctx->program->names, &w->ctx->program->types, ty);
    const MsSpan name = ms_strbuild_span(&ty_text);
    ms_verify_add(w->ctx, "MSV005", w->file, pos,
                  ms_message_format(w->ctx->arena,
                                    "cannot change part of a `%S` here because `%S` defines %S; change it through a "
                                    "`fn var %S.*` method, where the verifier proves the laws on exit",
                                    name, name, law_kind(law), name),
                  true);
    ms_strbuild_free(&ty_text);
    return;
  }
}

/* The law-bearing type that `ty` returns: `T`, `T?` or `T!`. */
static const MsTypeLaw *returned_law(const VerifyCtx *ctx, MsTy ty) {
  const MsTyTable *t = &ctx->program->types;
  if (ty == MS_TY_NONE) {
    return NULL;
  }
  if ((ms_ty_is(t, ty, MS_BUILTIN_Optional) || ms_ty_is(t, ty, MS_BUILTIN_Result)) && ms_ty_row(t, ty)->arg_count >= 1) {
    ty = ms_ty_args(t, ty)[0];
  }
  return ms_verify_law_for_ty(ctx, ty);
}

/* A law-bearing value may only be built where the verifier proves its `invariant()`: a `verify` block, a method of its
 * type, or a function that returns it (a constructor function), whose `require(...)` lines become preconditions its
 * callers prove, or check at runtime when they are not verified (MSV010). */
static void check_construction(RuleWalk *w, const MsExpr *expr) {
  const MsFacts *facts = &w->ctx->program->modules.ptr[w->module].facts;
  const MsTypeLaw *law = ms_verify_law_for_ty(w->ctx, ms_facts_type(facts, expr->id));
  if (law == NULL || law->invariant == NULL || w->in_verify) {
    return;
  }
  const MsTypeLaw *returned = returned_law(w->ctx, w->result);
  if (law->def == w->method_def || (returned != NULL && returned->def == law->def)) {
    if (w->builds_law != NULL && law->def != w->var_method_def) {
      *w->builds_law = true;
    }
    return;
  }
  MsStrBuild ty_text = ms_strbuild_new();
  ms_ty_show(&ty_text, w->ctx->program->names, &w->ctx->program->types, law->ty);
  const MsSpan name = ms_strbuild_span(&ty_text);
  ms_verify_add(w->ctx, "MSV010", w->file, expr->pos,
                ms_message_format(w->ctx->arena,
                                  "cannot build a `%S` here because `%S` defines `invariant`; build it in a function "
                                  "that returns `%S`, with `require(...)` lines for what the invariant needs, so the "
                                  "verifier proves every value it returns",
                                  name, name, name),
                true);
  ms_strbuild_free(&ty_text);
}

static bool ty_mentions(const MsTyTable *t, MsTy ty, MsTy part, uint32_t depth) {
  if (ty == part) {
    return true;
  }
  if (ty == MS_TY_NONE || depth > 8) {
    return false;
  }
  const uint32_t n = ms_ty_row(t, ty)->arg_count;
  for (uint32_t i = 0; i < n; i++) {
    if (ty_mentions(t, ms_ty_args(t, ty)[i], part, depth + 1)) {
      return true;
    }
  }
  return false;
}

/* A `Data`-bounded generic that returns its type argument builds values by reflection, not through a constructor, so
 * it cannot build a value whose type has an invariant (MSV010): decode a plain type, then call the constructor
 * function. */
static void check_reflective_build(RuleWalk *w, const MsExpr *expr, const MsCall *call) {
  const MsCheckProgram *p = w->ctx->program;
  if (call->type_arg_count == 0 || call->callee.kind != MS_REF_FUNCTION) {
    return;
  }
  const MsSymbol *callee = NULL;
  for (size_t i = 1; i < p->symbols.len && callee == NULL; i++) {
    const MsSymbol *sym = &p->symbols.ptr[i];
    if (sym->module == call->callee.decl.module && sym->decl != NULL && sym->decl->id == call->callee.decl.node) {
      callee = sym;
    }
  }
  const MsFacts *facts = &p->modules.ptr[w->module].facts;
  for (uint32_t i = 0; callee != NULL && i < call->type_arg_count && i < callee->var_count; i++) {
    const MsTypeLaw *law = ms_verify_law_for_ty(w->ctx, call->type_args[i]);
    if (law == NULL || law->invariant == NULL ||
        !ty_mentions(&p->types, ms_facts_type(facts, expr->id), call->type_args[i], 0)) {
      continue;
    }
    const MsTyVariable *var = ms_ty_variable(&w->ctx->program->types, p->symbol_vars.ptr[callee->var_at + i]);
    for (size_t b = 0; var != NULL && b < var->bounds.len; b++) {
      if (!ms_ty_is(&p->types, var->bounds.ptr[b], MS_BUILTIN_Data)) {
        continue;
      }
      MsStrBuild ty_text = ms_strbuild_new();
      ms_ty_show(&ty_text, p->names, &p->types, law->ty);
      const MsSpan name = ms_strbuild_span(&ty_text);
      ms_verify_add(w->ctx, "MSV010", w->file, expr->pos,
                    ms_message_format(w->ctx->arena,
                                      "cannot decode a `%S` directly because `%S` defines `invariant`; decode a plain "
                                      "type, then build `%S` with a function that returns it",
                                      name, name, name),
                    true);
      ms_strbuild_free(&ty_text);
      return;
    }
  }
}

/* The written expression the call passes as its argument `node`, or NULL. */
static const MsExpr *call_arg_expr(const MsExpr *call, MsNode node) {
  const MsExpr *callee = call->u.call.callee;
  if (callee != NULL && callee->kind == MS_E_MEMBER && callee->u.member.left != NULL &&
      callee->u.member.left->id == node) {
    return callee->u.member.left;
  }
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *value = call->u.call.args.ptr[i].value;
    if (value != NULL && value->id == node) {
      return value;
    }
  }
  return NULL;
}

/* A `var` argument is a place the callee changes: check it like an assignment target. */
static void check_var_arguments(RuleWalk *w, const MsExpr *expr, const MsCall *call) {
  for (uint32_t i = 0; i < call->arg_count; i++) {
    const MsCallArg *arg = &call->args[i];
    if (arg->source != MS_ARG_WRITTEN || (arg->flags & MS_PARAM_VAR) == 0 || arg->node.module != w->module) {
      continue;
    }
    const MsExpr *place = call_arg_expr(expr, arg->node.node);
    if (place != NULL) {
      check_part_change(w, place, place->pos);
    }
  }
}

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
  if (call->constructor && call->callee.kind == MS_REF_TYPE) {
    check_construction(w, expr);
  }
  check_var_arguments(w, expr, call);
  check_reflective_build(w, expr, call);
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
  if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.member_target && stmt->u.assign.target != NULL) {
    check_part_change(w, stmt->u.assign.target, stmt->pos);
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

/* The declared result type of free function `decl`, or MS_TY_NONE. */
static MsTy fn_result(const VerifyCtx *ctx, uint32_t module, const MsDecl *decl) {
  const MsCheckProgram *p = ctx->program;
  for (size_t i = 0; i < p->symbols.len; i++) {
    const MsSymbol *sym = &p->symbols.ptr[i];
    if (sym->decl == decl && sym->module == module && sym->ty != MS_TY_NONE) {
      return ms_ty_result(&p->types, sym->ty);
    }
  }
  return MS_TY_NONE;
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
        bool builds = false;
        RuleWalk w = {.ctx = ctx, .module = m, .file = mod->file, .result = fn_result(ctx, m, decl), .builds_law = &builds};
        walk_body_rules(&w, decl->u.fn.body);
        if (builds) {
          ms_verify_node_list_push(&ctx->builders, (MsNodeRef){.module = m, .node = decl->id});
        }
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
          const uint32_t recv_def = recv != NULL && recv->kind == MS_TY_TYPE ? recv->def : 0;
          bool builds = false;
          RuleWalk w = {.ctx = ctx,
                        .module = m,
                        .file = mod->file,
                        .in_law = is_law,
                        .law_node = method->id,
                        .var_method_def = method->mutating ? recv_def : 0,
                        .method_def = recv_def,
                        .result = entry != NULL ? ms_ty_result(&ctx->program->types, entry->ty) : MS_TY_NONE,
                        .builds_law = &builds};
          walk_body_rules(&w, method->func.body);
          if (builds) {
            ms_verify_node_list_push(&ctx->builders, (MsNodeRef){.module = m, .node = method->id});
          }
        }
      }
    }
  }
}
