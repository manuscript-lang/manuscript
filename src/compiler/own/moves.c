/* compiler/own/moves.c: mutability/change checks, moved-value-used-again, and borrowed-view checks. */
#include "base/alloc.h"
#include "base/sort.h"
#include "compiler/check/properties.h"
#include "compiler/own/own_internal.h"
#include "compiler/syntax/parse.h"

/* ---- mutability & held-place change checks ---- */

enum { BK_OTHER = 0, BK_PARAM, BK_OWNED_PARAM, BK_LOOP, BK_SELF };
typedef struct BindInfo {
  MsName name; MsPos decl; const MsMethod *method;
  const MsExpr *held, *frozen;
  uint32_t lambda_depth; uint8_t kind, frozen_kind; bool present, mutable_, is_local;
} BindInfo;

typedef struct Changes {
  MsCheckProgram *program; uint32_t module, lambda_depth;
  const MsFacts *facts; MsSpan source; BindInfo *binds;
  const MsExpr *lambda, *closure;
  const BindInfo *captured, *owner; bool pat_mutable;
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
static const MsExpr *frozen_owner(Changes *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  for (uint32_t i = 0; fact != NULL && i < fact->arg_count; i++) {
    const MsExpr *v = ms_own_call_borrows(pass->program, fact, i) ? ms_own_call_arg_expr(call, &fact->args[i], NULL) : NULL;
    if (v == NULL) continue;
    if (v->kind == MS_E_CALL) { const MsExpr *in = frozen_owner(pass, v); if (in != NULL) return in; continue; }
    const MsExpr *root = ms_own_place_root(v, NULL);
    const BindInfo *b = bind_of_expr(pass, root);
    if (b != NULL && refuses_change(b, false)) { pass->owner = b; return root; }
  }
  return NULL;
}
static void record_pat_name(void *ctx, const MsPattern *p) {
  Changes *pass = ctx;
  record_bind(pass, p->id, (BindInfo){.name = p->u.name, .decl = p->pos, .mutable_ = pass->pat_mutable, .kind = BK_OTHER, .is_local = true});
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
  if (b->mutable_ && b->frozen != NULL) {
    MsStrBuild text = ms_strbuild_new();
    ms_own_appendf(pass->program, &text, "cannot change `%N` in place: it borrows a part of `%N` through `%S`, and ", b->name, b->frozen->u.sym, ms_own_place_text(pass->source, b->held));
    if (b->frozen_kind == BK_SELF) ms_own_appendf(pass->program, &text, "this method does not change its receiver; write `fn var` in its declaration");
    else if (b->frozen_kind == BK_PARAM) ms_own_appendf(pass->program, &text, "parameter `%N` is not declared var; write `var %N <Type>` in the signature", b->frozen->u.sym, b->frozen->u.sym);
    else ms_own_appendf(pass->program, &text, "`%N` is an immutable binding; declare it `var %N`", b->frozen->u.sym, b->frozen->u.sym);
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
  if (s->kind == MS_S_BIND) {
    pass->pat_mutable = s->u.bind.is_mutable;
    ms_walk_pattern(s->u.bind.pattern, record_pat_name, pass);
    if (s->u.bind.is_mutable && s->u.bind.pattern != NULL && s->u.bind.pattern->kind == MS_P_NAME &&
        s->u.bind.pattern->id < pass->facts->node_count && s->u.bind.value != NULL && s->u.bind.value->kind == MS_E_CALL) {
      const MsCall *called = ms_facts_call(pass->facts, s->u.bind.value->id);
      if (called != NULL && ms_own_fn_returns_ref(&pass->program->types, called->callee_ty) &&
          ms_own_call_is_place(pass->program, pass->facts, s->u.bind.value) && !ms_own_call_takes_receiver(pass->program, pass->facts, s->u.bind.value)) {
        BindInfo *b = &pass->binds[s->u.bind.pattern->id];
        b->held = s->u.bind.value;
        if ((b->frozen = frozen_owner(pass, s->u.bind.value)) != NULL) b->frozen_kind = pass->owner->kind;
      }
    }
  } else if (s->kind == MS_S_FOR) record_bind(pass, s->id, (BindInfo){.name = s->u.each.name, .decl = s->pos, .kind = BK_LOOP});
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
void ms_own_changes(MsCheckProgram *program, uint32_t m) {
  if (program->diagnostics.len != 0) return;
  Changes pass = {.program = program, .module = m, .facts = &program->modules.ptr[m].facts, .source = program->modules.ptr[m].source};
  pass.binds = ms_alloc_zeroed(((size_t)pass.facts->node_count + 1) * sizeof *pass.binds);
  ms_own_walk_module(program->modules.ptr[m].tree, MS_OWN_CALL_TESTS, changes_callable,
                     &(MsVisitor){.ctx = &pass, .stmt = changes_stmt, .expr = changes_expr, .enter_expr = changes_enter_lambda}, &pass);
  ms_free(pass.binds);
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

static void report_later(const Moves *p, MsPos at, MsName sym, MsPos later, const char *head, const char *tail) {
  MsStrBuild t = ms_strbuild_new();
  ms_own_appendf(p->program, &t, head, sym, sym);
  if (later.line != 0) ms_own_appendf(p->program, &t, " at %u:%u", later.line, later.column);
  ms_own_appendf(p->program, &t, tail, sym);
  ms_check_report(p->program, p->module, at, MS_CHECK_TYPE, ms_strbuild_finish(&t));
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
      report_later(p, lam->pos, sym, spot_of(p, use->next).pos, "this closure outlives the statement but captures the `var` `%N`, which is used again",
                   "; the closure would keep a stale value, so bind an immutable snapshot with `snapshot := %N` before the closure and capture `snapshot`");
    } else if (again && !copy && ms_ty_kind(&p->program->types, ty) == MS_TY_FUNCTION) {
      p->facts->uses[scan.use->id] = MS_USE_CLONE;
    } else if (again && !copy) {
      report_later(p, lam->pos, sym, spot_of(p, use->next).pos, "this closure outlives the statement, so it takes `%N` with it, but `%N` is used again",
                   "; move it at its last use, or keep the closure local so it borrows");
    }
  }
  ms_bind_id_list_free(&caps);
}

static bool owns_copy(Moves *p, MsTy ty, bool skip_native) {
  const MsTyKind k = ms_ty_kind(&p->program->types, ty);
  return k != MS_TY_FUNCTION && k != MS_TY_CONTRACT && (!skip_native || k != MS_TY_NATIVE) && ms_class_of(p->classes, ty) != MS_CLASS_COPY;
}
static bool variable_may_own(Moves *p, MsTy ty) {
  const MsTyList bounds = ms_ty_variable(&p->program->types, ty)->bounds;
  for (size_t i = 0; i < bounds.len; i++) {
    const MsTy set = bounds.ptr[i];
    if (!ms_ty_is(&p->program->types, set, MS_BUILTIN_TypeSet)) continue;
    bool owns = false;
    for (size_t m = 0; m < ms_ty_arg_count(&p->program->types, set); m++) owns = owns || owns_copy(p, ms_ty_args(&p->program->types, set)[m], true);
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
        (owns_copy(p, concrete, false) || (ms_ty_kind(&p->program->types, concrete) == MS_TY_CONTRACT && (any_data || !p->hold_result)))) ||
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
  if (ty == MS_TY_NONE || !(ms_ty_kind(&p->program->types, ty) == MS_TY_VARIABLE ? variable_may_own(p, ty) : owns_copy(p, ty, true)) ||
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
  if (!owns_copy(p, ty, true)) ms_own_appendf(p->program, &t, "it has no `.clone()`, so use `%S` in place%s", place, part ? "" : ", or take it with a `move` parameter");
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

/* ---- backward liveness analysis (formerly live.c) ---- */

#define MS_LIVE_STORE ((MsName)UINT32_MAX)
#define NO_PLACE UINT32_MAX

typedef struct LivePlace { uint32_t parent, next; MsName name; } LivePlace;
MS_LIST_DEFINE(LivePlaceList, live_place_list, LivePlace)
MS_MAP_DEFINE(LivePlaceMap, live_place_map, uint64_t, uint32_t, ms_hash_u64_key, ms_equal_u64_key)
MS_LIST_DEFINE(MsLiveSet, ms_live_set, MsNode)
MS_LIST_DEFINE(MsLiveStack, ms_live_stack, MsLiveSet)

typedef struct MsLivePass {
  const MsFacts *facts; const MsNames *names; MsLiveness *out;
  MsLiveQuery *queries; const uint32_t *query_order; size_t query_count;
  bool borrow_mode; uint32_t gathering;
  MsLiveStack breaks, continues, spare; MsLiveSet exit;
  LivePlaceList places; LivePlaceMap roots, parts;
} MsLivePass;

static uint32_t place_of(MsLivePass *p, uint32_t binding) {
  const uint32_t *k = live_place_map_get(&p->roots, binding);
  if (k != NULL) return *k;
  const uint32_t id = (uint32_t)p->places.len;
  live_place_list_push(&p->places, (LivePlace){.parent = NO_PLACE, .next = NO_PLACE});
  live_place_map_put(&p->roots, binding, id);
  return id;
}

static uint32_t part_of(MsLivePass *p, uint32_t parent, MsName name) {
  const uint64_t key = ((uint64_t)parent << 32) | name;
  const uint32_t *k = live_place_map_get(&p->parts, key);
  if (k != NULL) return *k;
  uint32_t root = parent;
  while (p->places.ptr[root].parent != NO_PLACE) root = p->places.ptr[root].parent;
  const uint32_t id = (uint32_t)p->places.len;
  live_place_list_push(&p->places, (LivePlace){.parent = parent, .next = p->places.ptr[root].next, .name = name});
  p->places.ptr[root].next = id;
  live_place_map_put(&p->parts, key, id);
  return id;
}

static bool is_under(const MsLivePass *p, uint32_t place, uint32_t top) {
  for (; place != NO_PLACE; place = p->places.ptr[place].parent) if (place == top) return true;
  return false;
}

static MsLiveSet live_clone(MsLivePass *p, const MsLiveSet *set) {
  MsLiveSet copy = {0};
  if (ms_live_stack_pop(&p->spare, &copy)) copy.len = 0;
  if (set->len != 0) __builtin_memcpy(ms_live_set_extend(&copy, set->len), set->ptr, set->len * sizeof *set->ptr);
  return copy;
}
static void free_live_stack(MsLiveStack *s) { for (size_t i = 0; i < s->len; i++) ms_live_set_free(&s->ptr[i]); ms_live_stack_free(s); }
static void live_end(MsLivePass *p, MsLiveSet *set) { if (set->ptr != NULL) ms_live_stack_push(&p->spare, *set); *set = (MsLiveSet){0}; }

static void live_insert(MsLiveSet *set, uint32_t place, MsNode node) {
  if (place >= set->len) {
    const size_t n = place + 1 - set->len;
    MsNode *room = ms_live_set_extend(set, n);
    for (size_t i = 0; i < n; i++) room[i] = MS_NO_NODE;
  }
  set->ptr[place] = node;
}

static void live_join(MsLiveSet *into, const MsLiveSet *from) {
  if (from->len > into->len) live_insert(into, (uint32_t)from->len - 1, MS_NO_NODE);
  for (size_t i = 0; i < from->len; i++) if (from->ptr[i] < into->ptr[i]) into->ptr[i] = from->ptr[i];
}

static void remove_group(const MsLivePass *p, MsLiveSet *set, uint32_t binding, uint32_t top) {
  const uint32_t *root = live_place_map_get(&p->roots, binding);
  for (uint32_t at = root != NULL ? *root : NO_PLACE; at != NO_PLACE; at = p->places.ptr[at].next) {
    if (at < set->len && (top == NO_PLACE || is_under(p, at, top))) set->ptr[at] = MS_NO_NODE;
  }
}

static MsNode live_next_use(const MsLivePass *p, const MsLiveSet *set, uint32_t binding, bool *stored) {
  const uint32_t *root = live_place_map_get(&p->roots, binding);
  MsNode best = MS_NO_NODE;
  for (uint32_t at = root != NULL ? *root : NO_PLACE; at != NO_PLACE; at = p->places.ptr[at].next) {
    if (at >= set->len || set->ptr[at] == MS_NO_NODE) continue;
    if (p->places.ptr[at].name == MS_LIVE_STORE) *stored = true;
    else if (set->ptr[at] < best) best = set->ptr[at];
  }
  return best;
}

static void live_record(MsLivePass *p, MsNode node, uint32_t binding, uint32_t place, MsLiveSet *live) {
  if (p->out != NULL && p->gathering == 0) {
    bool stored = false;
    const MsNode next = live_next_use(p, live, binding, &stored);
    ms_live_map_put(&p->out->uses, ms_live_key(node, binding), (MsUseLive){.next = next, .last = next == MS_NO_NODE, .stored = stored});
  }
  live_insert(live, place, node);
}

static void live_answer(MsLivePass *p, MsNode at, const MsLiveSet *live) {
  if (p->query_count == 0 || p->gathering != 0) return;
  size_t lo = 0, hi = p->query_count;
  while (lo < hi) { const size_t mid = lo + (hi - lo) / 2; if (p->queries[p->query_order[mid]].at < at) lo = mid + 1; else hi = mid; }
  for (size_t i = lo; i < p->query_count && p->queries[p->query_order[i]].at == at; i++) {
    MsLiveQuery *q = &p->queries[p->query_order[i]];
    bool stored = false;
    if (!q->live_after && live_next_use(p, live, q->binding, &stored) != MS_NO_NODE) q->live_after = true;
  }
}

static bool field_chain(MsLivePass *p, const MsExpr *e, bool store, const MsExpr **root, uint32_t *binding, uint32_t *place) {
  if (e->kind == MS_E_NAME) {
    if (!ms_bind_of(p->facts, e->id, binding)) return false;
    *root = e; *place = place_of(p, *binding);
    return true;
  }
  if (e->kind != MS_E_MEMBER || !field_chain(p, e->u.member.left, false, root, binding, place)) return false;
  *place = part_of(p, *place, e->u.member.name);
  if (store) *place = part_of(p, *place, MS_LIVE_STORE);
  return true;
}

static MsLiveSet live_block(MsLivePass *p, MsStmts body, MsLiveSet live);

static void live_expr(MsLivePass *p, const MsExpr *e, MsLiveSet *live) {
  live_answer(p, e->id, live);
  uint32_t b = 0;
  switch ((MsExprKind)e->kind) {
  case MS_E_NUMBER: case MS_E_BOOL: case MS_E_VOID: return;
  case MS_E_TEXT: for (uint32_t i = e->u.text.len; i > 0; i--) if (e->u.text.ptr[i - 1].expr != NULL) live_expr(p, e->u.text.ptr[i - 1].expr, live); return;
  case MS_E_NAME: if (ms_bind_of(p->facts, e->id, &b)) live_record(p, e->id, b, place_of(p, b), live); return;
  case MS_E_MEMBER: {
    const MsExpr *root = NULL; uint32_t place = 0;
    if (field_chain(p, e, false, &root, &b, &place)) live_record(p, root->id, b, place, live);
    else live_expr(p, e->u.member.left, live);
    return;
  }
  case MS_E_APPLY: if (e->u.apply.value != NULL) live_expr(p, e->u.apply.value, live); live_expr(p, e->u.apply.left, live); return;
  case MS_E_INDEX: live_expr(p, e->u.bin.right, live); live_expr(p, e->u.bin.left, live); return;
  case MS_E_PROBE: case MS_E_UNARY: live_expr(p, e->u.bin.left, live); return;
  case MS_E_LIST: for (uint32_t i = e->u.list.len; i > 0; i--) live_expr(p, e->u.list.ptr[i - 1], live); return;
  case MS_E_MAP: for (uint32_t i = e->u.map.len; i > 0; i--) { live_expr(p, e->u.map.ptr[i - 1].value, live); live_expr(p, e->u.map.ptr[i - 1].key, live); } return;
  case MS_E_BINARY:
    if (e->op == MS_B_AND || e->op == MS_B_OR) {
      MsLiveSet skipped = live_clone(p, live); live_expr(p, e->u.bin.right, live); live_join(live, &skipped); live_end(p, &skipped);
    } else live_expr(p, e->u.bin.right, live);
    live_expr(p, e->u.bin.left, live);
    return;
  case MS_E_LAMBDA: {
    MsBindIdList caps = ms_bind_captures(p->facts, e);
    MsLiveSet cap = p->borrow_mode ? live_clone(p, live) : (MsLiveSet){0};
    for (size_t i = 0; i < caps.len; i++) live_insert(&cap, place_of(p, caps.ptr[i]), e->id);
    const MsLiveSet saved_exit = p->exit; const MsLiveStack sb = p->breaks, sc = p->continues;
    p->exit = live_clone(p, &cap); p->breaks = (MsLiveStack){0}; p->continues = (MsLiveStack){0};
    MsLiveSet inner = live_block(p, e->u.lambda.body, cap);
    live_end(p, &inner); live_end(p, &p->exit); free_live_stack(&p->breaks); free_live_stack(&p->continues);
    p->exit = saved_exit; p->breaks = sb; p->continues = sc;
    for (size_t i = 0; i < caps.len; i++) live_record(p, e->id, caps.ptr[i], place_of(p, caps.ptr[i]), live);
    ms_bind_id_list_free(&caps);
    return;
  }
  case MS_E_CALL: {
    const MsExpr *callee = e->u.call.callee; const uint32_t cnt = e->u.call.args.len;
    if (p->borrow_mode && callee->kind == MS_E_NAME && ms_bind_of(p->facts, callee->id, &b)) live_insert(live, place_of(p, b), e->id);
    const bool store = cnt == 2 && callee->kind == MS_E_MEMBER && ms_span_is_text(ms_names_span(p->names, callee->u.member.name), MS_INDEX_SET) &&
                       ms_own_member_root(e->u.call.args.ptr[0].value)->kind == MS_E_NAME;
    for (uint32_t i = 0; i < cnt; i++) live_expr(p, e->u.call.args.ptr[store ? i : cnt - 1 - i].value, live);
    live_expr(p, callee, live);
    return;
  }
  case MS_E_MATCH: {
    MsLiveSet after = live_clone(p, live), joined = {0};
    for (uint32_t i = e->u.match.arms.len; i > 0; i--) {
      const MsArm *arm = e->u.match.arms.ptr[i - 1];
      MsLiveSet al = live_clone(p, &after);
      if (arm->value != NULL) live_expr(p, arm->value, &al);
      al = live_block(p, arm->body, al);
      for (uint32_t at = 0; at < arm->bindings.len; at++) remove_group(p, &al, arm->bindings.ptr[at].id, NO_PLACE);
      live_join(&joined, &al); live_end(p, &al);
    }
    live_end(p, &after); live_end(p, live); *live = joined;
    live_expr(p, e->u.match.scrutinee, live);
    return;
  }
  }
}

typedef struct PatLive { MsLivePass *p; MsLiveSet *live; bool keep; } PatLive;
static void on_pat_name(void *ctx, const MsPattern *n) {
  PatLive *pl = ctx; uint32_t b = 0;
  if (!ms_bind_of(pl->p->facts, n->id, &b)) return;
  if (pl->keep) live_insert(pl->live, place_of(pl->p, b), n->id);
  else remove_group(pl->p, pl->live, b, NO_PLACE);
}
static void walk_pat(MsLivePass *p, const MsPattern *pat, MsLiveSet *live, bool keep) {
  ms_walk_pattern(pat, on_pat_name, &(PatLive){p, live, keep});
}

static MsLiveSet looping(MsLivePass *p, const MsExpr *cond, const MsExpr *iter, const MsStmt *each, MsStmts body, MsLiveSet after) {
  MsLiveSet head = live_clone(p, &after); uint32_t var = 0;
  const bool has_var = each != NULL && ms_bind_of(p->facts, each->id, &var);
  for (int round = 0; round < 2; round++) {
    if (round == 0) p->gathering++;
    else if (p->gathering != 0) break;
    ms_live_stack_push(&p->breaks, live_clone(p, &after));
    MsLiveSet bend = live_clone(p, &head);
    if (p->borrow_mode && has_var) live_insert(&bend, place_of(p, var), each->id);
    ms_live_stack_push(&p->continues, live_clone(p, &bend));
    MsLiveSet entry = live_block(p, body, bend), pop = {0};
    if (ms_live_stack_pop(&p->continues, &pop)) live_end(p, &pop);
    if (ms_live_stack_pop(&p->breaks, &pop)) live_end(p, &pop);
    if (has_var) remove_group(p, &entry, var, NO_PLACE);
    live_join(&entry, &after);
    if (cond != NULL) live_expr(p, cond, &entry);
    live_join(&head, &entry); live_end(p, &entry);
    if (round == 0) p->gathering--;
  }
  live_end(p, &after);
  if (iter != NULL) live_expr(p, iter, &head);
  return head;
}

static MsLiveSet walk_live_stmt(MsLivePass *p, const MsStmt *s, MsLiveSet live) {
  uint32_t b = 0;
  switch ((MsStmtKind)s->kind) {
  case MS_S_BIND: walk_pat(p, s->u.bind.pattern, &live, false); live_expr(p, s->u.bind.value, &live); return live;
  case MS_S_ASSIGN: {
    live_answer(p, s->id, &live);
    const MsExpr *target = s->u.assign.target, *root = NULL; uint32_t place = 0;
    if (!s->u.assign.member_target) {
      if (ms_bind_of(p->facts, s->id, &b)) { if (p->borrow_mode) live_insert(&live, place_of(p, b), s->id); else remove_group(p, &live, b, NO_PLACE); }
    } else if (target->kind == MS_E_MEMBER && field_chain(p, target, true, &root, &b, &place)) {
      remove_group(p, &live, b, p->places.ptr[place].parent);
      live_record(p, root->id, b, place, &live);
      if (p->borrow_mode) live_insert(&live, place_of(p, b), s->id);
    } else live_expr(p, target, &live);
    live_expr(p, s->u.assign.value, &live);
    return live;
  }
  case MS_S_CALL: live_expr(p, s->u.expr, &live); return live;
  case MS_S_RETURN: live_end(p, &live); live = live_clone(p, &p->exit); if (s->u.expr != NULL) live_expr(p, s->u.expr, &live); return live;
  case MS_S_BREAK: live_end(p, &live); return p->breaks.len == 0 ? (MsLiveSet){0} : live_clone(p, &p->breaks.ptr[p->breaks.len - 1]);
  case MS_S_CONTINUE: live_end(p, &live); return p->continues.len == 0 ? (MsLiveSet){0} : live_clone(p, &p->continues.ptr[p->continues.len - 1]);
  case MS_S_IF: {
    MsLiveSet bl = live_clone(p, &live);
    if (p->borrow_mode && s->u.branch.is_mutable) walk_pat(p, s->u.branch.binding, &bl, true);
    MsLiveSet joined = live_block(p, s->u.branch.body, bl);
    walk_pat(p, s->u.branch.binding, &joined, false);
    MsLiveSet other = live_block(p, s->u.branch.else_body, live);
    live_join(&joined, &other); live_end(p, &other);
    live_expr(p, s->u.branch.cond, &joined);
    return joined;
  }
  case MS_S_WHILE: return looping(p, s->u.loop.cond, NULL, NULL, s->u.loop.body, live);
  case MS_S_FOR:   return looping(p, NULL, s->u.each.iter, s, s->u.each.body, live);
  }
  return live;
}

static MsLiveSet live_block(MsLivePass *p, MsStmts body, MsLiveSet live) {
  for (uint32_t i = body.len; i > 0; i--) live = walk_live_stmt(p, body.ptr[i - 1], live);
  return live;
}

static void run_live_walk(MsLivePass *p, MsStmts body) {
  MsLiveSet end = live_block(p, body, (MsLiveSet){0});
  live_end(p, &end); free_live_stack(&p->breaks); free_live_stack(&p->continues); live_end(p, &p->exit);
  free_live_stack(&p->spare); live_place_list_free(&p->places); live_place_map_free(&p->roots); live_place_map_free(&p->parts);
}

MsLiveness ms_live_compute(const MsFacts *facts, const MsNames *names, MsStmts body) {
  MsLiveness out = {0};
  MsLivePass p = {.facts = facts, .names = names, .out = &out};
  run_live_walk(&p, body);
  return out;
}

static int64_t cmp_query(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  const MsLiveQuery *q = (const MsLiveQuery *)(const void *)env;
  const uint32_t ia = *(const uint32_t *)(const void *)a, ib = *(const uint32_t *)(const void *)b;
  return q[ia].at < q[ib].at ? -1 : q[ia].at > q[ib].at;
}

void ms_live_compute_queries(const MsFacts *facts, const MsNames *names, MsStmts body, MsLiveQuery *queries, size_t query_count) {
  if (query_count == 0) return;
  MsArena arena = ms_arena_new();
  uint32_t *order = MS_ARENA_NEW_ARRAY(&arena, uint32_t, query_count);
  for (size_t i = 0; i < query_count; i++) { queries[i].live_after = false; order[i] = (uint32_t)i; }
  ms_sort((uint8_t *)(void *)order, query_count, sizeof *order, cmp_query, (uint8_t *)(void *)queries);
  MsLivePass p = {.facts = facts, .names = names, .queries = queries, .query_order = order, .query_count = query_count, .borrow_mode = true};
  run_live_walk(&p, body);
  ms_arena_free(&arena);
}

void ms_liveness_free(MsLiveness *liveness) { ms_live_map_free(&liveness->uses); }
