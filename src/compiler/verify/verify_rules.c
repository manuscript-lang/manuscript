/* compiler/verify/verify_rules.c: structural, signature, purity, and law-encapsulation rules
 * (`MSV001`..`MSV006`, `MSV010`) for Manuscript Lean 4 formal verification. */
#include "compiler/verify/verify_internal.h"

#include "base/list.h"
#include "base/message.h"
#include "compiler/check/properties.h"
#include "compiler/syntax/walk.h"

typedef struct TypeLaw {
  uint32_t def;
  MsTy ty;
  bool has_invariant;
  bool has_transition;
} TypeLaw;

MS_LIST_DEFINE(TypeLawList, type_law_list, TypeLaw)
MS_LIST_DEFINE(VerifyFindingList, verify_finding_list, MsVerifyFinding)

typedef struct RulesCtx {
  MsCheckProgram *program;
  MsArena *arena;
  TypeLawList laws;
  VerifyFindingList findings;
} RulesCtx;

static void add_finding(RulesCtx *ctx, const char *code, uint32_t module_index, MsPos pos, MsSpan msg) {
  const MsSpan file = module_index < ctx->program->modules.len
                          ? ms_names_span(ctx->program->names, ctx->program->modules.ptr[module_index].file)
                          : (MsSpan){0};
  verify_finding_list_push(&ctx->findings, (MsVerifyFinding){
                                               .code = code,
                                               .file = file,
                                               .pos = pos,
                                               .message = ms_arena_copy(ctx->arena, msg),
                                               .is_error = true,
                                           });
}

