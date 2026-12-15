/* compiler/own/own.c: ownership entry, classification, query helpers, place results, and plain-borrow marks. */
#include "compiler/own/own_internal.h"
#include "base/alloc.h"
#include "compiler/check/properties.h"

enum { MS_CLASS_ACTIVE = 255 };

typedef struct DeclaredBorrow { uint64_t holds; bool any; } DeclaredBorrow;
MS_MAP_DEFINE(DeclaredBorrows, declared_borrows, uint64_t, DeclaredBorrow, ms_hash_u64_key, ms_equal_u64_key)
struct MsOwnMemo { MsHeldList look_records; DeclaredBorrows borrows; };

enum { TIER_MIXED, TIER_TAKEN, TIER_USES, TIER_CHANGES, TIER_BORROWS, TIER_STORES, TIER_MOVES, TIER_OVERLAPS, TIER_RELAYS,
       TIER_CLOSERS, TIER_UNUSED, TIER_COUNT };
static const bool tier_gated[TIER_COUNT] = {[TIER_CHANGES] = true, [TIER_BORROWS] = true, [TIER_STORES] = true,
                                            [TIER_OVERLAPS] = true, [TIER_RELAYS] = true, [TIER_UNUSED] = true};

typedef struct MsOwnRun {
  MsCheckProgram *program;
  struct MsOwnMemo memo;
  MsClassifier classes;
  MsTy **written;
  MsCheckDiagList tiers[TIER_COUNT];
  bool checked_clean;
} MsOwnRun;

static void hold_back(MsOwnRun *run, unsigned tier, size_t from) {
  MsCheckDiagList *found = &run->program->diagnostics;
  for (size_t at = from; at < found->len; at++) ms_check_diag_list_push(&run->tiers[tier], found->ptr[at]);
  found->len = from;
}

void ms_own_check(MsCheckProgram *program) {
  struct MsOwnRun run = {.program = program, .checked_clean = program->diagnostics.len == 0};
  if (run.checked_clean) {
    for (size_t i = 0; i < program->ownership.len; i++) ms_check_diag_list_push(&program->diagnostics, program->ownership.ptr[i]);
    program->ownership.len = 0;
  }
  program->own_memo = &run.memo;
  run.classes = ms_class_new(program);
  run.written = ms_own_declared_borrows(program);
  MsClassifier *cl = &run.classes;
  for (uint32_t m = 0; m < program->modules.len; m++) {
#define PASS(tier, call) do { const size_t from = program->diagnostics.len; call; hold_back(&run, tier, from); } while (0)
    PASS(TIER_USES, ms_own_uses(program, cl, m, true));
    if (ms_own_escapes(program, m)) ms_own_uses(program, cl, m, false);
    if (run.checked_clean) {
      PASS(TIER_MIXED, ms_own_result_mixed(program, cl, run.written, m));
      PASS(TIER_TAKEN, ms_own_uses_taken(program, m));
    }
    PASS(TIER_BORROWS, ms_own_borrows(program, cl, m));
    PASS(TIER_STORES, ms_own_look_stores(program, m));
    if (run.checked_clean) {
      PASS(TIER_MOVES, ms_own_moves(program, cl, run.written[m], m));
      PASS(TIER_CHANGES, ms_own_changes(program, m));
      if (program->diagnostics.len == 0) PASS(TIER_OVERLAPS, ms_own_overlaps(program, cl, m));
      if (program->diagnostics.len == 0) PASS(TIER_RELAYS, ms_own_relays(program, cl, m));
    }
    PASS(TIER_CLOSERS, ms_own_closers(program, cl, m));
    PASS(TIER_UNUSED, ms_own_unused(program, m));
#undef PASS
  }
  for (unsigned t = 0; t < TIER_COUNT; t++) {
    MsCheckDiagList *tier = &run.tiers[t];
    const bool keep = !tier_gated[t] || program->diagnostics.len == 0;
    for (size_t i = 0; i < tier->len; i++) {
      if (keep) ms_check_diag_list_push(&program->diagnostics, tier->ptr[i]);
      else { ms_string_release(&tier->ptr[i].message); ms_string_release(&tier->ptr[i].fix_text); }
    }
    ms_check_diag_list_free(tier);
  }
  ms_own_declared_free(program, run.written);
  ms_class_free(&run.classes);
  program->own_memo = NULL;
  ms_held_list_free(&run.memo.look_records);
  declared_borrows_free(&run.memo.borrows);
}

/* ---- value classes & plain-borrow marks ---- */

MsClassifier ms_class_new(MsCheckProgram *program) { return (MsClassifier){.program = program}; }
void ms_class_free(MsClassifier *c) { ms_class_memo_free(&c->memo); }

static MsClass class_in(MsClassifier *c, MsTy ty);

static MsClass compute_class(MsClassifier *c, MsTy ty) {
  MsTyTable *t = &c->program->types;
  if (ms_ty_is(t, ty, MS_BUILTIN_Simd)) return MS_CLASS_COPY;
  switch (ms_ty_kind(t, ty)) {
  case MS_TY_PRIMITIVE: case MS_TY_NATIVE: return ms_ty_is_plain_scalar(t, ty) ? MS_CLASS_COPY : MS_CLASS_MOVE;
  case MS_TY_INVALID: return MS_CLASS_COPY;
  case MS_TY_ALTERNATIVE: {
    const MsDef *def = ms_check_def_of(c->program, ty);
    for (size_t i = 0; def != NULL && i < def->cases.len; i++) {
      for (size_t at = 0; at < def->cases.ptr[i].fields.len; at++) {
        if (class_in(c, ms_check_part_type(c->program, ty, def, def->cases.ptr[i].fields.ptr[at].ty)) != MS_CLASS_COPY) return MS_CLASS_MOVE;
      }
    }
    return MS_CLASS_COPY;
  }
  case MS_TY_VARIABLE: case MS_TY_CONTRACT: case MS_TY_FUNCTION: case MS_TY_TYPE: return MS_CLASS_MOVE;
  }
  return MS_CLASS_MOVE;
}

static uint8_t *memo_slot(MsClassifier *c, MsTy ty) {
  const size_t rows = c->program->types.rows.len, known = c->memo.len;
  if (known < rows) __builtin_memset(ms_class_memo_extend(&c->memo, rows - known), 0, rows - known);
  return &c->memo.ptr[ty];
}

static MsClass class_in(MsClassifier *c, MsTy ty) {
  uint8_t *slot = memo_slot(c, ty);
  if (*slot == MS_CLASS_ACTIVE) { c->cuts++; return MS_CLASS_MOVE; }
  if (*slot != 0) return (MsClass)(*slot - 1);
  const uint32_t cuts_before = c->cuts;
  *slot = MS_CLASS_ACTIVE; c->depth++;
  const MsClass cls = compute_class(c, ty);
  c->depth--;
  *memo_slot(c, ty) = c->depth == 0 || c->cuts == cuts_before ? (uint8_t)(cls + 1) : 0;
  return cls;
}

