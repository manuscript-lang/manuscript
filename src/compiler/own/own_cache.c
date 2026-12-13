/* compiler/own/own_cache.c: per-module ownership cache (MSOW v6), call operand overlaps, and borrowed error relays. */
#include "compiler/modcache/modcache.h"
#include "base/alloc.h"
#include "base/sha256.h"
#include "base/wire.h"
#include "compiler/own/own_internal.h"
#include "compiler/syntax/parse.h"

enum { OWN_CACHE_VERSION = 6 };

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
  const MsModule *tree = program->modules.ptr[m].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (!ms_own_decl_callables(tree->decls[i], MS_OWN_CALL_TESTS, relay_callable, &p)) {
      ms_walk_decl(&(MsVisitor){.ctx = &p, .expr = relay_visit_expr, .stmt = relay_visit_stmt}, tree->decls[i]);
    }
  }
  ms_bind_id_list_free(&p.views);
}

/* ---- per-module ownership cache (MSOW v6) ---- */

typedef struct OwnMethodIndex { uint32_t *mod_offsets, *mod_methods, module_count; } OwnMethodIndex;

static void own_method_index_init(OwnMethodIndex *mi, MsArena *arena, const MsCheckProgram *p) {
  const uint32_t mc = (uint32_t)p->modules.len; const size_t nm = p->methods.len;
  mi->module_count = mc;
  mi->mod_offsets = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)mc + 1);
  mi->mod_methods = MS_ARENA_NEW_ARRAY(arena, uint32_t, nm + 1);
  for (size_t i = 0; i < nm; i++) if (p->methods.ptr[i].module < mc) mi->mod_offsets[p->methods.ptr[i].module + 1]++;
  for (uint32_t m = 0; m < mc; m++) mi->mod_offsets[m + 1] += mi->mod_offsets[m];
  uint32_t *cur = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)mc + 1);
  for (size_t i = 0; i < nm; i++) { const uint32_t m = p->methods.ptr[i].module; if (m < mc) mi->mod_methods[mi->mod_offsets[m] + cur[m]++] = (uint32_t)i; }
}

static bool c_sparse_u8(bool enc, MsWireIn *in, MsStrBuild *out, uint8_t *arr, uint32_t n, bool implicit_one) {
  if (enc) {
    uint32_t cnt = 0;
    for (uint32_t i = 0; arr != NULL && i < n; i++) cnt += arr[i] != 0 ? 1u : 0u;
    ms_wire_u32(out, cnt);
    for (uint32_t i = 0; arr != NULL && i < n; i++) if (arr[i] != 0) { ms_wire_u32(out, i); if (!implicit_one) ms_wire_u8(out, arr[i]); }
    return true;
  }
  const uint32_t cnt = ms_wire_get_u32(in);
  if (!in->ok || cnt > n) return false;
  for (uint32_t i = 0; i < cnt; i++) {
    const uint32_t idx = ms_wire_get_u32(in); const uint8_t val = implicit_one ? 1 : ms_wire_get_u8(in);
    if (!in->ok || idx >= n) return false;
    if (arr != NULL) arr[idx] = val;
  }
  return true;
}