MsVerifyIntrinsic ms_verify_intrinsic(const MsCheckProgram *program, const MsRef *callee) {
  if (callee == NULL || callee->kind != MS_REF_FUNCTION || callee->decl.module >= program->modules.len) {
    return MS_VI_NONE;
  }
  const MsModuleInfo *mod = &program->modules.ptr[callee->decl.module];
  const MsSpan file = ms_names_span(program->names, mod->id != MS_NAME_EMPTY ? mod->id : mod->file);
  if (!ms_span_is_text(file, "@std/test/verify.ms")) return MS_VI_NONE;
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

static TypeLaw *find_law(RulesCtx *ctx, uint32_t def) {
  if (def == 0) return NULL;
  for (size_t i = 0; i < ctx->laws.len; i++) {
    if (ctx->laws.ptr[i].def == def) return &ctx->laws.ptr[i];
  }
  return NULL;
}

static TypeLaw *law_for_ty(RulesCtx *ctx, MsTy ty) {
  if (ty == MS_TY_NONE) return NULL;
  const MsTyRow *row = ms_ty_row(&ctx->program->types, ms_ty_unref(&ctx->program->types, ty));
  return row->kind == MS_TY_TYPE ? find_law(ctx, row->def) : NULL;
}

static TypeLaw *ensure_law(RulesCtx *ctx, uint32_t def, MsTy ty) {
  TypeLaw *existing = find_law(ctx, def);
  if (existing != NULL) return existing;
  type_law_list_push(&ctx->laws, (TypeLaw){.def = def, .ty = ty});
  return &ctx->laws.ptr[ctx->laws.len - 1];
}

static bool is_symbolic_given_ty_rec(MsCheckProgram *p, MsTy ty, uint8_t *vis_def) {
  if (ty == MS_TY_NONE) return false;
  if (ms_check_holds_resource(p, ty)) return false;
  const MsTyTable *t = &p->types;
  const MsTyRow *row = ms_ty_row(t, ty);
  if (ms_builtin_is_int((MsBuiltin)row->builtin) || row->builtin == MS_BUILTIN_Bool ||
      row->builtin == MS_BUILTIN_String || row->builtin == MS_BUILTIN_Bytes ||
      row->builtin == MS_BUILTIN_Float || row->builtin == MS_BUILTIN_Float32 ||
      row->builtin == MS_BUILTIN_Float64) {
    return true;
  }
  if ((row->builtin == MS_BUILTIN_Nullable || row->builtin == MS_BUILTIN_List ||
       row->builtin == MS_BUILTIN_Set) && row->arg_count == 1) {
    return is_symbolic_given_ty_rec(p, ms_ty_args(t, ty)[0], vis_def);
  }
  if (row->builtin == MS_BUILTIN_Map && row->arg_count == 2) {
    return is_symbolic_given_ty_rec(p, ms_ty_args(t, ty)[0], vis_def) &&
           is_symbolic_given_ty_rec(p, ms_ty_args(t, ty)[1], vis_def);
  }
  if (row->builtin == MS_BUILTIN_Result && row->arg_count >= 1) {
    return is_symbolic_given_ty_rec(p, ms_ty_args(t, ty)[0], vis_def);
  }
  if (row->kind == MS_TY_CONTRACT) {
    return true;
  }
  if ((row->kind == MS_TY_ALTERNATIVE || row->kind == MS_TY_TYPE) && row->def != 0 && row->def <= p->defs.count) {
    if (vis_def[row->def] != 0) return false;
    vis_def[row->def] = 1;
    const MsDef *def = ms_defs_get(&p->defs, row->def);
    bool ok = true;
    if (row->kind == MS_TY_ALTERNATIVE) {
      for (size_t i = 0; ok && i < def->cases.len; i++) {
        for (size_t f = 0; f < def->cases.ptr[i].fields.len; f++) {
          const MsTy fty = ms_check_part_type(p, ty, def, def->cases.ptr[i].fields.ptr[f].ty);
          if (!is_symbolic_given_ty_rec(p, fty, vis_def)) {
            ok = false;
            break;
          }
        }
      }
    } else {
      for (size_t i = 0; i < def->fields.len; i++) {
        const MsTy fty = ms_check_part_type(p, ty, def, def->fields.ptr[i].ty);
        if (!is_symbolic_given_ty_rec(p, fty, vis_def)) {
          ok = false;
          break;
        }
      }
    }
    vis_def[row->def] = 0;
    return ok;
  }
  return false;
}

static bool is_symbolic_given_ty(MsCheckProgram *p, MsTy ty) {
  MsArena tmp = ms_arena_new();
  uint8_t *vis_def = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, p->defs.count + 2);
  const bool ok = is_symbolic_given_ty_rec(p, ty, vis_def);
  ms_arena_free(&tmp);
  return ok;
}

/* Discovers `fn T.invariant() Bool` and `fn T.transition(next T) Bool` and flags malformed signatures (`MSV003`). */
static void collect_type_laws(RulesCtx *ctx) {
  const MsCheckProgram *p = ctx->program;
  for (size_t i = 0; i < p->methods.len; i++) {
    const MsMethodEntry *m = &p->methods.ptr[i];
    if (m->module >= p->user_modules || m->source == NULL || m->source->func.external) continue;
    const MsTyRow *recv = ms_ty_row(&p->types, m->receiver);
    if (recv->kind != MS_TY_TYPE || recv->def == 0) continue;
    const MsSpan name = ms_names_span(p->names, m->source->func.name);
    const bool is_inv = ms_span_is_text(name, "invariant");
    const bool is_trans = ms_span_is_text(name, "transition");
    if (!is_inv && !is_trans) continue;
    const bool bad_recv = m->source->mutating || m->source->consuming || m->source->holding;
    const bool is_gen = m->variables.len > 0;
    const bool ret_bool = ms_ty_is(&p->types, ms_ty_result(&p->types, m->ty), MS_BUILTIN_Bool);
    if (is_inv) {
      if (bad_recv || is_gen || !ret_bool || ms_ty_param_count(&p->types, m->ty) != 0) {
        add_finding(ctx, "MSV003", m->module, m->source->pos,
                    ms_span_of_text("`invariant` must have signature `fn T.invariant() Bool` with a plain borrowed receiver"));
        continue;
      }
      ensure_law(ctx, recv->def, m->receiver)->has_invariant = true;
    } else {
      const bool one_same = ms_ty_param_count(&p->types, m->ty) == 1 &&
                            ms_ty_params(&p->types, m->ty)[0].ty == m->receiver &&
                            (ms_ty_params(&p->types, m->ty)[0].flags & (MS_PARAM_VAR | MS_PARAM_HOLD)) == 0;
      if (bad_recv || is_gen || !ret_bool || !one_same) {
        add_finding(ctx, "MSV003", m->module, m->source->pos,
                    ms_span_of_text("`transition` must have signature `fn T.transition(next T) Bool` with a plain borrowed receiver"));
        continue;
      }
      ensure_law(ctx, recv->def, m->receiver)->has_transition = true;
    }
  }
}

