/* compiler/hir/hir_query.c: static ownership/place/closer/ref-result queries shared by HIR, lower, and tooling. */
#include "compiler/hir/hir_internal.h"
#include "base/alloc.h"
#include "compiler/check/methods.h"
#include "compiler/syntax/walk.h"
#include <stdarg.h>
#include "compiler/check/methods.h"
#include "compiler/check/properties.h"

static bool type_ref_named(const MsCheckProgram *p, const MsTypeRef *t, const char *name) {
  return t != NULL && t->kind == MS_TYPE_NAMED && ms_span_is_text(ms_names_span(p->names, t->name), name);
}

static bool type_ref_has_ref(const MsTypeRef *t) {
  if (t == NULL) return false;
  if (t->is_ref) return true;
  for (uint32_t i = 0; t->kind == MS_TYPE_NAMED && i < t->args.len; i++) {
    if (type_ref_has_ref(t->args.ptr[i])) return true;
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
  return d != NULL && type_ref_has_ref(d->result);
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

HirPlaceResult hir_place_result(const MsCheckProgram *p, uint32_t mod, uint32_t node, const MsFunc *fn) {
  if (fn == NULL || !ms_func_has_body(fn)) return HIR_PLACE_NONE;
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
  if (ms_facts_conversion_of(facts, node, MS_CONV_REF) != NULL ||
      ms_facts_conversion_of(facts, node, MS_CONV_SHARED_BORROW) != NULL) {
    return HIR_BORROW;
  }
  const MsTy cty = call->callee_ty;
  const bool fn_ty = cty != MS_TY_NONE && ms_ty_kind(&prog->types, cty) == MS_TY_FUNCTION;
  const MsDecl *ctor_decl = NULL;
  if (call->constructor && fn_ty) {
    const MsDef *def = ms_check_def_of(prog, ms_ty_result(&prog->types, cty));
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

static bool ty_has_ref_rec(const MsTypeRef *t) {
  if (t == NULL) return false;
  if (t->is_ref) return true;
  for (uint32_t i = 0; t->kind == MS_TYPE_NAMED && i < t->args.len; i++) {
    if (ty_has_ref_rec(t->args.ptr[i])) return true;
  }
  return false;
}

uint64_t hir_declared_hold_mask(const MsCheckProgram *prog, const HirFunc *fn, bool *has_hold_param,
                                bool *has_ref_result, bool *ret_wrapped) {
  *has_hold_param = false;
  *has_ref_result = false;
  *ret_wrapped = false;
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
    if (ms_ty_result_ref(&prog->types, fty)) {
      *has_ref_result = true;
    }
    return mask;
  }
  const MsModule *tree = prog->modules.ptr[fn->module].tree;
  if (tree == NULL) return 0;
  const MsFunc *f = NULL;
  const MsMethod *me = NULL;
  for (uint32_t i = 0; i < tree->ndecls && f == NULL; i++) {
    const MsDecl *d = tree->decls[i];
    if (d->kind == MS_D_FN && d->id == fn->node) {
      f = &d->u.fn;
    } else if (d->kind == MS_D_IMPL || d->kind == MS_D_INTERFACE) {
      MsMethod *const *ms = d->kind == MS_D_IMPL ? d->u.impl.methods.ptr : d->u.iface.methods.ptr;
      const uint32_t n = d->kind == MS_D_IMPL ? d->u.impl.methods.len : d->u.iface.methods.len;
      for (uint32_t k = 0; k < n; k++) {
        if (ms[k]->id == fn->node) { f = &ms[k]->func; me = ms[k]; break; }
      }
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
  if (ty_has_ref_rec(f->result)) {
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
  if (hir_is_look_or_ref(prog, ty)) return false;
  if (ms_ty_kind(&prog->types, ty) == MS_TY_NATIVE && !ms_check_holds_resource(prog, ty)) return true;
  return !hir_ty_needs_drop(prog, ty);
}

static void q_reportf(MsCheckProgram *prog, uint32_t mod, MsPos pos, MsCode code, const char *fmt, ...) {
  MsStrBuild text = ms_strbuild_new();
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(prog, &text, NULL, fmt, &ap);
  va_end(ap);
  ms_check_report(prog, mod, pos, code, ms_strbuild_finish(&text));
}

typedef struct IfVarScan { MsCheckProgram *prog; uint32_t mod; const MsFacts *facts; uint32_t base_local; MsName base_name; } IfVarScan;

static bool if_var_check_write(void *ctx, const MsStmt *stmt) {
  IfVarScan *s = ctx;
  if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.target != NULL && stmt->u.assign.target->kind == MS_E_INDEX &&
      stmt->u.assign.target->u.bin.left != NULL && stmt->u.assign.target->u.bin.left->kind == MS_E_NAME) {
    const MsRef *r = ms_facts_ref(s->facts, stmt->u.assign.target->u.bin.left->id);
    if (r != NULL && r->kind == MS_REF_LOCAL && r->local == s->base_local) {
      q_reportf(s->prog, s->mod, stmt->pos, MS_CHECK_TYPE,
              "cannot write back into `%N` inside `if var`; mutate the `if var` alias in place", s->base_name);
    }
  }
  return false;
}

static bool if_var_enter(void *ctx, const MsStmt *stmt) {
  IfVarScan *s = ctx;
  if (stmt->kind == MS_S_IF && stmt->u.branch.is_mutable && stmt->u.branch.cond != NULL) {
    const MsExpr *c = stmt->u.branch.cond;
    const bool ok = c->kind == MS_E_PROBE || c->kind == MS_E_CALL;
    if (!ok) {
      q_reportf(s->prog, s->mod, c->pos, MS_CHECK_TYPE,
              "`if var` borrows an entry from `place[key]?` or `map.get(key)`; test `if value != null` and write back instead");
    } else if (c->kind == MS_E_PROBE && c->u.bin.left != NULL && c->u.bin.left->kind == MS_E_NAME) {
      const MsRef *r = ms_facts_ref(s->facts, c->u.bin.left->id);
      if (r != NULL && r->kind == MS_REF_LOCAL) {
        IfVarScan sub = *s;
        sub.base_local = r->local;
        sub.base_name = c->u.bin.left->u.sym;
        ms_walk_block(&(MsVisitor){.ctx = &sub, .enter_stmt = if_var_check_write}, stmt->u.branch.body);
      }
    }
  }
  return false;
}

static bool closure_mutates_local(const MsCheckProgram *prog, const HirProgram *hir, const HirFunc *fn,
                                  HirLocal target, uint32_t depth) {
  if (fn == NULL || depth > 4 || target >= fn->locals.len) return false;
  const MsFacts *facts = &prog->modules.ptr[fn->module].facts;
  const uint32_t np = (uint32_t)fn->places.len;
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && s.dst < np && fn->places.ptr[s.dst].root == target) return true;
      if (s.kind == HS_ASSIGN && s.rvalue.kind == HRV_MAKE_CLOSURE && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *ch = &hir->funcs.ptr[s.rvalue.ref_id];
        for (size_t ci = 0; ci < ch->captures.len; ci++) {
          if (ch->captures.ptr[ci].outer_local == target &&
              closure_mutates_local(prog, hir, ch, ch->captures.ptr[ci].inner_local, depth + 1)) {
            return true;
          }
        }
      }
    }
    const HirTerm t = bb->term;
    if (t.kind == HT_CALL) {
      const MsCall *call = ms_facts_call(facts, t.ast);
      for (uint32_t k = 0; call != NULL && k < t.nargs && k < call->arg_count; k++) {
        if (t.args[k].place < np && fn->places.ptr[t.args[k].place].root == target &&
            (call->args[k].flags & MS_PARAM_VAR) != 0) {
          return true;
        }
      }
      if (t.value.place < np && fn->places.ptr[t.value.place].root == target) return true;
    }
  }
  return false;
}

static bool ref_stores_hold_borrow(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr) {
  if (expr == NULL) return false;
  const MsRef *ref = ms_facts_ref(facts, expr->id);
  if (ref == NULL || (ref->kind != MS_REF_FUNCTION && ref->kind != MS_REF_METHOD)) return false;
  const MsFunc *f = hir_find_func(prog, ref);
  if (f == NULL) return false;
  bool has_var = false, has_hold = false;
  if (ref->kind == MS_REF_METHOD && ref->decl.module < prog->modules.len) {
    const MsMethodEntry *me = ms_check_method_at(prog, ref->decl.module, ref->decl.node);
    if (me != NULL && ms_ty_kind(&prog->types, me->ty) == MS_TY_FUNCTION && ms_ty_param_count(&prog->types, me->ty) > 0 &&
        (ms_ty_params(&prog->types, me->ty)[0].flags & MS_PARAM_VAR) != 0) {
      has_var = true;
    }
  }
  for (uint32_t i = 0; i < f->params.len; i++) {
    if (f->params.ptr[i]->is_mutable) has_var = true;
    if (f->params.ptr[i]->holding) has_hold = true;
  }
  return has_var && has_hold;
}

static bool local_read_after(const HirFunc *fn, size_t start_bi, HirLocal target) {
  const uint32_t np = (uint32_t)fn->places.len;
  for (size_t bi = start_bi; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN) continue;
      if (s.rvalue.a.place < np && fn->places.ptr[s.rvalue.a.place].root == target) return true;
      if (s.rvalue.b.place < np && fn->places.ptr[s.rvalue.b.place].root == target) return true;
      for (uint32_t k = 0; k < s.rvalue.nargs; k++) {
        if (s.rvalue.args[k].place < np && fn->places.ptr[s.rvalue.args[k].place].root == target) return true;
      }
    }
    const HirTerm t = bb->term;
    if (t.value.place < np && fn->places.ptr[t.value.place].root == target) return true;
    for (uint32_t k = 0; k < t.nargs; k++) {
      if (t.args[k].place < np && fn->places.ptr[t.args[k].place].root == target) return true;
    }
  }
  return false;
}

