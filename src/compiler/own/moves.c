/* compiler/own/moves.c: mutability/change checks, moved-value-used-again, and borrowed-view checks. */
#include "base/alloc.h"
#include "base/sort.h"
#include "compiler/check/properties.h"
#include "compiler/own/own_internal.h"

/* ---- mutability & held-place change checks ---- */

enum { BK_OTHER = 0, BK_PARAM, BK_OWNED_PARAM, BK_LOOP, BK_SELF };
typedef struct BindInfo {
  MsName name; MsPos decl; const MsMethod *method;
  uint32_t lambda_depth; uint8_t kind; bool present, mutable_, is_local;
} BindInfo;

typedef struct Changes {
  MsCheckProgram *program; uint32_t module, lambda_depth, nheld;
  const MsFacts *facts; MsSpan source; BindInfo *binds;
  const MsExpr *lambda, *closure, **held, **frozen;
  const BindInfo *captured, *owner; uint8_t *frozen_kind;
} Changes;

static bool refuses_change(const BindInfo *b, bool by_arg) {
  return !b->mutable_ && (b->kind == BK_PARAM || (b->kind == BK_SELF && !by_arg) || b->kind == BK_LOOP || (b->kind == BK_OTHER && b->is_local));
}
static const BindInfo *bind_of_expr(const Changes *pass, const MsExpr *expr) {
  const MsRef *ref = ms_own_is_name(expr) ? ms_facts_ref(pass->facts, expr->id) : NULL;
  if (ref == NULL || (ref->kind != MS_REF_LOCAL && ref->kind != MS_REF_PARAM) ||
      ref->decl.module != pass->module || ref->decl.node >= pass->facts->node_count) return NULL;
  return pass->binds[ref->decl.node].present ? &pass->binds[ref->decl.node] : NULL;
}
static void record_bind(Changes *pass, MsNode node, BindInfo info) {
  if (node >= pass->facts->node_count) return;
  info.present = true; info.lambda_depth = pass->lambda_depth;
  pass->binds[node] = info;
}
static void record_params(Changes *pass, MsParams params) {
  for (uint32_t i = 0; i < params.len; i++) {
    const MsParam *p = params.ptr[i];
    record_bind(pass, p->id, (BindInfo){.name = p->name, .decl = p->pos, .mutable_ = p->is_mutable, .kind = p->moving ? BK_OWNED_PARAM : BK_PARAM});
  }
}
static void note_held_place(void *ctx, const MsStmt *s) {
  Changes *pass = ctx;
  if (s->kind != MS_S_BIND || !s->u.bind.is_mutable || s->u.bind.pattern == NULL || s->u.bind.pattern->kind != MS_P_NAME ||
      s->u.bind.pattern->id > pass->facts->node_count) return;
  const MsCall *called = s->u.bind.value != NULL && s->u.bind.value->kind == MS_E_CALL ? ms_facts_call(pass->facts, s->u.bind.value->id) : NULL;
  if (called != NULL && ms_own_fn_returns_ref(&pass->program->types, called->callee_ty) &&
      ms_own_call_is_place(pass->program, pass->facts, s->u.bind.value) && !ms_own_call_takes_receiver(pass->program, pass->facts, s->u.bind.value)) {
    pass->held[s->u.bind.pattern->id] = s->u.bind.value; pass->nheld++;
  }
}
static const MsExpr *frozen_owner(Changes *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  for (uint32_t i = 0; fact != NULL && i < fact->arg_count; i++) {
    bool is_recv = false;
    const MsExpr *v = ms_own_call_borrows(pass->program, fact, i) ? ms_own_call_arg_expr(call, &fact->args[i], &is_recv) : NULL;
    if (v == NULL) continue;
    if (v->kind == MS_E_CALL) { const MsExpr *in = frozen_owner(pass, v); if (in != NULL) return in; continue; }
    const MsExpr *root = ms_own_place_root(v, NULL);
    const BindInfo *b = bind_of_expr(pass, root);
    if (b != NULL && refuses_change(b, false)) { pass->owner = b; return root; }
  }
  return NULL;
}
static void record_pattern(Changes *pass, const MsPattern *p, bool mutable_) {
  if (p == NULL) return;
  if (p->kind == MS_P_NAME) {
    record_bind(pass, p->id, (BindInfo){.name = p->u.name, .decl = p->pos, .mutable_ = mutable_, .kind = BK_OTHER, .is_local = true});
    const MsExpr *call = pass->held != NULL && mutable_ && p->id <= pass->facts->node_count ? pass->held[p->id] : NULL;
    if (call != NULL && (pass->frozen[p->id] = frozen_owner(pass, call)) != NULL) pass->frozen_kind[p->id] = pass->owner->kind;
  } else if (p->kind == MS_P_LIST) { for (uint32_t i = 0; i < p->u.list.len; i++) record_pattern(pass, p->u.list.ptr[i], mutable_); }
  else if (p->kind == MS_P_TYPE) { for (uint32_t i = 0; i < p->u.fields.len; i++) record_pattern(pass, p->u.fields.ptr[i].pattern, mutable_); }
}
static void report_change(Changes *pass, const MsExpr *place, const MsExpr *root, const BindInfo *b, MsPos at) {
  const size_t start = root->pos.offset < place->pos.offset ? root->pos.offset : place->pos.offset;
  if (place->end.offset > pass->source.len) return;
  const MsSpan w = {pass->source.ptr + start, place->end.offset > start ? place->end.offset - start : 0};
  if (b->kind == BK_SELF) ms_own_reportf(pass->program, pass->module, at, MS_CODE(3000, 19), "cannot change `%S`: this method does not change its receiver; write `fn var` in its declaration to allow that", w);
  else if (b->kind == BK_PARAM) ms_own_reportf(pass->program, pass->module, at, MS_CODE(3000, 18), "cannot change `%S`: parameter `%N` is not declared var; write `var %N <Type>` in the signature", w, b->name, b->name);
  else ms_own_reportf(pass->program, pass->module, at, MS_CODE(3060, 2), "cannot change `%S`: `%N` is an immutable binding, immutable including its contents; declare it `var %N` to change it", w, b->name, b->name);
  MsVarFix fix = {0}; bool has_fix = false;
  if (b->kind == BK_SELF && b->method != NULL) { fix = (MsVarFix){b->method->var_at, b->method->var_at, ms_string_from_span(ms_span_of_text("var "))}; has_fix = true; }
  else if (b->kind == BK_PARAM) { fix = (MsVarFix){b->decl, b->decl, ms_string_from_span(ms_span_of_text("var "))}; has_fix = true; }
  else if (b->kind != BK_SELF) has_fix = ms_var_fix(pass->source, b->decl, &fix);
  if (has_fix) ms_check_attach_fix(pass->program, fix.pos, fix.end, fix.replacement);
}
static void changes_check_place(Changes *pass, const MsExpr *place, bool by_arg) {
  const MsExpr *root = ms_own_place_root(place, NULL);
  const BindInfo *b = bind_of_expr(pass, root);
  if (b == NULL) return;
  const MsNode node = ms_facts_ref(pass->facts, root->id)->decl.node;
  if (pass->held != NULL && (!b->mutable_ || pass->frozen[node] == NULL)) return;
  const MsExpr *frozen = pass->held != NULL ? pass->frozen[node] : NULL;
  if (frozen != NULL) {
    const uint8_t kind = pass->frozen_kind[node];
    MsStrBuild text = ms_strbuild_new();
    ms_own_appendf(pass->program, &text, "cannot change `%N` in place: it borrows a part of `%N` through `%S`, and ", b->name, frozen->u.sym, ms_own_place_text(pass->source, pass->held[node]));
    if (kind == BK_SELF) ms_own_appendf(pass->program, &text, "this method does not change its receiver; write `fn var` in its declaration");
    else if (kind == BK_PARAM) ms_own_appendf(pass->program, &text, "parameter `%N` is not declared var; write `var %N <Type>` in the signature", frozen->u.sym, frozen->u.sym);
    else ms_own_appendf(pass->program, &text, "`%N` is an immutable binding; declare it `var %N`", frozen->u.sym, frozen->u.sym);
    ms_check_report(pass->program, pass->module, ms_expr_start(place), MS_CODE(3000, 21), ms_strbuild_finish(&text));
    return;
  }
  if (refuses_change(b, by_arg)) {
    report_change(pass, place, root, b, place->pos);
    if (pass->lambda != NULL && b->lambda_depth < pass->lambda_depth && b->kind == BK_PARAM &&
        (pass->closure != pass->lambda || pass->captured != b)) {
      pass->closure = pass->lambda; pass->captured = b;
      report_change(pass, root, root, b, pass->lambda->pos);
    }
  }
}
static void changes_stmt(void *ctx, const MsStmt *s);
static void changes_expr(void *ctx, const MsExpr *e);
static bool changes_enter_lambda(void *ctx, const MsExpr *e) {
  Changes *pass = ctx;
  if (e->kind != MS_E_LAMBDA) return false;
  const MsExpr *saved = pass->lambda; pass->lambda = e; pass->lambda_depth++;
  record_params(pass, e->u.lambda.params);
  ms_walk_callable(&(MsVisitor){.ctx = pass, .stmt = changes_stmt, .expr = changes_expr, .enter_expr = changes_enter_lambda}, e->u.lambda.params, e->u.lambda.body);
  pass->lambda_depth--; pass->lambda = saved;
  return true;
}
static void changes_expr(void *ctx, const MsExpr *e) {
  Changes *pass = ctx;
  const MsCall *fact = e->kind == MS_E_CALL ? ms_facts_call(pass->facts, e->id) : NULL;
  for (uint32_t i = 0; fact != NULL && i < fact->arg_count; i++) {
    bool is_recv = false;
    const MsExpr *v = (fact->args[i].flags & MS_PARAM_VAR) != 0 ? ms_own_call_arg_expr(e, &fact->args[i], &is_recv) : NULL;
    if (v != NULL) changes_check_place(pass, v, !is_recv);
  }
}
static void changes_stmt(void *ctx, const MsStmt *s) {
  Changes *pass = ctx;
  if (s->kind == MS_S_BIND) record_pattern(pass, s->u.bind.pattern, s->u.bind.is_mutable);
  else if (s->kind == MS_S_FOR) record_bind(pass, s->id, (BindInfo){.name = s->u.each.name, .decl = s->pos, .kind = BK_LOOP});
  else if (s->kind == MS_S_ASSIGN && s->u.assign.target != NULL) changes_check_place(pass, s->u.assign.target, false);
}
static void changes_callable(void *ctx, const MsOwnCallable *c) {
  Changes *pass = ctx;
  if (c->method != NULL) {
    record_bind(pass, c->method->id, (BindInfo){.name = ms_names_intern(pass->program->names, ms_span_of_text("self")),
                                                .decl = c->method->pos, .method = c->method,
                                                .mutable_ = c->method->mutating || c->method->consuming, .kind = BK_SELF});
  }
  record_params(pass, c->params);
  ms_walk_callable(&(MsVisitor){.ctx = pass, .stmt = changes_stmt, .expr = changes_expr, .enter_expr = changes_enter_lambda}, c->params, c->body);
}
static void run_changes(Changes *pass) {
  const MsModule *tree = pass->program->modules.ptr[pass->module].tree;
  pass->binds = ms_alloc_zeroed(((size_t)pass->facts->node_count + 1) * sizeof *pass->binds);
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (!ms_own_decl_callables(tree->decls[i], MS_OWN_CALL_TESTS, changes_callable, pass)) {
      ms_walk_decl(&(MsVisitor){.ctx = pass, .stmt = changes_stmt, .expr = changes_expr, .enter_expr = changes_enter_lambda}, tree->decls[i]);
    }
  }
  ms_free(pass->binds);
}
void ms_own_changes(MsCheckProgram *program, uint32_t m) {
  if (program->diagnostics.len != 0) return;
  Changes pass = {.program = program, .module = m, .facts = &program->modules.ptr[m].facts, .source = program->modules.ptr[m].source};
  run_changes(&pass);
}
void ms_own_held_changes(MsCheckProgram *program, uint32_t m) {
  if (program->diagnostics.len != 0) return;
  const MsFacts *facts = &program->modules.ptr[m].facts;
  Changes pass = {.program = program, .module = m, .facts = facts, .source = program->modules.ptr[m].source};
  const size_t nodes = (size_t)facts->node_count + 1;
  pass.held = ms_alloc_zeroed(2 * nodes * sizeof *pass.held);
  pass.frozen = pass.held + nodes;
  pass.frozen_kind = ms_alloc_zeroed(nodes);
  const MsModule *tree = program->modules.ptr[m].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) ms_walk_decl(&(MsVisitor){.ctx = &pass, .stmt = note_held_place}, tree->decls[i]);
  if (pass.nheld != 0) run_changes(&pass);
  ms_free(pass.held); ms_free(pass.frozen_kind);
}

