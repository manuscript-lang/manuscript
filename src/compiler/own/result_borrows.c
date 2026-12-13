/* compiler/own/result_borrows.c: result-borrow masks, mixed return reporting, and escaping-closure settlement. */
#include "base/alloc.h"
#include "compiler/check/properties.h"
#include "compiler/own/own_internal.h"
#include "compiler/syntax/walk.h"

/* ---- result-borrow masks & mixed returns ---- */

typedef struct Returns { MsExprPtrList values; uint32_t lambdas; } Returns;
static void push_return(void *ctx, const MsExpr *v) { ms_expr_ptr_list_push(&((Returns *)ctx)->values, v); }
static void collect_return(void *ctx, const MsStmt *s) { Returns *r = ctx; if (s->kind == MS_S_RETURN && r->lambdas == 0) ms_each_returned(s->u.expr, push_return, r); }
static void enter_lambda(void *ctx, const MsExpr *e) { ((Returns *)ctx)->lambdas += e->kind == MS_E_LAMBDA ? 1u : 0u; }
static void leave_lambda(void *ctx, const MsExpr *e) { ((Returns *)ctx)->lambdas -= e->kind == MS_E_LAMBDA ? 1u : 0u; }

typedef struct Reach { uint64_t mask; bool owned; } Reach;
typedef struct View { uint32_t local; const MsExpr *source; } View;
MS_LIST_DEFINE(ReachList, reach_list, Reach)
MS_LIST_DEFINE(ViewList, view_list, View)

typedef struct Pass {
  ViewList views; uint32_t depth, self_module;
  MsCheckProgram *program; MsClassifier *classes; const MsFacts *facts;
  bool method, look_receiver; MsName self_name;
  const MsExpr *lambda; MsBindIdList captures; const MsTy *written;
} Pass;

static Reach join_r(Reach l, Reach r) { return (Reach){l.mask | r.mask, l.owned || r.owned}; }
static const Reach NEUTRAL = {0, false}, OWNED = {0, true};
#define CAPTURED (UINT64_C(1) << 62)

static Reach classify(Pass *p, const MsExpr *e);

static int position_of(const Pass *p, const MsExpr *name) {
  uint32_t local = 0;
  if (!ms_own_is_param(p->facts, name->id, &local)) return -1;
  if (p->method && name->u.sym == p->self_name) return 0;
  const MsParams *own = p->lambda != NULL ? &p->lambda->u.lambda.params : NULL;
  if (own != NULL && (local >= own->len || own->ptr[local]->name != name->u.sym)) return -1;
  const uint32_t pos = local + (p->method ? 1u : 0u);
  return pos < 62 ? (int)pos : -1;
}
static void add_view(Pass *p, uint32_t local, const MsExpr *src) { view_list_push(&p->views, (View){local, src}); }

static bool is_element(const Pass *p, const MsExpr *e, const MsExpr **container) {
  MsExpr *base = NULL, *pos = NULL;
  if (!ms_expr_index(e, &base, &pos)) return false;
  const MsTy ty = ms_facts_type(p->facts, base->id);
  *container = base;
  return ms_ty_is(&p->program->types, ty, MS_BUILTIN_List) || ms_ty_is(&p->program->types, ty, MS_BUILTIN_Map);
}

static void view_stmt(void *ctx, const MsStmt *s) {
  Pass *p = ctx; const MsExpr *dummy = NULL; uint32_t local = 0;
  if (s->kind == MS_S_IF && s->u.branch.binding != NULL && s->u.branch.binding->kind == MS_P_NAME) {
    if (ms_own_is_local(p->facts, s->u.branch.binding->id, &local)) add_view(p, local, s->u.branch.cond);
  } else if (s->kind == MS_S_FOR && (s->u.each.iter->kind == MS_E_NAME || s->u.each.iter->kind == MS_E_MEMBER)) {
    if (ms_own_is_local(p->facts, s->id, &local)) add_view(p, local, s->u.each.iter);
  } else if (s->kind == MS_S_BIND && s->u.bind.pattern->kind == MS_P_NAME && s->u.bind.value != NULL) {
    const MsExpr *v = s->u.bind.value;
    const bool plain = !s->u.bind.is_mutable && (v->kind == MS_E_NAME || v->kind == MS_E_MEMBER || is_element(p, v, &dummy) || v->kind == MS_E_CALL || ms_own_is_try(v)) &&
                       !(v->kind == MS_E_MEMBER && ms_facts_use(p->facts, v->id) == MS_USE_MOVE);
    if ((plain || ms_own_holds_borrows(p->program, p->facts, v)) && ms_own_is_local(p->facts, s->u.bind.pattern->id, &local)) add_view(p, local, v);
  } else if (s->kind == MS_S_ASSIGN && s->u.assign.value != NULL && ms_own_holds_borrows(p->program, p->facts, s->u.assign.value)) {
    const MsExpr *root = s->u.assign.member_target && s->u.assign.target != NULL ? ms_own_place_root(s->u.assign.target, NULL) : NULL;
    if (s->u.assign.member_target ? ms_own_is_name(root) && ms_own_is_local(p->facts, root->id, &local) : ms_own_is_local(p->facts, s->id, &local)) {
      add_view(p, local, s->u.assign.value);
    }
  }
}

static void view_expr(void *ctx, const MsExpr *e) {
  Pass *p = ctx; uint32_t local = 0;
  const MsExpr *recv = ms_own_call_receiver(e);
  const MsCall *fact = recv != NULL ? ms_facts_call(p->facts, e->id) : NULL;
  if (fact != NULL && ms_own_is_name(recv) && ms_own_is_local(p->facts, recv->id, &local)) {
    for (uint32_t i = 0; i < e->u.call.args.len; i++) {
      const MsExpr *v = e->u.call.args.ptr[i].value; const MsCallArg *arg = ms_own_call_arg_for(fact, v, NULL);
      if (arg != NULL && (arg->flags & MS_PARAM_MOVE) != 0 && ms_own_look_record(p->program, ms_facts_type(p->facts, v->id))) add_view(p, local, v);
    }
  }
  const MsCall *made = e->kind == MS_E_CALL ? ms_facts_call(p->facts, e->id) : NULL;
  for (uint32_t at = 0; made != NULL && at < made->arg_count; at++) {
    const MsExpr *place = (made->args[at].flags & MS_PARAM_VAR) != 0 ? ms_own_call_arg_expr(e, &made->args[at], NULL) : NULL;
    const MsExpr *root = place != NULL ? ms_own_place_root(place, NULL) : NULL;
    if (!ms_own_is_name(root) || !ms_own_is_local(p->facts, root->id, &local) || !ms_own_look_record(p->program, ms_facts_type(p->facts, place->id))) continue;
    for (uint32_t o = 0; o < made->arg_count; o++) {
      const MsExpr *g = o != at && (made->args[o].flags & MS_PARAM_VAR) == 0 ? ms_own_call_arg_expr(e, &made->args[o], NULL) : NULL;
      if (g != NULL && (ms_own_stored_borrow(p->facts, g) || (made->args[o].flags & MS_PARAM_HOLD) != 0)) add_view(p, local, g);
    }
  }
  for (uint32_t arm = 0; e->kind == MS_E_MATCH && arm < e->u.match.arms.len; arm++) {
    const MsArm *one = e->u.match.arms.ptr[arm]; const MsRef *bound = ms_facts_ref(p->facts, one->id);
    for (uint32_t at = 0; bound != NULL && bound->kind == MS_REF_CASE && at < one->bindings.len; at++) add_view(p, bound->local + at, e->u.match.scrutinee);
  }
}

