/* compiler/own/own_cache.c: borrowed error relays and overlapping call operands. */
#include "base/alloc.h"
#include "compiler/own/own_internal.h"
#include "compiler/syntax/parse.h"

/* ---- borrowed error relays & function value escapes ---- */

typedef struct Relays {
  MsCheckProgram *program; MsClassifier *classes; uint32_t module;
  const MsFacts *facts; const MsExpr *callee, *applied;
  MsBindIdList views; uint64_t moving; bool ref_result;
} Relays;

static bool is_borrowed_param_place(const Relays *p, const MsExpr *place) {
  const MsExpr *root = ms_own_member_root(place);
  const MsRef *ref = ms_own_is_name(root) ? ms_facts_ref(p->facts, root->id) : NULL;
  if (ref == NULL) return false;
  if (ref->kind == MS_REF_LOCAL) { uint32_t b = 0; return ms_bind_of(p->facts, root->id, &b) && ms_bind_id_list_contains(&p->views, b); }
  return ref->kind == MS_REF_PARAM && !ms_own_bit(p->moving, ref->local);
}

static bool ty_reaches(MsCheckProgram *p, MsTy from, MsTy target, MsTyList *seen) {
  const MsTyTable *t = &p->types;
  if (from == MS_TY_NONE) return false;
  if (from == target) return true;
  const MsTyKind k = ms_ty_kind(t, from);
  if (k == MS_TY_VARIABLE || k == MS_TY_CONTRACT || k == MS_TY_FUNCTION) return true;
  for (size_t i = 0; i < seen->len; i++) if (seen->ptr[i] == from) return false;
  ms_ty_list_push(seen, from);
  for (size_t i = 0; i < ms_ty_arg_count(t, from); i++) if (ty_reaches(p, ms_ty_args(t, from)[i], target, seen)) return true;
  const MsDef *def = k == MS_TY_TYPE || k == MS_TY_ALTERNATIVE ? ms_check_def_of(p, from) : NULL;
  for (size_t i = 0; def != NULL && i < def->fields.len; i++) if (ty_reaches(p, ms_check_part_type(p, from, def, def->fields.ptr[i].ty), target, seen)) return true;
  for (size_t i = 0; def != NULL && i < def->cases.len; i++)
    for (size_t at = 0; at < def->cases.ptr[i].fields.len; at++) if (ty_reaches(p, ms_check_part_type(p, from, def, def->cases.ptr[i].fields.ptr[at].ty), target, seen)) return true;
  return false;
}

static bool borrows_a_place(const Relays *p, const MsExpr *call_e, MsTy error) {
  const MsCall *call = ms_facts_call(p->facts, call_e->id); MsExpr *left = NULL, *at = NULL;
  const MsFunc *fn = call != NULL && call->callee.kind == MS_REF_FUNCTION ? ms_own_find_func(p->program, &call->callee) : NULL;
  if (fn == NULL || fn->external || fn->bodiless || !ms_own_result_is_borrowed(p->program, call->callee.decl.module, call->callee.decl.node)) return false;
  const uint64_t mask = ms_own_result_borrow_mask(p->program, call->callee.decl.module, call->callee.decl.node);
  for (uint32_t i = 0; i < call->arg_count && i < 63; i++) {
    bool is_recv = false;
    const MsExpr *w = ms_own_bit(mask, i) ? ms_own_call_arg_expr(call_e, &call->args[i], &is_recv) : NULL;
    if (w == NULL || is_recv || !(is_borrowed_param_place(p, w) || w->kind == MS_E_NAME || w->kind == MS_E_MEMBER || ms_expr_index(w, &left, &at))) continue;
    MsTyList seen = {0}; const bool ok = ty_reaches(p->program, ms_facts_type(p->facts, w->id), error, &seen);
    ms_ty_list_free(&seen);
    if (ok) return true;
  }
  return false;
}