typedef struct BodyWalk {
  RulesCtx *ctx;
  uint32_t module_index;
  const MsFacts *facts;
  bool in_verify;
  bool in_law;
  bool in_mut_method;
  bool is_generic;
  uint32_t owner_type_def;   /* type def for method receiver, or 0 */
  uint32_t return_type_def;  /* type def returned (directly or via T?/T!), or 0 */
  bool past_preconditions;
  const MsExpr *self_assign_rhs;
  const MsExpr *return_expr;
} BodyWalk;

static bool expr_is_self_root(const BodyWalk *w, const MsExpr *e) {
  while (e != NULL) {
    if (e->kind == MS_E_MEMBER) { e = e->u.member.left; continue; }
    if (e->kind == MS_E_PROBE || (e->kind == MS_E_UNARY && e->op == MS_U_TRY)) { e = e->u.bin.left; continue; }
    MsExpr *left = NULL, *idx = NULL;
    if (ms_expr_index(e, &left, &idx)) { e = left; continue; }
    if (e->kind == MS_E_NAME) {
      return ms_span_is_text(ms_names_span(w->ctx->program->names, e->u.sym), "self");
    }
    return false;
  }
  return false;
}

static bool expr_is_direct_ctor(const BodyWalk *w, const MsExpr *root, const MsExpr *target) {
  if (root == NULL) return false;
  if (root == target) return true;
  if (root->kind == MS_E_MATCH) {
    for (uint32_t i = 0; i < root->u.match.arms.len; i++) {
      if (expr_is_direct_ctor(w, root->u.match.arms.ptr[i]->value, target)) return true;
    }
    return false;
  }
  if (root->kind == MS_E_CALL && root->u.call.args.len == 1) {
    const MsCall *call = ms_facts_call(w->facts, root->id);
    const MsTy rty = ms_facts_type(w->facts, root->id);
    if (call != NULL && call->constructor &&
        (ms_ty_is(&w->ctx->program->types, rty, MS_BUILTIN_Result) ||
         ms_ty_is(&w->ctx->program->types, rty, MS_BUILTIN_Nullable))) {
      return expr_is_direct_ctor(w, root->u.call.args.ptr[0].value, target);
    }
  }
  return false;
}

static bool is_require_stmt(const BodyWalk *w, const MsStmt *stmt) {
  if (stmt->kind != MS_S_CALL || stmt->u.expr == NULL || stmt->u.expr->kind != MS_E_CALL) return false;
  const MsCall *call = ms_facts_call(w->facts, stmt->u.expr->id);
  return call != NULL && ms_verify_intrinsic(w->ctx->program, &call->callee) == MS_VI_REQUIRE;
}