void hir_check_extra_rules(MsCheckProgram *prog, const HirProgram *hir, const HirFunc *fn) {
  if (fn == NULL || fn->module >= prog->user_modules || fn->blocks.len == 0 || fn->locals.len == 0) return;
  const MsFacts *facts = &prog->modules.ptr[fn->module].facts;
  const uint32_t nl = (uint32_t)fn->locals.len;
  const uint32_t np = (uint32_t)fn->places.len;
  uint64_t *mut_mask = ms_alloc_zeroed((nl + 1) * sizeof *mut_mask);
  uint64_t *bor_mask = ms_alloc_zeroed((nl + 1) * sizeof *bor_mask);
  HirLocal *if_var_own = ms_alloc((nl + 1) * sizeof *if_var_own);
  uint8_t *var_param_aliased = ms_alloc_zeroed(nl + 1);
  for (uint32_t i = 0; i <= nl; i++) if_var_own[i] = HIR_NO_LOCAL;
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN || s.dst >= np) continue;
      const HirPlace dp = fn->places.ptr[s.dst];
      const HirLocal dr = dp.root;
      if (dp.proj_len == 0 && dr < fn->nparams && (fn->locals.ptr[dr].flags & HIR_LF_VAR) != 0 && var_param_aliased[dr]) {
        q_reportf(prog, fn->module, s.pos, MS_CHECK_TYPE,
                "cannot alias `var` parameter `%N` before reassigning it; clone it or mutate `%N` in place",
                fn->locals.ptr[dr].name, fn->locals.ptr[dr].name);
      }
      if (dp.proj_len > 0) {
        for (HirLocal h = 0; h < nl; h++) {
          if (if_var_own[h] == dr && s.rvalue.a.place < np && fn->places.ptr[s.rvalue.a.place].root == h) {
            q_reportf(prog, fn->module, s.pos, MS_CHECK_TYPE,
                    "cannot write back into `%N` while `if var` alias `%N` borrows it; mutate `%N` in place",
                    fn->locals.ptr[dr].name, fn->locals.ptr[h].name, fn->locals.ptr[h].name);
            break;
          }
        }
      }
      if ((s.rvalue.kind == HRV_ADDR_OF || s.rvalue.kind == HRV_PROBE || s.rvalue.kind == HRV_USE) &&
          s.rvalue.a.place < np &&
          (fn->locals.ptr[dr].flags & (HIR_LF_VAR | HIR_LF_ALIAS | HIR_LF_BY_REF)) ==
              (HIR_LF_VAR | HIR_LF_ALIAS | HIR_LF_BY_REF)) {
        const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
        if_var_own[dr] = if_var_own[sr] != HIR_NO_LOCAL ? if_var_own[sr] : sr;
      } else if (s.rvalue.kind == HRV_PROBE && s.rvalue.a.place < np) {
        if_var_own[dr] = fn->places.ptr[s.rvalue.a.place].root;
      } else if (s.rvalue.kind == HRV_REF && s.rvalue.expr != NULL) {
        if (ref_stores_hold_borrow(prog, facts, s.rvalue.expr)) {
          q_reportf(prog, fn->module, s.pos, MS_CHECK_TYPE,
                  "cannot take a function value of a function/method that stores a `hold` borrow; call it directly");
        }
        if (s.rvalue.a.place < np) {
          const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
          const MsRef *ref = ms_facts_ref(facts, s.rvalue.expr->id);
          const MsMethodEntry *me = (ref != NULL && ref->kind == MS_REF_METHOD)
                                        ? ms_check_method_at(prog, ref->decl.module, ref->decl.node) : NULL;
          if (me != NULL && ms_ty_kind(&prog->types, me->ty) == MS_TY_FUNCTION &&
              ms_ty_param_count(&prog->types, me->ty) > 0 &&
              (ms_ty_params(&prog->types, me->ty)[0].flags & MS_PARAM_VAR) != 0 && sr < 60) {
            mut_mask[dr] |= UINT64_C(1) << sr;
          }
        }
      } else if (s.rvalue.kind == HRV_MAKE_CLOSURE && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *ch = &hir->funcs.ptr[s.rvalue.ref_id];
        const bool ch_esc = ms_facts_use(facts, ch->node) == MS_USE_MOVE;
        bool child_esc = false;
        for (size_t fi2 = 0; !ch_esc && fi2 < hir->funcs.len; fi2++) {
          if (hir->funcs.ptr[fi2].parent_func == ch->id && ms_facts_use(facts, hir->funcs.ptr[fi2].node) == MS_USE_MOVE) {
            child_esc = true;
            break;
          }
        }
        bool fn_returns_fn = fn->is_lambda;
        for (size_t bi2 = 0; !fn_returns_fn && bi2 < fn->blocks.len; bi2++) {
          const HirTerm rt = fn->blocks.ptr[bi2].term;
          if (rt.kind == HT_RETURN && rt.value.place < np) {
            const MsTy rty = ms_ty_unref(&prog->types, fn->places.ptr[rt.value.place].ty);
            if (rty != MS_TY_NONE && ms_ty_kind(&prog->types, rty) == MS_TY_FUNCTION) fn_returns_fn = true;
          }
        }
        for (size_t ci = 0; ci < ch->captures.len; ci++) {
          const HirLocal ol = ch->captures.ptr[ci].outer_local;
          if (ol >= nl) continue;
          const MsTy oty = fn->locals.ptr[ol].ty;
          bool ol_is_cap = false;
          for (size_t cj = 0; fn->is_lambda && cj < fn->captures.len; cj++) {
            if (fn->captures.ptr[cj].inner_local == ol) { ol_is_cap = true; break; }
          }
          if (ch_esc && fn_returns_fn && (!ch->captures.ptr[ci].moves || ol_is_cap) && !hir_is_copy_ty(prog, oty) &&
              (fn->locals.ptr[ol].flags & HIR_LF_TEMP) == 0 && fn->locals.ptr[ol].name != MS_NAME_EMPTY &&
              (local_read_after(fn, bi + 1, ol) || (fn->is_lambda && ol >= fn->nparams))) {
            q_reportf(prog, fn->module, s.pos, MS_CHECK_TYPE,
                    "escaping closure cannot borrow `%N`; clone `%N` first or move it at its last use",
                    fn->locals.ptr[ol].name, fn->locals.ptr[ol].name);
          }
          if ((ch_esc || child_esc) && (fn->locals.ptr[ol].flags & HIR_LF_VAR) != 0 &&
              fn->locals.ptr[ol].name != MS_NAME_EMPTY && hir_is_copy_ty(prog, oty)) {
            for (size_t bi2 = bi; bi2 < fn->blocks.len; bi2++) {
              const HirBlockData *b2 = &fn->blocks.ptr[bi2];
              for (size_t si2 = (bi2 == bi ? si + 1 : 0); si2 < b2->stmts.len; si2++) {
                const HirStmt s2 = b2->stmts.ptr[si2];
                if (s2.kind == HS_ASSIGN && s2.dst < np && fn->places.ptr[s2.dst].root == ol) {
                  q_reportf(prog, fn->module, s.pos, MS_CHECK_TYPE,
                          "escaping closure captures `var %N` which is mutated later; bind an immutable snapshot before the closure",
                          fn->locals.ptr[ol].name);
                  bi2 = fn->blocks.len;
                  break;
                }
              }
            }
          }
          if (ol >= 60) continue;
          if (((fn->locals.ptr[ol].flags & HIR_LF_VAR) != 0 || mut_mask[ol] != 0) &&
              closure_mutates_local(prog, hir, ch, ch->captures.ptr[ci].inner_local, 0)) {
            mut_mask[dr] |= (mut_mask[ol] != 0) ? mut_mask[ol] : (UINT64_C(1) << ol);
          } else {
            bor_mask[dr] |= UINT64_C(1) << ol;
          }
        }
      } else if (s.rvalue.kind == HRV_USE && s.rvalue.a.place < np) {
        const HirPlace sp = fn->places.ptr[s.rvalue.a.place];
        mut_mask[dr] |= mut_mask[sp.root];
        bor_mask[dr] |= bor_mask[sp.root];
        if (sp.proj_len > 0 && sp.root < 60 && (fn->locals.ptr[dr].flags & HIR_LF_VAR) == 0 &&
            !hir_is_copy_ty(prog, dp.ty)) {
          bor_mask[dr] |= UINT64_C(1) << sp.root;
        }
        const uint16_t df = fn->locals.ptr[dr].flags;
        if (sp.proj_len == 0 && sp.root < fn->nparams && (fn->locals.ptr[sp.root].flags & HIR_LF_VAR) != 0 &&
            (df & HIR_LF_TEMP) == 0 && !hir_is_copy_ty(prog, dp.ty)) {
          var_param_aliased[sp.root] = 1;
        }
        if ((df & HIR_LF_VAR) != 0 && (df & HIR_LF_ALIAS) == 0 && sp.proj_len > 0 &&
            fn->projs.ptr[sp.proj_at].kind == HP_FIELD && ms_check_holds_resource(prog, dp.ty)) {
          q_reportf(prog, fn->module, s.pos, MS_CHECK_TYPE,
                  "cannot bind `var` to resource field of `%N`; take it with `part := owner.field` and refill `owner.field = ...`",
                  fn->locals.ptr[sp.root].name);
        }
      }
    }
    const HirTerm t = bb->term;
    if (t.kind == HT_CALL) {
      if (t.dst < np && t.nargs > 0 && t.args[0].place < np &&
          (fn->locals.ptr[fn->places.ptr[t.dst].root].flags & HIR_LF_BY_REF) != 0) {
        if_var_own[fn->places.ptr[t.dst].root] = fn->places.ptr[t.args[0].place].root;
      }
      const MsCall *call = ms_facts_call(facts, t.ast);
      uint64_t call_mut = (t.value.place < np) ? mut_mask[fn->places.ptr[t.value.place].root] : 0;
      for (uint32_t k = 0; k < t.nargs; k++) {
        if (t.args[k].place >= np) continue;
        const HirPlace ap = fn->places.ptr[t.args[k].place];
        if (call != NULL && call->constructor && ap.proj_len > 0 && ms_check_owned_array(prog, ap.ty)) {
          q_reportf(prog, fn->module, t.pos, MS_CHECK_TYPE,
                  "cannot move owned Array field out of `%N`; clone it or move the whole owner",
                  fn->locals.ptr[ap.root].name);
        }
        /* Index store value mutating index key: m[k] = bump(var k) (HP_INDEX or Map.set HT_CALL). */
        if (call != NULL && k < call->arg_count && (call->args[k].flags & MS_PARAM_VAR) != 0 &&
            t.dst < np && t.target < fn->blocks.len) {
          const HirBlockData *tb = &fn->blocks.ptr[t.target];
          const HirLocal dr = fn->places.ptr[t.dst].root;
          const MsCall *tb_call = tb->term.kind == HT_CALL ? ms_facts_call(facts, tb->term.ast) : NULL;
          if (tb_call != NULL && tb->term.nargs >= 3 && tb_call->callee.kind == MS_REF_METHOD &&
              tb_call->arg_count > 0 && (tb_call->args[0].flags & MS_PARAM_VAR) != 0) {
            bool has_k = false, has_dr = false;
            for (uint32_t j = 1; j < tb->term.nargs; j++) {
              if (tb->term.args[j].place >= np) continue;
              const HirLocal jr = fn->places.ptr[tb->term.args[j].place].root;
              if (jr == ap.root) has_k = true;
              if (jr == dr) has_dr = true;
            }
            if (has_k && has_dr) {
              q_reportf(prog, fn->module, t.pos, MS_CHECK_TYPE,
                      "cannot mutate index key `%N` while evaluating index store; compute the value first",
                      fn->locals.ptr[ap.root].name);
            }
          }
          for (size_t tsi = 0; tsi < tb->stmts.len; tsi++) {
            const HirStmt ts = tb->stmts.ptr[tsi];
            if (ts.kind == HS_ASSIGN && ts.dst < np && ts.rvalue.a.place < np &&
                fn->places.ptr[ts.rvalue.a.place].root == dr) {
              const HirPlace tdp = fn->places.ptr[ts.dst];
              for (uint32_t pi = 0; pi < tdp.proj_len; pi++) {
                const HirProj pr = fn->projs.ptr[tdp.proj_at + pi];
                if (pr.kind == HP_INDEX && pr.idx == ap.root) {
                  q_reportf(prog, fn->module, t.pos, MS_CHECK_TYPE,
                          "cannot mutate index key `%N` while evaluating index store; compute the value first",
                          fn->locals.ptr[ap.root].name);
                }
              }
            }
          }
        }
        /* if-var writeback via Map.set(var m, key, v). */
        if (call != NULL && k == 0 && call->arg_count > 0 && (call->args[0].flags & MS_PARAM_VAR) != 0) {
          for (uint32_t j = 1; j < t.nargs; j++) {
            if (t.args[j].place < np && if_var_own[fn->places.ptr[t.args[j].place].root] == ap.root) {
              q_reportf(prog, fn->module, t.pos, MS_CHECK_TYPE,
                      "cannot write back into `%N` while `if var` alias borrows it; mutate the alias in place",
                      fn->locals.ptr[ap.root].name);
              break;
            }
          }
        }
        const uint64_t mm = mut_mask[ap.root];
        call_mut |= mm;
        if (mm != 0) {
          for (uint32_t j = 0; j < t.nargs; j++) {
            if (j == k || t.args[j].place >= np) continue;
            const HirLocal jr = fn->places.ptr[t.args[j].place].root;
            if (jr < 60 && ((mm >> jr) & 1u) != 0) {
              q_reportf(prog, fn->module, t.pos, MS_CHECK_TYPE,
                      "callable argument mutates `%N` which is also borrowed in the same call; avoid mutating `%N` during the call",
                      fn->locals.ptr[jr].name, fn->locals.ptr[jr].name);
              break;
            }
          }
        }
      }
      if (call_mut != 0 && t.target < fn->blocks.len) {
        for (HirLocal h = 0; h < nl; h++) {
          if ((bor_mask[h] & call_mut) != 0 && (fn->locals.ptr[h].flags & HIR_LF_TEMP) == 0 &&
              local_read_after(fn, t.target, h)) {
            q_reportf(prog, fn->module, t.pos, MS_CHECK_TYPE,
                    "cannot invoke mutating callable while `%N` still borrows the mutated value; finish using `%N` first",
                    fn->locals.ptr[h].name, fn->locals.ptr[h].name);
            break;
          }
        }
      }
    }
  }
  ms_free(var_param_aliased);
  ms_free(if_var_own);
  ms_free(bor_mask);
  ms_free(mut_mask);
}