MsClass ms_class_of(MsClassifier *c, MsTy ty) { return class_in(c, ty); }
bool ms_class_owns_memory(const MsFacts *f, MsClassifier *c, const MsExpr *e) { return ms_own_is_move_ty(c, ms_facts_type(f, e->id)); }

static bool holds_memory_depth(MsClassifier *c, MsTy ty, uint32_t depth) {
  MsCheckProgram *p = c->program;
  if (!ms_own_is_move_ty(c, ty)) return false;
  const MsTyKind kind = ms_ty_kind(&p->types, ty);
  const MsDef *def = kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE ? ms_check_def_of(p, ty) : NULL;
  if (def == NULL || depth > 8 || (kind == MS_TY_TYPE && ms_ty_builtin(&p->types, ty) != MS_BUILTIN_NONE)) return true;
  for (size_t i = 0; i < def->fields.len; i++) {
    if (holds_memory_depth(c, ms_check_part_type(p, ty, def, def->fields.ptr[i].ty), depth + 1)) return true;
  }
  for (size_t i = 0; i < def->cases.len; i++) {
    for (size_t at = 0; at < def->cases.ptr[i].fields.len; at++) {
      if (holds_memory_depth(c, ms_check_part_type(p, ty, def, def->cases.ptr[i].fields.ptr[at].ty), depth + 1)) return true;
    }
  }
  return false;
}
bool ms_class_holds_memory(MsClassifier *c, MsTy ty) { return holds_memory_depth(c, ty, 0); }

typedef struct PlainMarks { MsCheckProgram *p; MsClassifier *cl; uint32_t mod, nodes; const MsTy *by_node; } PlainMarks;
static void mark_type(PlainMarks *m, const MsTypeRef *t);
static void mark_params(PlainMarks *m, MsParams params) {
  for (uint32_t i = 0; i < params.len; i++) {
    const MsParam *p = params.ptr[i];
    if (p->ty == NULL) continue;
    const MsTy ty = p->ty->id < m->nodes ? m->by_node[p->ty->id] : MS_TY_NONE;
    if (p->borrowing && !p->is_mutable && ty != MS_TY_NONE && !ms_ty_has_variable(&m->p->types, ty) &&
        ms_class_of(m->cl, ty) == MS_CLASS_COPY) {
      const MsSpan name = ms_names_span(m->p->names, p->name);
      if (name.len > 1 && name.ptr[0] == '_' && name.ptr[1] >= '0' && name.ptr[1] <= '9') {
        ms_own_reportf(m->p, m->mod, p->ty->pos, MS_CHECK_TYPE, "a plain value copies, so there is nothing to borrow; delete the `&`");
      } else {
        ms_own_reportf(m->p, m->mod, p->ty->pos, MS_CHECK_TYPE, "`%N` is a plain value that copies, so there is nothing to borrow; delete the `&`", p->name);
      }
    }
    mark_type(m, p->ty);
  }
}
static void mark_type(PlainMarks *m, const MsTypeRef *t) {
  if (t == NULL) return;
  if (t->kind == MS_TYPE_FN) mark_params(m, t->params);
  for (uint32_t i = 0; i < t->args.len; i++) mark_type(m, t->args.ptr[i]);
  mark_type(m, t->result);
}
void ms_own_report_plain_borrows(MsCheckProgram *program, MsClassifier *classes, uint32_t module, const MsTy *written) {
  const MsModule *tree = program->modules.ptr[module].tree;
  if (written == NULL) return;
  PlainMarks m = {program, classes, module, program->modules.ptr[module].facts.node_count, written};
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    const MsDecl *d = tree->decls[i];
    switch ((MsDeclKind)d->kind) {
    case MS_D_FN: mark_params(&m, d->u.fn.params); mark_type(&m, d->u.fn.result); break;
    case MS_D_CONST: mark_type(&m, d->u.konst.ty); break;
    case MS_D_TYPE: mark_params(&m, d->u.type.fields); break;
    case MS_D_ENUM: for (uint32_t k = 0; k < d->u.enumeration.cases.len; k++) mark_params(&m, d->u.enumeration.cases.ptr[k]->fields); break;
    case MS_D_ALIAS: for (uint32_t k = 0; k < d->u.alias.targets.len; k++) mark_type(&m, d->u.alias.targets.ptr[k]); break;
    case MS_D_INTERFACE: case MS_D_IMPL: {
      MsMethod *const *ptr = d->kind == MS_D_IMPL ? d->u.impl.methods.ptr : d->u.iface.methods.ptr;
      const uint32_t len = d->kind == MS_D_IMPL ? d->u.impl.methods.len : d->u.iface.methods.len;
      for (uint32_t k = 0; k < len; k++) { mark_params(&m, ptr[k]->func.params); mark_type(&m, ptr[k]->func.result); }
      break;
    }
    case MS_D_TEST: break;
    }
  }
}

/* ---- look fields, entry reads & masks ---- */

static const MsDef *type_def_of(const MsCheckProgram *p, MsTy ty) {
  return ty != MS_TY_NONE && ms_ty_kind(&p->types, ty) == MS_TY_TYPE ? ms_check_def_of(p, ty) : NULL;
}

static const MsDecl *constructed_decl(const MsCheckProgram *p, const MsCall *call) {
  const MsDef *def = call->callee.kind == MS_REF_TYPE && call->callee.decl.module < p->modules.len
                         ? type_def_of(p, ms_ty_result(&p->types, call->callee_ty)) : NULL;
  if (def == NULL) return NULL;
  const MsSymbol *sym = &p->symbols.ptr[def->symbol];
  return sym->decl != NULL && sym->decl->kind == MS_D_TYPE && sym->module == call->callee.decl.module &&
                 sym->decl->id == call->callee.decl.node ? sym->decl : NULL;
}

bool ms_own_look_field(const MsCheckProgram *p, const MsCall *call, uint32_t index) {
  const MsDecl *d = constructed_decl(p, call);
  return d != NULL && index < d->u.type.fields.len && d->u.type.fields.ptr[index]->ty != NULL && d->u.type.fields.ptr[index]->ty->is_ref;
}

bool ms_own_look_record(const MsCheckProgram *p, MsTy ty) {
  if (p->own_memo == NULL) return ms_check_look_record(p, ty);
  MsHeldList *known = &p->own_memo->look_records;
  while (known->len <= ty) ms_held_list_push(known, (MsHeld){0});
  if (known->ptr[ty].stamp == 0) known->ptr[ty] = (MsHeld){.stamp = 1, .result = ms_check_look_record(p, ty)};
  return known->ptr[ty].result;
}