static const MsExpr *step_place_parent(const MsExpr *cur, bool follow_calls) {
  if (cur == NULL) return NULL;
  if (cur->kind == MS_E_MEMBER) return cur->u.member.left;
  if (cur->kind == MS_E_PROBE || (cur->kind == MS_E_UNARY && cur->op == MS_U_TRY)) return cur->u.bin.left;
  MsExpr *left = NULL, *idx = NULL;
  if (ms_expr_index(cur, &left, &idx)) return left;
  if (follow_calls && cur->kind == MS_E_CALL) {
    const MsExpr *callee = cur->u.call.callee;
    if (callee != NULL && callee->kind == MS_E_APPLY) callee = callee->u.apply.left;
    if (callee != NULL && callee->kind == MS_E_MEMBER) return callee->u.member.left;
  }
  return NULL;
}

static void check_place_encapsulation(BodyWalk *w, const MsExpr *target, MsPos pos, bool strict_only,
                                      bool root_transition_only, bool follow_calls) {
  if (w->ctx->laws.len == 0 || target == NULL) return;
  const MsExpr *cur = strict_only ? step_place_parent(target, follow_calls) : target;
  while (cur != NULL) {
    const MsTy ty = ms_facts_type(w->facts, cur->id);
    const TypeLaw *law = law_for_ty(w->ctx, ty);
    if (law != NULL && !(cur == target && root_transition_only && !law->has_transition)) {
      const bool allowed = w->in_verify ||
                           (!w->is_generic && w->in_mut_method && w->owner_type_def == law->def &&
                            expr_is_self_root(w, cur));
      if (!allowed) {
        add_finding(w->ctx, "MSV005", w->module_index, pos,
                    ms_span_of_text("cannot directly mutate a value whose type defines `invariant()` or `transition(next)` outside its own `fn var T.*` methods"));
        return;
      }
    }
    cur = step_place_parent(cur, follow_calls);
  }
}

static void check_assign_encapsulation(BodyWalk *w, const MsStmt *stmt) {
  w->self_assign_rhs = NULL;
  if (w->ctx->laws.len == 0) return;
  const MsExpr *target = stmt->u.assign.target;
  if (target == NULL) {
    if (stmt->u.assign.value == NULL) return;
    const bool is_self = ms_span_is_text(ms_names_span(w->ctx->program->names, stmt->u.assign.name), "self");
    if (is_self && !w->is_generic && w->in_mut_method) w->self_assign_rhs = stmt->u.assign.value;
    const TypeLaw *law = law_for_ty(w->ctx, ms_facts_type(w->facts, stmt->u.assign.value->id));
    if (law != NULL && law->has_transition) {
      const bool allowed = w->in_verify || (!w->is_generic && w->in_mut_method && w->owner_type_def == law->def && is_self);
      if (!allowed) {
        add_finding(w->ctx, "MSV005", w->module_index, stmt->pos,
                    ms_span_of_text("cannot directly mutate a value whose type defines `invariant()` or `transition(next)` outside its own `fn var T.*` methods"));
      }
    }
    return;
  }
  check_place_encapsulation(w, target, stmt->pos, false, false, false);
}

static const MsExpr *call_arg_expr_for(const MsExpr *call_expr, MsNode target) {
  if (call_expr == NULL || call_expr->kind != MS_E_CALL || target == 0) return NULL;
  const MsExpr *callee = call_expr->u.call.callee;
  if (callee != NULL && callee->kind == MS_E_APPLY) callee = callee->u.apply.left;
  if (callee != NULL && callee->kind == MS_E_MEMBER && callee->u.member.left != NULL &&
      callee->u.member.left->id == target) {
    return callee->u.member.left;
  }
  for (uint32_t j = 0; j < call_expr->u.call.args.len; j++) {
    const MsExpr *v = call_expr->u.call.args.ptr[j].value;
    if (v != NULL && v->id == target) return v;
  }
  return NULL;
}

static void check_body_stmts(BodyWalk *w, MsStmts body);