/* ---- moved-value & borrowed-view checks ---- */

enum {
  BF_VAR = 1u << 0, BF_READ = 1u << 1, BF_MOVING = 1u << 2,
  BF_PLAINPARAM = 1u << 4, BF_VARPARAM = 1u << 5, BF_BORROWED = 1u << 6, BF_PART = 1u << 7, BF_OWNER = 1u << 8,
};
typedef struct Spot { MsNode node; MsPos pos; bool lambda; } Spot;
MS_LIST_DEFINE(SpotList, spot_list, Spot)

typedef struct Moves {
  MsCheckProgram *program; uint32_t module, assigning, depth, nsubst;
  const MsFacts *facts; const MsLiveness *live; SpotList spots; MsClassifier *classes;
  uint16_t *flags; size_t flags_len; MsBindIdList touched, outer, marks;
  bool ref_result, hold_result, instance, found;
  const MsTy *subst_vars, *subst_args; MsPos at; MsName who;
} Moves;

static void flag_set(Moves *p, uint32_t id, uint16_t bit) {
  if (id >= p->flags_len) return;
  if (p->flags[id] == 0) ms_bind_id_list_push(&p->touched, id);
  p->flags[id] = (uint16_t)(p->flags[id] | bit);
}
static bool flag_has(const Moves *p, uint32_t id, uint16_t mask) { return id < p->flags_len && (p->flags[id] & mask) != 0; }