static bool captured(const Pass *p, const MsExpr *name) {
  uint32_t b = 0;
  return p->lambda != NULL && ms_own_is_name(name) && ms_bind_of(p->facts, name->id, &b) &&
         ms_bind_id_list_contains(&p->captures, b) && !ms_own_look_record(p->program, ms_facts_type(p->facts, name->id));
}

static Reach classify_place(Pass *p, const MsExpr *e) {
  const MsExpr *root = e, *cont = NULL;
  for (;;) { if (root->kind == MS_E_MEMBER) root = root->u.member.left; else if (is_element(p, root, &cont)) root = cont; else break; }
  if (!ms_own_is_name(root)) return OWNED;
  const MsRef *ref = ms_facts_ref(p->facts, root->id);
  if (ref != NULL && ref->kind != MS_REF_PARAM && ref->kind != MS_REF_LOCAL) return NEUTRAL;
  if (root != e && captured(p, root)) return (Reach){CAPTURED, false};
  if (ref != NULL && ref->kind == MS_REF_LOCAL) {
    Reach joined = NEUTRAL; bool viewed = false;
    for (size_t i = 0; i < p->views.len; i++) {
      if (p->views.ptr[i].local == ref->local && p->depth < 8) { p->depth++; joined = join_r(joined, classify(p, p->views.ptr[i].source)); p->depth--; viewed = true; }
    }
    const MsTy held = ms_facts_type(p->facts, root->id);
    return viewed || (root == e && held != MS_TY_NONE && ms_own_look_record(p->program, held)) ? joined : OWNED;
  }
  const int pos = position_of(p, root);
  return pos < 0 ? OWNED : (Reach){UINT64_C(1) << pos, false};
}

static Reach classify_call(Pass *p, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(p->facts, call->id);
  if (fact == NULL) return OWNED;
  const MsRefKind kind = fact->callee.kind;
  const MsTy made = ms_facts_type(p->facts, call->id);
  if (kind == MS_REF_CASE && !ms_own_is_wrap_ty(p->program, made)) return OWNED;
  const bool fn_val = kind != MS_REF_CASE && !ms_own_is_value_ref(kind) && ms_own_fn_returns_ref(&p->program->types, fact->callee_ty);
  if (kind != MS_REF_CASE && !ms_own_is_value_ref(kind) && !fn_val) return OWNED;
  const MsExpr *callee = call->u.call.callee;
  const bool recv = callee->kind == MS_E_MEMBER && !ms_ref_is_namespace_target(&fact->callee) && kind != MS_REF_CASE && !fn_val;
  const bool carries = made != MS_TY_NONE && ms_own_look_record(p->program, made);
  Reach out = NEUTRAL; uint32_t pos = 0;
  if (recv) {
    const MsExpr *self = callee->u.member.left;
    if (kind == MS_REF_CASE || ms_own_call_borrows(p->program, fact, 0) || (carries && ms_own_holds_borrows(p->program, p->facts, self))) out = join_r(out, classify(p, self));
    pos = 1;
  }
  for (uint32_t i = 0; i < call->u.call.args.len; i++, pos++) {
    const MsExpr *v = call->u.call.args.ptr[i].value;
    if (kind == MS_REF_CASE || ms_own_call_borrows(p->program, fact, pos) || (carries && ms_own_holds_borrows(p->program, p->facts, v))) out = join_r(out, classify(p, v));
  }
  return (out.mask != 0 || out.owned) ? out : (carries ? NEUTRAL : OWNED);
}

static Reach classify(Pass *p, const MsExpr *e) {
  if (!ms_class_owns_memory(p->facts, p->classes, e) && !ms_own_stored_borrow(p->facts, e)) return NEUTRAL;
  if ((e->kind == MS_E_LIST || e->kind == MS_E_MAP) && ms_own_holds_borrows(p->program, p->facts, e) && !ms_own_stored_borrow(p->facts, e)) {
    Reach out = NEUTRAL;
    for (uint32_t i = 0; e->kind == MS_E_LIST && i < e->u.list.len; i++) out = join_r(out, classify(p, e->u.list.ptr[i]));
    for (uint32_t i = 0; e->kind == MS_E_MAP && i < e->u.map.len; i++) out = join_r(out, join_r(classify(p, e->u.map.ptr[i].key), classify(p, e->u.map.ptr[i].value)));
    return out;
  }
  if (e->kind == MS_E_NAME || e->kind == MS_E_MEMBER) return classify_place(p, e);
  if (ms_own_is_try(e)) return classify(p, e->u.bin.left);
  if (ms_own_is_nullable_or(p->program, p->facts, e)) {
    const MsExpr *fb = e->u.bin.right; const Reach pay = classify(p, e->u.bin.left);
    return (fb->kind == MS_E_NAME || fb->kind == MS_E_MEMBER) && e->u.bin.left->kind == MS_E_CALL && pay.mask != 0 ? join_r(pay, classify(p, fb)) : pay;
  }
  const MsExpr *cont = NULL;
  if (is_element(p, e, &cont)) return captured(p, cont) ? (Reach){CAPTURED, false} : classify(p, cont);
  return e->kind == MS_E_CALL ? classify_call(p, e) : OWNED;
}

typedef struct Reached { Reach all; const MsExpr *borrowed, *fresh; bool known, mixed; } Reached;
enum { CASE_OK = 1, CASE_ERROR = 2, CASE_ALL = 3 };