void hir_check_if_var(MsCheckProgram *prog, uint32_t mod) {
  const MsModule *tree = prog->modules.ptr[mod].tree;
  if (tree == NULL) return;
  IfVarScan iv = {.prog = prog, .mod = mod, .facts = &prog->modules.ptr[mod].facts};
  for (uint32_t d = 0; d < tree->ndecls; d++) {
    ms_walk_decl(&(MsVisitor){.ctx = &iv, .enter_stmt = if_var_enter}, tree->decls[d]);
  }
}

bool hir_is_non_escaping_text_dst(const MsCheckProgram *prog, const HirFunc *fn, HirLocal dst, MsTy ty) {
  if (fn->is_lambda || dst < fn->nparams || dst >= fn->locals.len || ty == MS_TY_NONE) return false;
  const MsTy u = ms_ty_unref(&prog->types, ty);
  const bool text_or_list = ms_ty_ref_is_itself(&prog->types, u) ||
                            (ms_ty_is(&prog->types, u, MS_BUILTIN_List) &&
                             ms_ty_arg_count(&prog->types, u) == 1 &&
                             ms_ty_ref_is_itself(&prog->types, ms_ty_args(&prog->types, u)[0]));
  if (!text_or_list) return false;
  const size_t np = fn->places.len;
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    if (bb->term.kind == HT_RETURN && bb->term.value.place < np) {
      const HirLocal rl = fn->places.ptr[bb->term.value.place].root;
      if (rl == dst) return false;
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt s = bb->stmts.ptr[si];
        if (s.kind == HS_ASSIGN && s.dst < np && s.rvalue.a.place < np && fn->places.ptr[s.dst].root == rl &&
            fn->places.ptr[s.rvalue.a.place].root == dst) {
          return false;
        }
      }
    }
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && s.dst < np && s.rvalue.a.place < np &&
          fn->places.ptr[s.rvalue.a.place].root == dst &&
          (fn->places.ptr[s.dst].proj_len > 0 || fn->places.ptr[s.dst].root < fn->nparams)) {
        return false;
      }
    }
  }
  return true;
}

bool hir_var_is_view_only(const HirFunc *fn, HirLocal dr, const uint8_t *borrowed) {
  const size_t np = fn->places.len;
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && s.dst < np && fn->places.ptr[s.dst].root == dr &&
          fn->places.ptr[s.dst].proj_len == 0 &&
          (s.rvalue.kind != HRV_USE || s.rvalue.a.place >= np || !borrowed[fn->places.ptr[s.rvalue.a.place].root])) {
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
      if (bb->stmts.ptr[si].kind == HS_DROP && bb->stmts.ptr[si].local == loc) return true;
    }
  }
  return false;
}
