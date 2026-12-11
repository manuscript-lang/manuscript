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
  MsCheckProgram *program;
  MsClassifier *classes;
  uint32_t module;
  const MsFacts *facts;
  const MsExpr *callee, *applied;
  MsBindIdList views;
  uint64_t moving;
  bool ref_result;
} Relays;

static bool is_borrowed_param_place(const Relays *pass, const MsExpr *place) {
  const MsExpr *root = ms_own_member_root(place);
  const MsRef *ref = ms_own_is_name(root) ? ms_facts_ref(pass->facts, root->id) : NULL;
  if (ref == NULL) return false;
  if (ref->kind == MS_REF_LOCAL) {
    uint32_t binding = 0;
    return ms_bind_of(pass->facts, root->id, &binding) && ms_bind_id_list_contains(&pass->views, binding);
  }
  return ref->kind == MS_REF_PARAM && !ms_own_bit(pass->moving, ref->local);
}

/* Whether a value of type `from` can hold one of type `target`: itself, or through a field, a case payload or a type
 * argument. An interface, a type variable and a function value can hold anything. */
static bool ty_reaches(MsCheckProgram *program, MsTy from, MsTy target, MsTyList *seen) {
  const MsTyTable *types = &program->types;
  if (from == MS_TY_NONE) return false;
  if (from == target) return true;
  const MsTyKind kind = ms_ty_kind(types, from);
  if (kind == MS_TY_VARIABLE || kind == MS_TY_CONTRACT || kind == MS_TY_FUNCTION) return true;
  for (size_t i = 0; i < seen->len; i++) if (seen->ptr[i] == from) return false;
  ms_ty_list_push(seen, from);
  for (size_t i = 0; i < ms_ty_arg_count(types, from); i++) {
    if (ty_reaches(program, ms_ty_args(types, from)[i], target, seen)) return true;
  }
  const MsDef *def = kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE ? ms_check_def_of(program, from) : NULL;
  for (size_t i = 0; def != NULL && i < def->fields.len; i++) {
    if (ty_reaches(program, ms_check_part_type(program, from, def, def->fields.ptr[i].ty), target, seen)) return true;
  }
  for (size_t i = 0; def != NULL && i < def->cases.len; i++) {
    for (size_t at = 0; at < def->cases.ptr[i].fields.len; at++) {
      if (ty_reaches(program, ms_check_part_type(program, from, def, def->cases.ptr[i].fields.ptr[at].ty), target, seen)) return true;
    }
  }
  return false;
}

/* Whether the error of this call's result can belong to an argument: the callee declares a borrowed result, and an
 * argument it holds is a place whose type can hold the error. The callee's signature and the argument types decide
 * it; the callee's body is not read. */
static bool borrows_a_place(const Relays *pass, const MsExpr *call_expr, MsTy error) {
  const MsCall *call = ms_facts_call(pass->facts, call_expr->id);
  MsExpr *left = NULL, *at = NULL;
  const MsFunc *func = call != NULL && call->callee.kind == MS_REF_FUNCTION ? ms_own_find_func(pass->program, &call->callee) : NULL;
  if (func == NULL || func->external || func->bodiless ||
      !ms_own_result_is_borrowed(pass->program, call->callee.decl.module, call->callee.decl.node)) {
    return false;
  }
  const uint64_t mask = ms_own_result_borrow_mask(pass->program, call->callee.decl.module, call->callee.decl.node);
  for (uint32_t i = 0; i < call->arg_count && i < 63; i++) {
    bool is_recv = false;
    const MsExpr *written = ms_own_bit(mask, i) ? ms_own_call_arg_expr(call_expr, &call->args[i], &is_recv) : NULL;
    if (written == NULL || is_recv ||
        !(is_borrowed_param_place(pass, written) || written->kind == MS_E_NAME || written->kind == MS_E_MEMBER ||
          ms_expr_index(written, &left, &at))) {
      continue;
    }
    MsTyList seen = {0};
    const bool reaches = ty_reaches(pass->program, ms_facts_type(pass->facts, written->id), error, &seen);
    ms_ty_list_free(&seen);
    if (reaches) return true;
  }
  return false;
}

/* The `Error` a Result fails with, read from the `error` case of its declaration. */
static MsTy result_error_ty(const Relays *pass, MsTy result) {
  const MsTyTable *types = &pass->program->types;
  const MsDef *def = ms_ty_is(types, result, MS_BUILTIN_Result) ? ms_check_def_of(pass->program, result) : NULL;
  const MsTyParamList *cause = def != NULL && def->cases.len == 2 ? &def->cases.ptr[1].fields : NULL; /* ok, then error */
  return cause != NULL && cause->len == 1 ? cause->ptr[0].ty : MS_TY_NONE;
}