static bool relays_borrowed_error(const Relays *p, const MsExpr *op) {
  const MsTy ty = ms_facts_type(p->facts, op->id);
  const MsDef *def = ty != MS_TY_NONE && ms_ty_is(&p->program->types, ty, MS_BUILTIN_Result) ? ms_check_def_of(p->program, ty) : NULL;
  const MsTy error = def != NULL && def->cases.len == 2 && def->cases.ptr[1].fields.len == 1 ? def->cases.ptr[1].fields.ptr[0].ty : MS_TY_NONE;
  if (error == MS_TY_NONE) return false;
  return op->kind == MS_E_CALL ? borrows_a_place(p, op, error) : is_borrowed_param_place(p, op);
}

static bool fn_holds_arg(const Relays *p, MsTy ty, bool need_var_look) {
  const MsTyTable *t = &p->program->types;
  if (ty == MS_TY_NONE || ms_ty_kind(t, ty) != MS_TY_FUNCTION) return false;
  bool holds = false, keeps = !need_var_look;
  for (size_t i = 0; i < ms_ty_param_count(t, ty); i++) {
    const MsTyParam *pm = &ms_ty_params(t, ty)[i];
    holds = holds || ((pm->flags & MS_PARAM_HOLD) != 0 && (pm->flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) == 0);
    keeps = keeps || ((pm->flags & MS_PARAM_VAR) != 0 && ms_own_look_record(p->program, pm->ty));
  }
  return holds && keeps;
}

static void check_function_value(Relays *p, const MsExpr *name, const MsExpr *val) {
  const MsRef *ref = ms_facts_ref(p->facts, name->id); const MsTy ty = ms_facts_type(p->facts, val->id);
  if (ref == NULL || ref->kind != MS_REF_FUNCTION || ty == MS_TY_NONE || ms_ty_kind(&p->program->types, ty) != MS_TY_FUNCTION) return;
  if (fn_holds_arg(p, ty, true)) {
    ms_own_reportf(p->program, p->module, name->pos, MS_CHECK_TYPE, "`%E` stores a borrow of a `hold` argument in a `var` argument, and a function value cannot say that to its caller; call it directly", name);
  } else if (ms_own_result_is_borrowed(p->program, ref->decl.module, ref->decl.node) && !ms_ty_result_ref(&p->program->types, ty) &&
             ms_own_is_move_ty(p->classes, ms_ty_result(&p->program->types, ty))) {
    ms_own_reportf(p->program, p->module, name->pos, MS_CHECK_TYPE, "`%E` returns a borrow of its arguments, so as a function value its result would be a hidden copy; call it directly, or use it in place in a closure that reads the result without keeping it", name);
  }
}

static void relay_visit_stmt(void *ctx, const MsStmt *s) {
  Relays *p = ctx; uint32_t b = 0;
  if (s->kind == MS_S_BIND && !s->u.bind.is_mutable && s->u.bind.pattern->kind == MS_P_NAME && s->u.bind.value != NULL &&
      (s->u.bind.value->kind == MS_E_NAME || s->u.bind.value->kind == MS_E_MEMBER) &&
      is_borrowed_param_place(p, s->u.bind.value) && ms_bind_of(p->facts, s->u.bind.pattern->id, &b)) ms_bind_id_list_push(&p->views, b);
}

