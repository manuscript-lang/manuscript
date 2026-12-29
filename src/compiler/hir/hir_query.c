/* compiler/hir/hir_query.c: static ownership/place/closer/ref-result queries shared by HIR, lower, and tooling. */
#include "compiler/hir/hir_internal.h"
#include "base/alloc.h"
#include "compiler/check/methods.h"
#include "compiler/check/properties.h"
#include "compiler/syntax/walk.h"
#include <stdarg.h>
#include <string.h>

static bool type_ref_named(const MsCheckProgram *p, const MsTypeRef *t, const char *name) {
  return t != NULL && t->kind == MS_TYPE_NAMED && ms_span_is_text(ms_names_span(p->names, t->name), name);
}

bool hir_type_ref_has_ref(const MsTypeRef *t) {
  if (t == NULL) return false;
  if (t->is_ref) return true;
  for (uint32_t i = 0; t->kind == MS_TYPE_NAMED && i < t->args.len; i++) {
    if (hir_type_ref_has_ref(t->args.ptr[i])) return true;
  }
  return false;
}

static const MsSymbol *decl_symbol(const MsCheckProgram *p, uint32_t mod, MsNode node) {
  if (p->decl_symbols == NULL || mod >= p->decl_modules_len) return NULL;
  const uint32_t base = p->decl_base[mod];
  if (node >= p->decl_base[mod + 1] - base) return NULL;
  const MsSymbolId sid = p->decl_symbols[base + node];
  return sid != 0 && sid < p->symbols.len ? &p->symbols.ptr[sid] : NULL;
}

static const MsMethod *find_iface_method(const MsCheckProgram *p, const MsRef *ref) {
  if (ref->decl.module >= p->modules.len) return NULL;
  const MsModule *tree = p->modules.ptr[ref->decl.module].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    const MsDecl *d = tree->decls[i];
    if (d->kind != MS_D_INTERFACE) continue;
    if (ref->kind == MS_REF_OPERATION && d->id == ref->decl.node && ref->index < d->u.iface.methods.len) {
      return d->u.iface.methods.ptr[ref->index];
    }
    for (uint32_t at = 0; at < d->u.iface.methods.len; at++) {
      if (d->u.iface.methods.ptr[at]->id == ref->decl.node) return d->u.iface.methods.ptr[at];
    }
  }
  return NULL;
}

const MsFunc *hir_find_func(const MsCheckProgram *p, const MsRef *ref) {
  const MsMethodEntry *e = ms_check_method_at(p, ref->decl.module, ref->decl.node);
  if (e != NULL) return &e->source->func;
  const MsSymbol *sym = decl_symbol(p, ref->decl.module, ref->decl.node);
  if (sym != NULL && sym->module == ref->decl.module && sym->decl != NULL && sym->decl->kind == MS_D_FN &&
      sym->decl->id == ref->decl.node) {
    return &sym->decl->u.fn;
  }
  if (ref->decl.module >= p->modules.len) return NULL;
  const MsMethod *iface = find_iface_method(p, ref);
  if (iface != NULL) return &iface->func;
  const MsModule *tree = p->modules.ptr[ref->decl.module].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (tree->decls[i]->kind == MS_D_FN && tree->decls[i]->id == ref->decl.node) return &tree->decls[i]->u.fn;
  }
  return NULL;
}

bool hir_closer_of(MsCheckProgram *p, MsTy ty, MsCloser *out) {
  if (ty == MS_TY_NONE) return false;
  if (ms_ty_kind(&p->types, ty) == MS_TY_CONTRACT) {
    *out = (MsCloser){.flags = MS_CLOSER_CONSUMES};
    return ms_check_closeable(p, ty);
  }
  if (!ms_check_closeable(p, ty)) {
    *out = (MsCloser){.flags = MS_CLOSER_PARTS | MS_CLOSER_CONSUMES};
    return ms_check_holds_resource(p, ty);
  }
  MsMethodMatchList found = {0};
  ms_check_find_method(p, ty, ms_names_intern(p->names, ms_span_of_text("close")), &found);
  const MsMethodEntry *e = NULL;
  for (size_t i = 0; e == NULL && i < found.len; i++) {
    const MsMethodEntry *cand = found.ptr[i].entry;
    if (cand != NULL && cand->source->func.params.len == 0 && !cand->source->func.external) e = cand;
  }
  ms_method_match_list_free(&found);
  if (e == NULL) return false;
  *out = (MsCloser){.method = {e->module, e->source->id},
                    .flags = (uint16_t)((e->source->consuming ? MS_CLOSER_CONSUMES : 0) |
                                        (e->source->mutating ? MS_CLOSER_WRITES_BACK : 0))};
  return true;
}

uint64_t hir_result_borrow_mask(const MsCheckProgram *p, uint32_t mod, MsNode node) {
  if (mod >= p->modules.len) return 0;
  const MsFacts *f = &p->modules.ptr[mod].facts;
  return f->result_borrows != NULL && node < f->node_count ? f->result_borrows[node] : 0;
}

bool hir_result_is_borrowed(const MsCheckProgram *p, uint32_t mod, MsNode node) {
  return (hir_result_borrow_mask(p, mod, node) & HIR_RESULT_BORROWED) != 0;
}

bool hir_declared_ref_result(const MsCheckProgram *p, const MsRef *callee) {
  const MsFunc *d = hir_find_func(p, callee);
  return d != NULL && d->result != NULL && d->result->is_ref;
}

bool hir_declared_view_result(const MsCheckProgram *p, const MsRef *callee) {
  const MsFunc *d = hir_find_func(p, callee);
  return d != NULL && hir_type_ref_has_ref(d->result);
}

bool hir_written_ok_is_ref(const MsCheckProgram *p, const MsTypeRef *res) {
  if (res == NULL || res->kind != MS_TYPE_NAMED || res->args.len < 1) return false;
  const MsTypeRef *ok = res->args.ptr[0];
  while (!ok->is_ref && ok->args.len == 1 && type_ref_named(p, ok, "Nullable")) ok = ok->args.ptr[0];
  return ok->is_ref;
}

HirNativeGet hir_native_get(const MsCheckProgram *p, const MsFacts *facts, const MsExpr *call) {
  const MsExpr *callee = call->kind == MS_E_CALL ? call->u.call.callee : NULL;
  if (callee == NULL || ms_facts_call(facts, call->id) == NULL || callee->kind != MS_E_MEMBER ||
      !ms_span_is_text(ms_names_span(p->names, callee->u.member.name), "get")) {
    return HIR_NATIVE_GET_NONE;
  }
  const MsConversion *conv = ms_facts_conversion(facts, callee->u.member.left->id);
  const MsTy held = conv != NULL && conv->kind == MS_CONV_NARROW ? conv->to : ms_facts_type(facts, callee->u.member.left->id);
  if (held == MS_TY_NONE) return HIR_NATIVE_GET_NONE;
  if (call->u.call.args.len == 1) {
    return ms_ty_is(&p->types, held, MS_BUILTIN_Map)    ? HIR_NATIVE_GET_MAP
           : ms_ty_is(&p->types, held, MS_BUILTIN_List) ? HIR_NATIVE_GET_LIST
                                                        : HIR_NATIVE_GET_NONE;
  }
  const bool wrap = ms_ty_is(&p->types, held, MS_BUILTIN_Result) || ms_ty_is(&p->types, held, MS_BUILTIN_Nullable);
  return call->u.call.args.len == 0 && wrap ? HIR_NATIVE_GET_PAYLOAD : HIR_NATIVE_GET_NONE;
}