static bool relays_borrowed_error(const Relays *pass, const MsExpr *operand) {
  const MsTy ty = ms_facts_type(pass->facts, operand->id);
  const MsTy error = ty == MS_TY_NONE ? MS_TY_NONE : result_error_ty(pass, ty);
  if (error == MS_TY_NONE) return false;
  return operand->kind == MS_E_CALL ? borrows_a_place(pass, operand, error) : is_borrowed_param_place(pass, operand);
}

/* Whether a function of type `ty` can leave a borrow of a `hold` argument in what the caller passes for a `var`
 * parameter: the caller of a function value does not know to keep that argument where it is. */
static bool keeps_held_argument(const Relays *pass, MsTy ty) {
  const MsTyTable *types = &pass->program->types;
  bool holds = false, keeps = false;
  for (size_t i = 0; i < ms_ty_param_count(types, ty); i++) {
    const MsTyParam *param = &ms_ty_params(types, ty)[i];
    holds = holds || ((param->flags & MS_PARAM_HOLD) != 0 && (param->flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) == 0);
    keeps = keeps || ((param->flags & MS_PARAM_VAR) != 0 && ms_own_look_record(pass->program, param->ty));
  }
  return holds && keeps;
}

static bool holds_argument(const Relays *pass, MsTy ty) {
  const MsTyTable *types = &pass->program->types;
  if (ty == MS_TY_NONE || ms_ty_kind(types, ty) != MS_TY_FUNCTION) return false;
  for (size_t i = 0; i < ms_ty_param_count(types, ty); i++) {
    const uint32_t flags = ms_ty_params(types, ty)[i].flags;
    if ((flags & MS_PARAM_HOLD) != 0 && (flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) == 0) return true;
  }
  return false;
}

static void check_function_value(Relays *pass, const MsExpr *name, const MsExpr *value) {
  const MsRef *ref = ms_facts_ref(pass->facts, name->id);
  const MsTy ty = ms_facts_type(pass->facts, value->id);
  const MsTyTable *types = &pass->program->types;
  if (ref != NULL && ref->kind == MS_REF_FUNCTION && ty != MS_TY_NONE && ms_ty_kind(types, ty) == MS_TY_FUNCTION && keeps_held_argument(pass, ty)) {
    ms_own_reportf(pass->program, pass->module, name->pos, MS_CHECK_TYPE,
                   "`%E` stores a borrow of a `hold` argument in a `var` argument, and a function value cannot say that to its caller; call it directly",
                   name);
    return;
  }
  if (ref == NULL || ref->kind != MS_REF_FUNCTION || !ms_own_result_is_borrowed(pass->program, ref->decl.module, ref->decl.node)) {
    return;
  }
  if (ty == MS_TY_NONE || ms_ty_kind(types, ty) != MS_TY_FUNCTION || ms_ty_result_ref(types, ty) ||
      !ms_own_is_move_ty(pass->classes, ms_ty_result(types, ty))) {
    return;
  }
  ms_own_reportf(pass->program, pass->module, name->pos, MS_CHECK_TYPE,
                 "`%E` returns a borrow of its arguments, so as a function value its result would be a hidden copy; call it "
                 "directly, or use it in place in a closure that reads the result without keeping it",
                 name);
}

static void relay_visit_stmt(void *ctx, const MsStmt *stmt) {
  Relays *pass = ctx;
  uint32_t binding = 0;
  if (stmt->kind == MS_S_BIND && !stmt->u.bind.is_mutable && stmt->u.bind.pattern->kind == MS_P_NAME &&
      stmt->u.bind.value != NULL && (stmt->u.bind.value->kind == MS_E_NAME || stmt->u.bind.value->kind == MS_E_MEMBER) &&
      is_borrowed_param_place(pass, stmt->u.bind.value) && ms_bind_of(pass->facts, stmt->u.bind.pattern->id, &binding)) {
    ms_bind_id_list_push(&pass->views, binding);
  }
}