static void relay_visit_expr(void *ctx, const MsExpr *e) {
  Relays *p = ctx;
  if (e->kind == MS_E_CALL) p->callee = ms_own_unwrap_callable(e->u.call.callee);
  if (ms_own_is_try(e) && !p->ref_result && relays_borrowed_error(p, e->u.bin.left)) {
    ms_own_reportf(p->program, p->module, e->pos, MS_CODE(3000, 11),
                   e->u.bin.left->kind == MS_E_CALL
                       ? "the result of `%E` is a borrow of its arguments, so `?` cannot move its error out; take the error from an owner you can move, or handle it in place with `match`"
                       : "`%E` is a borrow, so `?` cannot move its error out; take the error from an owner you can move, or handle it in place with `match`", e->u.bin.left);
  }
  if (e->kind == MS_E_APPLY && ms_own_is_name(e->u.apply.left) && e->u.apply.left != p->callee) { p->applied = e->u.apply.left; check_function_value(p, e->u.apply.left, e); }
  if (ms_own_is_name(e) && e != p->callee && e != p->applied) check_function_value(p, e, e);
  if (e->kind == MS_E_MEMBER && e != p->callee && ms_own_is_method_value(p->facts, e) &&
      ms_own_method_mutates(p->program, p->facts, e, false) && fn_holds_arg(p, ms_facts_type(p->facts, e->id), false) &&
      ms_own_look_record(p->program, ms_facts_type(p->facts, e->u.member.left->id))) {
    ms_own_reportf(p->program, p->module, e->pos, MS_CHECK_TYPE, "`%E` stores a borrow of a `hold` argument in `%E`, and a function value cannot say that to its caller; call it directly", e, e->u.member.left);
  }
}

static void relay_callable(void *ctx, const MsOwnCallable *c) {
  Relays *p = ctx;
  p->ref_result = c->func != NULL && ms_own_result_is_borrowed(p->program, p->module, c->node);
  p->moving = c->func != NULL ? ms_own_moving_mask(p->facts, c->params, c->consuming) : 0;
  ms_walk_callable(&(MsVisitor){.ctx = p, .expr = relay_visit_expr, .stmt = relay_visit_stmt}, c->params, c->body);
  p->ref_result = false; p->moving = 0;
}

void ms_own_relays(MsCheckProgram *program, MsClassifier *classes, uint32_t m) {
  if (m >= program->user_modules || !ms_check_is_user_module(program, m)) return;
  Relays p = {.program = program, .classes = classes, .module = m, .facts = &program->modules.ptr[m].facts};
  ms_own_walk_module(program->modules.ptr[m].tree, MS_OWN_CALL_TESTS, relay_callable,
                     &(MsVisitor){.ctx = &p, .expr = relay_visit_expr, .stmt = relay_visit_stmt}, &p);
  ms_bind_id_list_free(&p.views);
}

/* ---- overlapping call operands ---- */

typedef enum Mode { MODE_BORROW, MODE_MOVE, MODE_MUTATE } Mode;
typedef enum OperandKind { OP_RECEIVER, OP_CALLEE, OP_ARGUMENT } OperandKind;
typedef struct Held { MsOwnPlace place; bool write; } Held;
typedef struct BoundFn { uint32_t binding; const MsExpr *value; } BoundFn;
MS_LIST_DEFINE(HeldList, held_list, Held)
MS_LIST_DEFINE(PlaceList, place_list, MsOwnPlace)
MS_LIST_DEFINE(BoundFnList, bound_fn_list, BoundFn)
typedef struct Operand { OperandKind kind; const MsExpr *expr; HeldList held; PlaceList passing; } Operand;
MS_LIST_DEFINE(OperandList, operand_list, Operand)
typedef struct Overlaps { MsCheckProgram *program; MsClassifier *classes; uint32_t module; const MsFacts *facts; BoundFnList bound_fns; } Overlaps;