static bool is_view_type(const MsCheckProgram *p, MsTy declared, const MsTypeRef *part) {
  if (type_ref_named(p, part, "String") || type_ref_named(p, part, "Bytes")) return true;
  if (declared == MS_TY_NONE || ms_ty_kind(&p->types, declared) != MS_TY_FUNCTION) return false;
  const MsTy res = ms_ty_result(&p->types, declared);
  const MsTy inner = ms_ty_is(&p->types, res, MS_BUILTIN_Nullable) ? ms_ty_unwrap_nullable(&p->types, res) : res;
  return ms_ty_kind(&p->types, inner) == MS_TY_CONTRACT;
}

HirPlaceResult hir_written_place(const MsCheckProgram *p, MsTy declared, const MsTypeRef *res) {
  if (res == NULL) return HIR_PLACE_NONE;
  if (res->is_ref) return is_view_type(p, declared, res) ? HIR_PLACE_NONE : HIR_PLACE_PART;
  return res->kind == MS_TYPE_NAMED && res->args.len == 1 && res->args.ptr[0]->is_ref &&
                 type_ref_named(p, res, "Nullable") && !is_view_type(p, declared, res->args.ptr[0])
             ? HIR_PLACE_NULLABLE
             : HIR_PLACE_NONE;
}

static bool stmts_return_non_place(const MsFacts *f, MsStmts stmts);
static bool expr_returns_non_place(const MsFacts *f, const MsExpr *e) {
  if (e == NULL) return false;
  if (e->kind == MS_E_MATCH) {
    for (size_t i = 0; i < e->u.match.arms.len; i++)
      if (expr_returns_non_place(f, e->u.match.arms.ptr[i]->value) || stmts_return_non_place(f, e->u.match.arms.ptr[i]->body)) return true;
    return false;
  }
  if (e->kind == MS_E_UNARY) return expr_returns_non_place(f, e->u.bin.left);
  if (e->kind == MS_E_NAME || e->kind == MS_E_MEMBER) {
    const MsRef *r = ms_facts_ref(f, e->id);
    if (r != NULL && r->kind == MS_REF_CONSTANT) return true;
  }
  return e->kind == MS_E_NUMBER || e->kind == MS_E_BOOL || e->kind == MS_E_TEXT || e->kind == MS_E_LIST || e->kind == MS_E_MAP;
}
static bool stmts_return_non_place(const MsFacts *f, MsStmts stmts) {
  for (size_t i = 0; i < stmts.len; i++) {
    const MsStmt *s = stmts.ptr[i];
    if (s->kind == MS_S_RETURN && expr_returns_non_place(f, s->u.expr)) return true;
    if (s->kind == MS_S_IF && (stmts_return_non_place(f, s->u.branch.body) || stmts_return_non_place(f, s->u.branch.else_body))) return true;
    if ((s->kind == MS_S_WHILE && stmts_return_non_place(f, s->u.loop.body)) || (s->kind == MS_S_FOR && stmts_return_non_place(f, s->u.each.body))) return true;
    if (s->kind == MS_S_CALL && s->u.expr != NULL && s->u.expr->kind == MS_E_MATCH && expr_returns_non_place(f, s->u.expr)) return true;
  }
  return false;
}

HirPlaceResult hir_place_result(const MsCheckProgram *p, uint32_t mod, uint32_t node, const MsFunc *fn) {
  if (fn == NULL || !ms_func_has_body(fn)) return HIR_PLACE_NONE;
  if (mod < p->modules.len && stmts_return_non_place(&p->modules.ptr[mod].facts, fn->body)) return HIR_PLACE_NONE;
  const MsMethodEntry *m = ms_check_method_at(p, mod, node);
  const MsSymbol *sym = m == NULL ? decl_symbol(p, mod, node) : NULL;
  const MsTy declared = m != NULL ? m->ty : sym != NULL ? sym->ty : MS_TY_NONE;
  return hir_written_place(p, declared, fn->result);
}

HirPlaceResult hir_call_place(const MsCheckProgram *p, const MsFacts *facts, const MsExpr *call) {
  const MsCall *fact = call != NULL && call->kind == MS_E_CALL ? ms_facts_call(facts, call->id) : NULL;
  if (fact == NULL) return HIR_PLACE_NONE;
  if (fact->callee.kind == MS_REF_OPERATION) {
    const MsMethodEntry *e = ms_check_method_at(p, fact->callee.decl.module, fact->callee.decl.node);
    const MsMethod *op = e != NULL ? e->source : find_iface_method(p, &fact->callee);
    return op != NULL ? hir_written_place(p, fact->callee_ty, op->func.result) : HIR_PLACE_NONE;
  }
  if ((fact->callee.kind != MS_REF_FUNCTION && fact->callee.kind != MS_REF_METHOD) ||
      fact->callee.decl.module >= p->modules.len) {
    return HIR_PLACE_NONE;
  }
  return hir_place_result(p, fact->callee.decl.module, fact->callee.decl.node, hir_find_func(p, &fact->callee));
}

uint8_t hir_call_arg_mode(const MsCheckProgram *prog, const MsFacts *facts, const MsCall *call, MsNode node) {
  if (call == NULL) return HIR_COPY;
  if (ms_facts_conversion_of(facts, node, MS_CONV_REF) != NULL) {
    return HIR_BORROW;
  }
  const MsTy cty = call->callee_ty;
  const bool fn_ty = cty != MS_TY_NONE && ms_ty_kind(&prog->types, cty) == MS_TY_FUNCTION;
  const MsDecl *ctor_decl = NULL;
  if (call->constructor && fn_ty) {
    const MsTy res_ty = ms_ty_result(&prog->types, cty);
    if ((ms_ty_is(&prog->types, res_ty, MS_BUILTIN_Bytes) && call->arg_count == 0) ||
        (ms_ty_is(&prog->types, res_ty, MS_BUILTIN_Set) && ms_ty_param_count(&prog->types, cty) == 1 &&
         ms_ty_is(&prog->types, ms_ty_params(&prog->types, cty)[0].ty, MS_BUILTIN_List))) {
      return HIR_BORROW;
    }
    const MsDef *def = ms_check_def_of(prog, res_ty);
    if (def != NULL && def->symbol < prog->symbols.len) ctor_decl = prog->symbols.ptr[def->symbol].decl;
  }
  for (uint32_t i = 0; i < call->arg_count; i++) {
    const MsCallArg *a = &call->args[i];
    if (a->source == MS_ARG_WRITTEN && a->node.node == node) {
      if (fn_ty && i < ms_ty_param_count(&prog->types, cty) &&
          ms_ty_is(&prog->types, ms_ty_params(&prog->types, cty)[i].ty, MS_BUILTIN_Ref)) {
        return HIR_BORROW;
      }
      if (ctor_decl != NULL && ctor_decl->kind == MS_D_TYPE && i < ctor_decl->u.type.fields.len) {
        const MsParam *fp = ctor_decl->u.type.fields.ptr[i];
        if (fp->borrowing || (fp->ty != NULL && fp->ty->is_ref)) return HIR_BORROW;
      }
      return (call->constructor || (a->flags & MS_PARAM_MOVE) != 0 || ms_facts_use(facts, node) == MS_USE_MOVE)
                 ? HIR_MOVE : HIR_BORROW;
    }
  }
  return call->constructor ? HIR_MOVE : HIR_BORROW;
}