static void relay_visit_expr(void *ctx, const MsExpr *expr) {
  Relays *pass = ctx;
  if (expr->kind == MS_E_CALL) pass->callee = ms_own_unwrap_callable(expr->u.call.callee);
  if (ms_own_is_try(expr) && !pass->ref_result && relays_borrowed_error(pass, expr->u.bin.left)) {
    ms_own_reportf(pass->program, pass->module, expr->pos, MS_CODE(3000, 11),
                   expr->u.bin.left->kind == MS_E_CALL
                       ? "the result of `%E` is a borrow of its arguments, so `?` cannot move its error out; take the error from an owner you can move, or handle it in place with `match`"
                       : "`%E` is a borrow, so `?` cannot move its error out; take the error from an owner you can move, or handle it in place with `match`",
                   expr->u.bin.left);
  }
  if (expr->kind == MS_E_APPLY && ms_own_is_name(expr->u.apply.left) && expr->u.apply.left != pass->callee) {
    pass->applied = expr->u.apply.left;
    check_function_value(pass, expr->u.apply.left, expr);
  }
  if (ms_own_is_name(expr) && expr != pass->callee && expr != pass->applied) check_function_value(pass, expr, expr);
  if (expr->kind == MS_E_MEMBER && expr != pass->callee && ms_own_is_method_value(pass->facts, expr) &&
      ms_own_method_mutates(pass->program, pass->facts, expr, false) && holds_argument(pass, ms_facts_type(pass->facts, expr->id)) &&
      ms_own_look_record(pass->program, ms_facts_type(pass->facts, expr->u.member.left->id))) {
    ms_own_reportf(pass->program, pass->module, expr->pos, MS_CHECK_TYPE,
                   "`%E` stores a borrow of a `hold` argument in `%E`, and a function value cannot say that to its caller; call it directly",
                   expr, expr->u.member.left);
  }
}

static void relay_callable(void *ctx, const MsOwnCallable *c) {
  Relays *pass = ctx;
  pass->ref_result = c->func != NULL && ms_own_result_is_borrowed(pass->program, pass->module, c->node);
  pass->moving = c->func != NULL ? ms_own_moving_mask(pass->facts, c->params, c->consuming) : 0;
  ms_walk_callable(&(MsVisitor){.ctx = pass, .expr = relay_visit_expr, .stmt = relay_visit_stmt}, c->params, c->body);
  pass->ref_result = false;
  pass->moving = 0;
}

void ms_own_relays(MsCheckProgram *program, MsClassifier *classes, uint32_t m) {
  if (m >= program->user_modules || !ms_check_is_user_module(program, m)) return;
  Relays pass = {.program = program, .classes = classes, .module = m,
                 .facts = &program->modules.ptr[m].facts};
  const MsModule *tree = program->modules.ptr[m].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (!ms_own_decl_callables(tree->decls[i], MS_OWN_CALL_TESTS, relay_callable, &pass)) {
      ms_walk_decl(&(MsVisitor){.ctx = &pass, .expr = relay_visit_expr, .stmt = relay_visit_stmt}, tree->decls[i]);
    }
  }
  ms_bind_id_list_free(&pass.views);
}

typedef struct OwnMethodIndex { uint32_t *mod_offsets, *mod_methods, module_count; } OwnMethodIndex;

static void own_method_index_init(OwnMethodIndex *mi, MsArena *arena, const MsCheckProgram *program) {
  const uint32_t mc = (uint32_t)program->modules.len;
  const size_t nm = program->methods.len;
  mi->module_count = mc;
  mi->mod_offsets = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)mc + 1);
  mi->mod_methods = MS_ARENA_NEW_ARRAY(arena, uint32_t, nm + 1);
  for (size_t i = 0; i < nm; i++) if (program->methods.ptr[i].module < mc) mi->mod_offsets[program->methods.ptr[i].module + 1]++;
  for (uint32_t m = 0; m < mc; m++) mi->mod_offsets[m + 1] += mi->mod_offsets[m];
  uint32_t *cursor = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)mc + 1);
  for (size_t i = 0; i < nm; i++) {
    const uint32_t m = program->methods.ptr[i].module;
    if (m < mc) mi->mod_methods[mi->mod_offsets[m] + cursor[m]++] = (uint32_t)i;
  }
}

static bool own_method_ordinal(const OwnMethodIndex *mi, const MsCheckProgram *program, uint32_t module, uint32_t node,
                               uint32_t *out_ord) {
  if (module >= mi->module_count) return false;
  const uint32_t from = mi->mod_offsets[module], to = mi->mod_offsets[module + 1];
  for (uint32_t i = from; i < to; i++) {
    const MsMethodEntry *e = &program->methods.ptr[mi->mod_methods[i]];
    if (e->source != NULL && e->source->id == node) { *out_ord = i - from; return true; }
  }
  return false;
}

static bool own_method_node(const OwnMethodIndex *mi, const MsCheckProgram *program, uint32_t module, uint32_t ord,
                            uint32_t *out_node) {
  if (module >= mi->module_count) return false;
  const uint32_t from = mi->mod_offsets[module], to = mi->mod_offsets[module + 1];
  if (ord >= to - from) return false;
  const MsMethodEntry *e = &program->methods.ptr[mi->mod_methods[from + ord]];
  if (e->source == NULL) return false;
  *out_node = e->source->id;
  return true;
}