static uint32_t case_of(const Pass *p, const MsExpr *v) {
  const MsExpr *c = v->kind == MS_E_CALL ? v->u.call.callee : NULL;
  if (!ms_own_is_name(c)) return CASE_ALL;
  const MsSpan name = ms_names_span(p->program->names, c->u.sym);
  return ms_span_is_text(name, "ok") ? CASE_OK : ms_span_is_text(name, "error") ? CASE_ERROR : CASE_ALL;
}
static uint64_t param_positions(const Pass *p, MsParams params, bool fn_only) {
  uint64_t mask = 0;
  for (uint32_t i = 0; i < params.len; i++) {
    const uint32_t pos = i + (p->method ? 1u : 0u);
    if (pos >= 63) continue;
    if (fn_only) { const MsTy ty = ms_facts_type(p->facts, params.ptr[i]->id); if (ty != MS_TY_NONE && ms_ty_kind(&p->program->types, ty) == MS_TY_FUNCTION) mask |= UINT64_C(1) << pos; }
    else if (params.ptr[i]->moving) mask |= UINT64_C(1) << pos;
  }
  return mask;
}
static MsExprPtrList collect_returns(Pass *p, MsParams params, MsStmts body) {
  p->views.len = 0; p->depth = 0;
  ms_walk_callable(&(MsVisitor){.ctx = p, .stmt = view_stmt, .expr = view_expr}, params, body);
  Returns r = {0};
  ms_walk_block(&(MsVisitor){.ctx = &r, .stmt = collect_return, .expr = enter_lambda, .leave_expr = leave_lambda}, body);
  return r.values;
}
static Reached reached_by(Pass *p, MsParams params, const MsExprPtrList *vals, MsTy result) {
  Reached out = {.all = NEUTRAL, .known = vals->len != 0}; ReachList rs = {0};
  for (size_t i = 0; out.known && i < vals->len; i++) {
    const Reach r = classify(p, vals->ptr[i]); reach_list_push(&rs, r);
    out.all = join_r(out.all, r); out.mixed = out.mixed || (r.owned && r.mask != 0);
  }
  const uint64_t owned_params = param_positions(p, params, false);
  const bool view_res = result != MS_TY_NONE && ms_ty_kind(&p->program->types, result) == MS_TY_CONTRACT;
  for (size_t f = 0; out.known && !view_res && f < vals->len && out.fresh == NULL; f++) {
    if (!rs.ptr[f].owned || rs.ptr[f].mask != 0) continue;
    for (size_t b = 0; b < vals->len; b++) {
      if (result != MS_TY_NONE && ms_facts_type(p->facts, vals->ptr[b]->id) != result) continue;
      if ((rs.ptr[b].mask & ~owned_params) != 0 && (case_of(p, vals->ptr[f]) & case_of(p, vals->ptr[b])) != 0) {
        out.fresh = vals->ptr[f]; out.borrowed = vals->ptr[b]; break;
      }
    }
  }
  reach_list_free(&rs);
  return out;
}

static MsTy written_type(const Pass *p, const MsTypeRef *ref) { return ref != NULL && ref->id < p->facts->node_count ? p->written[ref->id] : MS_TY_NONE; }
static bool ref_result(const Pass *p, const MsTypeRef *t) {
  if (t == NULL) return false;
  if (t->is_ref || (p->written != NULL && ms_own_look_record(p->program, written_type(p, t)))) return true;
  return t->args.len >= 1 && ms_own_is_wrap_ref(p->program, t) && ref_result(p, t->args.ptr[0]);
}
static uint64_t declared_mask(const Pass *p, const MsFunc *fn, const MsMethod *m) {
  const bool rh = m != NULL && (m->holding || (p->look_receiver && ref_result(p, fn->result)));
  uint64_t mask = rh && p->method ? UINT64_C(1) : 0, flows = 0;
  if (m != NULL && m->consuming) for (uint32_t i = 0; i < m->receiver_args.len; i++) if (ms_own_writes_name(fn->result, m->receiver_args.ptr[i]->name)) { flows = 1; break; }
  for (uint32_t i = 0; i < fn->params.len; i++) { const uint32_t pos = i + (p->method ? 1u : 0u); if (pos < 63 && fn->params.ptr[i]->holding) mask |= UINT64_C(1) << pos; }
  const MsTypeRef *r = fn->result;
  const bool bare = r != NULL && r->kind == MS_TYPE_NAMED && r->args.len == 0 && !r->is_ref;
  return mask | flows | ((flows != 0 && bare) || ref_result(p, r) ? MS_RESULT_BORROWED : 0);
}
static bool holds_interface(const MsTyTable *t, MsTy ty) {
  if (ms_ty_kind(t, ty) == MS_TY_CONTRACT) return true;
  for (size_t i = 0; i < ms_ty_arg_count(t, ty); i++) if (holds_interface(t, ms_ty_args(t, ty)[i])) return true;
  return false;
}

static void report_declared(Pass *p, uint32_t mod, MsPos pos, const MsFunc *fn, const MsMethod *m, const Reached *found) {
  const MsParams params = fn->params;
  const uint64_t decl = declared_mask(p, fn, m), holds = decl & ~MS_RESULT_BORROWED;
  const MsTypeRef *made = fn->result;
  const bool carries = made != NULL && !made->is_ref && !(ms_own_is_wrap_ref(p->program, made) && ms_own_written_ok_is_ref(p->program, made));
  if ((decl & MS_RESULT_BORROWED) != 0 && holds == 0 && !(carries && found->known && found->all.mask == 0)) {
    ms_own_reportf(p->program, mod, pos, MS_CHECK_TYPE, "a `&` result points into an argument; mark that argument `hold`, or return an owned value"); return;
  }
  if (!found->known) return;
  const uint64_t moved = param_positions(p, params, false) | (m != NULL && m->consuming ? UINT64_C(1) : 0);
  const uint64_t used = found->all.mask & ~moved & ~param_positions(p, params, true) & ~MS_RESULT_BORROWED;
  for (uint32_t pos_i = 0; pos_i < 63; pos_i++) {
    if (!ms_own_bit(used, pos_i) || ms_own_bit(holds, pos_i)) continue;
    MsSpan pname = ms_span_of_text("self");
    if (!(p->method && pos_i == 0)) {
      const uint32_t idx = pos_i - (p->method ? 1u : 0u);
      if (idx >= params.len) return;
      pname = ms_names_span(p->program->names, params.ptr[idx]->name);
    }
    ms_own_reportf(p->program, mod, pos, MS_CHECK_TYPE, "the result is a part of `%S`, so the signature must say `hold` for it; write `hold` before it and `&` before the result type so the caller borrows it, or build a new value", pname);
    return;
  }
  if ((decl & MS_RESULT_BORROWED) == 0 && (used & holds) != 0 && !holds_interface(&p->program->types, written_type(p, fn->result))) {
    ms_own_reportf(p->program, mod, pos, MS_CHECK_TYPE, "the result is a part of a `hold` argument but its type is an owned value; write `&` before the result type to return the part as a borrow, or build a new value");
  } else if ((decl & MS_RESULT_BORROWED) != 0 && !(used == 0 && !found->all.owned)) {
    if (found->mixed && (used & holds) != 0) ms_own_reportf(p->program, mod, pos, MS_CHECK_TYPE, "a `&` result must be a part of a `hold` argument, but this body also puts a value it owns into the result; keep only parts of the held argument in the result, or return a new value built from them");
    else if (carries && found->all.owned) ms_own_reportf(p->program, mod, pos, MS_CHECK_TYPE, "the result keeps a borrow of a value this function owns, and that value is gone when the function returns; borrow from a `hold` parameter, or return values the result owns");
    else if ((used & holds) == 0) ms_own_reportf(p->program, mod, pos, MS_CHECK_TYPE, "a `&` result must be a part of a `hold` argument, but this body returns a new value; remove the `&` or return a part of the held argument");
  }
}