bool ms_own_look_carrier(const MsCheckProgram *p, const MsCall *call, uint32_t index) {
  const MsDef *def = call->callee.kind == MS_REF_TYPE ? type_def_of(p, ms_ty_result(&p->types, call->callee_ty)) : NULL;
  return def != NULL && index < def->fields.len && ms_own_look_record(p, def->fields.ptr[index].ty);
}

bool ms_own_look_member(const MsCheckProgram *p, const MsFacts *facts, const MsExpr *member) {
  const MsDef *def = type_def_of(p, ms_facts_type(facts, member->u.member.left->id));
  const MsDecl *d = def != NULL ? p->symbols.ptr[def->symbol].decl : NULL;
  for (uint32_t i = 0; d != NULL && d->kind == MS_D_TYPE && i < d->u.type.fields.len && i < def->fields.len; i++) {
    if (def->fields.ptr[i].name == member->u.member.name) return d->u.type.fields.ptr[i]->ty != NULL && d->u.type.fields.ptr[i]->ty->is_ref;
  }
  return false;
}

static MsTy own_read_type(const MsFacts *facts, const MsExpr *expr) {
  const MsConversion *conv = ms_facts_conversion(facts, expr->id);
  return conv != NULL && conv->kind == MS_CONV_NARROW ? conv->to : ms_facts_type(facts, expr->id);
}

static bool own_call_never(const MsCheckProgram *p, const MsFacts *facts, const MsExpr *expr) {
  if (expr == NULL || expr->kind != MS_E_CALL) return false;
  const MsCall *call = ms_facts_call(facts, expr->id);
  MsTy ty = ms_facts_type(facts, expr->id);
  if (call != NULL && call->callee_ty != MS_TY_NONE && ms_ty_kind(&p->types, call->callee_ty) == MS_TY_FUNCTION) ty = ms_ty_result(&p->types, call->callee_ty);
  return ty != MS_TY_NONE && ms_ty_is(&p->types, ty, MS_BUILTIN_Never);
}

bool ms_own_entry_read_parts(const MsCheckProgram *p, const MsFacts *facts, const MsExpr *place, MsExpr **container, MsExpr **key) {
  if (place == NULL) return false;
  if (ms_expr_index(place, container, key)) return true;
  const MsExpr *read = place;
  if (read->kind == MS_E_BINARY && read->op == MS_B_OR && own_call_never(p, facts, read->u.bin.right)) {
    read = read->u.bin.left;
    if (read->kind != MS_E_CALL || ms_own_native_get(p, facts, read) != MS_NATIVE_GET_MAP) return false;
    *container = read->u.call.callee->u.member.left; *key = read->u.call.args.ptr[0].value;
    return true;
  }
  if (read->kind == MS_E_CALL && read->u.call.args.len == 0 && read->u.call.callee->kind == MS_E_MEMBER &&
      read->u.call.callee->u.member.left->kind == MS_E_CALL && ms_own_native_get(p, facts, read) == MS_NATIVE_GET_PAYLOAD) {
    read = read->u.call.callee->u.member.left;
  }
  const MsNativeGet get = read->kind == MS_E_CALL ? ms_own_native_get(p, facts, read) : MS_NATIVE_GET_NONE;
  if (get != MS_NATIVE_GET_MAP && !(get == MS_NATIVE_GET_LIST && read == place)) return false;
  *container = read->u.call.callee->u.member.left; *key = read->u.call.args.ptr[0].value;
  return true;
}

bool ms_own_probe_parts(const MsCheckProgram *p, const MsFacts *facts, const MsStmt *stmt, MsExpr **container, MsExpr **key) {
  if (stmt == NULL || stmt->u.branch.binding == NULL || stmt->u.branch.cond == NULL) return false;
  const MsExpr *cond = stmt->u.branch.cond;
  if (cond->kind == MS_E_PROBE) return ms_expr_index(cond->u.bin.left, container, key);
  const MsExpr *callee = ms_own_call_receiver(cond) != NULL ? cond->u.call.callee : NULL;
  const MsCall *call = callee != NULL ? ms_facts_call(facts, cond->id) : NULL;
  if (!stmt->u.branch.is_mutable || call == NULL ||
      (call->callee.kind != MS_REF_NATIVE && call->callee.kind != MS_REF_METHOD) ||
      !ms_span_is_text(ms_names_span(p->names, callee->u.member.name), "get") ||
      cond->u.call.args.len != 1) return false;
  const MsTyTable *t = &p->types;
  const MsTy held = own_read_type(facts, callee->u.member.left), res = ms_facts_type(facts, cond->id), kty = ms_facts_type(facts, cond->u.call.args.ptr[0].value->id);
  if (held == MS_TY_NONE || res == MS_TY_NONE || kty == MS_TY_NONE || !ms_ty_is(t, res, MS_BUILTIN_Nullable) || ms_ty_arg_count(t, res) != 1) return false;
  const MsTy entry = ms_ty_args(t, res)[0];
  const bool ok = (ms_ty_is(t, held, MS_BUILTIN_Map) && ms_ty_arg_count(t, held) == 2 && ms_ty_args(t, held)[0] == kty && ms_ty_args(t, held)[1] == entry) ||
                  (ms_ty_is(t, held, MS_BUILTIN_List) && ms_ty_arg_count(t, held) == 1 && ms_ty_args(t, held)[0] == entry && ms_ty_is(t, kty, MS_BUILTIN_Int));
  if (!ok) return false;
  *container = callee->u.member.left; *key = cond->u.call.args.ptr[0].value;
  return true;
}

uint64_t ms_own_result_borrow_mask(const MsCheckProgram *p, uint32_t mod, MsNode node) {
  if (mod >= p->modules.len) return 0;
  const MsFacts *f = &p->modules.ptr[mod].facts;
  return f->result_borrows != NULL && node < f->node_count ? f->result_borrows[node] : 0;
}

static bool own_result_is_view(const MsCheckProgram *p, const MsCall *call);

static bool native_result_is_fresh(const MsCheckProgram *p, const MsCall *call) {
  const MsFunc *fn = ms_own_find_func(p, &call->callee);
  const MsMethodEntry *m = ms_check_method_at(p, call->callee.decl.module, call->callee.decl.node);
  if (m == NULL && fn != NULL && fn->external) return ms_own_result_borrow_mask(p, call->callee.decl.module, call->callee.decl.node) == 0;
  const bool rk = m != NULL || (fn != NULL && call->arg_count > 0 && call->args[0].node.node != 0 && call->args[0].node.module < p->modules.len);
  return rk && !ms_ty_result_ref(&p->types, call->callee_ty) && !own_result_is_view(p, call);
}