static void enter_lambda_outer(Moves *p, const MsExpr *e) {
  MsBindIdList caps = ms_bind_captures(p->facts, e);
  ms_bind_id_list_push(&p->marks, (uint32_t)p->outer.len);
  for (size_t i = 0; i < caps.len; i++) ms_bind_id_list_push(&p->outer, caps.ptr[i]);
  p->depth++; ms_bind_id_list_free(&caps);
}
static void note_expr(void *ctx, const MsExpr *e) {
  Moves *p = ctx;
  if (e->kind == MS_E_NAME || e->kind == MS_E_LAMBDA) spot_list_push(&p->spots, (Spot){e->id, e->pos, e->kind == MS_E_LAMBDA});
  if (e->kind == MS_E_LAMBDA) enter_lambda_outer(p, e);
}
static void leave_expr(void *ctx, const MsExpr *e) {
  Moves *p = ctx;
  if (e->kind == MS_E_LAMBDA && p->depth > 0) { p->depth--; if (p->marks.len > 0) p->outer.len = p->marks.ptr[--p->marks.len]; }
}
static Spot spot_of(const Moves *p, MsNode node) {
  for (size_t i = 0; i < p->spots.len; i++) if (p->spots.ptr[i].node == node) return p->spots.ptr[i];
  return (Spot){0};
}

static void report_move(const Moves *p, const MsExpr *e, MsNode next) {
  const Spot spot = spot_of(p, next);
  const MsTy ty = ms_facts_type(p->facts, e->id);
  MsStrBuild text = ms_strbuild_new();
  ms_own_appendf(p->program, &text, "`%N` is moved here but used again", e->u.sym);
  if (next == e->id) ms_strbuild_append_text(&text, " on the next loop iteration");
  else if (spot.pos.line != 0) ms_own_appendf(p->program, &text, "%s%u:%u%s", spot.lambda ? " when the closure at " : " at ", spot.pos.line, spot.pos.column, spot.lambda ? " that captures it runs again" : "");
  ms_strbuild_append_text(&text, ty != MS_TY_NONE && ms_check_holds_resource(p->program, ty)
      ? "; a resource has one owner and cannot be cloned, so move it only at its last use, or pass it where it is only read"
      : "; a value has one owner, so move it only at its last use, borrow it where it is only read, or reorder so the move is last");
  ms_check_report(p->program, p->module, e->pos, MS_CODE(3000, 2), ms_strbuild_finish(&text));
}

static void report_borrowed(Moves *p, const MsExpr *e) {
  if (p->instance) { if (!p->found) { p->found = true; p->at = e->pos; p->who = e->u.sym; } return; }
  ms_own_reportf(p->program, p->module, e->pos, MS_CHECK_TYPE,
                 "`%N` is a borrow, not an owner, so it cannot be passed where the callee takes its argument; write that parameter `&T` to read it in place, or make `%N` a by-value parameter here",
                 e->u.sym, e->u.sym);
}

typedef struct CapUse { const MsFacts *facts; uint32_t binding; const MsExpr *use; bool changed; } CapUse;
static void scan_cap_expr(void *ctx, const MsExpr *e) {
  CapUse *s = ctx; uint32_t b = 0;
  if (s->use == NULL && ms_own_is_name(e) && ms_bind_of(s->facts, e->id, &b) && b == s->binding) s->use = e;
}
static void scan_cap_stmt(void *ctx, const MsStmt *st) {
  CapUse *s = ctx; uint32_t b = 0;
  if (st->kind != MS_S_ASSIGN || s->changed) return;
  if (st->u.assign.target == NULL) s->changed = ms_bind_of(s->facts, st->id, &b) && b == s->binding;
  else if (st->u.assign.target->kind == MS_E_MEMBER) {
    const MsExpr *root = ms_own_member_root(st->u.assign.target);
    s->changed = ms_own_is_name(root) && ms_bind_of(s->facts, root->id, &b) && b == s->binding;
  }
}
static int64_t cmp_u32(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env; uint32_t x = 0, y = 0; __builtin_memcpy(&x, a, sizeof x); __builtin_memcpy(&y, b, sizeof y);
  return x < y ? -1 : x > y;
}