static void report_lambda(void *ctx, const MsExpr *e) {
  Pass *p = ctx; const MsTyTable *t = &p->program->types;
  const MsTy ty = e->kind == MS_E_LAMBDA ? ms_facts_type(p->facts, e->id) : MS_TY_NONE;
  if (ty == MS_TY_NONE || ms_ty_kind(t, ty) != MS_TY_FUNCTION) return;
  const bool ret_ref = ms_ty_result_ref(t, ty); const MsParams params = e->u.lambda.params;
  const MsExpr *outer = p->lambda; const MsBindIdList ocaps = p->captures;
  p->lambda = e; p->captures = ms_bind_captures(p->facts, e);
  MsExprPtrList vals = collect_returns(p, params, e->u.lambda.body);
  uint64_t used = 0;
  for (size_t i = 0; i < vals.len; i++) used |= vals.ptr[i]->kind == MS_E_CALL && !ms_own_holds_borrows(p->program, p->facts, vals.ptr[i]) ? 0 : classify(p, vals.ptr[i]).mask;
  ms_expr_ptr_list_free(&vals); ms_bind_id_list_free(&p->captures); p->lambda = outer; p->captures = ocaps;
  uint64_t handed = param_positions(p, params, true);
  for (uint32_t i = 0; i < params.len && i < ms_ty_param_count(t, ty) && i < 63; i++) {
    const uint8_t fl = ms_ty_params(t, ty)[i].flags;
    if ((fl & MS_PARAM_MOVE) != 0 || (ret_ref && (fl & MS_PARAM_HOLD) != 0)) handed |= UINT64_C(1) << i;
  }
  used &= ~handed & ~MS_RESULT_BORROWED;
  if ((used & CAPTURED) != 0) { ms_own_reportf(p->program, p->self_module, e->pos, MS_CHECK_TYPE, "the closure's result is a part of a value it captures, but a closure returns a new value; build one from the part, or use the part in place without returning it"); return; }
  for (uint32_t i = 0; i < params.len && i < 63; i++) {
    if (!ms_own_bit(used, i)) continue;
    ms_own_reportf(p->program, p->self_module, e->pos, MS_CHECK_TYPE,
                   ret_ref ? "the closure's result is a part of `%N`, which is not marked `hold`; mark the parameter `hold` so the result borrows it"
                           : "the closure's result is a part of `%N`, but a closure returns a new value; build one from the part, or use the part in place", params.ptr[i]->name);
    return;
  }
}

static void enter_callable(Pass *p, const MsOwnCallable *c) {
  p->method = c->method != NULL;
  p->look_receiver = c->method != NULL && c->decl->kind == MS_D_IMPL && p->written != NULL && ms_own_look_record(p->program, written_type(p, c->decl->u.impl.receiver));
}

static const MsExpr *carrier_of(Pass *p, const MsExpr *e, bool inside) {
  if (e->kind == MS_E_BINARY && e->op == MS_B_OR) { const MsExpr *l = carrier_of(p, e->u.bin.left, inside); return l != NULL ? l : carrier_of(p, e->u.bin.right, inside); }
  const MsExpr *root = e, *cont = NULL;
  for (;;) { if (root->kind == MS_E_MEMBER) root = root->u.member.left; else if (is_element(p, root, &cont)) root = cont; else break; }
  if (root->kind == MS_E_CALL) {
    const MsCall *fact = ms_facts_call(p->facts, root->id);
    if (fact == NULL || fact->callee.kind == MS_REF_CASE || ms_own_call_place(p->program, p->facts, root) != MS_PLACE_NONE || ms_own_native_get(p->program, p->facts, root) == MS_NATIVE_GET_MAP) return NULL;
    if (ms_own_is_fn_or_method(fact->callee.kind) && fact->callee.decl.module < p->program->modules.len &&
        ms_span_is_text(ms_names_span(p->program->names, p->program->modules.ptr[fact->callee.decl.module].id), "@std/internal/runtime/raw.ms")) return NULL;
    return ms_own_fn_returns_ref(&p->program->types, fact->callee_ty) || ((inside || root != e) && classify_call(p, root).mask != 0) ? root : NULL;
  }
  uint32_t local = 0;
  if (!ms_own_is_name(root) || !ms_own_is_local(p->facts, root->id, &local) || p->depth >= 8) return NULL;
  for (size_t i = 0; i < p->views.len; i++) {
    if (p->views.ptr[i].local != local) continue;
    p->depth++; const MsExpr *found = carrier_of(p, p->views.ptr[i].source, inside || root != e); p->depth--;
    if (found != NULL) return found;
  }
  return NULL;
}

static void mixed_callable(void *ctx, const MsOwnCallable *c) {
  Pass *p = ctx; enter_callable(p, c);
  MsExprPtrList vals = collect_returns(p, c->params, c->body);
  const MsExpr *carrier = NULL, *cval = NULL;
  if (ms_own_place_result(p->program, p->self_module, c->node, c->func) != MS_PLACE_NONE) {
    for (size_t i = 0; carrier == NULL && i < vals.len; i++) carrier = carrier_of(p, cval = vals.ptr[i], false);
  }
  if (carrier != NULL) {
    ms_own_reportf(p->program, p->self_module, cval->pos, MS_CODE(3000, 23),
                   "a `&` result is the address of a part of a `hold` argument, but the call `%S(...)` at %u:%u hands its result back as a value, so this function has no address to return; return a field or entry of the argument, or the result of a named function or method that returns `&`",
                   ms_own_place_text(p->program->modules.ptr[p->self_module].source, carrier->u.call.callee), carrier->pos.line, carrier->pos.column);
  } else {
    const Reached reached = reached_by(p, c->params, &vals, written_type(p, c->func->result));
    if (reached.known && reached.borrowed != NULL && reached.fresh != NULL) {
      ms_own_reportf(p->program, p->self_module, reached.fresh->pos, MS_CHECK_TYPE,
                     "this function returns a reference into its arguments at %u:%u but a new value here; return a new value on every path, or a borrow on every path (`&` result)",
                     reached.borrowed->pos.line, reached.borrowed->pos.column);
      if (c->node < p->facts->node_count) p->facts->result_borrows[c->node] = 0;
    } else report_declared(p, p->self_module, c->method != NULL ? c->method->pos : c->decl->pos, c->func, c->method, &reached);
  }
  ms_expr_ptr_list_free(&vals);
}