static void walk_stmt(void *vctx, const MsStmt *stmt) {
  BodyWalk *w = (BodyWalk *)vctx;
  w->return_expr = stmt->kind == MS_S_RETURN ? stmt->u.expr : NULL;
  if (stmt->kind != MS_S_ASSIGN) w->self_assign_rhs = NULL;
  if (stmt->kind == MS_S_ASSIGN) check_assign_encapsulation(w, stmt);
  else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL && stmt->u.branch.is_mutable &&
           stmt->u.branch.cond != NULL) {
    check_place_encapsulation(w, stmt->u.branch.cond, stmt->pos, true, false, true);
  }
}

static bool enter_expr(void *vctx, const MsExpr *expr);

static void walk_expr(void *vctx, const MsExpr *expr) {
  BodyWalk *w = (BodyWalk *)vctx;
  if (expr->kind != MS_E_CALL) return;
  const MsCall *call = ms_facts_call(w->facts, expr->id);
  if (call == NULL) return;
  const MsVerifyIntrinsic vi = ms_verify_intrinsic(w->ctx->program, &call->callee);
  if (vi == MS_VI_GIVEN) {
    if (!w->in_verify) {
      add_finding(w->ctx, "MSV001", w->module_index, expr->pos,
                  ms_span_of_text("`given[T]()` may only be called inside a `verify` block"));
    } else {
      const MsTy res_ty = ms_facts_type(w->facts, expr->id);
      if (!is_symbolic_given_ty(w->ctx->program, res_ty)) {
        add_finding(w->ctx, "MSV006", w->module_index, expr->pos,
                    ms_span_of_text("`given[T]()` requires a symbolic data type without `Closeable` resources or opaque handles"));
      }
    }
    return;
  }
  if (vi == MS_VI_PROVE) {
    if (!w->in_verify) {
      add_finding(w->ctx, "MSV001", w->module_index, expr->pos,
                  ms_span_of_text("`prove(...)` may only be called inside a `verify` block"));
    }
    return;
  }
  if (vi == MS_VI_REQUIRE) {
    if (!w->in_verify && w->past_preconditions) {
      add_finding(w->ctx, "MSV002", w->module_index, expr->pos,
                  ms_span_of_text("`require(...)` in a function must appear at the top of the body before other statements"));
    }
    return;
  }
  /* Check purity inside `invariant()` / `transition(next)` / `verify`: disallow direct extern I/O calls. */
  if ((w->in_law || w->in_verify) &&
      (call->callee.kind == MS_REF_FUNCTION || call->callee.kind == MS_REF_NATIVE) &&
      call->callee.decl.module < w->ctx->program->modules.len) {
    const MsModule *cm = w->ctx->program->modules.ptr[call->callee.decl.module].tree;
    for (uint32_t i = 0; cm != NULL && i < cm->ndecls; i++) {
      const MsDecl *d = cm->decls[i];
      if (d->kind == MS_D_FN && d->id == call->callee.decl.node && d->u.fn.external) {
        const MsSpan ename = ms_names_span(w->ctx->program->names, d->u.fn.name);
        if (ms_verify_extern_trust(ename) == MS_VT_UNVERIFIED) {
          add_finding(w->ctx, "MSV004", w->module_index, expr->pos,
                      ms_span_of_text("impure external/FFI call is not allowed inside `verify`, `invariant()`, or `transition(next)`"));
        }
        break;
      }
    }
  } else if ((w->in_law || w->in_verify) && call->callee.kind == MS_REF_METHOD) {
    const MsMethodEntry *me = ms_check_method_at(w->ctx->program, call->callee.decl.module, call->callee.decl.node);
    if (me != NULL && me->source != NULL && me->source->func.external) {
      const MsSpan ename = ms_names_span(w->ctx->program->names, me->source->func.name);
      if (ms_verify_extern_trust(ename) == MS_VT_UNVERIFIED) {
        add_finding(w->ctx, "MSV004", w->module_index, expr->pos,
                    ms_span_of_text("impure external/FFI call is not allowed inside `verify`, `invariant()`, or `transition(next)`"));
      }
    }
  }
  /* Check encapsulation of `var` arguments and mutating receivers (`MSV005`). */
  if (w->ctx->laws.len > 0) {
    for (uint32_t i = 0; i < call->arg_count; i++) {
      if (call->args[i].source != MS_ARG_WRITTEN || (call->args[i].flags & MS_PARAM_VAR) == 0) continue;
      const MsExpr *arg_e = call_arg_expr_for(expr, call->args[i].node.node);
      if (arg_e == NULL) continue;
      bool own_mut = false;
      if (i == 0 && call->callee.kind == MS_REF_METHOD && call->callee.owner != MS_TY_NONE) {
        const TypeLaw *rlaw = law_for_ty(w->ctx, ms_facts_type(w->facts, arg_e->id));
        const MsTyRow *orow = ms_ty_row(&w->ctx->program->types, ms_ty_unref(&w->ctx->program->types, call->callee.owner));
        own_mut = rlaw != NULL && orow->kind == MS_TY_TYPE && orow->def == rlaw->def;
      }
      if (own_mut) {
        check_place_encapsulation(w, arg_e, expr->pos, true, false, false);
      } else {
        bool opaque_or_generic = call->type_arg_count > 0 ||
                                 (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD);
        if (!opaque_or_generic && call->callee.kind == MS_REF_METHOD) {
          const MsMethodEntry *me = ms_check_method_at(w->ctx->program, call->callee.decl.module, call->callee.decl.node);
          if (me != NULL && me->variables.len > 0) opaque_or_generic = true;
        }
        check_place_encapsulation(w, arg_e, expr->pos, !opaque_or_generic, opaque_or_generic, false);
      }
    }
  }
  /* Check invariant constructor encapsulation (`MSV010`). */
  if (call->callee.kind == MS_REF_TYPE && w->ctx->laws.len > 0) {
    const MsTy res_ty = ms_facts_type(w->facts, expr->id);
    const TypeLaw *law = law_for_ty(w->ctx, res_ty);
    if (law != NULL && law->has_invariant) {
      const bool allowed = w->in_verify ||
                           (!w->is_generic &&
                            ((w->return_type_def == law->def && expr_is_direct_ctor(w, w->return_expr, expr)) ||
                             (w->in_mut_method && w->owner_type_def == law->def &&
                              expr_is_direct_ctor(w, w->self_assign_rhs, expr))));
      if (!allowed) {
        add_finding(w->ctx, "MSV010", w->module_index, expr->pos,
                    ms_span_of_text("type with `invariant()` may only be constructed in `verify` blocks, its own methods, or constructor functions returning it"));
      }
    }
  }
}