static void check_lambda(const Moves *p, const MsExpr *lam) {
  MsBindIdList caps = ms_bind_captures(p->facts, lam);
  ms_sort((uint8_t *)(void *)caps.ptr, caps.len, sizeof *caps.ptr, cmp_u32, NULL);
  for (size_t i = 0; i < caps.len; i++) {
    CapUse scan = {.facts = p->facts, .binding = caps.ptr[i]};
    ms_walk_expr(&(MsVisitor){.ctx = &scan, .expr = scan_cap_expr, .stmt = scan_cap_stmt}, lam);
    const MsRef *ref = scan.use != NULL ? ms_facts_ref(p->facts, scan.use->id) : NULL;
    const MsTy ty = scan.use != NULL ? ms_facts_type(p->facts, scan.use->id) : MS_TY_NONE;
    if (ref == NULL || ty == MS_TY_NONE) continue;
    const bool copy = ms_class_of(p->classes, ty) == MS_CLASS_COPY;
    const MsName sym = scan.use->u.sym;
    if (ms_own_look_record(p->program, ty)) {
      ms_own_reportf(p->program, p->module, lam->pos, MS_CHECK_TYPE,
                     "this closure outlives the statement but captures `%N`, which looks at a value another binding owns; keep the closure local so it borrows, or take the value by `move` into the closure", sym);
      continue;
    }
    const MsUseLive *use = ms_live_map_get(&p->live->uses, ms_live_key(lam->id, scan.binding));
    const bool again = use != NULL && !use->last;
    if (scan.changed) ms_own_reportf(p->program, p->module, lam->pos, MS_CODE(3030, 0), "this closure changes captured `%N`, so it cannot be returned, stored or passed to a moving parameter; keep the closure local, or have it return a new value instead of changing `%N`", sym, sym);
    if (!copy && flag_has(p, scan.binding, BF_VARPARAM)) {
      ms_own_reportf(p->program, p->module, lam->pos, MS_CODE(3000, 18), "this closure outlives the statement but captures the `var` parameter `%N`, which the caller keeps; keep the closure local so it borrows, or take the parameter by `move`", sym);
    } else if (!copy && (ms_bind_id_list_contains(&p->outer, scan.binding) || (flag_has(p, scan.binding, BF_BORROWED | BF_PLAINPARAM) && ms_ty_kind(&p->program->types, ty) != MS_TY_FUNCTION))) {
      ms_own_reportf(p->program, p->module, lam->pos, MS_CHECK_TYPE, "this closure outlives the statement but captures `%N`, which is borrowed, not owned; keep the closure local so it borrows, or take the parameter by `move`", sym);
    } else if (again && copy && flag_has(p, scan.binding, BF_VAR)) {
      const MsPos later = spot_of(p, use->next).pos;
      MsStrBuild t = ms_strbuild_new();
      ms_own_appendf(p->program, &t, "this closure outlives the statement but captures the `var` `%N`, which is used again", sym);
      if (later.line != 0) ms_own_appendf(p->program, &t, " at %u:%u", later.line, later.column);
      ms_own_appendf(p->program, &t, "; the closure would keep a stale value, so bind an immutable snapshot with `snapshot := %N` before the closure and capture `snapshot`", sym);
      ms_check_report(p->program, p->module, lam->pos, MS_CHECK_TYPE, ms_strbuild_finish(&t));
    } else if (again && !copy && ms_ty_kind(&p->program->types, ty) == MS_TY_FUNCTION) {
      p->facts->uses[scan.use->id] = MS_USE_CLONE;
    } else if (again && !copy) {
      const MsPos later = spot_of(p, use->next).pos;
      MsStrBuild t = ms_strbuild_new();
      ms_own_appendf(p->program, &t, "this closure outlives the statement, so it takes `%N` with it, but `%N` is used again", sym, sym);
      if (later.line != 0) ms_own_appendf(p->program, &t, " at %u:%u", later.line, later.column);
      ms_own_appendf(p->program, &t, "; move it at its last use, or keep the closure local so it borrows");
      ms_check_report(p->program, p->module, lam->pos, MS_CHECK_TYPE, ms_strbuild_finish(&t));
    }
  }
  ms_bind_id_list_free(&caps);
}

static bool copy_is_written(Moves *p, MsTy ty) {
  const MsTyKind k = ms_ty_kind(&p->program->types, ty);
  return k != MS_TY_FUNCTION && k != MS_TY_CONTRACT && k != MS_TY_NATIVE && ms_class_of(p->classes, ty) != MS_CLASS_COPY;
}
static bool name_would_copy(Moves *p, MsTy ty) {
  const MsTyKind k = ms_ty_kind(&p->program->types, ty);
  return k != MS_TY_FUNCTION && k != MS_TY_CONTRACT && ms_class_of(p->classes, ty) != MS_CLASS_COPY;
}
static bool variable_may_own(Moves *p, MsTy ty) {
  const MsTyList bounds = ms_ty_variable(&p->program->types, ty)->bounds;
  for (size_t i = 0; i < bounds.len; i++) {
    const MsTy set = bounds.ptr[i];
    if (!ms_ty_is(&p->program->types, set, MS_BUILTIN_TypeSet)) continue;
    bool owns = false;
    for (size_t m = 0; m < ms_ty_arg_count(&p->program->types, set); m++) owns = owns || copy_is_written(p, ms_ty_args(&p->program->types, set)[m]);
    if (!owns) return false;
  }
  return true;
}

static void check_handed_on(Moves *p, const MsExpr *value, bool any_data) {
  uint32_t b = 0;
  if (ms_own_stored_borrow(p->facts, value)) return;
  const MsTy ty = ms_facts_type(p->facts, value->id);
  const MsTy concrete = p->instance && ty != MS_TY_NONE && ms_ty_has_variable(&p->program->types, ty)
      ? ms_ty_subst(&p->program->types, ty, p->subst_vars, p->subst_args, p->nsubst) : (p->instance ? MS_TY_NONE : ty);
  const bool view = ms_own_is_name(value) && ms_bind_of(p->facts, value->id, &b) && flag_has(p, b, BF_BORROWED);
  if (p->depth == 0 && ms_own_is_name(value) && ms_bind_of(p->facts, value->id, &b) &&
      (view || (any_data && !p->instance && flag_has(p, b, BF_PLAINPARAM))) && concrete != MS_TY_NONE &&
      (ms_check_holds_resource(p->program, concrete) ||
       ((any_data || (view && !p->ref_result)) && !p->instance && !ms_ty_has_variable(&p->program->types, concrete) &&
        (name_would_copy(p, concrete) || (ms_ty_kind(&p->program->types, concrete) == MS_TY_CONTRACT && (any_data || !p->hold_result)))) ||
       (any_data && !p->instance && ms_ty_kind(&p->program->types, concrete) == MS_TY_VARIABLE && view && variable_may_own(p, concrete)))) {
    report_borrowed(p, value);
  }
}

static bool owner_at_last_use(Moves *p, const MsExpr *name, bool allow_var);

static void check_place_handed_on(Moves *p, const MsExpr *v) {
  uint32_t b = 0; MsExpr *left = NULL, *at = NULL;
  if (p->depth != 0 || p->instance || (v->kind != MS_E_MEMBER && !ms_expr_index(v, &left, &at)) || ms_own_stored_borrow(p->facts, v)) return;
  const MsRef *member = v->kind == MS_E_MEMBER ? ms_facts_ref(p->facts, v->id) : NULL;
  if (member != NULL && member->kind == MS_REF_CASE) return;
  bool el = false;
  const MsExpr *root = ms_own_place_root(v, &el);
  if (!ms_own_is_name(root) || !ms_bind_of(p->facts, root->id, &b)) return;
  const MsTy ty = ms_facts_type(p->facts, v->id);
  if (ty == MS_TY_NONE || !(ms_ty_kind(&p->program->types, ty) == MS_TY_VARIABLE ? variable_may_own(p, ty) : copy_is_written(p, ty)) ||
      (ms_ty_has_variable(&p->program->types, ty) && !flag_has(p, b, BF_PLAINPARAM | BF_BORROWED))) return;
  const bool looks = v->kind == MS_E_MEMBER && ms_own_look_member(p->program, p->facts, v);
  const bool arr = ms_check_owned_array(p->program, ty);
  const bool leaves = !arr && !el && !looks && v->kind == MS_E_MEMBER && root == v->u.member.left &&
                      !flag_has(p, b, BF_BORROWED | BF_VAR | BF_VARPARAM) && owner_at_last_use(p, root, false);
  const bool res = ms_check_holds_resource(p->program, ty);
  const bool var_kept = flag_has(p, b, BF_VAR | BF_VARPARAM) && !owner_at_last_use(p, root, true);
  if (leaves || (res && !el && !var_kept && !flag_has(p, b, BF_BORROWED))) return;
  const MsSpan sp = ms_own_place_text(p->program->modules.ptr[p->module].source, v);
  MsStrBuild t = ms_strbuild_new();
  if (looks) ms_own_appendf(p->program, &t, "`%S` looks at a value its record does not own (the field is written `&`), so a new owner would need a copy; use it in place, or make the field owned by dropping the `&`", sp);
  else ms_own_appendf(p->program, &t, "`%S` belongs to `%N`, so a new owner %s", sp, root->u.sym,
                      !res ? "would get a hidden copy; use it in place" : (el ? "would close it a second time; use it in place, or take it out with `pop`" : "would close it a second time; use it in place"));
  if (!arr && !el && !looks && !flag_has(p, b, BF_BORROWED | BF_PLAINPARAM | BF_VARPARAM)) ms_strbuild_append_text(&t, ", or move it by using the field at the last use of the record");
  ms_check_report(p->program, p->module, v->pos, MS_CHECK_TYPE, ms_strbuild_finish(&t));
}