static void result_borrow_callable(void *ctx, const MsOwnCallable *c) {
  Pass *p = ctx; enter_callable(p, c);
  if (c->node < p->facts->node_count) p->facts->result_borrows[c->node] = declared_mask(p, c->func, c->method);
}

MsTy **ms_own_declared_borrows(MsCheckProgram *program) {
  MsTy **written = ms_alloc_zeroed((program->modules.len + 1) * sizeof *written);
  for (uint32_t m = 0; m < program->modules.len; m++) written[m] = ms_alloc_zeroed(((size_t)program->modules.ptr[m].facts.node_count + 1) * sizeof *written[m]);
  for (size_t i = 0; i < program->type_refs.len; i++) {
    const MsTypeRefRecord *r = &program->type_refs.ptr[i];
    if (r->module < program->modules.len && r->node < program->modules.ptr[r->module].facts.node_count) written[r->module][r->node] = r->ty;
  }
  const MsName self_name = ms_names_intern(program->names, ms_span_of_text("self"));
  for (uint32_t m = 0; m < program->modules.len; m++) {
    if (program->modules.ptr[m].facts.result_borrows == NULL) continue;
    Pass p = {.program = program, .facts = &program->modules.ptr[m].facts, .self_module = m, .self_name = self_name, .written = written[m]};
    ms_own_module_callables(program->modules.ptr[m].tree, MS_OWN_CALL_DEFERRED, result_borrow_callable, &p);
  }
  return written;
}
void ms_own_declared_free(MsCheckProgram *program, MsTy **written) {
  for (uint32_t m = 0; m < program->modules.len; m++) ms_free(written[m]);
  ms_free(written);
}
void ms_own_result_mixed(MsCheckProgram *program, MsClassifier *classes, MsTy **written, uint32_t m) {
  if (m >= program->user_modules || !ms_check_is_user_module(program, m) || program->modules.ptr[m].facts.result_borrows == NULL) return;
  const MsModule *tree = program->modules.ptr[m].tree;
  Pass p = {.program = program, .classes = classes, .facts = &program->modules.ptr[m].facts, .self_module = m,
            .self_name = ms_names_intern(program->names, ms_span_of_text("self")), .written = written[m]};
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    p.method = false;
    ms_walk_decl(&(MsVisitor){.ctx = &p, .expr = report_lambda}, tree->decls[i]);
    (void)ms_own_decl_callables(tree->decls[i], MS_OWN_CALL_DEFERRED, mixed_callable, &p);
  }
  view_list_free(&p.views);
}

/* ---- escaping closures & parameter transfer modes ---- */

typedef struct EscCallable { MsParams params; MsStmts body; } EscCallable;
typedef struct EscTie { MsNode lambda, call; } EscTie;
typedef struct EscAlias { uint32_t binding; MsNode rhs; uint32_t target; } EscAlias;
typedef struct EscBound { const MsExpr *lambda; MsNode binding; } EscBound;
typedef struct EscLoop { MsBindIdList declared; MsExprPtrList lambdas; } EscLoop;
typedef struct EscItem { const MsStmt *stmt; const MsExpr *expr; } EscItem;
MS_LIST_DEFINE(EscCallableList, esc_callable_list, EscCallable)
MS_LIST_DEFINE(EscTieList, esc_tie_list, EscTie)
MS_LIST_DEFINE(EscAliasList, esc_alias_list, EscAlias)
MS_LIST_DEFINE(EscBoundList, esc_bound_list, EscBound)
MS_LIST_DEFINE(EscItemList, esc_item_list, EscItem)
MS_LIST_DEFINE(EscLoopList, esc_loop_list, EscLoop)

enum { EF_OK = 1u << 0, EF_BAD = 1u << 1, EF_KEPT = 1u << 2, EF_HELD = 1u << 3, EF_MOVED = 1u << 4, EF_HOLDN = 1u << 5, EF_KEPT_RES = 1u << 6, EF_SEEN = 1u << 7 };
typedef struct EscMod { EscCallableList callables; EscTieList stored, ties; uint8_t *flags; MsBindIdList flagged; } EscMod;
typedef struct EscScan { const MsFacts *facts; EscLoopList loops; EscBoundList bound, call_bound; EscAliasList aliases; MsExprPtrList lambdas; EscItemList items; } EscScan;
typedef struct Escapes { MsCheckProgram *program; EscMod mod; uint32_t module; } Escapes;

static void esc_set(EscMod *m, MsNode n, uint8_t bits) { if (m->flags[n] == 0) ms_bind_id_list_push(&m->flagged, n); m->flags[n] |= (uint8_t)(bits | EF_SEEN); }
static void esc_clear(EscMod *m, uint8_t bits) { for (size_t i = 0; i < m->flagged.len; i++) m->flags[m->flagged.ptr[i]] &= (uint8_t)~bits; }
static void esc_flag(Escapes *p, MsNode n, uint8_t bit) { if (n < p->program->modules.ptr[p->module].facts.node_count) esc_set(&p->mod, n, bit); }
static void esc_collect_cb(void *ctx, const MsOwnCallable *c) { esc_callable_list_push(ctx, (EscCallable){c->params, c->body}); }