static const MsMethod *find_iface_method(const MsCheckProgram *p, const MsRef *ref) {
  if (ref->decl.module >= p->modules.len) return NULL;
  const MsModule *tree = p->modules.ptr[ref->decl.module].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    const MsDecl *d = tree->decls[i];
    if (d->kind != MS_D_INTERFACE) continue;
    if (ref->kind == MS_REF_OPERATION && d->id == ref->decl.node && ref->index < d->u.iface.methods.len) return d->u.iface.methods.ptr[ref->index];
    for (uint32_t at = 0; at < d->u.iface.methods.len; at++) if (d->u.iface.methods.ptr[at]->id == ref->decl.node) return d->u.iface.methods.ptr[at];
  }
  return NULL;
}

static const MsMethod *find_method(const MsCheckProgram *p, const MsRef *ref) {
  const MsMethodEntry *e = ms_check_method_at(p, ref->decl.module, ref->decl.node);
  return e != NULL ? e->source : find_iface_method(p, ref);
}

static bool has_ref(const MsTypeRef *t) {
  if (t == NULL) return false;
  if (t->is_ref) return true;
  for (uint32_t i = 0; t->kind == MS_TYPE_NAMED && i < t->args.len; i++) if (has_ref(t->args.ptr[i])) return true;
  return false;
}
static bool ref_written(const MsTypeRef *t) { return t != NULL && (t->is_ref || (t->args.len >= 1 && ref_written(t->args.ptr[0]))); }

static DeclaredBorrow declared_borrow_all(const MsCheckProgram *p, const MsCall *call, const MsFunc *decl, uint32_t pos, bool *ans_out) {
  const MsMethod *m = find_method(p, &call->callee);
  const MsMethodEntry *e = m != NULL ? ms_check_method_at(p, call->callee.decl.module, call->callee.decl.node) : NULL;
  const bool rh = m != NULL && (m->holding || (e != NULL && ref_written(decl->result) && ms_own_look_record(p, e->receiver)));
  DeclaredBorrow out = {.holds = rh ? UINT64_C(1) : 0, .any = rh || has_ref(decl->result)};
  bool ans = rh && pos == 0;
  for (uint32_t i = 0; i < decl->params.len; i++) {
    if (!decl->params.ptr[i]->holding) continue;
    const uint32_t at = i + (m != NULL ? 1u : 0u);
    out.any = true;
    if (at < 64) out.holds |= UINT64_C(1) << at;
    if (at == pos) ans = true;
  }
  if (ans_out != NULL) *ans_out = ans;
  return out;
}

static bool declared_borrow(const MsCheckProgram *p, const MsCall *call, const MsFunc *decl, uint32_t pos, bool *ans) {
  struct MsOwnMemo *memo = p->own_memo;
  if (memo == NULL || call->callee.kind == MS_REF_OPERATION || decl->params.len >= 63) {
    return declared_borrow_all(p, call, decl, pos, ans).any;
  }
  const uint64_t key = (uint64_t)call->callee.decl.module << 32 | call->callee.decl.node;
  const DeclaredBorrow *known = declared_borrows_get(&memo->borrows, key);
  if (known == NULL) {
    const DeclaredBorrow found = declared_borrow_all(p, call, decl, pos, NULL);
    declared_borrows_put(&memo->borrows, key, found);
    known = declared_borrows_get(&memo->borrows, key);
  }
  *ans = ms_own_bit(known->holds, pos);
  return known->any;
}

static bool own_result_is_view(const MsCheckProgram *p, const MsCall *call) {
  const MsMethod *m = find_method(p, &call->callee);
  return m != NULL && has_ref(m->func.result);
}

bool ms_own_call_borrows(const MsCheckProgram *p, const MsCall *call, uint32_t pos) {
  const MsRefKind kind = call->callee.kind;
  bool written = false;
  if (kind == MS_REF_OPERATION) {
    const MsMethod *op = find_method(p, &call->callee);
    return op != NULL && declared_borrow(p, call, &op->func, pos, &written) && written;
  }
  if (!ms_own_is_fn_or_method(kind) && kind != MS_REF_NATIVE) {
    if (kind == MS_REF_CASE || (kind == MS_REF_TYPE && ms_own_look_arg(p, call, pos))) return true;
    return ms_own_fn_returns_ref(&p->types, call->callee_ty) && pos < ms_ty_param_count(&p->types, call->callee_ty) &&
           (ms_ty_params(&p->types, call->callee_ty)[pos].flags & MS_PARAM_HOLD) != 0;
  }
  const MsFunc *decl = ms_own_find_func(p, &call->callee);
  if (decl == NULL) return !native_result_is_fresh(p, call);
  if (declared_borrow(p, call, decl, pos, &written)) return written;
  if (decl->external) return has_ref(decl->result);
  if (kind == MS_REF_NATIVE || decl->bodiless) return !native_result_is_fresh(p, call);
  return pos < 63 && ms_own_bit(ms_own_result_borrow_mask(p, call->callee.decl.module, call->callee.decl.node), pos);
}

bool ms_own_result_is_borrowed(const MsCheckProgram *p, uint32_t mod, MsNode node) {
  return (ms_own_result_borrow_mask(p, mod, node) & MS_RESULT_BORROWED) != 0;
}

static const MsSymbol *decl_symbol(const MsCheckProgram *p, uint32_t mod, MsNode node) {
  if (p->decl_symbols == NULL || mod >= p->decl_modules_len) return NULL;
  const uint32_t base = p->decl_base[mod];
  if (node >= p->decl_base[mod + 1] - base) return NULL;
  const MsSymbolId sid = p->decl_symbols[base + node];
  return sid != 0 && sid < p->symbols.len ? &p->symbols.ptr[sid] : NULL;
}

const MsFunc *ms_own_find_func(const MsCheckProgram *p, const MsRef *ref) {
  const MsMethodEntry *e = ms_check_method_at(p, ref->decl.module, ref->decl.node);
  if (e != NULL) return &e->source->func;
  const MsSymbol *sym = decl_symbol(p, ref->decl.module, ref->decl.node);
  if (sym != NULL && sym->module == ref->decl.module && sym->decl != NULL && sym->decl->kind == MS_D_FN && sym->decl->id == ref->decl.node) {
    return &sym->decl->u.fn;
  }
  if (ref->decl.module >= p->modules.len) return NULL;
  const MsMethod *iface = find_iface_method(p, ref);
  if (iface != NULL) return &iface->func;
  const MsModule *tree = p->modules.ptr[ref->decl.module].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) if (tree->decls[i]->kind == MS_D_FN && tree->decls[i]->id == ref->decl.node) return &tree->decls[i]->u.fn;
  return NULL;
}