static bool c_own_facts(bool enc, const MsScope *id_scope, const OwnMethodIndex *mi, MsCheckProgram *p, uint32_t mod, MsStrBuild *out, MsSpan bytes) {
  MsFacts *f = &p->modules.ptr[mod].facts; const uint32_t n = f->node_count;
  MsWireIn in = enc ? (MsWireIn){.ok = true} : ms_wire_in(bytes);
  if (enc) { ms_strbuild_append_text(out, "MSOW"); ms_wire_u32(out, OWN_CACHE_VERSION); ms_wire_u32(out, n); }
  else if (!ms_span_is_text(ms_wire_get_bytes(&in, 4), "MSOW") || ms_wire_get_u32(&in) != OWN_CACHE_VERSION || ms_wire_get_u32(&in) != n || !in.ok) return false;
  if (!c_sparse_u8(enc, &in, out, f->uses, n, false) || !c_sparse_u8(enc, &in, out, f->last, n, true)) return false;
  const uint32_t cnt = enc ? (uint32_t)f->closers.len : ms_wire_get_u32(&in);
  if (enc) ms_wire_u32(out, cnt);
  else { if (!in.ok || !ms_wire_rem_allows(&in, cnt, 12)) return false; f->closers.len = 0; }
  for (uint32_t i = 0; i < cnt; i++) {
    MsCloser c = enc ? f->closers.ptr[i] : (MsCloser){0};
    if (enc) {
      ms_wire_u32(out, c.node); ms_wire_u8(out, (uint8_t)c.ref_kind); ms_wire_u32(out, c.local); ms_wire_u16(out, c.flags);
      if (c.method.node != 0) {
        if (c.method.module >= mi->module_count) return false;
        uint32_t ord = UINT32_MAX;
        for (uint32_t k = mi->mod_offsets[c.method.module]; k < mi->mod_offsets[c.method.module + 1]; k++) {
          const MsMethodEntry *e = &p->methods.ptr[mi->mod_methods[k]];
          if (e->source != NULL && e->source->id == c.method.node) { ord = k - mi->mod_offsets[c.method.module]; break; }
        }
        if (ord == UINT32_MAX) return false;
        const MsSpan mid = ms_names_span(p->names, p->modules.ptr[c.method.module].id);
        ms_wire_u8(out, 1); ms_wire_u32(out, (uint32_t)mid.len); ms_strbuild_append(out, mid); ms_wire_u32(out, ord);
      } else ms_wire_u8(out, 0);
    } else {
      c.node = ms_wire_get_u32(&in); c.ref_kind = (MsRefKind)ms_wire_get_u8(&in); c.local = ms_wire_get_u32(&in); c.flags = ms_wire_get_u16(&in);
      const uint8_t hm = ms_wire_get_u8(&in);
      if (!in.ok) return false;
      if (hm == 1) {
        const MsSpan mid = ms_wire_get_bytes(&in, ms_wire_get_u32(&in)); const uint32_t ord = ms_wire_get_u32(&in);
        if (!in.ok || !ms_modcache_find_module(p, id_scope, mid, &c.method.module) || c.method.module >= mi->module_count ||
            ord >= mi->mod_offsets[c.method.module + 1] - mi->mod_offsets[c.method.module]) return false;
        const MsMethodEntry *e = &p->methods.ptr[mi->mod_methods[mi->mod_offsets[c.method.module] + ord]];
        if (e->source == NULL) return false;
        c.method.node = e->source->id;
      } else if (hm != 0) return false;
      ms_closer_list_push(&f->closers, c);
    }
  }
  return enc || in.at == in.len;
}