uint64_t hir_declared_hold_mask(const MsCheckProgram *prog, const HirFunc *fn, bool *has_hold_param,
                                bool *has_ref_result, bool *ret_wrapped, bool *ret_place) {
  *has_hold_param = false;
  *has_ref_result = false;
  *ret_wrapped = false;
  if (ret_place != NULL) *ret_place = false;
  if (fn->module >= prog->modules.len) return 0;
  if (fn->is_lambda) {
    const MsTy fty = ms_facts_type(&prog->modules.ptr[fn->module].facts, fn->node);
    if (fty == MS_TY_NONE || ms_ty_kind(&prog->types, fty) != MS_TY_FUNCTION) return 0;
    uint64_t mask = 0;
    const size_t pc = ms_ty_param_count(&prog->types, fty);
    const MsTyParam *ps = ms_ty_params(&prog->types, fty);
    for (size_t i = 0; i < pc && i < 60; i++) {
      if ((ps[i].flags & MS_PARAM_HOLD) != 0) { *has_hold_param = true; mask |= UINT64_C(1) << i; }
    }
    if (fn->lambda_result != NULL && !fn->lambda_result->is_ref) *ret_wrapped = true;
    if (ms_ty_result_ref(&prog->types, fty) || hir_type_ref_has_ref(fn->lambda_result)) *has_ref_result = true;
    return mask;
  }
  const MsMethodEntry *m = ms_check_method_at(prog, fn->module, fn->node);
  const MsMethod *me = m != NULL ? m->source : NULL;
  const MsFunc *f = me != NULL ? &me->func : NULL;
  if (f == NULL) {
    const MsSymbol *sym = decl_symbol(prog, fn->module, fn->node);
    if (sym != NULL && sym->module == fn->module && sym->decl != NULL && sym->decl->kind == MS_D_FN &&
        sym->decl->id == fn->node) {
      f = &sym->decl->u.fn;
    } else {
      const MsRef ref = {.kind = MS_REF_FUNCTION, .decl = {fn->module, fn->node}};
      me = find_iface_method(prog, &ref);
      f = me != NULL ? &me->func : hir_find_func(prog, &ref);
    }
  }
  if (f == NULL) return 0;
  uint64_t mask = 0;
  if (me != NULL && me->holding) { mask |= UINT64_C(1); *has_hold_param = true; }
  for (uint32_t i = 0; i < f->params.len; i++) {
    if (f->params.ptr[i]->holding) {
      const uint32_t at = i + (me != NULL ? 1u : 0u);
      *has_hold_param = true;
      if (at < 60) mask |= UINT64_C(1) << at;
    }
  }
  if (f->result != NULL && !f->result->is_ref) *ret_wrapped = true;
  if (ret_place != NULL) *ret_place = hir_place_result(prog, fn->module, fn->node, f) != HIR_PLACE_NONE;
  if (hir_type_ref_has_ref(f->result)) {
    *has_ref_result = true;
    if (me != NULL && mask == 0) mask |= UINT64_C(1);
  }
  return mask;
}

bool hir_is_look_or_ref(const MsCheckProgram *prog, MsTy ty) {
  if (ty == MS_TY_NONE) return false;
  if (ms_ty_is(&prog->types, ty, MS_BUILTIN_Ref) || ms_ty_kind(&prog->types, ty) == MS_TY_CONTRACT ||
      ms_check_look_record((MsCheckProgram *)(uintptr_t)prog, ty)) {
    return true;
  }
  for (size_t i = 0; i < ms_ty_arg_count(&prog->types, ty); i++) {
    if (hir_is_look_or_ref(prog, ms_ty_args(&prog->types, ty)[i])) return true;
  }
  return false;
}

bool hir_is_copy_ty(MsCheckProgram *prog, MsTy ty) {
  if (ty == MS_TY_NONE) return true;
  const MsBuiltin bi = ms_ty_builtin(&prog->types, ty);
  if (ms_builtin_is_meta_comptime(bi)) return true;
  if (ms_builtin_is_meta_partial(bi)) return false;
  if (hir_is_look_or_ref(prog, ty)) return false;
  if (ms_ty_kind(&prog->types, ty) == MS_TY_NATIVE && !ms_check_holds_resource(prog, ty)) return true;
  return !hir_ty_needs_clone(prog, ty);
}

void hir_reportf(MsCheckProgram *prog, uint32_t mod, MsPos pos, MsCode code, const char *fmt, ...) {
  MsStrBuild text = ms_strbuild_new();
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(prog, &text, NULL, fmt, &ap);
  va_end(ap);
  ms_check_report(prog, mod, pos, code, ms_strbuild_finish(&text));
}

bool hir_var_is_view_only(const HirFunc *fn, HirLocal dr, const uint8_t *borrowed) {
  const size_t np = fn->places.len;
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && s.dst < np && fn->places.ptr[s.dst].root == dr &&
          fn->places.ptr[s.dst].proj_len == 0 &&
          (s.rvalue.kind != HRV_USE || s.rvalue.a.place >= np || (borrowed[fn->places.ptr[s.rvalue.a.place].root] & 1u) == 0)) {
        return false;
      }
    }
  }
  return true;
}

bool hir_local_has_inner_drop(const HirFunc *fn, HirLocal loc) {
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    if (bb->term.kind == HT_RETURN) continue;
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_DROP && s.dst < fn->places.len && fn->places.ptr[s.dst].root == loc) return true;
    }
  }
  return false;
}

void hir_add_op_live(const HirFunc *fn, HirOperand op, const uint32_t *slot, uint64_t *bits) {
  if (op.place != HIR_NO_PLACE && op.place < fn->places.len) {
    const uint32_t k = slot[fn->places.ptr[op.place].root];
    if (k != UINT32_MAX) bits[k / 64] |= UINT64_C(1) << (k % 64);
  }
}

static bool is_alias_init(HirRvalue rv) {
  return rv.kind == HRV_ADDR_OF || (rv.kind == HRV_USE && rv.flag);
}