static void check_new_owner(Moves *p, const MsExpr *v);
static void check_branch_owner(Moves *p, const MsExpr *v) {
  if (ms_own_is_optional_or(p->program, p->facts, v)) { check_new_owner(p, v->u.bin.left); check_new_owner(p, v->u.bin.right); }
  else if (v->kind == MS_E_MATCH) { for (uint32_t i = 0; i < v->u.match.arms.len; i++) if (v->u.match.arms.ptr[i]->value != NULL) check_new_owner(p, v->u.match.arms.ptr[i]->value); }
}
static void check_new_owner(Moves *p, const MsExpr *v) { check_handed_on(p, v, true); check_place_handed_on(p, v); check_branch_owner(p, v); }

static void check_returned(void *ctx, const MsExpr *v) {
  Moves *p = ctx; uint32_t ret = 0, rb = 0; bool el = false;
  if (p->instance && ms_own_is_name(v) && ms_bind_of(p->facts, v->id, &ret) && (p->ref_result || flag_has(p, ret, BF_PLAINPARAM))) return;
  check_handed_on(p, v, false);
  if (p->ref_result) { if (ms_own_is_optional_or(p->program, p->facts, v)) check_new_owner(p, v->u.bin.left); return; }
  const MsExpr *r = ms_own_place_root(v, &el);
  if (ms_own_is_name(r) && ms_bind_of(p->facts, r->id, &rb) && ((el && ms_check_holds_resource(p->program, ms_facts_type(p->facts, v->id))) || flag_has(p, rb, BF_BORROWED))) {
    check_place_handed_on(p, v);
  }
  check_branch_owner(p, v);
}

static void note_var_borrow(Moves *p, const MsStmt *s) {
  const MsExpr *v = s->u.bind.value, *root = ms_own_member_root(v); uint32_t b = 0;
  const MsTy ty = v != NULL ? ms_facts_type(p->facts, v->id) : MS_TY_NONE;
  if (p->instance || p->depth != 0 || v == NULL || (v->kind != MS_E_MEMBER && v->kind != MS_E_NAME) ||
      (v->kind == MS_E_MEMBER && ms_facts_use(p->facts, v->id) == MS_USE_BORROW) ||
      !ms_own_is_name(root) || !ms_bind_of(p->facts, root->id, &b) || !ms_own_is_move_ty(p->classes, ty) ||
      ms_ty_kind(&p->program->types, ty) == MS_TY_FUNCTION) return;
  if (ms_own_is_name(v) && (ms_ty_has_variable(&p->program->types, ty) || !ms_class_holds_memory(p->classes, ty))) return;
  const MsSpan place = ms_own_place_text(p->program->modules.ptr[p->module].source, v);
  if (v->kind == MS_E_MEMBER && flag_has(p, b, BF_VAR) && ms_check_holds_resource(p->program, ty)) {
    ms_own_reportf(p->program, p->module, v->pos, MS_CHECK_TYPE,
                   "`var %N` cannot take the resource `%S`: it would leave `%N` with a hole; use it in place, or take it with `part := %S` and refill `%S = ...` in the next statement",
                   s->u.bind.pattern->u.name, place, root->u.sym, place, place);
    return;
  }
  const bool part = ms_own_is_name(v) && flag_has(p, b, BF_PART);
  if (!part && !flag_has(p, b, BF_VARPARAM | BF_PLAINPARAM)) return;
  MsStrBuild t = ms_strbuild_new();
  ms_own_appendf(p->program, &t, "`var %N` cannot take `%S`%s, and a `var` is a value of its own; ", s->u.bind.pattern->u.name, place, part ? ": it is borrowed" : ": the caller keeps it");
  if (!copy_is_written(p, ty)) ms_own_appendf(p->program, &t, "it has no `.clone()`, so use `%S` in place%s", place, part ? "" : ", or take it with a `move` parameter");
  else ms_own_appendf(p->program, &t, "use `%S` in place%s%S%s", place, part ? "" : ", change it in place through `", part ? ms_span_of_text("") : ms_names_span(p->program->names, root->u.sym), part ? "" : "`");
  ms_check_report(p->program, p->module, v->pos, MS_CHECK_TYPE, ms_strbuild_finish(&t));
}

static void visit_stmt(void *ctx, const MsStmt *s) {
  Moves *p = ctx; uint32_t assigned = 0;
  if (s->kind == MS_S_BIND && s->u.bind.is_mutable && s->u.bind.pattern->kind == MS_P_NAME) note_var_borrow(p, s);
  p->assigning = s->kind == MS_S_ASSIGN && s->u.assign.target == NULL && !s->u.assign.has_compound && ms_bind_of(p->facts, s->id, &assigned) ? assigned : UINT32_MAX;
  if (s->kind == MS_S_RETURN && s->u.expr != NULL) ms_each_returned(s->u.expr, check_returned, p);
  if (s->kind == MS_S_BIND && !s->u.bind.is_mutable && s->u.bind.value != NULL && ms_own_is_optional_or(p->program, p->facts, s->u.bind.value)) {
    check_new_owner(p, s->u.bind.value->u.bin.left);
  }
  const bool assign = s->kind == MS_S_ASSIGN && s->u.assign.value != NULL && !s->u.assign.has_compound;
  const MsExpr *owned = assign ? s->u.assign.value : (s->kind == MS_S_BIND && s->u.bind.is_mutable ? s->u.bind.value : NULL);
  if (owned != NULL) {
    bool el = false; uint32_t root = 0;
    const MsExpr *name = ms_own_place_root(owned, &el);
    const bool named = ms_own_is_name(name) && ms_bind_of(p->facts, name->id, &root);
    const bool mut_own = named && flag_has(p, root, BF_VAR | BF_VARPARAM), kept = named && flag_has(p, root, BF_BORROWED | BF_PLAINPARAM | BF_VARPARAM);
    const bool narrowed = named && ms_facts_conversion(p->facts, name->id) != NULL && ms_facts_conversion(p->facts, name->id)->kind == MS_CONV_NARROW;
    if (assign) check_handed_on(p, owned, true);
    check_branch_owner(p, owned);
    if (assign ? el || kept || narrowed : named && ((!mut_own && (el || flag_has(p, root, BF_BORROWED))) || narrowed)) check_place_handed_on(p, owned);
  }
}