static bool enter_expr(void *vctx, const MsExpr *expr) {
  BodyWalk *w = (BodyWalk *)vctx;
  if (expr->kind == MS_E_MATCH) {
    const MsExpr *saved_ret = w->return_expr;
    const MsExpr *saved_self = w->self_assign_rhs;
    const MsVisitor v = {.ctx = w, .stmt = walk_stmt, .expr = walk_expr, .enter_expr = enter_expr};
    if (expr->u.match.scrutinee != NULL) {
      w->return_expr = NULL;
      w->self_assign_rhs = NULL;
      ms_walk_expr(&v, expr->u.match.scrutinee);
    }
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      const MsArm *arm = expr->u.match.arms.ptr[i];
      w->return_expr = NULL;
      w->self_assign_rhs = NULL;
      for (uint32_t j = 0; j < arm->body.len; j++) ms_walk_stmt(&v, arm->body.ptr[j]);
      if (arm->value != NULL) {
        w->return_expr = saved_ret;
        w->self_assign_rhs = saved_self;
        ms_walk_expr(&v, arm->value);
      }
    }
    w->return_expr = saved_ret;
    w->self_assign_rhs = saved_self;
    return true;
  }
  if (expr->kind != MS_E_LAMBDA) return false;
  BodyWalk inner = {
      .ctx = w->ctx,
      .module_index = w->module_index,
      .facts = w->facts,
      .in_verify = w->in_verify,
      .in_law = w->in_law,
      .is_generic = w->is_generic,
  };
  const MsVisitor iv = {.ctx = &inner, .stmt = walk_stmt, .expr = walk_expr, .enter_expr = enter_expr};
  for (uint32_t i = 0; i < expr->u.lambda.params.len; i++) {
    if (expr->u.lambda.params.ptr[i]->def != NULL) {
      ms_walk_expr(&iv, expr->u.lambda.params.ptr[i]->def);
    }
  }
  check_body_stmts(&inner, expr->u.lambda.body);
  return true;
}