void ms_own_check_cached(MsCheckProgram *program, const MsOwnCacheOptions *options) {
  MsCache *store = options != NULL ? options->cache : NULL;
  const uint32_t umod = program->user_modules < program->modules.len ? program->user_modules : (uint32_t)program->modules.len;
  bool keyed = store != NULL && store->mode != MS_CACHE_OFF && umod != 0 && program->diagnostics.len == 0 && program->ownership.len == 0;
  for (uint32_t m = 0; keyed && m < umod; m++) keyed = program->modules.ptr[m].has_mod_key;
  if (!keyed) { ms_own_check(program); return; }
  MsArena scratch = ms_arena_new(); OwnMethodIndex mi = {0}; own_method_index_init(&mi, &scratch, program);
  MsScope id_scope = {0}; ms_modcache_id_scope(program, &id_scope);
  uint8_t (*keys)[MS_CACHE_KEY_LEN] = ms_arena_alloc_array(&scratch, MS_CACHE_KEY_LEN, 1, umod);
  bool *key_valid = MS_ARENA_NEW_ARRAY(&scratch, bool, umod), *ran = MS_ARENA_NEW_ARRAY(&scratch, bool, umod);
  uint32_t hits = 0, misses = 0, stored = 0;
  MsOwnRun *run = ms_own_begin(program);
  for (uint32_t m = 0; m < (uint32_t)program->modules.len; m++) {
    if (m >= umod) { ms_own_module(run, m); continue; }
    MsSha256 ctx; uint8_t full[MS_SHA256_HEX_LEN];
    ms_sha256_init(&ctx); ms_sha256_update(&ctx, ms_span_of_text("ms-own-v4"));
    ms_sha256_update(&ctx, ms_span_of(program->modules.ptr[m].mod_key, MS_CACHE_KEY_LEN)); ms_sha256_finish_hex(&ctx, full);
    __builtin_memcpy(keys[m], full, MS_CACHE_KEY_LEN); key_valid[m] = true;
    MsStrBuild raw = ms_strbuild_new();
    const bool hit = store->mode == MS_CACHE_ON && ms_cache_mod_lookup(store, ms_span_of(keys[m], MS_CACHE_KEY_LEN), &raw) &&
                     c_own_facts(false, &id_scope, &mi, program, m, NULL, ms_strbuild_span(&raw));
    ms_strbuild_free(&raw);
    if (hit) { hits++; continue; }
    MsFacts *f = &program->modules.ptr[m].facts;
    if (f->uses != NULL && f->node_count > 0) __builtin_memset(f->uses, 0, f->node_count);
    if (f->last != NULL && f->node_count > 0) __builtin_memset(f->last, 0, f->node_count);
    f->closers.len = 0;
    ms_own_module(run, m); ran[m] = true; misses++;
  }
  ms_own_end(run);
  for (uint32_t m = 0; m < umod && program->diagnostics.len == 0; m++) {
    MsStrBuild enc = ms_strbuild_new(), why = ms_strbuild_new();
    const MsSpan key = ms_span_of(keys[m], MS_CACHE_KEY_LEN);
    if (ran[m] && c_own_facts(true, NULL, &mi, program, m, &enc, (MsSpan){0})) {
      if (store->mode == MS_CACHE_VERIFY && !ms_cache_mod_verify_bytes(store, key, ms_strbuild_span(&enc), &why)) {
        ms_check_report(program, m, (MsPos){1, 1, 0}, MS_CHECK_TYPE, ms_strbuild_finish(&why)); why = ms_strbuild_new();
      } else if (store->writable && ms_cache_mod_store(store, key, ms_strbuild_span(&enc))) stored++;
    }
    ms_strbuild_free(&enc); ms_strbuild_free(&why);
  }
  ms_modcache_finish(store, "own", hits, misses, (const uint8_t (*)[32])keys, key_valid, umod,
                     options->defer_prune, program->diagnostics.len == 0 ? options->keep_keys : NULL, options->any_stored, stored > 0);
  ms_scope_free(&id_scope); ms_arena_free(&scratch);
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
  if (callee->kind == MS_E_MEMBER) {
    for (uint32_t i = 0; i < fact->arg_count; i++) {
      bool is_recv = false; const MsExpr *recv = ms_own_call_arg_expr(call, &fact->args[i], &is_recv);
      if (is_recv && recv != NULL) held_of(p, recv, receiver_mode(p, call, &fact->args[i]), &add_operand(&ops, OP_RECEIVER, recv)->held);
    }
  } else if (ms_own_is_name(callee)) {
    uint32_t b = 0; MsOwnPlace pl;
    if (ms_bind_of(p->facts, callee->id, &b) && ms_own_place_of(p->facts, p->program->names, callee, true, &pl)) {
      Operand *op = add_operand(&ops, OP_CALLEE, callee); held_list_push(&op->held, (Held){pl, false}); (void)callable_held(p, callee, &op->held, 0);
    }
  } else if (callee->kind == MS_E_LAMBDA) lambda_held(p, callee, &add_operand(&ops, OP_CALLEE, callee)->held);
  const bool store = callee->kind == MS_E_MEMBER && ms_span_is_text(ms_names_span(p->program->names, callee->u.member.name), MS_INDEX_SET);
  bool first_arg = true;
  for (uint32_t i = 0; i < fact->arg_count; i++) {
    bool is_recv = false; const MsExpr *v = ms_own_call_arg_expr(call, &fact->args[i], &is_recv);
    if (v == NULL || is_recv) continue;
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