static bool owner_at_last_use(Moves *p, const MsExpr *name, bool allow_var) {
  uint32_t b = 0;
  if (!ms_own_is_name(name) || p->facts->last == NULL || p->instance || p->live == NULL ||
      !ms_bind_of(p->facts, name->id, &b) || ms_bind_id_list_contains(&p->outer, b) || flag_has(p, b, BF_BORROWED)) return false;
  const MsRef *ref = ms_facts_ref(p->facts, name->id);
  const MsUseLive *use = ms_live_map_get(&p->live->uses, ms_live_key(name->id, b));
  const bool owner = ref != NULL && (ref->kind == MS_REF_PARAM ? flag_has(p, b, BF_MOVING) : ref->kind == MS_REF_LOCAL && flag_has(p, b, (uint16_t)(BF_OWNER | (allow_var ? BF_VAR : 0))));
  return owner && use != NULL && use->last && !use->stored;
}
static bool mark_last_use(Moves *p, const MsExpr *name) {
  if (!owner_at_last_use(p, name, true)) return false;
  p->facts->last[name->id] = 1;
  return true;
}

static bool call_borrows_place(Moves *p, const MsExpr *v, bool consume_last) {
  const MsCall *call = v != NULL && v->kind == MS_E_CALL ? ms_facts_call(p->facts, v->id) : NULL;
  for (uint32_t pos = 0; call != NULL && pos < call->arg_count; pos++) {
    if (!ms_own_call_borrows(p->program, call, pos)) continue;
    if (pos == 0 && consume_last && ms_own_takes_payload(p->program, p->facts, v) && mark_last_use(p, v->u.call.callee->u.member.left)) return false;
    const MsExpr *borrowed = ms_own_call_arg_expr(v, &call->args[pos], NULL);
    return !(borrowed != NULL && (ms_own_fresh_value(p->facts, borrowed) || ms_own_place_root(borrowed, NULL)->kind != MS_E_NAME));
  }
  return false;
}

static void check_move_receiver(Moves *p, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(p->facts, call->id);
  const MsExpr *recv = ms_own_call_receiver(call); uint32_t b = 0;
  if (p->instance || p->depth != 0 || fact == NULL || fact->arg_count == 0 || recv == NULL ||
      fact->args[0].source != MS_ARG_WRITTEN || fact->args[0].node.node != recv->id || (fact->args[0].flags & MS_PARAM_MOVE) == 0) return;
  MsExpr *il = NULL, *ia = NULL;
  if (recv->kind == MS_E_MEMBER || ms_expr_index(recv, &il, &ia)) {
    bool el = false; const MsExpr *root = ms_own_place_root(recv, &el); const MsTy field = ms_facts_type(p->facts, recv->id);
    if (ms_own_is_name(root) && ms_bind_of(p->facts, root->id, &b) && (el || flag_has(p, b, BF_VAR | BF_VARPARAM)) && field != MS_TY_NONE && ms_check_holds_resource(p->program, field)) {
      ms_own_reportf(p->program, p->module, recv->pos, MS_CODE(3000, 11),
                     "cannot move the resource `%E` out of `%N`: a resource cannot be cloned, and it leaves `%N` only when `%N` is a local binding or a parameter and no type on the path has a `close` of its own; use `%E` in place, move the whole `%N`, or take it with `part := %E` and refill `%E = ...` in the next statement",
                     recv, root->u.sym, root->u.sym, root->u.sym, recv, root->u.sym, recv, recv);
    }
    return;
  }
  if (!ms_own_is_name(recv) || !ms_bind_of(p->facts, recv->id, &b)) return;
  const MsTy ty = ms_facts_type(p->facts, recv->id);
  if (ty == MS_TY_NONE || !ms_check_holds_resource(p->program, ty)) return;
  if (flag_has(p, b, BF_PLAINPARAM)) ms_own_reportf(p->program, p->module, recv->pos, MS_CHECK_TYPE, "cannot pass `%N` as a `move` receiver: it is not declared `move`, so the caller keeps it; write `move %N <Type>` in the signature", recv->u.sym, recv->u.sym);
  else if (flag_has(p, b, BF_BORROWED)) ms_own_reportf(p->program, p->module, recv->pos, MS_CHECK_TYPE, "cannot pass `%N` as a `move` receiver: it is a view of a part of another value, which keeps owning it; end the owner itself, or take the part out of it", recv->u.sym);
}