static bool esc_holds(const Escapes *p, const MsExpr *call_e, const MsCall *call, const MsCallArg *arg, const MsExpr *val) {
  const MsFacts *facts = &p->program->modules.ptr[p->module].facts;
  const MsTy vty = ms_facts_type(facts, ms_own_unwrap_callable(val)->id);
  if ((arg->flags & MS_PARAM_MOVE) == 0 || !ms_own_is_fn_or_method(call->callee.kind) || vty == MS_TY_NONE || ms_ty_kind(&p->program->types, vty) != MS_TY_FUNCTION) return false;
  for (uint32_t i = 0; i < call->arg_count; i++) if ((call->args[i].flags & MS_PARAM_VAR) != 0) return false;
  const MsFunc *f = call->callee.kind == MS_REF_FUNCTION ? ms_own_find_func(p->program, &call->callee) : NULL;
  const MsTy res = ms_facts_type(facts, call_e->id);
  return (f == NULL || !f->external) && res != MS_TY_NONE && ms_check_holds_resource(p->program, res);
}
static bool esc_keeps(const Escapes *p, const MsCall *call, const MsCallArg *arg) {
  if ((arg->flags & MS_PARAM_MOVE) != 0) return true;
  const MsRefKind k = call->callee.kind;
  if (k == MS_REF_NATIVE || k == MS_REF_LOCAL || k == MS_REF_PARAM || k == MS_REF_NONE) return false;
  if (!ms_own_is_fn_or_method(k)) return true;
  const MsFunc *f = k == MS_REF_FUNCTION ? ms_own_find_func(p->program, &call->callee) : NULL;
  return f != NULL && f->external;
}
static bool esc_joins(const Escapes *p, const MsCall *call, const MsCallArg *arg, const MsExpr *val) {
  const MsTy vty = ms_facts_type(&p->program->modules.ptr[p->module].facts, val->id);
  if (!ms_own_is_fn_or_method(call->callee.kind) || (vty != MS_TY_NONE && ms_ty_kind(&p->program->types, vty) == MS_TY_FUNCTION && (arg->flags & MS_PARAM_MOVE) != 0)) return false;
  const MsFunc *f = call->callee.kind == MS_REF_FUNCTION ? ms_own_find_func(p->program, &call->callee) : NULL;
  return f == NULL || !f->external;
}
static void esc_mark_res_kept(Escapes *p, const MsExpr *e) {
  if (e->kind == MS_E_CALL) esc_flag(p, e->id, EF_KEPT_RES);
  for (uint32_t i = 0; e->kind == MS_E_LIST && i < e->u.list.len; i++) esc_mark_res_kept(p, e->u.list.ptr[i]);
}
static void esc_mark_returned(void *ctx, const MsExpr *e) { esc_mark_res_kept(ctx, e); }
static void esc_roles_stmt(Escapes *p, const MsStmt *s) {
  if (s->kind == MS_S_RETURN) ms_each_returned(s->u.expr, esc_mark_returned, p);
  else if (s->kind == MS_S_BIND && s->u.bind.value != NULL && (s->u.bind.is_mutable || s->u.bind.value->kind == MS_E_LIST)) esc_mark_res_kept(p, s->u.bind.value);
  else if (s->kind == MS_S_ASSIGN && s->u.assign.value != NULL) esc_mark_res_kept(p, s->u.assign.value);
  else if (s->kind == MS_S_CALL && s->u.expr->kind == MS_E_CALL) esc_flag(p, s->u.expr->id, EF_OK);
}
static void esc_mark_elems_ok(Escapes *p, const MsExpr *list) {
  for (uint32_t i = 0; i < list->u.list.len; i++) {
    const MsExpr *el = list->u.list.ptr[i];
    if (el->kind == MS_E_CALL || el->kind == MS_E_LAMBDA || el->kind == MS_E_NAME) esc_flag(p, el->id, EF_OK);
  }
}
static bool esc_is_holder(const EscMod *m, const MsFacts *facts, const MsExpr *name) {
  uint32_t b = 0; if (!ms_bind_of(facts, name->id, &b)) return false;
  for (size_t i = 0; i < m->stored.len; i++) if (m->stored.ptr[i].lambda == b) return true;
  return false;
}
static void esc_visit_call(Escapes *p, const MsExpr *call) {
  const MsExpr *callee = ms_own_unwrap_callable(call->u.call.callee);
  if (callee->kind == MS_E_NAME || callee->kind == MS_E_LAMBDA || callee->kind == MS_E_MEMBER) esc_flag(p, callee->id, EF_OK);
  const MsFacts *facts = &p->program->modules.ptr[p->module].facts; EscMod *mod = &p->mod;
  const MsCall *fact = ms_facts_call(facts, call->id);
  if (fact != NULL && fact->arg_count != 0 && callee->kind == MS_E_MEMBER && callee->u.member.left->kind == MS_E_CALL &&
      fact->args[0].source == MS_ARG_WRITTEN && fact->args[0].node.node == callee->u.member.left->id &&
      (fact->args[0].flags & MS_PARAM_MOVE) == 0 && !ms_own_consuming_method(p->program, &fact->callee)) esc_flag(p, callee->u.member.left->id, EF_OK);
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    const MsExpr *val = call->u.call.args.ptr[at].value; uint32_t idx = 0;
    const MsCallArg *arg = fact == NULL ? NULL : ms_own_call_arg_for(fact, val, &idx);
    if (arg != NULL && val->kind == MS_E_NAME && esc_is_holder(mod, facts, val) && esc_joins(p, fact, arg, val)) esc_flag(p, val->id, EF_OK);
    else if (arg != NULL && val->kind == MS_E_LIST && esc_joins(p, fact, arg, val)) esc_mark_elems_ok(p, val);
    else if (arg == NULL || (esc_keeps(p, fact, arg) && !esc_holds(p, call, fact, arg, val))) {
      const MsRef *recv = callee->kind == MS_E_MEMBER && callee->u.member.left->kind == MS_E_NAME ? ms_facts_ref(facts, callee->u.member.left->id) : NULL;
      uint32_t holder = 0;
      if (val->kind == MS_E_CALL && fact != NULL && (fact->callee.kind == MS_REF_METHOD || fact->callee.kind == MS_REF_NATIVE) &&
          recv != NULL && recv->kind == MS_REF_LOCAL && idx > 0 && ms_bind_of(facts, callee->u.member.left->id, &holder)) {
        esc_tie_list_push(&mod->stored, (EscTie){holder, val->id}); esc_flag(p, callee->u.member.left->id, EF_OK);
      } else esc_mark_res_kept(p, val);
    } else {
      const bool holding = esc_holds(p, call, fact, arg, val); const MsExpr *un = ms_own_unwrap_callable(val);
      if (val->kind == MS_E_LIST && !holding) esc_mark_elems_ok(p, val);
      else if (holding && (un->kind == MS_E_LAMBDA || ms_own_is_method_value(facts, un))) esc_tie_list_push(&mod->ties, (EscTie){un->id, call->id});
      else if (holding && val->kind == MS_E_NAME && val->id < facts->node_count) { esc_set(mod, val->id, EF_HOLDN); esc_tie_list_push(&mod->ties, (EscTie){val->id, call->id}); }
      else if (val->kind == MS_E_NAME || un->kind == MS_E_LAMBDA || ms_own_is_method_value(facts, un)) esc_flag(p, un->id, EF_OK);
      else if (val->kind == MS_E_CALL && esc_joins(p, fact, arg, val)) esc_flag(p, val->id, EF_OK);
    }
  }
}