MsNativeGet ms_own_native_get(const MsCheckProgram *p, const MsFacts *facts, const MsExpr *call) {
  const MsExpr *callee = call->kind == MS_E_CALL ? call->u.call.callee : NULL;
  if (callee == NULL || ms_facts_call(facts, call->id) == NULL || callee->kind != MS_E_MEMBER ||
      !ms_span_is_text(ms_names_span(p->names, callee->u.member.name), "get")) return MS_NATIVE_GET_NONE;
  const MsTy held = own_read_type(facts, callee->u.member.left);
  if (held == MS_TY_NONE) return MS_NATIVE_GET_NONE;
  if (call->u.call.args.len == 1) {
    return ms_ty_is(&p->types, held, MS_BUILTIN_Map) ? MS_NATIVE_GET_MAP : ms_ty_is(&p->types, held, MS_BUILTIN_List) ? MS_NATIVE_GET_LIST : MS_NATIVE_GET_NONE;
  }
  return call->u.call.args.len == 0 && ms_own_is_wrap_ty(p, held) ? MS_NATIVE_GET_PAYLOAD : MS_NATIVE_GET_NONE;
}

bool ms_own_declared_ref_result(const MsCheckProgram *p, const MsRef *callee) {
  const MsFunc *d = ms_own_find_func(p, callee);
  return d != NULL && d->result != NULL && d->result->is_ref;
}
bool ms_own_declared_view_result(const MsCheckProgram *p, const MsRef *callee) {
  const MsFunc *d = ms_own_find_func(p, callee);
  return d != NULL && has_ref(d->result);
}
bool ms_own_written_ok_is_ref(const MsCheckProgram *p, const MsTypeRef *res) {
  if (res == NULL || res->kind != MS_TYPE_NAMED || res->args.len < 1) return false;
  const MsTypeRef *ok = res->args.ptr[0];
  while (!ok->is_ref && ok->args.len == 1 && ms_own_type_named(p, ok, "Nullable")) ok = ok->args.ptr[0];
  return ok->is_ref;
}

/* ---- bindings, AST, diagnostic & callable helpers ---- */

typedef struct CaptureScan { const MsFacts *facts; MsBindIdList seen, used; } CaptureScan;
static void note_pattern_id(void *ctx, const MsPattern *p) { ms_bind_id_list_push(&((CaptureScan *)ctx)->seen, p->id); }
static void scan_capture_stmt(void *ctx, const MsStmt *s) {
  CaptureScan *scan = ctx;
  ms_bind_id_list_push(&scan->seen, s->id);
  if (s->kind == MS_S_BIND) ms_walk_pattern(s->u.bind.pattern, note_pattern_id, scan);
  else if (s->kind == MS_S_IF && s->u.branch.binding != NULL) ms_walk_pattern(s->u.branch.binding, note_pattern_id, scan);
}
static void scan_capture_expr(void *ctx, const MsExpr *e) {
  CaptureScan *scan = ctx;
  ms_bind_id_list_push(&scan->seen, e->id);
  uint32_t b = 0;
  if (e->kind == MS_E_LAMBDA) { for (uint32_t i = 0; i < e->u.lambda.params.len; i++) ms_bind_id_list_push(&scan->seen, e->u.lambda.params.ptr[i]->id); }
  else if (e->kind == MS_E_MATCH) {
    for (uint32_t i = 0; i < e->u.match.arms.len; i++)
      for (uint32_t at = 0; at < e->u.match.arms.ptr[i]->bindings.len; at++) ms_bind_id_list_push(&scan->seen, e->u.match.arms.ptr[i]->bindings.ptr[at].id);
  } else if (e->kind == MS_E_NAME && ms_bind_of(scan->facts, e->id, &b)) ms_bind_id_list_push(&scan->used, b);
}

MsBindIdList ms_bind_captures(const MsFacts *facts, const MsExpr *lambda) {
  CaptureScan scan = {.facts = facts};
  ms_walk_expr(&(MsVisitor){.ctx = &scan, .stmt = scan_capture_stmt, .expr = scan_capture_expr}, lambda);
  MsBindIdList caps = {0};
  for (size_t i = 0; i < scan.used.len; i++) {
    const uint32_t b = scan.used.ptr[i];
    if (!ms_bind_id_list_contains(&scan.seen, b) && !ms_bind_id_list_contains(&caps, b)) ms_bind_id_list_push(&caps, b);
  }
  ms_bind_id_list_free(&scan.used); ms_bind_id_list_free(&scan.seen);
  return caps;
}

bool ms_bind_is_constructor(const MsFacts *facts, const MsExpr *call) {
  const MsExpr *c = call->u.call.callee;
  if (c->kind == MS_E_APPLY && c->u.apply.types.len != 0) c = c->u.apply.left;
  const MsRef *ref = ms_facts_ref(facts, c->id);
  return ref != NULL && (ref->kind == MS_REF_TYPE || ref->kind == MS_REF_CASE);
}

bool ms_own_is_method_value(const MsFacts *facts, const MsExpr *expr) {
  const MsExpr *in = ms_own_unwrap_callable(expr);
  const MsRef *ref = in != NULL && in->kind == MS_E_MEMBER ? ms_facts_ref(facts, in->id) : NULL;
  return ref != NULL && (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE || ref->kind == MS_REF_OPERATION);
}

bool ms_own_method_mutates(const MsCheckProgram *p, const MsFacts *facts, const MsExpr *expr, bool include_consuming) {
  const MsExpr *in = ms_own_unwrap_callable(expr);
  const MsRef *ref = in != NULL && in->kind == MS_E_MEMBER ? ms_facts_ref(facts, in->id) : NULL;
  if (ref == NULL) return false;
  const MsMethod *m = (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE || ref->kind == MS_REF_OPERATION) ? find_method(p, ref) : NULL;
  return m != NULL && (m->mutating || (include_consuming && m->consuming));
}

bool ms_own_fresh_value(const MsFacts *facts, const MsExpr *v) {
  v = ms_own_strip_try(v);
  if (v->kind == MS_E_MATCH) {
    bool yields = false;
    for (uint32_t i = 0; i < v->u.match.arms.len; i++) {
      if (v->u.match.arms.ptr[i]->value == NULL) continue;
      if (!ms_own_fresh_value(facts, v->u.match.arms.ptr[i]->value)) return false;
      yields = true;
    }
    return yields;
  }
  if (v->kind == MS_E_NAME) {
    const MsRef *ref = ms_facts_ref(facts, v->id);
    return ref == NULL || ref->kind == MS_REF_NONE || ref->kind == MS_REF_CASE;
  }
  return v->kind == MS_E_CALL || v->kind == MS_E_LIST || v->kind == MS_E_MAP || v->kind == MS_E_TEXT;
}

void ms_own_expr_text(MsStrBuild *out, const MsNames *names, const MsExpr *e) {
  MsExpr *left = NULL, *idx = NULL;
  if (e->kind == MS_E_NAME) ms_strbuild_append(out, ms_names_span(names, e->u.sym));
  else if (e->kind == MS_E_MEMBER) { ms_own_expr_text(out, names, e->u.member.left); ms_strbuild_append_text(out, "."); ms_strbuild_append(out, ms_names_span(names, e->u.member.name)); }
  else if (e->kind == MS_E_CALL) { ms_own_expr_text(out, names, e->u.call.callee); ms_strbuild_append_text(out, "(..)"); }
  else if (ms_expr_index(e, &left, &idx)) { ms_own_expr_text(out, names, left); ms_strbuild_append_text(out, "[..]"); }
  else ms_strbuild_append_text(out, "this value");
}