static bool c_sparse_u8(bool enc, MsWireIn *in, MsStrBuild *out, uint8_t *arr, uint32_t n, bool implicit_one) {
  if (enc) {
    uint32_t cnt = 0;
    for (uint32_t i = 0; arr != NULL && i < n; i++) cnt += arr[i] != 0 ? 1u : 0u;
    ms_wire_u32(out, cnt);
    for (uint32_t i = 0; arr != NULL && i < n; i++) {
      if (arr[i] != 0) { ms_wire_u32(out, i); if (!implicit_one) ms_wire_u8(out, arr[i]); }
    }
    return true;
  }
  const uint32_t cnt = ms_wire_get_u32(in);
  if (!in->ok || cnt > n) return false;
  for (uint32_t i = 0; i < cnt; i++) {
    const uint32_t idx = ms_wire_get_u32(in);
    const uint8_t val = implicit_one ? 1 : ms_wire_get_u8(in);
    if (!in->ok || idx >= n) return false;
    if (arr != NULL) arr[idx] = val;
  }
  return true;
}

static bool c_own_facts(bool enc, const MsScope *id_scope, const OwnMethodIndex *mi, MsCheckProgram *program,
                        uint32_t module, MsStrBuild *out, MsSpan bytes) {
  MsFacts *f = &program->modules.ptr[module].facts;
  const uint32_t n = f->node_count;
  MsWireIn in = enc ? (MsWireIn){.ok = true} : ms_wire_in(bytes);
  if (enc) { ms_strbuild_append_text(out, "MSOW"); ms_wire_u32(out, OWN_CACHE_VERSION); ms_wire_u32(out, n); }
  else {
    const MsSpan magic = ms_wire_get_bytes(&in, 4);
    if (!in.ok || !ms_span_is_text(magic, "MSOW") || ms_wire_get_u32(&in) != OWN_CACHE_VERSION ||
        ms_wire_get_u32(&in) != n) {
      return false;
    }
  }
  if (!c_sparse_u8(enc, &in, out, f->uses, n, false) || !c_sparse_u8(enc, &in, out, f->last, n, true)) return false;
  const uint32_t closer_cnt = enc ? (uint32_t)f->closers.len : ms_wire_get_u32(&in);
  if (enc) ms_wire_u32(out, closer_cnt);
  else {
    if (!in.ok || !ms_wire_rem_allows(&in, closer_cnt, 12)) return false;
    f->closers.len = 0;
  }
  for (uint32_t i = 0; i < closer_cnt; i++) {
    MsCloser c = enc ? f->closers.ptr[i] : (MsCloser){0};
    if (enc) {
      ms_wire_u32(out, c.node); ms_wire_u8(out, (uint8_t)c.ref_kind); ms_wire_u32(out, c.local); ms_wire_u16(out, c.flags);
      if (c.method.node != 0) {
        uint32_t ord = 0;
        if (c.method.module >= program->modules.len || !own_method_ordinal(mi, program, c.method.module, c.method.node, &ord)) return false;
        const MsSpan mid = ms_names_span(program->names, program->modules.ptr[c.method.module].id);
        ms_wire_u8(out, 1); ms_wire_u32(out, (uint32_t)mid.len); ms_strbuild_append(out, mid); ms_wire_u32(out, ord);
      } else ms_wire_u8(out, 0);
    } else {
      c.node = ms_wire_get_u32(&in); c.ref_kind = (MsRefKind)ms_wire_get_u8(&in);
      c.local = ms_wire_get_u32(&in); c.flags = ms_wire_get_u16(&in);
      const uint8_t has_method = ms_wire_get_u8(&in);
      if (!in.ok) return false;
      if (has_method == 1) {
        const MsSpan mid = ms_wire_get_bytes(&in, ms_wire_get_u32(&in));
        const uint32_t ord = ms_wire_get_u32(&in);
        if (!in.ok || !ms_modcache_find_module(program, id_scope, mid, &c.method.module) ||
            !own_method_node(mi, program, c.method.module, ord, &c.method.node)) {
          return false;
        }
      } else if (has_method != 0) return false;
      ms_closer_list_push(&f->closers, c);
    }
  }
  return enc || in.at == in.len;
}

/* Declared result borrows come from signatures on every run (ms_own_begin), so a cached module carries only what its
 * bodies decided. */
static void clear_own_facts(MsFacts *f) {
  const uint32_t n = f->node_count;
  if (f->uses != NULL && n > 0) __builtin_memset(f->uses, 0, n);
  if (f->last != NULL && n > 0) __builtin_memset(f->last, 0, n);
  f->closers.len = 0;
}

/* A module's ownership facts depend on its checked bodies and on the signatures of what it calls, which is what its
 * module key covers, so the facts are stored under a key made from that one alone. Nothing is stored from a run that
 * reported anything, in any module: a finding stops later passes, so its facts are not the whole answer. */