static void esc_loop_stmt(void *ctx, const MsStmt *s) {
  EscLoop *l = ctx;
  if (s->kind == MS_S_BIND && s->u.bind.pattern->kind == MS_P_NAME) ms_bind_id_list_push(&l->declared, s->u.bind.pattern->id);
  else if (s->kind == MS_S_FOR) ms_bind_id_list_push(&l->declared, s->id);
  else if (s->kind == MS_S_IF && s->u.branch.binding != NULL && s->u.branch.binding->kind == MS_P_NAME) ms_bind_id_list_push(&l->declared, s->u.branch.binding->id);
}
static void esc_loop_expr(void *ctx, const MsExpr *e) { if (e->kind == MS_E_LAMBDA) ms_expr_ptr_list_push(&((EscLoop *)ctx)->lambdas, e); }
static void esc_scan_stmt(void *ctx, const MsStmt *s) {
  EscScan *sc = ctx;
  if (s->kind == MS_S_RETURN || s->kind == MS_S_BIND || s->kind == MS_S_ASSIGN || s->kind == MS_S_CALL) esc_item_list_push(&sc->items, (EscItem){.stmt = s});
  if (s->kind == MS_S_WHILE || s->kind == MS_S_FOR) {
    EscLoop loop = {0};
    ms_walk_block(&(MsVisitor){.ctx = &loop, .stmt = esc_loop_stmt, .expr = esc_loop_expr}, s->kind == MS_S_WHILE ? s->u.loop.body : s->u.each.body);
    if (s->kind == MS_S_FOR) ms_bind_id_list_push(&loop.declared, s->id);
    esc_loop_list_push(&sc->loops, loop);
  }
  if (s->kind != MS_S_BIND || s->u.bind.pattern->kind != MS_P_NAME || s->u.bind.value == NULL) return;
  const MsExpr *rhs = ms_own_unwrap_callable(s->u.bind.value);
  if (rhs->kind == MS_E_LAMBDA || ms_own_is_method_value(sc->facts, rhs)) esc_bound_list_push(&sc->bound, (EscBound){rhs, s->u.bind.pattern->id});
  if (!s->u.bind.is_mutable && s->u.bind.value->kind == MS_E_NAME && ms_facts_conversion(sc->facts, s->u.bind.value->id) == NULL) {
    uint32_t b = 0, t = 0;
    if (ms_bind_of(sc->facts, s->u.bind.pattern->id, &b) && ms_bind_of(sc->facts, s->u.bind.value->id, &t)) esc_alias_list_push(&sc->aliases, (EscAlias){b, s->u.bind.value->id, t});
  }
  if (s->u.bind.value->kind == MS_E_CALL) esc_bound_list_push(&sc->call_bound, (EscBound){s->u.bind.value, s->u.bind.pattern->id});
}
static void esc_scan_expr(void *ctx, const MsExpr *e) {
  EscScan *sc = ctx;
  if (e->kind == MS_E_CALL || e->kind == MS_E_NAME || e->kind == MS_E_MEMBER) esc_item_list_push(&sc->items, (EscItem){.expr = e});
  if (e->kind == MS_E_LAMBDA || (e->kind == MS_E_MEMBER && ms_own_is_method_value(sc->facts, e))) ms_expr_ptr_list_push(&sc->lambdas, e);
}
static bool esc_captures_loop_local(const MsFacts *facts, const EscScan *sc, const MsExpr *lam) {
  bool found = false; MsBindIdList caps = ms_bind_captures(facts, lam);
  for (size_t at = 0; !found && at < sc->loops.len; at++) {
    const EscLoop *l = &sc->loops.ptr[at]; bool inside = false;
    for (size_t i = 0; i < l->lambdas.len; i++) inside = inside || l->lambdas.ptr[i] == lam;
    for (size_t i = 0; inside && !found && i < caps.len; i++) found = ms_bind_id_list_contains(&l->declared, caps.ptr[i]);
  }
  ms_bind_id_list_free(&caps);
  return found;
}
static bool esc_result_escapes(const EscMod *st, const MsFacts *facts, const EscScan *sc, MsNode call) {
  if (call >= facts->node_count || (st->flags[call] & EF_OK) != 0) return false;
  if ((st->flags[call] & EF_KEPT_RES) != 0) return true;
  for (size_t i = 0; i < st->stored.len; i++) if (st->stored.ptr[i].call == call) return (st->flags[st->stored.ptr[i].lambda] & EF_BAD) != 0;
  for (size_t i = 0; i < sc->call_bound.len; i++) {
    if (sc->call_bound.ptr[i].lambda->id != call) continue;
    const MsNode b = sc->call_bound.ptr[i].binding;
    for (size_t a = 0; a < sc->aliases.len; a++) if (sc->aliases.ptr[a].target == b) return true;
    return (st->flags[b] & EF_MOVED) != 0;
  }
  return true;
}
static bool esc_expr_escapes(const EscMod *st, const MsFacts *facts, const EscScan *sc, const MsExpr *e) {
  for (size_t i = 0; i < st->ties.len; i++) {
    if (st->ties.ptr[i].lambda == e->id) return esc_result_escapes(st, facts, sc, st->ties.ptr[i].call) || esc_captures_loop_local(facts, sc, e);
  }
  MsNode b = MS_NO_NODE;
  for (size_t i = 0; i < sc->bound.len; i++) if (sc->bound.ptr[i].lambda == e) { b = sc->bound.ptr[i].binding; break; }
  return (st->flags[e->id] & EF_OK) == 0 && (b == MS_NO_NODE || (st->flags[b] & EF_BAD) != 0);
}