static void visit_expr(void *ctx, const MsExpr *e) {
  Moves *p = ctx; uint32_t b = 0;
  if (e->kind == MS_E_CALL) check_move_receiver(p, e);
  if (!p->instance && e->kind == MS_E_MEMBER && p->facts->last != NULL && ms_own_is_name(e->u.member.left) && e->id < p->facts->node_count) {
    p->facts->last[e->id] = owner_at_last_use(p, e->u.member.left, true);
  }
  const MsCall *call = e->kind == MS_E_CALL ? ms_facts_call(p->facts, e->id) : NULL;
  for (uint32_t i = 0; call != NULL && i < call->arg_count; i++) {
    if ((!call->constructor && (call->args[i].flags & MS_PARAM_MOVE) == 0) || ms_own_look_arg(p->program, call, i) || (p->ref_result && call->callee.kind == MS_REF_CASE)) continue;
    bool is_recv = false; const MsExpr *v = ms_own_call_arg_expr(e, &call->args[i], &is_recv);
    if (v != NULL && !is_recv) check_new_owner(p, v);
  }
  if (e->kind == MS_E_MATCH) {
    const MsExpr *subj = ms_own_place_root(e->u.match.scrutinee, NULL);
    const MsTy sty = ms_facts_type(p->facts, e->u.match.scrutinee->id);
    const bool views = (sty != MS_TY_NONE && ms_ty_kind(&p->program->types, sty) == MS_TY_CONTRACT) || call_borrows_place(p, e->u.match.scrutinee, false) ||
                       (ms_own_is_name(subj) && ms_bind_of(p->facts, subj->id, &b) && flag_has(p, b, BF_BORROWED | BF_PLAINPARAM | BF_VARPARAM));
    const bool owns = !views && subj == e->u.match.scrutinee && mark_last_use(p, subj);
    for (uint32_t arm = 0; (views || owns) && arm < e->u.match.arms.len; arm++)
      for (uint32_t at = 0; at < e->u.match.arms.ptr[arm]->bindings.len; at++) flag_set(p, e->u.match.arms.ptr[arm]->bindings.ptr[at].id, (uint16_t)(views ? BF_BORROWED | BF_PART : BF_OWNER));
  }
  for (uint32_t i = 0; e->kind == MS_E_LIST && i < e->u.list.len; i++) check_new_owner(p, e->u.list.ptr[i]);
  for (uint32_t i = 0; e->kind == MS_E_MAP && i < e->u.map.len; i++) { check_new_owner(p, e->u.map.ptr[i].key); check_new_owner(p, e->u.map.ptr[i].value); }
  if (p->instance) return;
  if (e->kind == MS_E_LAMBDA) {
    if (ms_facts_use(p->facts, e->id) == MS_USE_MOVE) check_lambda(p, e);
    enter_lambda_outer(p, e);
    const MsTyParam *typed = ms_ty_params(&p->program->types, ms_facts_type(p->facts, e->id));
    for (uint32_t i = 0; typed != NULL && i < e->u.lambda.params.len; i++) if ((typed[i].flags & MS_PARAM_MOVE) != 0) flag_set(p, e->u.lambda.params.ptr[i]->id, BF_MOVING);
    return;
  }
  if (ms_own_is_name(e) && ms_facts_use(p->facts, e->id) == MS_USE_BORROW) (void)mark_last_use(p, e);
  if (!ms_own_is_name(e) || ms_facts_use(p->facts, e->id) != MS_USE_MOVE || flag_has(p, e->id, BF_READ) || !ms_bind_of(p->facts, e->id, &b)) return;
  if (p->depth == 0 && b != p->assigning && flag_has(p, b, BF_VARPARAM)) {
    const MsTy held = ms_facts_type(p->facts, e->id);
    if (ms_own_is_move_ty(p->classes, held) && ms_ty_kind(&p->program->types, held) != MS_TY_FUNCTION) {
      ms_own_reportf(p->program, p->module, e->pos, MS_CODE(3000, 11),
                     held != MS_TY_NONE && ms_check_holds_resource(p->program, held)
                         ? "cannot move `%N` out of the function: the caller keeps ownership of a var parameter and closes it; a resource cannot be cloned, so change it in place"
                         : "cannot move `%N` out of the function: the caller keeps ownership of a var parameter; change the value in place, or return a new value built from it", e->u.sym);
      return;
    }
  }
  const MsUseLive *use = ms_live_map_get(&p->live->uses, ms_live_key(e->id, b));
  if (use != NULL && !use->last) {
    const MsTy ty = ms_facts_type(p->facts, e->id);
    if (ty != MS_TY_NONE && ms_ty_kind(&p->program->types, ty) == MS_TY_FUNCTION) { p->facts->uses[e->id] = MS_USE_BORROW; return; }
    report_move(p, e, use->next);
  }
}

static void mark_borrowed_name(void *ctx, const MsPattern *p) { flag_set(ctx, p->id, BF_BORROWED); }

static void note_place_view(Moves *p, const MsStmt *s) {
  MsExpr *left = NULL, *at = NULL;
  const MsExpr *v = s->u.bind.value; const MsTy ty = ms_facts_type(p->facts, v->id);
  if (p->depth != 0 || ty == MS_TY_NONE || ms_ty_has_variable(&p->program->types, ty)) return;
  if (s->u.bind.pattern->kind == MS_P_LIST) { ms_walk_pattern(s->u.bind.pattern, mark_borrowed_name, p); return; }
  uint32_t b = 0;
  const bool named = ms_own_is_name(v) && ms_bind_of(p->facts, v->id, &b);
  const bool borrowed_name = named && flag_has(p, b, BF_BORROWED | BF_PLAINPARAM | BF_VARPARAM);
  const MsConversion *conv = ms_facts_conversion(p->facts, v->id);
  const bool iface_view = conv != NULL && conv->kind == MS_CONV_INTERFACE_VIEW && ms_facts_use(p->facts, v->id) != MS_USE_MOVE;
  if (s->u.bind.pattern->kind == MS_P_NAME && named) {
    if (borrowed_name || iface_view || (ms_facts_use(p->facts, v->id) != MS_USE_MOVE && !owner_at_last_use(p, v, true))) flag_set(p, s->u.bind.pattern->id, BF_BORROWED | BF_PART);
    return;
  }
  const MsRef *member = v->kind == MS_E_MEMBER ? ms_facts_ref(p->facts, v->id) : NULL;
  const bool parts = s->u.bind.pattern->kind != MS_P_NAME && ms_own_is_name(v) && (borrowed_name || ms_facts_use(p->facts, v->id) != MS_USE_MOVE);
  if ((!parts && v->kind != MS_E_MEMBER && !ms_expr_index(v, &left, &at)) || (member != NULL && member->kind == MS_REF_CASE) ||
      (v->kind == MS_E_MEMBER && ms_facts_use(p->facts, v->id) == MS_USE_MOVE)) return;
  const MsExpr *root = ms_own_place_root(v, NULL);
  if (ms_own_is_name(root) && ms_bind_of(p->facts, root->id, &b)) ms_walk_pattern(s->u.bind.pattern, mark_borrowed_name, p);
}