void ms_own_check_cached(MsCheckProgram *program, const MsOwnCacheOptions *options) {
  MsCache *store = options != NULL ? options->cache : NULL;
  const uint32_t user_modules = program->user_modules < program->modules.len ? program->user_modules : (uint32_t)program->modules.len;
  bool keyed = store != NULL && store->mode != MS_CACHE_OFF && user_modules != 0 && program->diagnostics.len == 0 &&
               program->ownership.len == 0;
  for (uint32_t m = 0; keyed && m < user_modules; m++) keyed = program->modules.ptr[m].has_mod_key;
  if (!keyed) { ms_own_check(program); return; }
  MsArena scratch = ms_arena_new();
  OwnMethodIndex mi = {0};
  own_method_index_init(&mi, &scratch, program);
  MsScope id_scope = {0};
  ms_modcache_id_scope(program, &id_scope);
  uint8_t (*keys)[MS_CACHE_KEY_LEN] = ms_arena_alloc_array(&scratch, MS_CACHE_KEY_LEN, 1, user_modules);
  bool *key_valid = MS_ARENA_NEW_ARRAY(&scratch, bool, user_modules);
  bool *ran = MS_ARENA_NEW_ARRAY(&scratch, bool, user_modules);
  uint32_t hits = 0, misses = 0, stored = 0;
  MsOwnRun *run = ms_own_begin(program);
  for (uint32_t m = 0; m < (uint32_t)program->modules.len; m++) {
    if (m >= user_modules) { ms_own_module(run, m); continue; }
    MsSha256 ctx;
    uint8_t full[MS_SHA256_HEX_LEN];
    ms_sha256_init(&ctx);
    ms_sha256_update(&ctx, ms_span_of_text("ms-own-v4"));
    ms_sha256_update(&ctx, ms_span_of(program->modules.ptr[m].mod_key, MS_CACHE_KEY_LEN));
    ms_sha256_finish_hex(&ctx, full);
    __builtin_memcpy(keys[m], full, MS_CACHE_KEY_LEN);
    key_valid[m] = true;
    MsStrBuild raw = ms_strbuild_new();
    const bool hit = store->mode == MS_CACHE_ON && ms_cache_mod_lookup(store, ms_span_of(keys[m], MS_CACHE_KEY_LEN), &raw) &&
                     c_own_facts(false, &id_scope, &mi, program, m, NULL, ms_strbuild_span(&raw));
    ms_strbuild_free(&raw);
    if (hit) { hits++; continue; }
    clear_own_facts(&program->modules.ptr[m].facts);
    ms_own_module(run, m);
    ran[m] = true;
    misses++;
  }
  ms_own_end(run);
  for (uint32_t m = 0; m < user_modules && program->diagnostics.len == 0; m++) {
    MsStrBuild enc = ms_strbuild_new(), why = ms_strbuild_new();
    const MsSpan key = ms_span_of(keys[m], MS_CACHE_KEY_LEN);
    if (!ran[m] || !c_own_facts(true, NULL, &mi, program, m, &enc, (MsSpan){0})) {
    } else if (store->mode == MS_CACHE_VERIFY && !ms_cache_mod_verify_bytes(store, key, ms_strbuild_span(&enc), &why)) {
      ms_check_report(program, m, (MsPos){.line = 1, .column = 1, .offset = 0}, MS_CHECK_TYPE, ms_strbuild_finish(&why));
      why = ms_strbuild_new();
    } else if (store->writable && ms_cache_mod_store(store, key, ms_strbuild_span(&enc))) stored++;
    ms_strbuild_free(&enc); ms_strbuild_free(&why);
  }
  ms_modcache_finish(store, "own", hits, misses, (const uint8_t (*)[32])keys, key_valid, user_modules,
                        options->defer_prune, program->diagnostics.len == 0 ? options->keep_keys : NULL,
                        options->any_stored, stored > 0);
  ms_scope_free(&id_scope);
  ms_arena_free(&scratch);
}

/* ---- overlapping call operands ---- */

typedef enum Mode { MODE_BORROW, MODE_MOVE, MODE_MUTATE } Mode;
typedef enum OperandKind { OP_RECEIVER, OP_CALLEE, OP_ARGUMENT } OperandKind;
typedef struct Held { MsOwnPlace place; bool write; } Held;
MS_LIST_DEFINE(HeldList, held_list, Held)
MS_LIST_DEFINE(PlaceList, place_list, MsOwnPlace)
typedef struct BoundFn { uint32_t binding; const MsExpr *value; } BoundFn;
MS_LIST_DEFINE(BoundFnList, bound_fn_list, BoundFn)
typedef struct Operand { OperandKind kind; const MsExpr *expr; HeldList held; PlaceList passing; } Operand;
MS_LIST_DEFINE(OperandList, operand_list, Operand)
typedef struct Overlaps { MsCheckProgram *program; MsClassifier *classes; uint32_t module; const MsFacts *facts; BoundFnList bound_fns; } Overlaps;