void hir_live_assign_step(const HirProgram *hir, const HirFunc *fn, HirStmt s, const uint32_t *slot, uint64_t *cur) {
  if (s.dst < fn->places.len) {
    const HirPlace dp = fn->places.ptr[s.dst];
    const HirLocal dr = dp.root;
    const uint32_t k = slot[dr];
    if (dp.proj_len == 0) {
      if (k != UINT32_MAX) {
        if ((fn->locals.ptr[dr].flags & (HIR_LF_VAR | HIR_LF_ALIAS)) == (HIR_LF_VAR | HIR_LF_ALIAS) && !is_alias_init(s.rvalue)) {
          cur[k / 64] |= UINT64_C(1) << (k % 64);
        } else {
          cur[k / 64] &= ~(UINT64_C(1) << (k % 64));
        }
      }
    } else {
      if (k != UINT32_MAX && (fn->locals.ptr[dr].flags & (HIR_LF_ALIAS | HIR_LF_BY_REF)) != 0) {
        cur[k / 64] |= UINT64_C(1) << (k % 64);
      }
      for (uint32_t pi = 0; pi < dp.proj_len; pi++) {
        const HirProj p = fn->projs.ptr[dp.proj_at + pi];
        if (p.kind == HP_INDEX && p.idx < fn->locals.len) {
          const uint32_t ik = slot[p.idx];
          if (ik != UINT32_MAX) cur[ik / 64] |= UINT64_C(1) << (ik % 64);
        }
      }
    }
  }
  if (s.rvalue.kind == HRV_MAKE_CLOSURE && hir != NULL && s.rvalue.ref_id < hir->funcs.len) {
    const HirFunc *ch = &hir->funcs.ptr[s.rvalue.ref_id];
    for (size_t ci = 0; ci < ch->captures.len; ci++) {
      const HirLocal ol = ch->captures.ptr[ci].outer_local;
      if (ol < fn->locals.len && slot[ol] != UINT32_MAX) cur[slot[ol] / 64] |= UINT64_C(1) << (slot[ol] % 64);
    }
  }
  hir_add_op_live(fn, s.rvalue.a, slot, cur);
  hir_add_op_live(fn, s.rvalue.b, slot, cur);
  for (uint32_t k = 0; k < s.rvalue.nargs; k++) hir_add_op_live(fn, s.rvalue.args[k], slot, cur);
}

static void mark_op_upward(const HirFunc *fn, HirOperand op, uint32_t bi1, const uint32_t *killed, uint8_t *upward) {
  if (op.place != HIR_NO_PLACE && op.place < fn->places.len) {
    const HirLocal r = fn->places.ptr[op.place].root;
    if (killed[r] != bi1) upward[r] = 1;
  }
}

void hir_compute_liveness(MsArena *scratch, const HirProgram *hir, const HirFunc *fn, const uint8_t *extra_track, HirLiveSet *out) {
  const uint32_t nl = (uint32_t)fn->locals.len, nb = (uint32_t)fn->blocks.len, np = (uint32_t)fn->places.len;
  uint32_t *slot = MS_ARENA_NEW_ARRAY_UNINIT(scratch, uint32_t, nl + 1);
  uint8_t *upward = MS_ARENA_NEW_ARRAY(scratch, uint8_t, nl + 1);
  uint32_t *killed = MS_ARENA_NEW_ARRAY(scratch, uint32_t, nl + 1);
  for (uint32_t bi = 0; bi < nb; bi++) {
    const uint32_t bi1 = bi + 1;
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN) continue;
      if (s.rvalue.kind == HRV_MAKE_CLOSURE && hir != NULL && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *ch = &hir->funcs.ptr[s.rvalue.ref_id];
        for (size_t ci = 0; ci < ch->captures.len; ci++) {
          const HirLocal ol = ch->captures.ptr[ci].outer_local;
          if (ol < nl && killed[ol] != bi1) upward[ol] = 1;
        }
      }
      mark_op_upward(fn, s.rvalue.a, bi1, killed, upward);
      mark_op_upward(fn, s.rvalue.b, bi1, killed, upward);
      for (uint32_t k = 0; k < s.rvalue.nargs; k++) mark_op_upward(fn, s.rvalue.args[k], bi1, killed, upward);
      if (s.dst < np) {
        const HirPlace dp = fn->places.ptr[s.dst];
        const HirLocal dr = dp.root;
        if (dp.proj_len == 0) {
          if ((fn->locals.ptr[dr].flags & (HIR_LF_VAR | HIR_LF_ALIAS)) != (HIR_LF_VAR | HIR_LF_ALIAS) || is_alias_init(s.rvalue)) killed[dr] = bi1;
          else if (killed[dr] != bi1) upward[dr] = 1;
        } else {
          if ((fn->locals.ptr[dr].flags & (HIR_LF_ALIAS | HIR_LF_BY_REF)) != 0 && killed[dr] != bi1) upward[dr] = 1;
          for (uint32_t pi = 0; pi < dp.proj_len; pi++) {
            const HirProj p = fn->projs.ptr[dp.proj_at + pi];
            if (p.kind == HP_INDEX && p.idx < nl && killed[p.idx] != bi1) upward[p.idx] = 1;
          }
        }
      }
    }
    const HirTerm t = bb->term;
    mark_op_upward(fn, t.value, bi1, killed, upward);
    for (uint32_t k = 0; k < t.nargs; k++) mark_op_upward(fn, t.args[k], bi1, killed, upward);
  }
  uint32_t nslots = 0;
  for (uint32_t l = 0; l < nl; l++) {
    if (upward[l] || (extra_track != NULL && extra_track[l] != 0)) slot[l] = nslots++;
    else slot[l] = UINT32_MAX;
  }
  slot[nl] = UINT32_MAX;
  const uint32_t nw = (nslots + 63u) / 64u;
  out->slot = slot;
  out->nw = nw;
  out->nslots = nslots;
  if (nw == 0) {
    out->live_in = NULL;
    out->live_out = NULL;
    return;
  }
  uint64_t *live_in = MS_ARENA_NEW_ARRAY(scratch, uint64_t, (size_t)nb * nw), *live_out = MS_ARENA_NEW_ARRAY(scratch, uint64_t, (size_t)nb * nw);
  uint64_t *gen = MS_ARENA_NEW_ARRAY(scratch, uint64_t, (size_t)nb * nw), *pass = MS_ARENA_NEW_ARRAY(scratch, uint64_t, (size_t)nb * nw);
  memset(pass, 0xff, (size_t)nb * nw * sizeof *pass);
  for (uint32_t bi = 0; bi < nb; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    const HirTerm t = bb->term;
    uint64_t *g = gen + (size_t)bi * nw, *p = pass + (size_t)bi * nw;
    if (t.kind == HT_CALL && t.dst < np && fn->places.ptr[t.dst].proj_len == 0) {
      const uint32_t k = slot[fn->places.ptr[t.dst].root];
      if (k != UINT32_MAX) p[k / 64] &= ~(UINT64_C(1) << (k % 64));
    }
    hir_add_op_live(fn, t.value, slot, g);
    for (uint32_t k = 0; k < t.nargs; k++) hir_add_op_live(fn, t.args[k], slot, g);
    for (size_t si = bb->stmts.len; si-- > 0;)
      if (bb->stmts.ptr[si].kind == HS_ASSIGN) { hir_live_assign_step(hir, fn, bb->stmts.ptr[si], slot, g); hir_live_assign_step(hir, fn, bb->stmts.ptr[si], slot, p); }
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t bi = nb; bi-- > 0;) {
      const HirTerm t = fn->blocks.ptr[bi].term;
      uint64_t *lo = live_out + (size_t)bi * nw, *li = live_in + (size_t)bi * nw;
      const uint64_t *g = gen + (size_t)bi * nw, *p = pass + (size_t)bi * nw;
      memset(lo, 0, nw * sizeof *lo);
      for (uint32_t si = 0, nsucc = hir_term_succ_count(&t); si < nsucc; si++) {
        const HirBlock sb = hir_term_succ_at(&t, si);
        if (sb < nb) {
          const uint64_t *a = live_in + (size_t)sb * nw;
          for (uint32_t w = 0; w < nw; w++) lo[w] |= a[w];
        }
      }
      for (uint32_t w = 0; w < nw; w++) {
        const uint64_t nv = g[w] | (lo[w] & p[w]);
        if (li[w] != nv) { li[w] = nv; changed = true; }
      }
    }
  }
  out->live_in = live_in;
  out->live_out = live_out;
}