static bool own_fmt_ext(MsStrBuild *out, const MsCheckProgram *p, char verb, va_list *ap) {
  if (verb != 'E') return false;
  ms_own_expr_text(out, p->names, va_arg(*ap, const MsExpr *));
  return true;
}
void ms_own_appendf_(const MsCheckProgram *p, MsStrBuild *out, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); ms_check_appendf_va(p, out, own_fmt_ext, fmt, &ap); va_end(ap);
}
void ms_own_reportf_(MsCheckProgram *p, uint32_t mod, MsPos pos, MsCode code, const char *fmt, ...) {
  MsStrBuild text = ms_strbuild_new();
  va_list ap; va_start(ap, fmt); ms_check_appendf_va(p, &text, own_fmt_ext, fmt, &ap); va_end(ap);
  ms_check_report(p, mod, pos, code, ms_strbuild_finish(&text));
}

const MsExpr *ms_own_place_root(const MsExpr *e, bool *indexed) {
  MsExpr *left = NULL, *idx = NULL;
  while (e != NULL) {
    if (e->kind == MS_E_MEMBER) e = e->u.member.left;
    else if (ms_expr_index(e, &left, &idx)) { if (indexed != NULL) *indexed = true; e = left; }
    else break;
  }
  return e;
}

const MsExpr *ms_own_expr_root(const MsExpr *e, bool unwrap_try) {
  for (;;) {
    e = ms_own_place_root(e, NULL);
    if (e != NULL && (e->kind == MS_E_PROBE || (unwrap_try && ms_own_is_try(e)))) e = e->u.bin.left;
    else return e;
  }
}

const MsExpr *ms_own_call_arg_expr(const MsExpr *call, const MsCallArg *arg, bool *is_receiver) {
  if (is_receiver != NULL) *is_receiver = false;
  if (arg->source != MS_ARG_WRITTEN) return NULL;
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind == MS_E_MEMBER && arg->node.node == callee->u.member.left->id) {
    if (is_receiver != NULL) *is_receiver = true;
    return callee->u.member.left;
  }
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    if (call->u.call.args.ptr[at].value->id == arg->node.node) return call->u.call.args.ptr[at].value;
  }
  return NULL;
}

const MsCallArg *ms_own_call_arg_for(const MsCall *fact, const MsExpr *value, uint32_t *index) {
  for (uint32_t at = 0; at < fact->arg_count; at++) {
    if (fact->args[at].source == MS_ARG_WRITTEN && fact->args[at].node.node == value->id) {
      if (index != NULL) *index = at;
      return &fact->args[at];
    }
  }
  return NULL;
}

uint64_t ms_own_moving_mask(const MsFacts *facts, MsParams params, bool consuming) {
  uint64_t moving = consuming ? UINT64_C(1) : 0;
  for (uint32_t at = 0; at < params.len; at++) {
    uint32_t local = 0;
    if (params.ptr[at]->moving && ms_own_is_param(facts, params.ptr[at]->id, &local) && local < 64) moving |= UINT64_C(1) << local;
  }
  return moving;
}

bool ms_own_decl_callables(const MsDecl *d, unsigned flags, MsOwnCallableFn fn, void *ctx) {
  const bool def = (flags & MS_OWN_CALL_DEFERRED) != 0;
  switch ((MsDeclKind)d->kind) {
  case MS_D_FN:
    if (def || !d->u.fn.deferred) fn(ctx, &(MsOwnCallable){.decl = d, .func = &d->u.fn, .node = d->id, .params = d->u.fn.params, .body = d->u.fn.body});
    return true;
  case MS_D_IMPL: case MS_D_INTERFACE: {
    MsMethod *const *ptr = d->kind == MS_D_IMPL ? d->u.impl.methods.ptr : d->u.iface.methods.ptr;
    const uint32_t len = d->kind == MS_D_IMPL ? d->u.impl.methods.len : d->u.iface.methods.len;
    for (uint32_t i = 0; i < len; i++) {
      const MsMethod *m = ptr[i];
      if ((d->kind == MS_D_IMPL || ms_func_has_body(&m->func)) && (def || !m->func.deferred)) {
        fn(ctx, &(MsOwnCallable){.decl = d, .func = &m->func, .method = m, .node = m->id, .params = m->func.params, .body = m->func.body, .consuming = m->consuming});
      }
    }
    return true;
  }
  case MS_D_TEST:
    if ((flags & MS_OWN_CALL_TESTS) != 0) { fn(ctx, &(MsOwnCallable){.decl = d, .node = d->id, .body = d->u.test.body}); return true; }
    return false;
  case MS_D_CONST: case MS_D_TYPE: case MS_D_ENUM: case MS_D_ALIAS: return false;
  }
  return false;
}

void ms_own_module_callables(const MsModule *tree, unsigned flags, MsOwnCallableFn fn, void *ctx) {
  for (uint32_t i = 0; i < tree->ndecls; i++) (void)ms_own_decl_callables(tree->decls[i], flags, fn, ctx);
}

void ms_own_walk_module(const MsModule *tree, unsigned flags, MsOwnCallableFn on_call, const MsVisitor *on_decl, void *ctx) {
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (!ms_own_decl_callables(tree->decls[i], flags, on_call, ctx) && on_decl != NULL) ms_walk_decl(on_decl, tree->decls[i]);
  }
}

static bool own_literal_index(const MsNames *names, const MsExpr *idx, uint64_t *val) {
  if (idx->kind != MS_E_NUMBER) return false;
  const MsSpan text = ms_names_span(names, idx->u.sym);
  unsigned base = 10; size_t at = 0;
  if (text.len > 2 && text.ptr[0] == '0' && (text.ptr[1] == 'x' || text.ptr[1] == 'b')) { base = text.ptr[1] == 'x' ? 16 : 2; at = 2; }
  uint64_t num = 0;
  for (; at < text.len; at++) {
    const char c = (char)text.ptr[at];
    if (c == '_') continue;
    const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (d < 0 || (unsigned)d >= base || num > (UINT64_MAX - (uint64_t)d) / base) return false;
    num = num * base + (uint64_t)d;
  }
  *val = num;
  return true;
}