static void selecting_keys(Overlaps *pass, const MsExpr *expr, HeldList *out) {
  MsExpr *left = NULL, *index = NULL;
  if (expr->kind == MS_E_MEMBER) selecting_keys(pass, expr->u.member.left, out);
  else if (ms_expr_index(expr, &left, &index)) {
    selecting_keys(pass, left, out);
    MsOwnPlace key;
    if (!ms_own_is_copy_expr(pass->classes, pass->facts, index) &&
        ms_own_place_of(pass->facts, pass->program->names, index, true, &key)) {
      held_list_push(out, (Held){.place = key, .write = false});
    }
  }
}

static void held_of(Overlaps *pass, const MsExpr *expr, Mode mode, HeldList *out) {
  if (expr->kind == MS_E_LAMBDA || (mode != MODE_MUTATE && ms_own_is_copy_expr(pass->classes, pass->facts, expr))) return;
  MsOwnPlace place;
  if (ms_own_place_of(pass->facts, pass->program->names, expr, true, &place)) {
    held_list_push(out, (Held){.place = place, .write = mode != MODE_BORROW});
    selecting_keys(pass, expr, out);
  }
}

static Mode mode_of_flags(uint8_t flags) {
  return (flags & MS_PARAM_VAR) != 0 ? MODE_MUTATE : (flags & MS_PARAM_MOVE) != 0 ? MODE_MOVE : MODE_BORROW;
}

static bool callback_changes_elements(Overlaps *pass, const MsExpr *call) {
  const MsTyTable *types = &pass->program->types;
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    const MsTy ty = ms_facts_type(pass->facts, call->u.call.args.ptr[at].value->id);
    if (ty == MS_TY_NONE || ms_ty_kind(types, ty) != MS_TY_FUNCTION) continue;
    for (size_t p = 0; p < ms_ty_param_count(types, ty); p++) if ((ms_ty_params(types, ty)[p].flags & MS_PARAM_VAR) != 0) return true;
  }
  return false;
}

static Mode receiver_mode(Overlaps *pass, const MsExpr *call, const MsCallArg *arg) {
  const Mode declared = mode_of_flags(arg->flags);
  return declared == MODE_BORROW && callback_changes_elements(pass, call) ? MODE_MUTATE : declared;
}

static void own_writes(Overlaps *pass, const MsExpr *call, PlaceList *out) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL || fact->constructor) return;
  for (uint32_t i = 0; i < fact->arg_count; i++) {
    bool is_recv = false;
    const MsExpr *value = ms_own_call_arg_expr(call, &fact->args[i], &is_recv);
    if (value == NULL) continue;
    const Mode mode = is_recv ? receiver_mode(pass, call, &fact->args[i]) : mode_of_flags(fact->args[i].flags);
    MsOwnPlace place;
    if (mode == MODE_BORROW || (mode != MODE_MUTATE && ms_own_is_copy_expr(pass->classes, pass->facts, value))) continue;
    if (ms_own_place_of(pass->facts, pass->program->names, value, true, &place)) place_list_push(out, place);
  }
}

typedef struct Collect { Overlaps *pass; PlaceList *out; uint32_t lambdas; } Collect;

static void collect_stmt(void *ctx, const MsStmt *stmt) {
  Collect *c = ctx;
  if (c->lambdas != 0 || stmt->kind != MS_S_ASSIGN) return;
  MsOwnPlace place;
  if (stmt->u.assign.member_target) {
    if (ms_own_place_of(c->pass->facts, c->pass->program->names, stmt->u.assign.target, true, &place)) place_list_push(c->out, place);
    return;
  }
  const MsRef *ref = ms_facts_ref(c->pass->facts, stmt->id);
  if (ref != NULL && (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM)) place_list_push(c->out, (MsOwnPlace){.root = ref->decl.node});
}

static void collect_expr(void *ctx, const MsExpr *e) {
  Collect *c = ctx;
  if (e->kind == MS_E_LAMBDA) c->lambdas++;
  else if (c->lambdas == 0 && e->kind == MS_E_CALL) own_writes(c->pass, e, c->out);
}

static void collect_leave(void *ctx, const MsExpr *e) { if (e->kind == MS_E_LAMBDA && ((Collect *)ctx)->lambdas > 0) ((Collect *)ctx)->lambdas--; }