void hir_for_iter_types(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *iter_expr, MsTy *cur_ty_out,
                        MsTy *stream_res_out) {
  *cur_ty_out = MS_TY_NONE;
  *stream_res_out = MS_TY_NONE;
  if (iter_expr == NULL) return;
  MsTy raw = ms_facts_type(facts, iter_expr->id);
  const MsConversion *narrow = ms_facts_conversion_of(facts, iter_expr->id, MS_CONV_NARROW);
  if (narrow != NULL) raw = narrow->to;
  if (raw == MS_TY_NONE) return;
  const MsTyTable *t = &prog->types;
  const MsTy ty = ms_ty_unref(t, raw);
  if (ms_ty_is(t, ty, MS_BUILTIN_List) || ms_ty_is(t, ty, MS_BUILTIN_Set) || ms_ty_is(t, ty, MS_BUILTIN_Map) ||
      ms_ty_is(t, ty, MS_BUILTIN_Array)) {
    return;
  }
  MsName next_nm = MS_NAME_EMPTY, iter_nm = MS_NAME_EMPTY;
  const bool has_next_nm = ms_names_find(prog->names, ms_span_of_text("next"), &next_nm);
  bool found_next = false;
  if (has_next_nm) {
    MsMethodMatchList found = {0};
    ms_check_find_method((MsCheckProgram *)(uintptr_t)prog, ty, next_nm, &found);
    if (found.len != 0) {
      found_next = true;
      const MsTy res = ms_ty_result(t, found.ptr[0].ty);
      if (ms_ty_unwrap_result(t, res) != MS_TY_NONE) *stream_res_out = res;
    }
    ms_method_match_list_free(&found);
  }
  if (!found_next && ms_names_find(prog->names, ms_span_of_text("iterate"), &iter_nm)) {
    MsMethodMatchList iters = {0};
    ms_check_find_method((MsCheckProgram *)(uintptr_t)prog, ty, iter_nm, &iters);
    if (iters.len != 0 && ms_ty_kind(t, iters.ptr[0].ty) == MS_TY_FUNCTION &&
        ms_ty_param_count(t, iters.ptr[0].ty) == 0) {
      const MsTy cursor = ms_ty_unref(t, ms_ty_result(t, iters.ptr[0].ty));
      *cur_ty_out = cursor;
      if (has_next_nm) {
        MsMethodMatchList found = {0};
        ms_check_find_method((MsCheckProgram *)(uintptr_t)prog, cursor, next_nm, &found);
        if (found.len != 0) {
          const MsTy res = ms_ty_result(t, found.ptr[0].ty);
          if (ms_ty_unwrap_result(t, res) != MS_TY_NONE) *stream_res_out = res;
        }
        ms_method_match_list_free(&found);
      }
    }
    ms_method_match_list_free(&iters);
  }
}

bool hir_closure_mutates_local(const MsCheckProgram *prog, const HirProgram *hir, const HirFunc *fn,
                               HirLocal target, uint32_t depth) {
  if (fn == NULL || depth > 4 || target >= fn->locals.len) return false;
  const MsFacts *facts = &prog->modules.ptr[fn->module].facts;
  const uint32_t nl = (uint32_t)fn->locals.len, np = (uint32_t)fn->places.len;
  uint8_t stack_alias[64] = {0};
  uint8_t *aliased = nl <= 64 ? stack_alias : ms_alloc_zeroed(nl);
  aliased[target] = 1;
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t bi = 0; bi < fn->blocks.len; bi++) {
      const HirBlockData *bb = &fn->blocks.ptr[bi];
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt s = bb->stmts.ptr[si];
        if (s.kind != HS_ASSIGN || s.dst >= np) continue;
        const HirLocal dr = fn->places.ptr[s.dst].root;
        if (aliased[dr]) continue;
        if ((s.rvalue.kind == HRV_ADDR_OF || s.rvalue.kind == HRV_USE || s.rvalue.kind == HRV_PROBE) &&
            s.rvalue.a.place < np && aliased[fn->places.ptr[s.rvalue.a.place].root] &&
            (fn->locals.ptr[dr].flags & (HIR_LF_ALIAS | HIR_LF_BY_REF | HIR_LF_VAR)) != 0) {
          aliased[dr] = 1;
          changed = true;
        }
      }
      const HirTerm t = bb->term;
      if (t.kind == HT_CALL && t.dst < np && !aliased[fn->places.ptr[t.dst].root]) {
        const MsCall *call = ms_facts_call(facts, t.ast);
        const bool ret_ref = call != NULL && call->callee_ty != MS_TY_NONE &&
                             ms_ty_kind(&prog->types, call->callee_ty) == MS_TY_FUNCTION &&
                             ms_ty_result_ref(&prog->types, call->callee_ty);
        if (ret_ref) {
          for (uint32_t k = 0; k < t.nargs; k++) {
            const uint32_t pi = hir_call_param_index(call, t.args[k], k);
            if (t.args[k].place < np && aliased[fn->places.ptr[t.args[k].place].root] && pi < call->arg_count &&
                (call->args[pi].flags & (MS_PARAM_HOLD | MS_PARAM_VAR)) != 0) {
              aliased[fn->places.ptr[t.dst].root] = 1;
              changed = true;
              break;
            }
          }
        }
      }
    }
  }
  bool mutates = false;
  for (size_t bi = 0; !mutates && bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; !mutates && si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && s.dst < np) {
        const HirPlace dp = fn->places.ptr[s.dst];
        if (dp.root == target || (aliased[dp.root] && (dp.proj_len > 0 || (s.rvalue.kind != HRV_ADDR_OF && !s.rvalue.flag &&
            (fn->locals.ptr[dp.root].flags & (HIR_LF_ALIAS | HIR_LF_BY_REF)) != 0)))) {
          mutates = true;
          break;
        }
      }
      if (s.kind == HS_ASSIGN && s.rvalue.kind == HRV_MAKE_CLOSURE && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *ch = &hir->funcs.ptr[s.rvalue.ref_id];
        for (size_t ci = 0; ci < ch->captures.len; ci++) {
          const HirLocal ol = ch->captures.ptr[ci].outer_local;
          if (ol < nl && aliased[ol] &&
              hir_closure_mutates_local(prog, hir, ch, ch->captures.ptr[ci].inner_local, depth + 1)) {
            mutates = true;
            break;
          }
        }
      }
    }
    const HirTerm t = bb->term;
    if (!mutates && t.kind == HT_CALL) {
      const MsCall *call = ms_facts_call(facts, t.ast);
      for (uint32_t k = 0; call != NULL && k < t.nargs; k++) {
        const uint32_t pi = hir_call_param_index(call, t.args[k], k);
        if (t.args[k].place < np && aliased[fn->places.ptr[t.args[k].place].root] && pi < call->arg_count &&
            (call->args[pi].flags & MS_PARAM_VAR) != 0) {
          mutates = true;
          break;
        }
      }
      if (t.value.place < np && aliased[fn->places.ptr[t.value.place].root]) mutates = true;
    }
  }
  if (aliased != stack_alias) ms_free(aliased);
  return mutates;
}