static void selecting_keys(Overlaps *p, const MsExpr *e, HeldList *out) {
  MsExpr *left = NULL, *idx = NULL;
  if (e->kind == MS_E_MEMBER) selecting_keys(p, e->u.member.left, out);
  else if (ms_expr_index(e, &left, &idx)) {
    selecting_keys(p, left, out);
    MsOwnPlace key;
    if (!ms_own_is_copy_expr(p->classes, p->facts, idx) && ms_own_place_of(p->facts, p->program->names, idx, true, &key)) held_list_push(out, (Held){key, false});
  }
}
static void held_of(Overlaps *p, const MsExpr *e, Mode mode, HeldList *out) {
  MsOwnPlace pl;
  if (e->kind != MS_E_LAMBDA && (mode == MODE_MUTATE || !ms_own_is_copy_expr(p->classes, p->facts, e)) &&
      ms_own_place_of(p->facts, p->program->names, e, true, &pl)) { held_list_push(out, (Held){pl, mode != MODE_BORROW}); selecting_keys(p, e, out); }
}
static Mode mode_of_flags(uint8_t fl) { return (fl & MS_PARAM_VAR) != 0 ? MODE_MUTATE : (fl & MS_PARAM_MOVE) != 0 ? MODE_MOVE : MODE_BORROW; }
static Mode receiver_mode(Overlaps *p, const MsExpr *call, const MsCallArg *arg) {
  const Mode d = mode_of_flags(arg->flags);
  if (d != MODE_BORROW) return d;
  const MsTyTable *t = &p->program->types;
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsTy ty = ms_facts_type(p->facts, call->u.call.args.ptr[i].value->id);
    if (ty == MS_TY_NONE || ms_ty_kind(t, ty) != MS_TY_FUNCTION) continue;
    for (size_t k = 0; k < ms_ty_param_count(t, ty); k++) if ((ms_ty_params(t, ty)[k].flags & MS_PARAM_VAR) != 0) return MODE_MUTATE;
  }
  return MODE_BORROW;
}

typedef struct Collect { Overlaps *p; PlaceList *out; uint32_t lambdas; } Collect;
static void collect_stmt(void *ctx, const MsStmt *s) {
  Collect *c = ctx; MsOwnPlace pl;
  if (c->lambdas != 0 || s->kind != MS_S_ASSIGN) return;
  if (s->u.assign.member_target) { if (ms_own_place_of(c->p->facts, c->p->program->names, s->u.assign.target, true, &pl)) place_list_push(c->out, pl); return; }
  const MsRef *ref = ms_facts_ref(c->p->facts, s->id);
  if (ref != NULL && (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM)) place_list_push(c->out, (MsOwnPlace){.root = ref->decl.node});
}
static void collect_expr(void *ctx, const MsExpr *e) {
  Collect *c = ctx;
  if (e->kind == MS_E_LAMBDA) { c->lambdas++; return; }
  if (c->lambdas != 0 || e->kind != MS_E_CALL) return;
  const MsCall *fact = ms_facts_call(c->p->facts, e->id);
  if (fact == NULL || fact->constructor) return;
  for (uint32_t i = 0; i < fact->arg_count; i++) {
    bool is_recv = false; const MsExpr *v = ms_own_call_arg_expr(e, &fact->args[i], &is_recv);
    if (v == NULL) continue;
    const Mode m = is_recv ? receiver_mode(c->p, e, &fact->args[i]) : mode_of_flags(fact->args[i].flags);
    MsOwnPlace pl;
    if (m != MODE_BORROW && (m == MODE_MUTATE || !ms_own_is_copy_expr(c->p->classes, c->p->facts, v)) && ms_own_place_of(c->p->facts, c->p->program->names, v, true, &pl)) place_list_push(c->out, pl);
  }
}
static void collect_leave(void *ctx, const MsExpr *e) { if (e->kind == MS_E_LAMBDA && ((Collect *)ctx)->lambdas > 0) ((Collect *)ctx)->lambdas--; }