static void lambda_held(Overlaps *pass, const MsExpr *lambda, HeldList *out) {
  PlaceList writes = {0};
  Collect collect = {.pass = pass, .out = &writes};
  ms_walk_block(&(MsVisitor){.ctx = &collect, .stmt = collect_stmt, .expr = collect_expr, .leave_expr = collect_leave},
                lambda->u.lambda.body);
  MsBindIdList captures = ms_bind_captures(pass->facts, lambda);
  for (size_t i = 0; i < captures.len; i++) {
    bool written = false;
    for (size_t at = 0; at < writes.len; at++) {
      if (writes.ptr[at].root == captures.ptr[i]) { held_list_push(out, (Held){.place = writes.ptr[at], .write = true}); written = true; }
    }
    if (!written && ms_own_is_move_ty(pass->classes, ms_facts_type(pass->facts, captures.ptr[i]))) {
      held_list_push(out, (Held){.place = {.root = captures.ptr[i]}, .write = false});
    }
  }
  ms_bind_id_list_free(&captures); place_list_free(&writes);
}

static bool callable_held(Overlaps *pass, const MsExpr *expr, HeldList *out, uint32_t depth) {
  const MsExpr *inner = ms_own_unwrap_callable(expr);
  if (inner == NULL) return false;
  if (inner->kind == MS_E_LAMBDA) { lambda_held(pass, inner, out); return true; }
  if (ms_own_is_method_value(pass->facts, inner)) {
    MsOwnPlace recv;
    if (ms_own_place_of(pass->facts, pass->program->names, inner->u.member.left, true, &recv)) {
      const bool write = ms_own_method_mutates(pass->program, pass->facts, inner, true);
      if (write || !ms_own_is_copy_expr(pass->classes, pass->facts, inner->u.member.left)) {
        held_list_push(out, (Held){.place = recv, .write = write});
        selecting_keys(pass, inner->u.member.left, out);
      }
    }
    return true;
  }
  uint32_t binding = 0;
  if (ms_own_is_name(inner) && depth < 8 && ms_bind_of(pass->facts, inner->id, &binding)) {
    for (size_t i = 0; i < pass->bound_fns.len; i++) {
      if (pass->bound_fns.ptr[i].binding == binding) (void)callable_held(pass, pass->bound_fns.ptr[i].value, out, depth + 1);
    }
  }
  return false;
}

static void collect_bound_stmt(void *ctx, const MsStmt *stmt) {
  Overlaps *pass = ctx;
  uint32_t binding = 0;
  const MsExpr *rhs = NULL;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME && stmt->u.bind.value != NULL) {
    binding = stmt->u.bind.pattern->id; rhs = stmt->u.bind.value;
  } else if (stmt->kind == MS_S_ASSIGN && !stmt->u.assign.member_target && stmt->u.assign.value != NULL &&
             ms_bind_of(pass->facts, stmt->id, &binding)) {
    rhs = stmt->u.assign.value;
  }
  const MsExpr *inner = ms_own_unwrap_callable(rhs);
  if (inner == NULL) return;
  if (inner->kind == MS_E_LAMBDA || ms_own_is_method_value(pass->facts, inner) ||
      (ms_own_is_name(inner) && ms_facts_type(pass->facts, inner->id) != MS_TY_NONE &&
       ms_ty_kind(&pass->program->types, ms_facts_type(pass->facts, inner->id)) == MS_TY_FUNCTION)) {
    bound_fn_list_push(&pass->bound_fns, (BoundFn){.binding = binding, .value = rhs});
  }
}

static void append_operand(const Overlaps *pass, MsStrBuild *out, const Operand *op) {
  if (op->expr->kind == MS_E_LAMBDA) { ms_own_appendf(pass->program, out, "the closure at %u:%u", op->expr->pos.line, op->expr->pos.column); return; }
  ms_own_appendf(pass->program, out, "%s%E`",
                 op->kind == OP_RECEIVER ? "the receiver `" : op->kind == OP_CALLEE ? "the called value `" : "argument `",
                 op->expr);
}

static bool clashes(const OperandList *operands, size_t first, const MsOwnPlace *place, bool held, size_t *other) {
  for (size_t i = 0; i < operands->len; i++) {
    if (i == first) continue;
    for (size_t at = 0; at < operands->ptr[i].held.len; at++) {
      const Held *e = &operands->ptr[i].held.ptr[at];
      if (ms_own_places_overlap(&e->place, place) && (held || !e->write || e->place.count != 0)) { *other = i; return true; }
    }
  }
  return false;
}

static Operand *add_operand(OperandList *operands, OperandKind kind, const MsExpr *expr) {
  operand_list_push(operands, (Operand){.kind = kind, .expr = expr});
  return &operands->ptr[operands->len - 1];
}