bool hir_ref_stores_hold_borrow(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr) {
  if (expr == NULL) return false;
  const MsRef *ref = ms_facts_ref(facts, expr->id);
  if (ref == NULL || (ref->kind != MS_REF_FUNCTION && ref->kind != MS_REF_METHOD)) return false;
  const MsFunc *f = hir_find_func(prog, ref);
  if (f == NULL) return false;
  bool has_var = false, has_hold = false;
  if (ref->kind == MS_REF_METHOD && ref->decl.module < prog->modules.len) {
    const MsMethodEntry *me = ms_check_method_at(prog, ref->decl.module, ref->decl.node);
    if (me != NULL && ms_ty_kind(&prog->types, me->ty) == MS_TY_FUNCTION && ms_ty_param_count(&prog->types, me->ty) > 0 &&
        (ms_ty_params(&prog->types, me->ty)[0].flags & MS_PARAM_VAR) != 0) has_var = true;
  }
  for (uint32_t i = 0; i < f->params.len; i++) {
    has_var |= f->params.ptr[i]->is_mutable;
    has_hold |= f->params.ptr[i]->holding;
  }
  return has_var && has_hold;
}

bool hir_call_mutates_index_key(const MsFacts *facts, const HirFunc *fn, const HirTerm *t, HirLocal ar) {
  const uint32_t np = (uint32_t)fn->places.len;
  if (t->dst >= np || t->target >= fn->blocks.len) return false;
  const HirBlockData *tb = &fn->blocks.ptr[t->target];
  const HirLocal dr = fn->places.ptr[t->dst].root;
  const MsCall *tbc = tb->term.kind == HT_CALL ? ms_facts_call(facts, tb->term.ast) : NULL;
  if (tbc != NULL && tb->term.nargs >= 3 && tbc->callee.kind == MS_REF_METHOD && tbc->arg_count > 0 &&
      (tbc->args[0].flags & MS_PARAM_VAR) != 0) {
    bool hk = false, hd = false;
    for (uint32_t j = 1; j < tb->term.nargs; j++) {
      if (tb->term.args[j].place >= np) continue;
      hk |= fn->places.ptr[tb->term.args[j].place].root == ar;
      hd |= fn->places.ptr[tb->term.args[j].place].root == dr;
    }
    if (hk && hd) return true;
  }
  for (size_t tsi = 0; tsi < tb->stmts.len; tsi++) {
    const HirStmt ts = tb->stmts.ptr[tsi];
    if (ts.kind != HS_ASSIGN || ts.dst >= np || ts.rvalue.a.place >= np || fn->places.ptr[ts.rvalue.a.place].root != dr) continue;
    const HirPlace tdp = fn->places.ptr[ts.dst];
    for (uint32_t pi = 0; pi < tdp.proj_len; pi++) {
      if (fn->projs.ptr[tdp.proj_at + pi].kind == HP_INDEX && fn->projs.ptr[tdp.proj_at + pi].idx == ar) return true;
    }
  }
  return false;
}

bool hir_call_var_refills(const HirFunc *fn, const HirTerm *t, HirLocal ar) {
  const uint32_t np = (uint32_t)fn->places.len;
  if ((fn->locals.ptr[ar].flags & HIR_LF_VAR) == 0 || t->dst >= np || t->target >= fn->blocks.len) return false;
  HirBlock cur_b = t->target;
  HirLocal cur_r = fn->places.ptr[t->dst].root;
  for (int hop = 0; hop < 2 && cur_b < fn->blocks.len; hop++) {
    const HirBlockData *tb = &fn->blocks.ptr[cur_b];
    for (size_t tsi = 0; tsi < tb->stmts.len; tsi++) {
      const HirStmt ts = tb->stmts.ptr[tsi];
      if (ts.kind == HS_ASSIGN && ts.dst < np && ts.rvalue.a.place < np && fn->places.ptr[ts.rvalue.a.place].root == cur_r) {
        if (fn->places.ptr[ts.dst].root == ar) return true;
        cur_r = fn->places.ptr[ts.dst].root;
      }
    }
    cur_b = tb->term.kind == HT_GOTO ? tb->term.target : HIR_NO_BLOCK;
  }
  return false;
}

bool hir_local_assigned_after(const HirFunc *fn, size_t bi, size_t si, HirLocal loc) {
  const uint32_t np = (uint32_t)fn->places.len;
  for (size_t bi2 = bi; bi2 < fn->blocks.len; bi2++) {
    const HirBlockData *b2 = &fn->blocks.ptr[bi2];
    for (size_t si2 = (bi2 == bi ? si + 1 : 0); si2 < b2->stmts.len; si2++) {
      if (b2->stmts.ptr[si2].kind == HS_ASSIGN && b2->stmts.ptr[si2].dst < np &&
          fn->places.ptr[b2->stmts.ptr[si2].dst].root == loc) {
        return true;
      }
    }
  }
  return false;
}

bool hir_call_arg_takes_owner(MsCheckProgram *prog, const MsFacts *facts, const MsCall *call, const HirFunc *fn,
                              const HirTerm *t, uint32_t k, MsTy dst_ty, bool is_ok_in_borrow) {
  if (call == NULL || is_ok_in_borrow || k >= t->nargs || t->args[k].place >= fn->places.len) return false;
  const HirPlace ap = fn->places.ptr[t->args[k].place];
  const MsTy cty = call->callee_ty;
  const bool cfn = cty != MS_TY_NONE && ms_ty_kind(&prog->types, cty) == MS_TY_FUNCTION;
  for (uint32_t ci = 0; ci < call->arg_count; ci++) {
    if (call->args[ci].source != MS_ARG_WRITTEN || call->args[ci].node.node != t->args[k].ast) continue;
    const bool is_ref_arg = ms_facts_conversion_of(facts, t->args[k].ast, MS_CONV_REF) != NULL ||
                            (cfn && ci < ms_ty_param_count(&prog->types, cty) &&
                             hir_is_look_or_ref(prog, ms_ty_params(&prog->types, cty)[ci].ty));
    const MsTy uap = ms_ty_unref(&prog->types, ap.ty);
    const bool skip = is_ref_arg ||
                      (ap.proj_len == 0 && ms_ty_kind(&prog->types, uap) == MS_TY_VARIABLE &&
                       ms_check_property(prog, uap, MS_PROPERTY_CLONABLE)) ||
                      (k == 0 && ms_ty_is(&prog->types, uap, MS_BUILTIN_Result) && dst_ty != MS_TY_NONE &&
                       hir_is_copy_ty(prog, dst_ty));
    return !skip && ((call->args[ci].flags & MS_PARAM_MOVE) != 0 ||
                     (call->constructor && !hir_is_look_or_ref(prog, dst_ty)));
  }
  return false;
}