bool ms_own_escapes(MsCheckProgram *program, uint32_t m) {
  MsFacts *facts = &program->modules.ptr[m].facts;
  if (facts->uses == NULL) return false;
  MsArena arena = ms_arena_new();
  Escapes p = {.program = program, .module = m, .mod = {.flags = MS_ARENA_NEW_ARRAY(&arena, uint8_t, facts->node_count + 1)}};
  EscMod *st = &p.mod; EscScan sc = {.facts = facts};
  ms_own_module_callables(program->modules.ptr[m].tree, MS_OWN_CALL_TESTS, esc_collect_cb, &st->callables);
  for (size_t i = 0; i < st->callables.len; i++) ms_walk_callable(&(MsVisitor){.ctx = &sc, .stmt = esc_scan_stmt, .expr = esc_scan_expr}, st->callables.ptr[i].params, st->callables.ptr[i].body);
  for (size_t i = 0; i < sc.items.len; i++) {
    if (sc.items.ptr[i].stmt != NULL) esc_roles_stmt(&p, sc.items.ptr[i].stmt);
    else if (sc.items.ptr[i].expr->kind == MS_E_CALL) esc_visit_call(&p, sc.items.ptr[i].expr);
  }
  for (size_t i = 0; i < sc.aliases.len; i++) if (sc.aliases.ptr[i].rhs < facts->node_count) esc_set(st, sc.aliases.ptr[i].rhs, EF_OK);
  for (bool again = true; again;) {
    again = false; esc_clear(st, EF_BAD | EF_KEPT | EF_HELD | EF_MOVED);
    for (size_t i = 0; i < sc.items.len; i++) {
      const MsExpr *e = sc.items.ptr[i].expr; uint32_t b = 0;
      if (e != NULL && e->kind == MS_E_NAME && ms_bind_of(facts, e->id, &b) && b < facts->node_count && e->id < facts->node_count) {
        if (facts->uses[e->id] == MS_USE_MOVE) esc_set(st, b, EF_MOVED);
        if ((st->flags[e->id] & EF_HOLDN) != 0) esc_set(st, b, EF_HELD);
        else if ((st->flags[e->id] & EF_OK) == 0) esc_set(st, b, EF_BAD | EF_KEPT);
      } else if (e != NULL && e->kind == MS_E_MEMBER && e->id < facts->node_count && facts->uses[e->id] == MS_USE_MOVE &&
                 ms_own_is_name(ms_own_member_root(e)) && ms_bind_of(facts, ms_own_member_root(e)->id, &b) && b < facts->node_count) esc_set(st, b, EF_MOVED);
    }
    for (size_t at = 0; at < sc.lambdas.len; at++) {
      const MsExpr *cl = sc.lambdas.ptr[at];
      if (cl->id >= facts->node_count || facts->uses[cl->id] != MS_USE_MOVE) continue;
      if (cl->kind == MS_E_MEMBER) {
        uint32_t recv = 0;
        if (cl->u.member.left->kind == MS_E_NAME && ms_bind_of(facts, cl->u.member.left->id, &recv) && recv < facts->node_count) esc_set(st, recv, EF_BAD | EF_HELD);
        continue;
      }
      MsBindIdList caps = ms_bind_captures(facts, cl);
      for (size_t i = 0; i < caps.len; i++) if (caps.ptr[i] < facts->node_count) esc_set(st, caps.ptr[i], EF_BAD | EF_HELD);
      ms_bind_id_list_free(&caps);
    }
    for (size_t i = 0; i < st->ties.len; i++) {
      uint32_t b = 0;
      if (ms_bind_of(facts, st->ties.ptr[i].lambda, &b) && b < facts->node_count && (st->flags[b] & EF_KEPT) == 0 && esc_result_escapes(st, facts, &sc, st->ties.ptr[i].call)) esc_set(st, b, EF_KEPT | EF_BAD);
    }
    for (bool prop = true; prop;) {
      prop = false;
      for (size_t i = 0; i < sc.aliases.len; i++) {
        const EscAlias a = sc.aliases.ptr[i];
        if (a.binding >= facts->node_count || a.target >= facts->node_count) continue;
        const uint8_t bf = st->flags[a.binding], tf = st->flags[a.target];
        if ((bf & EF_KEPT) != 0 && (tf & EF_KEPT) == 0) { esc_set(st, a.target, EF_KEPT | EF_BAD); prop = true; }
        if ((bf & EF_HELD) != 0 && (tf & EF_HELD) == 0) { esc_set(st, a.target, EF_HELD | EF_BAD); prop = true; }
        if ((bf & EF_BAD) != 0 && (tf & EF_BAD) == 0) { esc_set(st, a.target, EF_BAD); prop = true; }
      }
    }
    for (size_t i = 0; i < sc.lambdas.len; i++) {
      const MsExpr *lam = sc.lambdas.ptr[i]; const bool esc = esc_expr_escapes(st, facts, &sc, lam);
      const uint8_t use = esc ? MS_USE_MOVE : MS_USE_BORROW;
      if (facts->uses[lam->id] != use && !(!esc && facts->uses[lam->id] == MS_USE_MOVE)) { facts->uses[lam->id] = use; again = true; }
    }
  }
  if (program->diagnostics.len == 0) {
    for (size_t at = 0; at < st->callables.len; at++) {
      const EscCallable *c = &st->callables.ptr[at];
      for (uint32_t i = 0; i < c->params.len; i++) {
        const MsParam *pm = c->params.ptr[i]; const MsTy ty = ms_facts_type(facts, pm->id);
        if (!pm->moving && pm->id < facts->node_count && ty != MS_TY_NONE && ms_ty_kind(&program->types, ty) == MS_TY_FUNCTION && (st->flags[pm->id] & (EF_KEPT | EF_HELD)) != 0) {
          ms_own_reportf(program, m, pm->pos, MS_CHECK_TYPE, "the body keeps `%N`, so the signature must say so: write `move %N fn(...) Type`", pm->name, pm->name);
        }
      }
    }
  }
  bool moved_method = false;
  for (size_t at = 0; at < sc.lambdas.len; at++) {
    const MsExpr *e = sc.lambdas.ptr[at];
    if (e->kind == MS_E_MEMBER && ms_facts_use(facts, e->id) == MS_USE_MOVE && ms_own_is_method_value(facts, e)) moved_method = true;
    if (e->kind == MS_E_MEMBER && esc_expr_escapes(st, facts, &sc, e) && ms_own_method_mutates(program, facts, e, false)) {
      ms_own_reportf(program, m, e->pos, MS_CODE(3000, 18), "this method value changes `%E`, so it cannot be returned, stored or passed to a moving parameter; keep it local, or write a closure that returns a new value instead of changing `%E`", e->u.member.left, e->u.member.left);
    }
  }
  esc_callable_list_free(&st->callables); esc_tie_list_free(&st->ties); esc_tie_list_free(&st->stored); ms_bind_id_list_free(&st->flagged);
  esc_bound_list_free(&sc.call_bound); esc_alias_list_free(&sc.aliases); esc_bound_list_free(&sc.bound); ms_expr_ptr_list_free(&sc.lambdas); esc_item_list_free(&sc.items);
  for (size_t at = 0; at < sc.loops.len; at++) { ms_bind_id_list_free(&sc.loops.ptr[at].declared); ms_expr_ptr_list_free(&sc.loops.ptr[at].lambdas); }
  esc_loop_list_free(&sc.loops); ms_arena_free(&arena);
  return moved_method;
}