bool ms_own_place_of(const MsFacts *facts, const MsNames *names, const MsExpr *expr, bool track_indices, MsOwnPlace *out) {
  *out = (MsOwnPlace){0};
  while (expr != NULL) {
    MsExpr *left = NULL, *index = NULL;
    if (expr->kind == MS_E_MEMBER) {
      if (out->count < MS_COUNT_OF(out->steps)) out->steps[out->count++] = (MsOwnStep){.kind = MS_STEP_FIELD, .name = expr->u.member.name};
      else out->overflow = true;
      expr = expr->u.member.left;
    } else if (ms_expr_index(expr, &left, &index)) {
      if (track_indices) {
        uint64_t val = 0;
        const MsOwnStep s = own_literal_index(names, index, &val) ? (MsOwnStep){.kind = MS_STEP_INDEX, .index = val} : (MsOwnStep){.kind = MS_STEP_ELEMENT};
        if (out->count < MS_COUNT_OF(out->steps)) out->steps[out->count++] = s;
        else out->overflow = true;
      }
      expr = left;
    } else break;
  }
  for (uint8_t i = 0; i < out->count / 2; i++) {
    const MsOwnStep tmp = out->steps[i]; out->steps[i] = out->steps[out->count - 1 - i]; out->steps[out->count - 1 - i] = tmp;
  }
  return ms_own_is_name(expr) && ms_bind_of(facts, expr->id, &out->root);
}

bool ms_own_places_overlap(const MsOwnPlace *a, const MsOwnPlace *b) {
  if (a->root != b->root) return false;
  if (a->overflow || b->overflow) return true;
  const uint8_t shared = a->count < b->count ? a->count : b->count;
  for (uint8_t i = 0; i < shared; i++) {
    const MsOwnStep *sa = &a->steps[i], *sb = &b->steps[i];
    if (sa->kind == MS_STEP_INDEX && sb->kind == MS_STEP_INDEX) { if (sa->index != sb->index) return false; }
    else if (sa->kind == MS_STEP_FIELD && sb->kind == MS_STEP_FIELD) { if (sa->name != sb->name) return false; }
    else if (sa->kind == MS_STEP_FIELD || sb->kind == MS_STEP_FIELD) return false;
  }
  return true;
}

bool ms_own_takes_payload(const MsCheckProgram *p, const MsFacts *facts, const MsExpr *call) {
  const MsExpr *recv = ms_own_call_receiver(call);
  if (recv == NULL) return false;
  const MsTy held = ms_facts_type(facts, recv->id);
  return ms_own_is_wrap_ty(p, held) && ms_ty_arg_count(&p->types, held) != 0 && ms_facts_type(facts, call->id) == ms_ty_args(&p->types, held)[0];
}

void ms_own_note_if_var(MsCheckProgram *p, uint32_t mod, MsPos pos, const MsExpr *cond) {
  ms_own_reportf(p, mod, pos, MS_CHECK_TYPE,
                 "`if var` borrows an entry written as `place[key]?` or `map.get(key)`, but `%E` is not one; read the "
                 "payload by testing `if value != null { ... }`, then write the changed value back with `place[key] = value`", cond);
}

const MsMethodEntry *ms_own_close_method(MsCheckProgram *p, MsTy ty, MsName close_name) {
  MsMethodMatchList found = {0};
  ms_check_find_method(p, ty, close_name, &found);
  const MsMethodEntry *entry = NULL;
  for (size_t i = 0; entry == NULL && i < found.len; i++) {
    const MsMethodEntry *cand = found.ptr[i].entry;
    if (cand != NULL && cand->source->func.params.len == 0 && !cand->source->func.external) entry = cand;
  }
  ms_method_match_list_free(&found);
  return entry;
}

bool ms_own_writes_name(const MsTypeRef *t, MsName name) {
  if (t == NULL) return false;
  if (t->kind == MS_TYPE_FN) {
    for (uint32_t i = 0; i < t->params.len; i++) if (ms_own_writes_name(t->params.ptr[i]->ty, name)) return true;
    return ms_own_writes_name(t->result, name);
  }
  if (t->kind == MS_TYPE_ARRAY) return ms_own_writes_name(t->result, name);
  for (uint32_t i = 0; i < t->args.len; i++) if (ms_own_writes_name(t->args.ptr[i], name)) return true;
  return t->kind == MS_TYPE_NAMED && t->args.len == 0 && t->name == name;
}

/* ---- place results & stored-borrow traversal ---- */

static bool is_view_type(const MsCheckProgram *p, MsTy declared, const MsTypeRef *part) {
  if (ms_own_type_named(p, part, "String") || ms_own_type_named(p, part, "Bytes")) return true;
  if (declared == MS_TY_NONE || ms_ty_kind(&p->types, declared) != MS_TY_FUNCTION) return false;
  const MsTy res = ms_ty_result(&p->types, declared);
  return ms_ty_kind(&p->types, ms_ty_is(&p->types, res, MS_BUILTIN_Nullable) ? ms_ty_unwrap_nullable(&p->types, res) : res) == MS_TY_CONTRACT;
}

MsPlaceResult ms_own_written_place(const MsCheckProgram *p, MsTy declared, const MsTypeRef *res) {
  if (res == NULL) return MS_PLACE_NONE;
  if (res->is_ref) return is_view_type(p, declared, res) ? MS_PLACE_NONE : MS_PLACE_PART;
  return res->kind == MS_TYPE_NAMED && res->args.len == 1 && res->args.ptr[0]->is_ref && ms_own_type_named(p, res, "Nullable") &&
         !is_view_type(p, declared, res->args.ptr[0]) ? MS_PLACE_NULLABLE : MS_PLACE_NONE;
}

MsPlaceResult ms_own_place_result(const MsCheckProgram *p, uint32_t mod, uint32_t node, const MsFunc *fn) {
  if (fn == NULL || !ms_func_has_body(fn)) return MS_PLACE_NONE;
  const MsMethodEntry *m = ms_check_method_at(p, mod, node);
  const MsSymbol *sym = m == NULL ? decl_symbol(p, mod, node) : NULL;
  const MsTy declared = m != NULL ? m->ty : sym != NULL ? sym->ty : MS_TY_NONE;
  return ms_own_written_place(p, declared, fn->result);
}

MsPlaceResult ms_own_call_place(const MsCheckProgram *p, const MsFacts *facts, const MsExpr *call) {
  const MsCall *fact = call != NULL && call->kind == MS_E_CALL ? ms_facts_call(facts, call->id) : NULL;
  if (fact == NULL) return MS_PLACE_NONE;
  if (fact->callee.kind == MS_REF_OPERATION) {
    const MsMethod *op = find_method(p, &fact->callee);
    return op != NULL ? ms_own_written_place(p, fact->callee_ty, op->func.result) : MS_PLACE_NONE;
  }
  if (!ms_own_is_fn_or_method(fact->callee.kind) || fact->callee.decl.module >= p->modules.len) return MS_PLACE_NONE;
  return ms_own_place_result(p, fact->callee.decl.module, fact->callee.decl.node, ms_own_find_func(p, &fact->callee));
}