typedef struct StrIterCheck {
  const MsCheckProgram *prog;
  const MsFacts *facts;
  uint32_t kind, local;
  bool unsafe;
} StrIterCheck;

static bool str_iter_expr_is_local(const StrIterCheck *c, const MsExpr *e) {
  while (e != NULL) {
    if (e->kind == MS_E_MEMBER) e = e->u.member.left;
    else if (e->kind == MS_E_INDEX) e = e->u.bin.left;
    else break;
  }
  if (e == NULL || e->kind != MS_E_NAME) return false;
  const MsRef *r = ms_facts_ref(c->facts, e->id);
  return r != NULL && r->kind == c->kind && r->local == c->local;
}

static void str_iter_chk_stmt(void *ctx, const MsStmt *s) {
  StrIterCheck *c = ctx;
  if (c->unsafe) return;
  if (s->kind == MS_S_ASSIGN) {
    const MsRef *r = ms_facts_ref(c->facts, s->id);
    if ((r != NULL && r->kind == c->kind && r->local == c->local) || str_iter_expr_is_local(c, s->u.assign.target)) {
      c->unsafe = true;
    }
  }
}

static void str_iter_chk_expr(void *ctx, const MsExpr *e) {
  StrIterCheck *c = ctx;
  if (c->unsafe) return;
  if (e->kind == MS_E_NAME) {
    const MsRef *r = ms_facts_ref(c->facts, e->id);
    if (r != NULL && r->kind == c->kind && r->local == c->local && ms_facts_use(c->facts, e->id) == MS_USE_MOVE) {
      c->unsafe = true;
    }
    return;
  }
  if (e->kind == MS_E_CALL) {
    const MsCall *call = ms_facts_call(c->facts, e->id);
    if (call == NULL) return;
    if ((call->callee.kind == MS_REF_METHOD || call->callee.kind == MS_REF_OPERATION) &&
        e->u.call.callee != NULL && e->u.call.callee->kind == MS_E_MEMBER) {
      const MsMethod *m = NULL;
      if (call->callee.kind == MS_REF_METHOD) {
        const MsMethodEntry *me = ms_check_method_at(c->prog, call->callee.decl.module, call->callee.decl.node);
        if (me != NULL) m = me->source;
      } else {
        m = find_iface_method(c->prog, &call->callee);
      }
      if (m != NULL && m->mutating && str_iter_expr_is_local(c, e->u.call.callee->u.member.left)) {
        c->unsafe = true;
        return;
      }
    }
    for (uint32_t i = 0; i < call->arg_count; i++) {
      if ((call->args[i].flags & MS_PARAM_VAR) == 0) continue;
      const MsRef *r = ms_facts_ref(c->facts, call->args[i].node.node);
      if (r != NULL && r->kind == c->kind && r->local == c->local) { c->unsafe = true; return; }
      for (uint32_t a = 0; call->args[i].source == MS_ARG_WRITTEN && a < e->u.call.args.len; a++) {
        const MsExpr *ae = e->u.call.args.ptr[a].value;
        if (ae != NULL && ae->id == call->args[i].node.node && str_iter_expr_is_local(c, ae)) {
          c->unsafe = true;
          return;
        }
      }
    }
  }
}

static bool str_iter_var_captured(const HirProgram *hir, const HirFunc *fn, uint32_t kind, uint32_t local) {
  if (hir == NULL || fn == NULL) return false;
  HirLocal hloc = HIR_NO_LOCAL;
  if (kind == MS_REF_PARAM) {
    if (local < fn->nparams) hloc = local;
  } else {
    for (size_t i = fn->nparams; i < fn->locals.len; i++) {
      if (fn->locals.ptr[i].check_local == local) { hloc = (HirLocal)i; break; }
    }
  }
  if (hloc == HIR_NO_LOCAL || (fn->locals.ptr[hloc].flags & HIR_LF_VAR) == 0) return false;
  for (size_t i = 0; i < fn->captures.len; i++) {
    if (fn->captures.ptr[i].inner_local == hloc) return true;
  }
  for (size_t fi = 0; fi < hir->funcs.len; fi++) {
    const HirFunc *ch = &hir->funcs.ptr[fi];
    if (ch->parent_func != fn->id) continue;
    for (size_t ci = 0; ci < ch->captures.len; ci++) {
      if (ch->captures.ptr[ci].outer_local == hloc) return true;
    }
  }
  return false;
}

static bool str_iter_arg_safe(const MsCheckProgram *prog, const MsFacts *facts, const HirProgram *hir,
                              const HirFunc *fn, const MsExpr *e, MsStmts body) {
  if (e == NULL) return false;
  if (e->kind == MS_E_TEXT) return true;
  if (e->kind == MS_E_NAME) {
    const MsRef *r = ms_facts_ref(facts, e->id);
    if (r == NULL) return false;
    if (r->kind == MS_REF_CONSTANT) return true;
    if (r->kind != MS_REF_LOCAL && r->kind != MS_REF_PARAM) return false;
    if (str_iter_var_captured(hir, fn, r->kind, r->local)) return false;
    StrIterCheck chk = {.prog = prog, .facts = facts, .kind = r->kind, .local = r->local, .unsafe = false};
    const MsVisitor v = {.ctx = &chk, .stmt = str_iter_chk_stmt, .expr = str_iter_chk_expr};
    ms_walk_block(&v, body);
    return !chk.unsafe;
  }
  if (e->kind == MS_E_BINARY) return true;
  if (e->kind == MS_E_CALL) {
    const MsTy ty = ms_facts_type(facts, e->id);
    return ty != MS_TY_NONE && ms_ty_unref(&prog->types, ty) == ty;
  }
  return false;
}