static void check_body_stmts(BodyWalk *w, MsStmts body) {
  const MsVisitor v = {.ctx = w, .stmt = walk_stmt, .expr = walk_expr, .enter_expr = enter_expr};
  w->past_preconditions = false;
  for (uint32_t i = 0; i < body.len; i++) {
    const MsStmt *s = body.ptr[i];
    if (!w->in_verify && !is_require_stmt(w, s)) w->past_preconditions = true;
    w->self_assign_rhs = NULL;
    w->return_expr = NULL;
    ms_walk_stmt(&v, s);
  }
}

static void check_param_defaults(RulesCtx *ctx, uint32_t mod_idx, const MsFacts *facts, MsParams params, bool in_law) {
  BodyWalk w = {.ctx = ctx, .module_index = mod_idx, .facts = facts, .in_law = in_law, .past_preconditions = true};
  const MsVisitor v = {.ctx = &w, .stmt = walk_stmt, .expr = walk_expr, .enter_expr = enter_expr};
  for (uint32_t i = 0; i < params.len; i++) {
    if (params.ptr[i]->def != NULL) ms_walk_expr(&v, params.ptr[i]->def);
  }
}

static uint32_t returned_def(const MsCheckProgram *p, MsTy fn_ty) {
  if (fn_ty == MS_TY_NONE || ms_ty_kind(&p->types, fn_ty) != MS_TY_FUNCTION) return 0;
  MsTy res = ms_ty_result(&p->types, fn_ty);
  const MsTyRow *r = ms_ty_row(&p->types, res);
  if ((r->builtin == MS_BUILTIN_Nullable || r->builtin == MS_BUILTIN_Result) && r->arg_count >= 1) {
    res = ms_ty_args(&p->types, res)[0];
    r = ms_ty_row(&p->types, res);
  }
  return r->kind == MS_TY_TYPE ? r->def : 0;
}