static void lambda_held(Overlaps *p, const MsExpr *lam, HeldList *out) {
  PlaceList writes = {0}; Collect col = {p, &writes, 0};
  ms_walk_block(&(MsVisitor){.ctx = &col, .stmt = collect_stmt, .expr = collect_expr, .leave_expr = collect_leave}, lam->u.lambda.body);
  MsBindIdList caps = ms_bind_captures(p->facts, lam);
  for (size_t i = 0; i < caps.len; i++) {
    bool written = false;
    for (size_t at = 0; at < writes.len; at++) if (writes.ptr[at].root == caps.ptr[i]) { held_list_push(out, (Held){writes.ptr[at], true}); written = true; }
    if (!written && ms_own_is_move_ty(p->classes, ms_facts_type(p->facts, caps.ptr[i]))) held_list_push(out, (Held){{.root = caps.ptr[i]}, false});
  }
  ms_bind_id_list_free(&caps); place_list_free(&writes);
}
static bool callable_held(Overlaps *p, const MsExpr *e, HeldList *out, uint32_t depth) {
  const MsExpr *in = ms_own_unwrap_callable(e);
  if (in == NULL) return false;
  if (in->kind == MS_E_LAMBDA) { lambda_held(p, in, out); return true; }
  if (ms_own_is_method_value(p->facts, in)) {
    MsOwnPlace recv;
    if (ms_own_place_of(p->facts, p->program->names, in->u.member.left, true, &recv)) {
      const bool w = ms_own_method_mutates(p->program, p->facts, in, true);
      if (w || !ms_own_is_copy_expr(p->classes, p->facts, in->u.member.left)) { held_list_push(out, (Held){recv, w}); selecting_keys(p, in->u.member.left, out); }
    }
    return true;
  }
  uint32_t b = 0;
  if (ms_own_is_name(in) && depth < 8 && ms_bind_of(p->facts, in->id, &b)) {
    for (size_t i = 0; i < p->bound_fns.len; i++) if (p->bound_fns.ptr[i].binding == b) (void)callable_held(p, p->bound_fns.ptr[i].value, out, depth + 1);
  }
  return false;
}
static void collect_bound_stmt(void *ctx, const MsStmt *s) {
  Overlaps *p = ctx; uint32_t b = 0; const MsExpr *rhs = NULL;
  if (s->kind == MS_S_BIND && s->u.bind.pattern->kind == MS_P_NAME && s->u.bind.value != NULL) { b = s->u.bind.pattern->id; rhs = s->u.bind.value; }
  else if (s->kind == MS_S_ASSIGN && !s->u.assign.member_target && s->u.assign.value != NULL && ms_bind_of(p->facts, s->id, &b)) rhs = s->u.assign.value;
  const MsExpr *in = ms_own_unwrap_callable(rhs);
  if (in != NULL && (in->kind == MS_E_LAMBDA || ms_own_is_method_value(p->facts, in) ||
      (ms_own_is_name(in) && ms_facts_type(p->facts, in->id) != MS_TY_NONE && ms_ty_kind(&p->program->types, ms_facts_type(p->facts, in->id)) == MS_TY_FUNCTION))) {
    bound_fn_list_push(&p->bound_fns, (BoundFn){b, rhs});
  }
}
static void append_operand(const Overlaps *p, MsStrBuild *out, const Operand *op) {
  if (op->expr->kind == MS_E_LAMBDA) ms_own_appendf(p->program, out, "the closure at %u:%u", op->expr->pos.line, op->expr->pos.column);
  else ms_own_appendf(p->program, out, "%s%E`", op->kind == OP_RECEIVER ? "the receiver `" : op->kind == OP_CALLEE ? "the called value `" : "argument `", op->expr);
}
static bool clashes(const OperandList *ops, size_t first, const MsOwnPlace *pl, bool held, size_t *other) {
  for (size_t i = 0; i < ops->len; i++) {
    if (i == first) continue;
    for (size_t at = 0; at < ops->ptr[i].held.len; at++) {
      const Held *e = &ops->ptr[i].held.ptr[at];
      if (ms_own_places_overlap(&e->place, pl) && (held || !e->write || e->place.count != 0)) { *other = i; return true; }
    }
  }
  return false;
}
static Operand *add_operand(OperandList *ops, OperandKind kind, const MsExpr *e) {
  operand_list_push(ops, (Operand){.kind = kind, .expr = e});
  return &ops->ptr[ops->len - 1];
}
static void ov_visit_expr(void *ctx, const MsExpr *call) {
  if (call->kind != MS_E_CALL) return;
  Overlaps *p = ctx; const MsCall *fact = ms_facts_call(p->facts, call->id);
  if (fact == NULL || fact->constructor) return;
  const MsExpr *callee = call->u.call.callee; OperandList ops = {0};
  if (ms_own_is_name(callee)) {
    uint32_t b = 0; MsOwnPlace pl;
    if (ms_bind_of(p->facts, callee->id, &b) && ms_own_place_of(p->facts, p->program->names, callee, true, &pl)) {
      Operand *op = add_operand(&ops, OP_CALLEE, callee); held_list_push(&op->held, (Held){pl, false}); (void)callable_held(p, callee, &op->held, 0);
    }
  } else if (callee->kind == MS_E_LAMBDA) lambda_held(p, callee, &add_operand(&ops, OP_CALLEE, callee)->held);
  const bool store = callee->kind == MS_E_MEMBER && ms_span_is_text(ms_names_span(p->program->names, callee->u.member.name), MS_INDEX_SET);
  bool first_arg = true;
  for (uint32_t i = 0; i < fact->arg_count; i++) {
    bool is_recv = false; const MsExpr *v = ms_own_call_arg_expr(call, &fact->args[i], &is_recv);
    if (v == NULL) continue;
    if (is_recv) {
      if (callee->kind == MS_E_MEMBER) held_of(p, v, receiver_mode(p, call, &fact->args[i]), &add_operand(&ops, OP_RECEIVER, v)->held);
      continue;
    }
    Operand *op = add_operand(&ops, OP_ARGUMENT, v);
    if (!callable_held(p, v, &op->held, 0)) { held_of(p, v, mode_of_flags(fact->args[i].flags), &op->held); if (store && first_arg) held_of(p, v, MODE_BORROW, &op->held); }
    first_arg = false;
  }
  bool any = false;
  for (size_t i = 0; i < ops.len; i++) any = any || ops.ptr[i].held.len != 0;
  if (any) {
    const MsSpan context = callee->kind == MS_E_MEMBER ? ms_names_span(p->program->names, callee->u.member.name)
                         : ms_own_is_name(callee) ? ms_names_span(p->program->names, callee->u.sym) : ms_span_of_text("the callee");
    for (size_t i = 0; i < ops.len; i++) {
      Collect col = {p, &ops.ptr[i].passing, 0};
      ms_walk_expr(&(MsVisitor){.ctx = &col, .stmt = collect_stmt, .expr = collect_expr, .leave_expr = collect_leave}, ops.ptr[i].expr);
    }
    for (size_t i = 0; i < ops.len; i++) {
      const Operand *op = &ops.ptr[i]; size_t other = 0; bool found = false;
      for (size_t at = 0; !found && at < op->held.len; at++) found = op->held.ptr[at].write && clashes(&ops, i, &op->held.ptr[at].place, true, &other);
      for (size_t at = 0; !found && at < op->passing.len; at++) found = clashes(&ops, i, &op->passing.ptr[at], false, &other);
      if (!found) continue;
      MsStrBuild text = ms_strbuild_new();
      append_operand(p, &text, op); ms_own_appendf(p->program, &text, " of `%S` is moved or changed in place but overlaps ", context);
      append_operand(p, &text, &ops.ptr[other]);
      ms_strbuild_append_text(&text, "; a moved or changed value cannot also be read or changed through another operand, so pass distinct variables, or finish with one operand before using the other");
      ms_check_report(p->program, p->module, call->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
      break;
    }
  }
  for (size_t i = 0; i < ops.len; i++) { held_list_free(&ops.ptr[i].held); place_list_free(&ops.ptr[i].passing); }
  operand_list_free(&ops);
}
void ms_own_overlaps(MsCheckProgram *program, MsClassifier *classes, uint32_t m) {
  Overlaps p = {.program = program, .classes = classes, .module = m, .facts = &program->modules.ptr[m].facts};
  const MsModule *tree = program->modules.ptr[m].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    p.bound_fns.len = 0;
    ms_walk_decl(&(MsVisitor){.ctx = &p, .stmt = collect_bound_stmt}, tree->decls[i]);
    ms_walk_decl(&(MsVisitor){.ctx = &p, .expr = ov_visit_expr}, tree->decls[i]);
  }
  bound_fn_list_free(&p.bound_fns);
}