static void note_var(void *ctx, const MsStmt *s) {
  Moves *p = ctx;
  if (s->kind == MS_S_FOR) {
    const MsExpr *iter = s->u.each.iter; const MsTy src = ms_facts_type(p->facts, iter->id); const MsTyTable *t = &p->program->types;
    const bool list = src != MS_TY_NONE && ms_ty_is(t, src, MS_BUILTIN_List) && ms_ty_arg_count(t, src) == 1;
    const bool owns_el = list && (ms_class_of(p->classes, ms_ty_args(t, src)[0]) != MS_CLASS_COPY || ms_check_holds_resource(p->program, ms_ty_args(t, src)[0]));
    const bool consumes = list && ((ms_own_is_name(iter) && (ms_facts_use(p->facts, iter->id) == MS_USE_MOVE || (owns_el && mark_last_use(p, iter)))) ||
                                   (iter->kind != MS_E_NAME && ms_own_fresh_value(p->facts, iter) && !call_borrows_place(p, iter, false)));
    if (consumes) flag_set(p, s->id, BF_OWNER);
    else if ((src != MS_TY_NONE && ms_facts_use(p->facts, iter->id) != MS_USE_MOVE && ms_own_is_name(ms_own_place_root(iter, NULL)) &&
              (list || ms_ty_is(t, src, MS_BUILTIN_Set) || ms_ty_is(t, src, MS_BUILTIN_Map))) ||
             (list && iter->kind == MS_E_CALL && call_borrows_place(p, iter, false))) flag_set(p, s->id, BF_PART | BF_BORROWED);
  } else if (s->kind == MS_S_BIND && !s->u.bind.is_mutable) {
    note_place_view(p, s);
    if (s->u.bind.pattern->kind == MS_P_NAME) {
      const MsExpr *v = s->u.bind.value, *or_v = v != NULL && v->kind == MS_E_BINARY && v->op == MS_B_OR ? v->u.bin.left : v;
      if (call_borrows_place(p, or_v, true)) flag_set(p, s->u.bind.pattern->id, BF_BORROWED);
      if ((ms_own_fresh_value(p->facts, v) || (owner_at_last_use(p, v, true) && ms_check_holds_resource(p->program, ms_facts_type(p->facts, v->id)))) &&
          !flag_has(p, s->u.bind.pattern->id, BF_BORROWED)) flag_set(p, s->u.bind.pattern->id, BF_OWNER);
    }
  } else if (s->kind == MS_S_BIND && s->u.bind.is_mutable && s->u.bind.pattern->kind == MS_P_NAME) {
    flag_set(p, s->u.bind.pattern->id, BF_VAR);
    MsExpr *src = NULL, *key = NULL;
    if ((ms_facts_use(p->facts, s->u.bind.value->id) == MS_USE_BORROW && s->u.bind.value->kind == MS_E_MEMBER) ||
        (ms_own_entry_read_parts(p->program, p->facts, s->u.bind.value, &src, &key) && ms_own_is_name(ms_own_place_root(src, NULL)))) {
      flag_set(p, s->u.bind.pattern->id, BF_BORROWED);
    }
  } else if (s->kind == MS_S_IF && s->u.branch.binding != NULL) {
    const MsExpr *c = s->u.branch.cond; MsExpr *probe = NULL, *pk = NULL; uint32_t cb = 0;
    const bool name_view = ms_own_is_name(c) && ms_bind_of(p->facts, c->id, &cb) &&
                           (flag_has(p, cb, BF_BORROWED | BF_PLAINPARAM | BF_VARPARAM) || (!p->instance && ms_facts_use(p->facts, c->id) != MS_USE_MOVE));
    if (s->u.branch.is_mutable && ms_own_is_name(c) && !p->instance && !mark_last_use(p, c)) ms_own_note_if_var(p->program, p->module, s->u.branch.binding->pos, c);
    else if (s->u.branch.is_mutable && s->u.branch.binding->kind == MS_P_NAME && ms_own_probe_parts(p->program, p->facts, s, &probe, &pk)) flag_set(p, s->u.branch.binding->id, BF_BORROWED);
    else if (!s->u.branch.is_mutable && ms_own_is_name(c) && mark_last_use(p, c)) { if (s->u.branch.binding->kind == MS_P_NAME) flag_set(p, s->u.branch.binding->id, BF_OWNER); }
    else if (!s->u.branch.is_mutable && (call_borrows_place(p, c, true) || name_view || c->kind == MS_E_MEMBER || c->kind == MS_E_INDEX)) ms_walk_pattern(s->u.branch.binding, mark_borrowed_name, p);
    if (ms_own_is_name(c) && !ms_check_holds_resource(p->program, ms_facts_type(p->facts, c->id))) flag_set(p, c->id, BF_READ);
  }
}

static void release(Moves *p, bool drop) {
  for (size_t i = 0; i < p->touched.len; i++) if (p->touched.ptr[i] < p->flags_len) p->flags[p->touched.ptr[i]] = 0;
  ms_bind_id_list_clear(&p->touched); ms_bind_id_list_clear(&p->outer); ms_bind_id_list_clear(&p->marks); spot_list_clear(&p->spots);
  if (drop) { ms_free(p->flags); ms_bind_id_list_free(&p->touched); ms_bind_id_list_free(&p->outer); ms_bind_id_list_free(&p->marks); spot_list_free(&p->spots); }
}

static void check_callable(void *ctx, const MsOwnCallable *c) {
  Moves *p = ctx;
  if (c->body.len == 0) { release(p, false); return; }
  p->ref_result = c->func != NULL && ms_own_result_is_borrowed(p->program, p->module, c->node);
  p->hold_result = c->func != NULL && ms_own_result_borrow_mask(p->program, p->module, c->node) != 0;
  if (c->method != NULL && c->method->consuming) flag_set(p, c->node, BF_MOVING);
  for (uint32_t i = 0; i < c->params.len; i++) flag_set(p, c->params.ptr[i]->id, c->params.ptr[i]->moving ? BF_MOVING : (c->params.ptr[i]->is_mutable ? BF_VARPARAM : BF_PLAINPARAM));
  MsLiveness live = ms_live_compute(p->facts, p->program->names, c->body);
  p->live = &live;
  ms_walk_callable(&(MsVisitor){.ctx = p, .stmt = note_var, .expr = note_expr, .leave_expr = leave_expr}, c->params, c->body);
  ms_walk_callable(&(MsVisitor){.ctx = p, .expr = visit_expr, .stmt = visit_stmt, .leave_expr = leave_expr}, c->params, c->body);
  release(p, false); p->depth = 0; p->live = NULL; ms_liveness_free(&live);
}

bool ms_own_moves_instance(MsCheckProgram *program, uint32_t module, MsNode node, const MsFunc *func, const MsTy *vars,
                           const MsTy *args, uint32_t count, MsPos *at, MsName *who) {
  MsClassifier classes = ms_class_new(program);
  const MsFacts *facts = &program->modules.ptr[module].facts;
  Moves p = {.program = program, .module = module, .facts = facts, .classes = &classes, .flags_len = facts->node_count,
             .flags = facts->node_count ? ms_alloc_zeroed((size_t)facts->node_count * sizeof *p.flags) : NULL,
             .instance = true, .ref_result = ms_own_result_is_borrowed(program, module, node),
             .subst_vars = vars, .subst_args = args, .nsubst = count};
  for (uint32_t i = 0; i < func->params.len; i++) if (!func->params.ptr[i]->moving && !func->params.ptr[i]->is_mutable) flag_set(&p, func->params.ptr[i]->id, BF_BORROWED | BF_PLAINPARAM);
  ms_walk_callable(&(MsVisitor){.ctx = &p, .stmt = note_var}, func->params, func->body);
  ms_walk_callable(&(MsVisitor){.ctx = &p, .expr = visit_expr, .stmt = visit_stmt, .leave_expr = leave_expr}, func->params, func->body);
  *at = p.at; *who = p.who;
  release(&p, true); ms_class_free(&classes);
  return p.found;
}

void ms_own_moves(MsCheckProgram *program, MsClassifier *classes, const MsTy *written, uint32_t module) {
  const MsFacts *facts = &program->modules.ptr[module].facts;
  Moves p = {.program = program, .module = module, .facts = facts, .classes = classes, .flags_len = facts->node_count,
             .flags = facts->node_count ? ms_alloc_zeroed((size_t)facts->node_count * sizeof *p.flags) : NULL};
  ms_own_report_plain_borrows(program, classes, module, written);
  ms_own_module_callables(program->modules.ptr[module].tree, MS_OWN_CALL_TESTS, check_callable, &p);
  release(&p, true);
}