bool ms_verify_check_rules(MsCheckProgram *program, MsArena *arena, MsVerifyResult *out) {
  *out = (MsVerifyResult){0};
  RulesCtx ctx = {.program = program, .arena = arena};
  collect_type_laws(&ctx);

  for (uint32_t m = 0; m < program->user_modules; m++) {
    const MsModuleInfo *mod = &program->modules.ptr[m];
    const MsModule *tree = mod->tree;
    for (uint32_t i = 0; i < tree->ndecls; i++) {
      const MsDecl *d = tree->decls[i];
      if (d->kind == MS_D_TYPE) {
        check_param_defaults(&ctx, m, &mod->facts, d->u.type.fields, false);
      } else if (d->kind == MS_D_ENUM) {
        for (uint32_t c = 0; c < d->u.enumeration.cases.len; c++) {
          check_param_defaults(&ctx, m, &mod->facts, d->u.enumeration.cases.ptr[c]->fields, false);
        }
      } else if (d->kind == MS_D_INTERFACE) {
        for (uint32_t k = 0; k < d->u.iface.methods.len; k++) {
          check_param_defaults(&ctx, m, &mod->facts, d->u.iface.methods.ptr[k]->func.params, false);
        }
      } else if (d->kind == MS_D_FN && !d->u.fn.external) {
        check_param_defaults(&ctx, m, &mod->facts, d->u.fn.params, false);
        if (d->u.fn.body.len == 0) continue;
        MsTy fty = MS_TY_NONE;
        bool is_gen = d->u.fn.type_params.len > 0;
        for (size_t s = 1; s < program->symbols.len; s++) {
          if (program->symbols.ptr[s].module == m && program->symbols.ptr[s].decl == d) {
            fty = program->symbols.ptr[s].ty;
            if (program->symbols.ptr[s].var_count != 0) is_gen = true;
            break;
          }
        }
        BodyWalk w = {
            .ctx = &ctx,
            .module_index = m,
            .facts = &mod->facts,
            .is_generic = is_gen,
            .return_type_def = returned_def(program, fty),
        };
        check_body_stmts(&w, d->u.fn.body);
      } else if (d->kind == MS_D_IMPL) {
        for (uint32_t k = 0; k < d->u.impl.methods.len; k++) {
          const MsMethod *meth = d->u.impl.methods.ptr[k];
          if (meth->func.external) continue;
          const MsSpan nm = ms_names_span(program->names, meth->func.name);
          const bool is_law = ms_span_is_text(nm, "invariant") || ms_span_is_text(nm, "transition");
          check_param_defaults(&ctx, m, &mod->facts, meth->func.params, is_law);
          if (meth->func.body.len == 0) continue;
          MsTy mty = ms_facts_type(&mod->facts, meth->id);
          uint32_t owner_def = 0;
          bool is_gen = d->u.impl.bounds.len > 0 || meth->func.type_params.len > 0;
          for (size_t mi = 0; mi < program->methods.len; mi++) {
            if (program->methods.ptr[mi].module == m && program->methods.ptr[mi].source == meth) {
              if (mty == MS_TY_NONE) mty = program->methods.ptr[mi].ty;
              if (program->methods.ptr[mi].variables.len != 0) is_gen = true;
              const MsTyRow *r = ms_ty_row(&program->types, program->methods.ptr[mi].receiver);
              if (r->kind == MS_TY_TYPE) owner_def = r->def;
              break;
            }
          }
          BodyWalk w = {
              .ctx = &ctx,
              .module_index = m,
              .facts = &mod->facts,
              .in_law = is_law,
              .in_mut_method = meth->mutating,
              .is_generic = is_gen,
              .owner_type_def = owner_def,
              .return_type_def = returned_def(program, mty),
          };
          check_body_stmts(&w, meth->func.body);
        }
      } else if (d->kind == MS_D_TEST) {
        BodyWalk w = {.ctx = &ctx, .module_index = m, .facts = &mod->facts, .in_verify = d->u.test.verify};
        check_body_stmts(&w, d->u.test.body);
      } else if (d->kind == MS_D_CONST && d->u.konst.value != NULL) {
        BodyWalk w = {.ctx = &ctx, .module_index = m, .facts = &mod->facts, .past_preconditions = true};
        const MsVisitor v = {.ctx = &w, .stmt = walk_stmt, .expr = walk_expr, .enter_expr = enter_expr};
        ms_walk_expr(&v, d->u.konst.value);
      }
    }
  }

  if (ctx.findings.len > 0) {
    MsVerifyFinding *arr = MS_ARENA_NEW_ARRAY(arena, MsVerifyFinding, ctx.findings.len);
    __builtin_memcpy(arr, ctx.findings.ptr, ctx.findings.len * sizeof(MsVerifyFinding));
    out->findings = arr;
    out->finding_count = (uint32_t)ctx.findings.len;
    out->failed_count = (uint32_t)ctx.findings.len;
  }
  type_law_list_free(&ctx.laws);
  verify_finding_list_free(&ctx.findings);
  return out->finding_count == 0;
}