uint8_t hir_str_iter_match(const MsCheckProgram *prog, const MsFacts *facts, const HirProgram *hir, const HirFunc *fn,
                           const MsExpr *iter_expr, MsStmts body, MsTy ety, const MsExpr **text_out,
                           const MsExpr **sep_out) {
  *text_out = NULL;
  *sep_out = NULL;
  if (iter_expr == NULL || iter_expr->kind != MS_E_CALL) return 0;
  const MsExpr *callee = iter_expr->u.call.callee;
  if (callee == NULL || callee->kind != MS_E_MEMBER) return 0;
  const MsExpr *recv = callee->u.member.left;
  const MsTy rty = ms_facts_type(facts, recv->id);
  if (rty == MS_TY_NONE) return 0;
  const MsTy urty = ms_ty_unref(&prog->types, rty);
  const MsSpan mname = ms_names_span(prog->names, callee->u.member.name);
  if (ms_ty_is(&prog->types, urty, MS_BUILTIN_String) && ms_ty_is(&prog->types, ety, MS_BUILTIN_String)) {
    if (ms_span_is_text(mname, "split") && iter_expr->u.call.args.len == 1 &&
        iter_expr->u.call.args.ptr[0].name == MS_NAME_EMPTY) {
      const MsExpr *sep = iter_expr->u.call.args.ptr[0].value;
      const MsTy sty = ms_facts_type(facts, sep->id);
      if (sty == MS_TY_NONE || !ms_ty_is(&prog->types, ms_ty_unref(&prog->types, sty), MS_BUILTIN_String)) return 0;
      if (!str_iter_arg_safe(prog, facts, hir, fn, recv, body) || !str_iter_arg_safe(prog, facts, hir, fn, sep, body))
        return 0;
      *text_out = recv;
      *sep_out = sep;
      return 1;
    }
    if (ms_span_is_text(mname, "chars") && iter_expr->u.call.args.len == 0) {
      if (!str_iter_arg_safe(prog, facts, hir, fn, recv, body)) return 0;
      *text_out = recv;
      return 2;
    }
    return 0;
  }
  if (ms_ty_is(&prog->types, urty, MS_BUILTIN_Map) && iter_expr->u.call.args.len == 0 &&
      ms_span_is_text(mname, "entries") && str_iter_arg_safe(prog, facts, hir, fn, recv, body)) {
    *text_out = recv;
    return 3;
  }
  return 0;
}

MS_LIST_DEFINE(HirDefList, hir_def_list, const MsDef *)
MS_LIST_DEFINE(HirTyStack, hir_ty_stack, MsTy)

static bool hir_def_visit_ty(const MsCheckProgram *prog, MsTy root_ty, const MsDef *target, HirDefList *seen,
                             HirDefList *work, HirTyStack *tstack) {
  tstack->len = 0;
  if (root_ty != MS_TY_NONE) hir_ty_stack_push(tstack, root_ty);
  while (tstack->len > 0) {
    const MsTy ty = ms_ty_unref(&prog->types, tstack->ptr[--tstack->len]);
    if (ty == MS_TY_NONE) continue;
    const MsDef *d = ms_check_def_of(prog, ty);
    if (d == target) return true;
    if (d != NULL) {
      bool found = false;
      for (size_t i = 0; i < seen->len && !found; i++) found = seen->ptr[i] == d;
      if (!found) {
        hir_def_list_push(seen, d);
        hir_def_list_push(work, d);
      }
    }
    const size_t argc = ms_ty_arg_count(&prog->types, ty);
    const MsTy *args = argc > 0 ? ms_ty_args(&prog->types, ty) : NULL;
    for (size_t i = 0; i < argc; i++) hir_ty_stack_push(tstack, args[i]);
  }
  return false;
}

static bool hir_def_walk_work(const MsCheckProgram *prog, const MsDef *target, HirDefList *seen, HirDefList *work,
                              HirTyStack *tstack) {
  while (work->len > 0) {
    const MsDef *cur = work->ptr[--work->len];
    for (uint32_t i = 0; i < cur->fields.len; i++) {
      if (hir_def_visit_ty(prog, cur->fields.ptr[i].ty, target, seen, work, tstack)) return true;
    }
    for (uint32_t k = 0; k < cur->cases.len; k++) {
      const MsTyCase *mc = &cur->cases.ptr[k];
      for (uint32_t f = 0; f < mc->fields.len; f++) {
        if (hir_def_visit_ty(prog, mc->fields.ptr[f].ty, target, seen, work, tstack)) return true;
      }
    }
  }
  return false;
}

bool hir_ty_references_def(const MsCheckProgram *prog, MsTy ty, const MsDef *target) {
  if (prog == NULL || ty == MS_TY_NONE || target == NULL) return false;
  HirDefList seen = {0}, work = {0};
  HirTyStack tstack = {0};
  const bool rec = hir_def_visit_ty(prog, ty, target, &seen, &work, &tstack) ||
                   hir_def_walk_work(prog, target, &seen, &work, &tstack);
  hir_ty_stack_free(&tstack);
  hir_def_list_free(&work);
  hir_def_list_free(&seen);
  return rec;
}

bool hir_def_is_self_recursive(const MsCheckProgram *prog, const MsDef *def) {
  if (prog == NULL || def == NULL) return false;
  HirDefList seen = {0}, work = {0};
  HirTyStack tstack = {0};
  hir_def_list_push(&work, def);
  const bool rec = hir_def_walk_work(prog, def, &seen, &work, &tstack);
  hir_ty_stack_free(&tstack);
  hir_def_list_free(&work);
  hir_def_list_free(&seen);
  return rec;
}

bool hir_place_index_uses_local(const HirFunc *fn, HirPlaceId pid, HirLocal loc) {
  if (pid == HIR_NO_PLACE || pid >= fn->places.len) return false;
  const HirPlace p = fn->places.ptr[pid];
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const HirProj pr = fn->projs.ptr[p.proj_at + k];
    if (pr.kind == HP_INDEX && pr.idx == loc) return true;
  }
  return false;
}

bool hir_place_uses_local(const HirFunc *fn, HirPlaceId pid, HirLocal loc) {
  if (pid == HIR_NO_PLACE || pid >= fn->places.len) return false;
  return fn->places.ptr[pid].root == loc || hir_place_index_uses_local(fn, pid, loc);
}

static bool hir_place_has_proj(const HirFunc *fn, HirPlaceId pid) {
  return pid != HIR_NO_PLACE && pid < fn->places.len && fn->places.ptr[pid].proj_len > 0;
}

bool hir_stmt_may_unwind(const HirFunc *fn, const HirStmt *s) {
  if (s->kind == HS_DROP) return true;
  if (s->kind != HS_ASSIGN) return false;
  switch ((HirRvalueKind)s->rvalue.kind) {
  case HRV_BINARY: case HRV_UNARY: case HRV_MAKE_TEXT: case HRV_CONVERT: case HRV_MAKE_LIST: case HRV_MAKE_CLOSURE:
  case HRV_MAKE_MAP: case HRV_REF: case HRV_PROBE: case HRV_ITER_INIT: case HRV_ITER_NEXT: case HRV_USE: return true;
  default: break;
  }
  if (hir_place_has_proj(fn, s->dst) || hir_place_has_proj(fn, s->rvalue.a.place) ||
      hir_place_has_proj(fn, s->rvalue.b.place)) return true;
  for (uint32_t i = 0; i < s->rvalue.nargs; i++) {
    if (hir_place_has_proj(fn, s->rvalue.args[i].place)) return true;
  }
  return false;
}