static void ov_visit_call(Overlaps *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL || fact->constructor) return;
  const MsExpr *callee = call->u.call.callee;
  OperandList operands = {0};
  if (callee->kind == MS_E_MEMBER) {
    for (uint32_t i = 0; i < fact->arg_count; i++) {
      bool is_recv = false;
      const MsExpr *recv = ms_own_call_arg_expr(call, &fact->args[i], &is_recv);
      if (is_recv && recv != NULL) held_of(pass, recv, receiver_mode(pass, call, &fact->args[i]), &add_operand(&operands, OP_RECEIVER, recv)->held);
    }
  } else if (ms_own_is_name(callee)) {
    uint32_t binding = 0;
    MsOwnPlace place;
    if (ms_bind_of(pass->facts, callee->id, &binding) && ms_own_place_of(pass->facts, pass->program->names, callee, true, &place)) {
      Operand *op = add_operand(&operands, OP_CALLEE, callee);
      held_list_push(&op->held, (Held){.place = place, .write = false});
      (void)callable_held(pass, callee, &op->held, 0);
    }
  } else if (callee->kind == MS_E_LAMBDA) lambda_held(pass, callee, &add_operand(&operands, OP_CALLEE, callee)->held);
  const bool store = callee->kind == MS_E_MEMBER &&
                     ms_span_is_text(ms_names_span(pass->program->names, callee->u.member.name), MS_INDEX_SET);
  bool first_arg = true;
  for (uint32_t i = 0; i < fact->arg_count; i++) {
    bool is_recv = false;
    const MsExpr *value = ms_own_call_arg_expr(call, &fact->args[i], &is_recv);
    if (value == NULL || is_recv) continue;
    Operand *op = add_operand(&operands, OP_ARGUMENT, value);
    if (!callable_held(pass, value, &op->held, 0)) {
      held_of(pass, value, mode_of_flags(fact->args[i].flags), &op->held);
      if (store && first_arg) held_of(pass, value, MODE_BORROW, &op->held);
    }
    first_arg = false;
  }
  bool any = false;
  for (size_t i = 0; i < operands.len; i++) any = any || operands.ptr[i].held.len != 0;
  if (any) {
    const MsSpan context = callee->kind == MS_E_MEMBER ? ms_names_span(pass->program->names, callee->u.member.name)
                           : ms_own_is_name(callee)   ? ms_names_span(pass->program->names, callee->u.sym)
                                                      : ms_span_of_text("the callee");
    for (size_t i = 0; i < operands.len; i++) {
      Collect collect = {.pass = pass, .out = &operands.ptr[i].passing};
      ms_walk_expr(&(MsVisitor){.ctx = &collect, .stmt = collect_stmt, .expr = collect_expr, .leave_expr = collect_leave},
                   operands.ptr[i].expr);
    }
    for (size_t i = 0; i < operands.len; i++) {
      const Operand *op = &operands.ptr[i];
      size_t other = 0;
      bool found = false;
      for (size_t at = 0; !found && at < op->held.len; at++) found = op->held.ptr[at].write && clashes(&operands, i, &op->held.ptr[at].place, true, &other);
      for (size_t at = 0; !found && at < op->passing.len; at++) found = clashes(&operands, i, &op->passing.ptr[at], false, &other);
      if (!found) continue;
      MsStrBuild text = ms_strbuild_new();
      append_operand(pass, &text, op);
      ms_own_appendf(pass->program, &text, " of `%S` is moved or changed in place but overlaps ", context);
      append_operand(pass, &text, &operands.ptr[other]);
      ms_strbuild_append_text(&text, "; a moved or changed value cannot also be read or changed through another operand, so pass "
                                     "distinct variables, or finish with one operand before using the other");
      ms_check_report(pass->program, pass->module, call->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
      break;
    }
  }
  for (size_t i = 0; i < operands.len; i++) { held_list_free(&operands.ptr[i].held); place_list_free(&operands.ptr[i].passing); }
  operand_list_free(&operands);
}

static void ov_visit_expr(void *ctx, const MsExpr *expr) { if (expr->kind == MS_E_CALL) ov_visit_call(ctx, expr); }

void ms_own_overlaps(MsCheckProgram *program, MsClassifier *classes, uint32_t m) {
  Overlaps pass = {.program = program, .classes = classes, .module = m, .facts = &program->modules.ptr[m].facts};
  const MsModule *tree = program->modules.ptr[m].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    pass.bound_fns.len = 0;
    ms_walk_decl(&(MsVisitor){.ctx = &pass, .stmt = collect_bound_stmt}, tree->decls[i]);
    ms_walk_decl(&(MsVisitor){.ctx = &pass, .expr = ov_visit_expr}, tree->decls[i]);
  }
  bound_fn_list_free(&pass.bound_fns);
}