typedef struct WholeReturn { const MsFacts *facts; uint32_t ret, params, local, npay, pay_ret; bool same; MsName pay[8]; const MsExpr *recv; } WholeReturn;
static void note_payload_match(void *ctx, const MsExpr *e) {
  WholeReturn *c = ctx;
  const MsRef *ref = e->kind == MS_E_MATCH && e->u.match.scrutinee->kind == MS_E_NAME ? ms_facts_ref(c->facts, e->u.match.scrutinee->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_PARAM || ref->local != 0 || c->recv != NULL) return;
  c->recv = e->u.match.scrutinee;
  for (uint32_t i = 0; i < e->u.match.arms.len; i++)
    for (uint32_t b = 0; b < e->u.match.arms.ptr[i]->bindings.len && c->npay < 8; b++) c->pay[c->npay++] = e->u.match.arms.ptr[i]->bindings.ptr[b].name;
}
static void count_whole_return(void *ctx, const MsExpr *v) {
  WholeReturn *c = ctx;
  c->ret++;
  const MsRef *ref = v->kind == MS_E_NAME ? ms_facts_ref(c->facts, v->id) : NULL;
  if (ref != NULL && ref->kind == MS_REF_LOCAL) for (uint32_t i = 0; i < c->npay; i++) c->pay_ret += c->pay[i] == v->u.sym ? 1u : 0u;
  if (ref != NULL && ref->kind == MS_REF_PARAM) { c->same = c->params == 0 || c->local == ref->local; c->local = ref->local; c->params++; }
}
static void count_whole_returns(void *ctx, const MsStmt *s) { if (s->kind == MS_S_RETURN) ms_each_returned(s->u.expr, count_whole_return, ctx); }

static bool own_call_answers(const MsCheckProgram *p, const MsCall *call, bool *whole, bool *payload, uint32_t *local) {
  *whole = *payload = false;
  if (call == NULL || !ms_own_is_fn_or_method(call->callee.kind)) return false;
  const MsFunc *callee = ms_own_find_func(p, &call->callee);
  if (callee == NULL || callee->bodiless || callee->external) return false;
  WholeReturn c = {.facts = &p->modules.ptr[call->callee.decl.module].facts, .same = true};
  ms_walk_block(&(const MsVisitor){.ctx = &c, .stmt = count_whole_returns, .expr = note_payload_match}, callee->body);
  *whole = c.ret != 0 && c.ret == c.params && c.same;
  *payload = c.ret != 0 && c.ret == c.pay_ret && call->callee.kind == MS_REF_METHOD;
  *local = c.local;
  return *whole || *payload;
}

bool ms_own_call_takes_receiver(const MsCheckProgram *p, const MsFacts *facts, const MsExpr *call) {
  bool whole = false, payload = false; uint32_t local = 0;
  const MsExpr *recv = ms_own_call_receiver(call);
  if (!ms_own_is_name(recv)) return false;
  const MsRef *ref = ms_facts_ref(facts, recv->id);
  const bool dies = ms_facts_use(facts, recv->id) == MS_USE_MOVE || ms_own_is_last(facts, recv);
  return ref != NULL && (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM) && dies &&
         own_call_answers(p, ms_facts_call(facts, call->id), &whole, &payload, &local) && payload && !whole;
}

const MsExpr *ms_own_through_stored_borrow(const MsFacts *facts, const MsExpr *place, bool whole) {
  for (const MsExpr *at = place; at != NULL;) {
    if ((whole || at != place) &&
        (ms_facts_conversion_of(facts, at->id, MS_CONV_DEREF) != NULL ||
         ms_facts_conversion_of(facts, at->id, MS_CONV_SHARED_BORROW) != NULL))
      return at;
    MsExpr *left = NULL, *idx = NULL;
    if (at->kind == MS_E_MEMBER) at = at->u.member.left;
    else if (ms_expr_index(at, &left, &idx)) at = left;
    else break;
  }
  return NULL;
}

typedef struct LoopSpan { uint32_t from, to; bool strict, found; } LoopSpan;
static void span_reach(void *ctx, const MsExpr *e) {
  LoopSpan *s = ctx;
  const uint32_t off = s->strict ? e->end.offset : e->pos.offset;
  if (off > s->to) s->to = off;
}
static void span_reach_stmt(void *ctx, const MsStmt *st) {
  LoopSpan *s = ctx;
  if (!s->strict && st->pos.offset > s->to) s->to = st->pos.offset;
}
static void span_loop(void *ctx, const MsStmt *st) {
  LoopSpan *s = ctx;
  if (s->found || (st->kind != MS_S_FOR && st->kind != MS_S_WHILE)) return;
  if (s->strict ? st->pos.offset >= s->from : st->pos.offset > s->from) return;
  LoopSpan reach = {.strict = s->strict};
  if (s->strict) {
    const MsStmts b = st->kind == MS_S_WHILE ? st->u.loop.body : st->u.each.body;
    if (b.len == 0) return;
    ms_walk_block(&(MsVisitor){.ctx = &reach, .expr = span_reach}, b);
  } else {
    ms_walk_stmt(&(MsVisitor){.ctx = &reach, .stmt = span_reach_stmt, .expr = span_reach}, st);
  }
  s->found = s->strict ? reach.to > s->to : reach.to >= s->to;
}
bool ms_own_loop_holds(MsStmts body, uint32_t from, uint32_t to, bool strict) {
  LoopSpan s = {.from = from, .to = to, .strict = strict};
  ms_walk_block(&(MsVisitor){.ctx = &s, .stmt = span_loop}, body);
  return s.found;
}

const MsExpr *ms_own_c_read_pointer(const MsCheckProgram *p, const MsFacts *facts, const MsExpr *value) {
  const MsExpr *callee = value->kind == MS_E_CALL ? value->u.call.callee : NULL;
  if (callee == NULL || callee->kind != MS_E_MEMBER || !ms_own_is_name(callee->u.member.left) ||
      !ms_span_is_text(ms_names_span(p->names, callee->u.member.name), "read") ||
      ms_ty_kind(&p->types, ms_facts_type(facts, value->id)) != MS_TY_TYPE) return NULL;
  MsTy ptr = ms_facts_type(facts, callee->u.member.left->id);
  if (ms_ty_is(&p->types, ptr, MS_BUILTIN_Nullable)) ptr = ms_ty_args(&p->types, ptr)[0];
  return ms_ty_is(&p->types, ptr, MS_BUILTIN_Ptr) || ms_ty_is(&p->types, ptr, MS_BUILTIN_ConstPtr) ? callee->u.member.left : NULL;
}

bool ms_own_names_place(const MsCheckProgram *p, const MsFacts *facts, const MsExpr *value) {
  value = value != NULL ? ms_own_strip_try(value) : NULL;
  if (value == NULL) return false;
  MsExpr *left = NULL, *idx = NULL;
  if (value->kind == MS_E_NAME || value->kind == MS_E_MEMBER || ms_expr_index(value, &left, &idx)) return true;
  return value->kind == MS_E_CALL && ms_own_call_is_place(p, facts, value);
}
