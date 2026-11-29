/* compiler/verify/verify_smt_expr.c: encodes Manuscript expressions, calls, native collection/string/float ops,
 * match expressions/statements, and constructor invariant checks into SMT-LIB2. */
#include "compiler/verify/verify_smt.h"

#include "base/message.h"
#include "compiler/syntax/parse.h"

static const MsFunc *find_fn_decl(const MsCheckProgram *p, uint32_t mod, uint32_t node) {
  const MsModule *tree = p->modules.ptr[mod].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (tree->decls[i]->kind == MS_D_FN && tree->decls[i]->id == node && !tree->decls[i]->u.fn.external) {
      return &tree->decls[i]->u.fn;
    }
  }
  return NULL;
}

static const MsExpr *find_field_default(const MsCheckProgram *p, uint32_t mod, uint32_t expr_id) {
  const MsModule *tree = p->modules.ptr[mod].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    const MsDecl *d = tree->decls[i];
    if (d->kind == MS_D_TYPE) {
      for (uint32_t f = 0; f < d->u.type.fields.len; f++) {
        if (d->u.type.fields.ptr[f]->def != NULL && d->u.type.fields.ptr[f]->def->id == expr_id) {
          return d->u.type.fields.ptr[f]->def;
        }
      }
    } else if (d->kind == MS_D_FN) {
      for (uint32_t k = 0; k < d->u.fn.params.len; k++) {
        if (d->u.fn.params.ptr[k]->def != NULL && d->u.fn.params.ptr[k]->def->id == expr_id) {
          return d->u.fn.params.ptr[k]->def;
        }
      }
    }
  }
  return NULL;
}

static SVal eval_call_arg(SmtEnv *e, const MsExpr *call_expr, const MsCall *call, uint32_t idx) {
  const MsCallArg *am = &call->args[idx];
  if (am->source == MS_ARG_WRITTEN) {
    for (uint32_t k = 0; k < call_expr->u.call.args.len; k++) {
      if (call_expr->u.call.args.ptr[k].value->id == am->node.node) {
        return smt_eval_expr(e, call_expr->u.call.args.ptr[k].value);
      }
    }
  }
  if (am->source == MS_ARG_DEFAULT) {
    const MsExpr *def = find_field_default(e->ctx->program, am->node.module, am->node.node);
    if (def != NULL) {
      const uint32_t saved_mod = e->module;
      e->module = am->node.module;
      const SVal v = smt_eval_expr(e, def);
      e->module = saved_mod;
      return v;
    }
  }
  return (SVal){0};
}

/* Recursively updates a local, nested struct field (`a.b.c`), or collection slot (`m[k]`, `xs[i]`) under `smt_active(e)`. */
bool smt_update_place(SmtEnv *e, const MsExpr *place, SVal next) {
  if (place == NULL || !next.valid) return false;
  const MsSpan act = smt_active(e);
  if (place->kind == MS_E_NAME) {
    Binding *b = smt_find_local(e, place->u.sym);
    if (b == NULL || !b->val.valid) return false;
    b->val = sval_ite(e, act, next, b->val);
    return true;
  }
  if (place->kind == MS_E_MEMBER && place->u.member.left != NULL) {
    SVal parent = smt_eval_expr(e, place->u.member.left);
    const int32_t fi = parent.valid ? smt_field_index(e->ctx->program, parent.ty, place->u.member.name) : -1;
    if (fi < 0 || (uint32_t)fi >= parent.field_count) return false;
    SVal *copy = MS_ARENA_NEW_ARRAY(e->ctx->arena, SVal, parent.field_count);
    for (uint32_t i = 0; i < parent.field_count; i++) copy[i] = parent.fields[i];
    copy[fi] = sval_ite(e, act, next, parent.fields[fi]);
    parent.fields = copy;
    return smt_update_place(e, place->u.member.left, parent);
  }
  MsExpr *left_expr = NULL, *idx_expr = NULL;
  if (ms_expr_index(place, &left_expr, &idx_expr)) {
    SVal coll = smt_eval_expr(e, left_expr);
    const SVal idx = smt_eval_expr(e, idx_expr);
    if (!coll.valid || !idx.valid || idx.atom.len == 0) return false;
    if (ms_ty_is(&e->ctx->program->types, coll.ty, MS_BUILTIN_Map) && coll.present.len > 0 && coll.atom.len > 0 &&
        next.atom.len > 0) {
      const MsSpan had = ms_message_format(e->ctx->arena, "(select %S %S)", coll.present, idx.atom);
      SVal updated = coll;
      updated.present = ms_message_format(e->ctx->arena, "(store %S %S true)", coll.present, idx.atom);
      updated.atom = ms_message_format(e->ctx->arena, "(store %S %S %S)", coll.atom, idx.atom, next.atom);
      updated.size = ms_message_format(e->ctx->arena, "(ite %S %S (+ %S 1))", had, coll.size, coll.size);
      return smt_update_place(e, left_expr, updated);
    }
    if (ms_ty_is(&e->ctx->program->types, coll.ty, MS_BUILTIN_List) && coll.atom.len > 0 && next.atom.len > 0) {
      const MsSpan in_bounds = ms_message_format(e->ctx->arena, "(and (>= %S 0) (< %S (seq.len %S)))", idx.atom, idx.atom, coll.atom);
      smt_emit_vc(e, e->ctx->program->modules.ptr[e->module].file, place->pos, smt_lit("list index bounds"),
                  smt_and(e, act, smt_not(e, in_bounds)), false);
      SVal updated = coll;
      updated.atom = ms_message_format(e->ctx->arena, "(seq.update %S %S (seq.unit %S))", coll.atom, idx.atom, next.atom);
      return smt_update_place(e, left_expr, updated);
    }
  }
  return false;
}

static SVal eval_string_method(SmtEnv *e, const MsExpr *expr, MsSpan mname, SVal recv, MsTy res_ty) {
  if (ms_span_is_text(mname, "length")) {
    return (SVal){.valid = true, .ty = res_ty, .atom = ms_message_format(e->ctx->arena, "(str.len %S)", recv.atom)};
  }
  if (ms_span_is_text(mname, "is_empty")) {
    return (SVal){.valid = true, .ty = res_ty, .atom = ms_message_format(e->ctx->arena, "(= (str.len %S) 0)", recv.atom)};
  }
  if (expr->u.call.args.len == 1) {
    const SVal arg = smt_eval_expr(e, expr->u.call.args.ptr[0].value);
    if (arg.valid && arg.atom.len > 0) {
      if (ms_span_is_text(mname, "starts_with")) {
        return (SVal){.valid = true, .ty = res_ty, .atom = ms_message_format(e->ctx->arena, "(str.prefixof %S %S)", arg.atom, recv.atom)};
      }
      if (ms_span_is_text(mname, "ends_with")) {
        return (SVal){.valid = true, .ty = res_ty, .atom = ms_message_format(e->ctx->arena, "(str.suffixof %S %S)", arg.atom, recv.atom)};
      }
      if (ms_span_is_text(mname, "contains")) {
        return (SVal){.valid = true, .ty = res_ty, .atom = ms_message_format(e->ctx->arena, "(str.contains %S %S)", recv.atom, arg.atom)};
      }
    }
  }
  return (SVal){0};
}

static SVal eval_list_method(SmtEnv *e, const MsExpr *expr, const MsExpr *recv_expr, MsSpan mname, SVal recv, MsTy res_ty) {
  const MsTy elem_ty = ms_ty_args(&e->ctx->program->types, recv.ty)[0];
  if (ms_span_is_text(mname, "length")) {
    return (SVal){.valid = true, .ty = res_ty, .atom = ms_message_format(e->ctx->arena, "(seq.len %S)", recv.atom)};
  }
  if (ms_span_is_text(mname, "is_empty")) {
    return (SVal){.valid = true, .ty = res_ty, .atom = ms_message_format(e->ctx->arena, "(= (seq.len %S) 0)", recv.atom)};
  }
  if (ms_span_is_text(mname, "first") || ms_span_is_text(mname, "last")) {
    const MsSpan idx = ms_span_is_text(mname, "first") ? smt_lit("0") : ms_message_format(e->ctx->arena, "(- (seq.len %S) 1)", recv.atom);
    SVal out = {.valid = true, .ty = res_ty, .present = ms_message_format(e->ctx->arena, "(> (seq.len %S) 0)", recv.atom)};
    out.inner = MS_ARENA_NEW(e->ctx->arena, SVal);
    *out.inner = (SVal){.valid = true, .ty = elem_ty, .atom = ms_message_format(e->ctx->arena, "(seq.nth %S %S)", recv.atom, idx)};
    return out;
  }
  if (expr->u.call.args.len == 1) {
    const SVal arg = smt_eval_expr(e, expr->u.call.args.ptr[0].value);
    if (arg.valid && arg.atom.len > 0) {
      if (ms_span_is_text(mname, "get")) {
        SVal out = {.valid = true, .ty = res_ty,
                    .present = ms_message_format(e->ctx->arena, "(and (>= %S 0) (< %S (seq.len %S)))", arg.atom, arg.atom, recv.atom)};
        out.inner = MS_ARENA_NEW(e->ctx->arena, SVal);
        *out.inner = (SVal){.valid = true, .ty = elem_ty, .atom = ms_message_format(e->ctx->arena, "(seq.nth %S %S)", recv.atom, arg.atom)};
        return out;
      }
      if (ms_span_is_text(mname, "contains")) {
        return (SVal){.valid = true, .ty = res_ty, .atom = ms_message_format(e->ctx->arena, "(seq.contains %S (seq.unit %S))", recv.atom, arg.atom)};
      }
      if (ms_span_is_text(mname, "append") || ms_span_is_text(mname, "push")) {
        SVal updated = recv;
        updated.atom = ms_message_format(e->ctx->arena, "(seq.++ %S (seq.unit %S))", recv.atom, arg.atom);
        if (!smt_update_place(e, recv_expr, updated)) e->incomplete = true;
        return (SVal){.valid = true, .ty = res_ty, .atom = smt_lit("0")};
      }
    }
  }
  if (ms_span_is_text(mname, "slice") && expr->u.call.args.len == 2) {
    const SVal a = smt_eval_expr(e, expr->u.call.args.ptr[0].value);
    const SVal b = smt_eval_expr(e, expr->u.call.args.ptr[1].value);
    if (a.valid && b.valid && a.atom.len > 0 && b.atom.len > 0) {
      return (SVal){.valid = true, .ty = res_ty,
                    .atom = ms_message_format(e->ctx->arena, "(seq.extract %S %S (- %S %S))", recv.atom, a.atom, b.atom, a.atom)};
    }
  }
  if ((ms_span_is_text(mname, MS_INDEX_SET) || ms_span_is_text(mname, "set")) && expr->u.call.args.len == 2) {
    const SVal idx = smt_eval_expr(e, expr->u.call.args.ptr[0].value);
    const SVal val = smt_eval_expr(e, expr->u.call.args.ptr[1].value);
    if (idx.valid && val.valid && idx.atom.len > 0 && val.atom.len > 0) {
      const MsSpan in_b = ms_message_format(e->ctx->arena, "(and (>= %S 0) (< %S (seq.len %S)))", idx.atom, idx.atom, recv.atom);
      smt_emit_vc(e, e->ctx->program->modules.ptr[e->module].file, expr->pos, smt_lit("list index bounds"),
                  smt_and(e, smt_active(e), smt_not(e, in_b)), false);
      SVal updated = recv;
      updated.atom = ms_message_format(e->ctx->arena, "(seq.update %S %S (seq.unit %S))", recv.atom, idx.atom, val.atom);
      if (!smt_update_place(e, recv_expr, updated)) e->incomplete = true;
      return (SVal){.valid = true, .ty = res_ty, .atom = smt_lit("0")};
    }
  }
  return (SVal){0};
}

static SVal eval_map_set_method(SmtEnv *e, const MsExpr *expr, const MsExpr *recv_expr, MsSpan mname, SVal recv,
                                bool is_map, MsTy res_ty) {
  if (ms_span_is_text(mname, "length")) return (SVal){.valid = true, .ty = res_ty, .atom = recv.size};
  if (ms_span_is_text(mname, "is_empty")) {
    return (SVal){.valid = true, .ty = res_ty, .atom = ms_message_format(e->ctx->arena, "(= %S 0)", recv.size)};
  }
  if (expr->u.call.args.len >= 1) {
    const SVal k = smt_eval_expr(e, expr->u.call.args.ptr[0].value);
    if (!k.valid || k.atom.len == 0) return (SVal){0};
    const MsSpan pres_arr = is_map ? recv.present : recv.atom;
    const MsSpan has_k = ms_message_format(e->ctx->arena, "(select %S %S)", pres_arr, k.atom);
    if (ms_span_is_text(mname, "contains") || ms_span_is_text(mname, "has")) {
      return (SVal){.valid = true, .ty = res_ty, .atom = has_k};
    }
    if (is_map && ms_span_is_text(mname, "get")) {
      const MsTy vty = ms_ty_args(&e->ctx->program->types, recv.ty)[1];
      SVal out = {.valid = true, .ty = res_ty, .present = has_k};
      out.inner = MS_ARENA_NEW(e->ctx->arena, SVal);
      *out.inner = (SVal){.valid = true, .ty = vty, .atom = ms_message_format(e->ctx->arena, "(select %S %S)", recv.atom, k.atom)};
      return out;
    }
    if (is_map && ms_span_is_text(mname, "get_or") && expr->u.call.args.len == 2) {
      const SVal def = smt_eval_expr(e, expr->u.call.args.ptr[1].value);
      if (def.valid && def.atom.len > 0) {
        return (SVal){.valid = true, .ty = res_ty,
                      .atom = ms_message_format(e->ctx->arena, "(ite %S (select %S %S) %S)", has_k, recv.atom, k.atom, def.atom)};
      }
    }
    if (is_map && (ms_span_is_text(mname, "set") || ms_span_is_text(mname, MS_INDEX_SET)) && expr->u.call.args.len == 2) {
      const SVal v = smt_eval_expr(e, expr->u.call.args.ptr[1].value);
      if (v.valid && v.atom.len > 0) {
        SVal updated = recv;
        updated.present = ms_message_format(e->ctx->arena, "(store %S %S true)", recv.present, k.atom);
        updated.atom = ms_message_format(e->ctx->arena, "(store %S %S %S)", recv.atom, k.atom, v.atom);
        updated.size = ms_message_format(e->ctx->arena, "(ite %S %S (+ %S 1))", has_k, recv.size, recv.size);
        if (!smt_update_place(e, recv_expr, updated)) e->incomplete = true;
        return (SVal){.valid = true, .ty = res_ty, .atom = smt_lit("0")};
      }
    }
    if (!is_map && (ms_span_is_text(mname, "insert") || ms_span_is_text(mname, "add"))) {
      SVal updated = recv;
      updated.atom = ms_message_format(e->ctx->arena, "(store %S %S true)", recv.atom, k.atom);
      updated.size = ms_message_format(e->ctx->arena, "(ite %S %S (+ %S 1))", has_k, recv.size, recv.size);
      if (!smt_update_place(e, recv_expr, updated)) e->incomplete = true;
      return (SVal){.valid = true, .ty = res_ty, .atom = smt_lit("0")};
    }
    if (ms_span_is_text(mname, "remove") || ms_span_is_text(mname, "delete")) {
      SVal updated = recv;
      if (is_map) updated.present = ms_message_format(e->ctx->arena, "(store %S %S false)", recv.present, k.atom);
      else updated.atom = ms_message_format(e->ctx->arena, "(store %S %S false)", recv.atom, k.atom);
      updated.size = ms_message_format(e->ctx->arena, "(ite %S (- %S 1) %S)", has_k, recv.size, recv.size);
      if (!smt_update_place(e, recv_expr, updated)) e->incomplete = true;
      return (SVal){.valid = true, .ty = res_ty, .atom = has_k};
    }
  }
  return (SVal){0};
}

static SVal eval_call(SmtEnv *e, const MsExpr *expr, MsTy res_ty) {
  const MsFacts *facts = &e->ctx->program->modules.ptr[e->module].facts;
  const MsCall *call = ms_facts_call(facts, expr->id);
  if (call == NULL) return (SVal){0};
  const MsName file = e->ctx->program->modules.ptr[e->module].file;
  const MsVerifyIntrinsic vi = ms_verify_intrinsic(e->ctx->program, &call->callee);
  if (vi == MS_VI_GIVEN) return sval_fresh(e, res_ty, (MsSpan){0}, false, 0);
  if (vi == MS_VI_REQUIRE && expr->u.call.args.len == 1) {
    const SVal cond = smt_eval_expr(e, expr->u.call.args.ptr[0].value);
    if (cond.valid && cond.atom.len > 0) {
      const MsSpan act = smt_active(e);
      if (e->check_requires && !e->incomplete) {
        smt_emit_vc(e, file, expr->pos, smt_lit("callee `require(...)` precondition"),
                    smt_and(e, act, smt_not(e, cond.atom)), false);
      } else if (e->check_requires) {
        smt_report_unverified(e, file, expr->pos, smt_lit("callee `require(...)` precondition"));
      }
      ms_strbuild_printf(&e->script, "(assert (=> %.*s %.*s))\n", (int)act.len, act.ptr, (int)cond.atom.len, cond.atom.ptr);
    } else {
      e->incomplete = true;
      if (e->check_requires) smt_report_unverified(e, file, expr->pos, smt_lit("callee `require(...)` precondition"));
    }
    return (SVal){.valid = true, .ty = res_ty, .atom = smt_lit("0")};
  }
  if (vi == MS_VI_PROVE && expr->u.call.args.len == 1) {
    const SVal cond = smt_eval_expr(e, expr->u.call.args.ptr[0].value);
    const MsSpan label = ms_message_format(e->ctx->arena, "`prove(...)` in verify \"%S\"", e->verify_name);
    if (!e->incomplete && cond.valid && cond.atom.len > 0) {
      smt_emit_vc(e, file, expr->pos, label, smt_and(e, smt_active(e), smt_not(e, cond.atom)), false);
    } else {
      smt_report_unverified(e, file, expr->pos, label);
    }
    return (SVal){.valid = true, .ty = res_ty, .atom = smt_lit("0")};
  }
  /* Prelude ok(...) / error(...) constructors. */
  if (call->constructor && ms_ty_is(&e->ctx->program->types, res_ty, MS_BUILTIN_Result)) {
    const MsSpan cname = expr->u.call.callee->kind == MS_E_NAME ? ms_names_span(e->ctx->program->names, expr->u.call.callee->u.sym) : (MsSpan){0};
    SVal out = {.valid = true, .ty = res_ty, .inner = MS_ARENA_NEW(e->ctx->arena, SVal)};
    if (ms_span_is_text(cname, "error")) {
      out.present = smt_lit("false");
      *out.inner = (SVal){.valid = true, .atom = smt_lit("0")};
      return out;
    }
    out.present = smt_lit("true");
    *out.inner = expr->u.call.args.len == 1 ? smt_eval_expr(e, expr->u.call.args.ptr[0].value) : (SVal){.valid = true, .atom = smt_lit("0")};
    out.valid = out.inner->valid;
    return out;
  }
  /* Set() constructor. */
  if (ms_ty_is(&e->ctx->program->types, res_ty, MS_BUILTIN_Set) && expr->u.call.args.len == 0) {
    const MsSpan es = smt_sort_of(e, ms_ty_args(&e->ctx->program->types, res_ty)[0]);
    if (es.len > 0) {
      return (SVal){.valid = true, .ty = res_ty,
                    .atom = ms_message_format(e->ctx->arena, "((as const (Array %S Bool)) false)", es),
                    .size = smt_lit("0")};
    }
  }
  /* Struct type constructor (and automatic T.invariant() check!). */
  if (call->constructor && ms_ty_kind(&e->ctx->program->types, res_ty) == MS_TY_TYPE) {
    SVal out = {.valid = true, .ty = res_ty, .field_count = call->arg_count};
    out.fields = MS_ARENA_NEW_ARRAY(e->ctx->arena, SVal, call->arg_count + 1);
    for (uint32_t i = 0; i < call->arg_count; i++) {
      out.fields[i] = eval_call_arg(e, expr, call, i);
      if (!out.fields[i].valid) out.valid = false;
    }
    const MsTypeLaw *law = ms_verify_law_for_ty(e->ctx, res_ty);
    if (law != NULL && law->invariant != NULL && out.valid) {
      SVal tmp = out;
      const SVal inv = smt_invoke_inline(e, law->invariant->module, &law->invariant->source->func, &tmp, false, false,
                                         NULL, 0, ms_ty_result(&e->ctx->program->types, law->invariant->ty));
      MsStrBuild tn = ms_strbuild_new();
      ms_ty_show(&tn, e->ctx->program->names, &e->ctx->program->types, res_ty);
      const MsSpan lbl = ms_message_format(e->ctx->arena, "`%S.invariant()` on construction", ms_strbuild_span(&tn));
      ms_strbuild_free(&tn);
      if (!e->incomplete && inv.valid && inv.atom.len > 0) {
        smt_emit_vc(e, file, expr->pos, lbl, smt_and(e, smt_active(e), smt_not(e, inv.atom)), false);
      } else {
        smt_report_unverified(e, file, expr->pos, lbl);
      }
    }
    return out;
  }
  /* Method calls (built-in or user-defined). */
  if (expr->u.call.callee->kind == MS_E_MEMBER) {
    const MsExpr *recv_expr = expr->u.call.callee->u.member.left;
    const MsSpan mname = ms_names_span(e->ctx->program->names, expr->u.call.callee->u.member.name);
    SVal recv = smt_eval_expr(e, recv_expr);
    if (recv.valid && recv.ty != MS_TY_NONE) {
      if (ms_span_is_text(mname, "clone") && expr->u.call.args.len == 0) return recv;
      const MsTyTable *tt = &e->ctx->program->types;
      if (ms_ty_is(tt, recv.ty, MS_BUILTIN_Result)) {
        if (ms_span_is_text(mname, "is_ok") && recv.present.len > 0) return (SVal){.valid = true, .ty = res_ty, .atom = recv.present};
        if (ms_span_is_text(mname, "is_error") && recv.present.len > 0) return (SVal){.valid = true, .ty = res_ty, .atom = smt_not(e, recv.present)};
        if (ms_span_is_text(mname, "get_or") && expr->u.call.args.len == 1 && recv.present.len > 0 && recv.inner != NULL) {
          return sval_ite(e, recv.present, *recv.inner, smt_eval_expr(e, expr->u.call.args.ptr[0].value));
        }
      }
      if (ms_ty_is(tt, recv.ty, MS_BUILTIN_Optional) && ms_span_is_text(mname, "get_or") &&
          expr->u.call.args.len == 1 && recv.present.len > 0 && recv.inner != NULL) {
        return sval_ite(e, recv.present, *recv.inner, smt_eval_expr(e, expr->u.call.args.ptr[0].value));
      }
      if (ms_builtin_is_int((MsBuiltin)ms_ty_row(tt, recv.ty)->builtin) && recv.atom.len > 0) {
        if (ms_span_is_text(mname, "abs")) {
          return (SVal){.valid = true, .ty = res_ty,
                        .atom = ms_message_format(e->ctx->arena, "(ite (< %S 0) (- %S) %S)", recv.atom, recv.atom, recv.atom)};
        }
        if ((ms_span_is_text(mname, "min") || ms_span_is_text(mname, "max")) && expr->u.call.args.len == 1) {
          const SVal o = smt_eval_expr(e, expr->u.call.args.ptr[0].value);
          if (o.valid && o.atom.len > 0) {
            return (SVal){.valid = true, .ty = res_ty,
                          .atom = ms_message_format(e->ctx->arena, "(ite (%s %S %S) %S %S)",
                                                    ms_span_is_text(mname, "min") ? "<" : ">", recv.atom, o.atom, recv.atom, o.atom)};
          }
        }
      }
      if (ms_ty_is(tt, recv.ty, MS_BUILTIN_String) && recv.atom.len > 0) {
        const SVal r = eval_string_method(e, expr, mname, recv, res_ty);
        if (r.valid) return r;
      }
      if (ms_ty_is(tt, recv.ty, MS_BUILTIN_List) && recv.atom.len > 0) {
        const SVal r = eval_list_method(e, expr, recv_expr, mname, recv, res_ty);
        if (r.valid) return r;
      }
      if ((ms_ty_is(tt, recv.ty, MS_BUILTIN_Map) || ms_ty_is(tt, recv.ty, MS_BUILTIN_Set)) && recv.size.len > 0) {
        const SVal r = eval_map_set_method(e, expr, recv_expr, mname, recv, ms_ty_is(tt, recv.ty, MS_BUILTIN_Map), res_ty);
        if (r.valid) return r;
      }
      if (call->callee.kind == MS_REF_METHOD) {
        const MsMethodEntry *me = ms_check_method_at(e->ctx->program, call->callee.decl.module, call->callee.decl.node);
        if (me != NULL && me->source != NULL && !me->source->func.external) {
          const uint32_t nargs = call->arg_count > 0 ? call->arg_count - 1 : 0;
          SVal *args = MS_ARENA_NEW_ARRAY(e->ctx->arena, SVal, nargs + 1);
          for (uint32_t i = 0; i < nargs; i++) args[i] = eval_call_arg(e, expr, call, i + 1);
          SVal recv_after = recv;
          const SVal res = smt_invoke_inline(e, me->module, &me->source->func, &recv_after, me->source->mutating, true,
                                             args, nargs, res_ty);
          if (me->source->mutating && !smt_update_place(e, recv_expr, recv_after)) e->incomplete = true;
          return res;
        }
      }
    }
  }
  /* Direct user function call. */
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsFunc *fn = find_fn_decl(e->ctx->program, call->callee.decl.module, call->callee.decl.node);
    if (fn != NULL) {
      SVal *args = MS_ARENA_NEW_ARRAY(e->ctx->arena, SVal, call->arg_count + 1);
      for (uint32_t i = 0; i < call->arg_count; i++) args[i] = eval_call_arg(e, expr, call, i);
      return smt_invoke_inline(e, call->callee.decl.module, fn, NULL, false, true, args, call->arg_count, res_ty);
    }
  }
  /* Dynamic interface call: opaque fresh symbolic value of `res_ty`. */
  if (call->callee.kind == MS_REF_OPERATION) return sval_fresh(e, res_ty, (MsSpan){0}, false, 0);
  return (SVal){0};
}

static SVal eval_match(SmtEnv *e, const MsExpr *expr, MsTy res_ty) {
  const MsFacts *facts = &e->ctx->program->modules.ptr[e->module].facts;
  const SVal scrut = smt_eval_expr(e, expr->u.match.scrutinee);
  if (!scrut.valid) { e->incomplete = true; return (SVal){0}; }
  const MsSpan saved_pc = e->pc;
  MsSpan unmatched = smt_lit("true");
  SVal acc = {.valid = true, .ty = res_ty, .atom = smt_lit("0")};
  bool has_acc = false;
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    MsSpan cond = unmatched;
    bool bind_payload = false;
    if (arm->path != NULL) {
      const MsRef *ref = arm->id < facts->node_count ? ms_facts_ref(facts, arm->id) : NULL;
      if (ref == NULL && arm->path->id < facts->node_count) ref = ms_facts_ref(facts, arm->path->id);
      const MsSpan pname = arm->path->kind == MS_E_NAME ? ms_names_span(e->ctx->program->names, arm->path->u.sym) : (MsSpan){0};
      MsSpan arm_eq = {0};
      if (ms_span_is_text(pname, "_")) {
        arm_eq = smt_lit("true");
      } else if (ms_span_is_text(pname, "null") && scrut.present.len > 0) {
        arm_eq = smt_not(e, scrut.present);
      } else if (ms_span_is_text(pname, "ok") && scrut.present.len > 0) {
        arm_eq = scrut.present; bind_payload = true;
      } else if (ms_span_is_text(pname, "error") && scrut.present.len > 0) {
        arm_eq = smt_not(e, scrut.present);
      } else if (ref != NULL && ref->kind == MS_REF_CASE && scrut.atom.len > 0) {
        arm_eq = ms_message_format(e->ctx->arena, "(= %S %u)", scrut.atom, ref->index);
      } else if (arm->bare && scrut.present.len > 0) {
        arm_eq = scrut.present; bind_payload = true;
      } else {
        const SVal pv = smt_eval_expr(e, arm->path);
        arm_eq = sval_eq(e, scrut, pv);
      }
      if (arm_eq.len == 0) { e->incomplete = true; break; }
      cond = smt_and(e, unmatched, arm_eq);
      unmatched = smt_and(e, unmatched, smt_not(e, arm_eq));
    } else {
      unmatched = smt_lit("false");
    }
    const size_t saved_locals = e->locals.len;
    e->pc = smt_and(e, saved_pc, cond);
    if (bind_payload && scrut.inner != NULL) {
      if (arm->bindings.len == 1) smt_bind_local(e, arm->bindings.ptr[0].name, *scrut.inner);
      else if (arm->bare && arm->path != NULL && arm->path->kind == MS_E_NAME) smt_bind_local(e, arm->path->u.sym, *scrut.inner);
    }
    if (arm->body.len > 0) smt_exec_stmts(e, arm->body);
    if (arm->value != NULL) {
      const SVal val = smt_eval_expr(e, arm->value);
      if (val.valid) {
        acc = has_acc ? sval_ite(e, cond, val, acc) : val;
        has_acc = true;
      } else { e->incomplete = true; }
    }
    e->locals.len = saved_locals;
  }
  e->pc = saved_pc;
  return acc;
}

static MsSpan to_smt_str(SmtEnv *e, SVal v) {
  if (!v.valid || v.atom.len == 0) return (MsSpan){0};
  const MsTyTable *t = &e->ctx->program->types;
  if (v.ty != MS_TY_NONE && ms_ty_is(t, v.ty, MS_BUILTIN_String)) return v.atom;
  if (v.ty != MS_TY_NONE && ms_ty_is(t, v.ty, MS_BUILTIN_Bool)) {
    return ms_message_format(e->ctx->arena, "(ite %S \"true\" \"false\")", v.atom);
  }
  if (v.ty != MS_TY_NONE && ms_builtin_is_int((MsBuiltin)ms_ty_row(t, v.ty)->builtin)) {
    return ms_message_format(e->ctx->arena, "(ite (< %S 0) (str.++ \"-\" (str.from_int (- %S))) (str.from_int %S))",
                             v.atom, v.atom, v.atom);
  }
  return (MsSpan){0};
}

SVal smt_eval_expr(SmtEnv *e, const MsExpr *expr) {
  if (expr == NULL) return (SVal){0};
  const MsFacts *facts = &e->ctx->program->modules.ptr[e->module].facts;
  const MsTy ty = expr->id < facts->node_count ? ms_facts_type(facts, expr->id) : MS_TY_NONE;
  const MsConversion *conv = expr->id < facts->node_count ? ms_facts_conversion(facts, expr->id) : NULL;

  MsExpr *idx_left = NULL, *idx_arg = NULL;
  if (ms_expr_index(expr, &idx_left, &idx_arg)) {
    const SVal coll = smt_eval_expr(e, idx_left);
    const SVal idx = smt_eval_expr(e, idx_arg);
    if (!coll.valid || !idx.valid || idx.atom.len == 0) { e->incomplete = true; return (SVal){0}; }
    if (ms_ty_is(&e->ctx->program->types, coll.ty, MS_BUILTIN_List) && coll.atom.len > 0) {
      const MsSpan in_b = ms_message_format(e->ctx->arena, "(and (>= %S 0) (< %S (seq.len %S)))", idx.atom, idx.atom, coll.atom);
      smt_emit_vc(e, e->ctx->program->modules.ptr[e->module].file, expr->pos, smt_lit("list index bounds"),
                  smt_and(e, smt_active(e), smt_not(e, in_b)), false);
      return (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(seq.nth %S %S)", coll.atom, idx.atom)};
    }
    if (ms_ty_is(&e->ctx->program->types, coll.ty, MS_BUILTIN_Map) && coll.present.len > 0 && coll.atom.len > 0) {
      SVal out = {.valid = true, .ty = ty, .present = ms_message_format(e->ctx->arena, "(select %S %S)", coll.present, idx.atom)};
      out.inner = MS_ARENA_NEW(e->ctx->arena, SVal);
      *out.inner = (SVal){.valid = true, .ty = ms_ty_args(&e->ctx->program->types, coll.ty)[1],
                          .atom = ms_message_format(e->ctx->arena, "(select %S %S)", coll.atom, idx.atom)};
      return out;
    }
    e->incomplete = true;
    return (SVal){0};
  }

  SVal out = {0};
  switch ((MsExprKind)expr->kind) {
  case MS_E_NUMBER: {
    const MsSpan raw = ms_names_span(e->ctx->program->names, expr->u.sym);
    MsSpan parsed = {0};
    if (smt_is_float_ty(e->ctx->program, ty)) {
      if (smt_parse_float_lit(e, raw, ty, &parsed)) out = (SVal){.valid = true, .ty = ty, .atom = parsed};
      else e->incomplete = true;
    } else if (smt_parse_int_lit(e, raw, &parsed)) {
      out = (SVal){.valid = true, .ty = ty, .atom = parsed};
    } else {
      e->incomplete = true;
    }
    break;
  }
  case MS_E_BOOL: out = (SVal){.valid = true, .ty = ty, .atom = smt_lit(expr->u.flag ? "true" : "false")}; break;
  case MS_E_VOID: out = (SVal){.valid = true, .ty = ty, .atom = smt_lit("0")}; break;
  case MS_E_TEXT: {
    if (expr->u.text.len == 0) { out = (SVal){.valid = true, .ty = ty, .atom = smt_lit("\"\"")}; break; }
    MsSpan acc = {0};
    bool ok = true;
    for (uint32_t i = 0; i < expr->u.text.len; i++) {
      const MsSpan part = expr->u.text.ptr[i].expr == NULL
                              ? smt_escape_string(e, expr->u.text.ptr[i].lit)
                              : to_smt_str(e, smt_eval_expr(e, expr->u.text.ptr[i].expr));
      if (part.len == 0) { ok = false; break; }
      acc = acc.len == 0 ? part : ms_message_format(e->ctx->arena, "(str.++ %S %S)", acc, part);
    }
    if (ok && acc.len > 0) out = (SVal){.valid = true, .ty = ty, .atom = acc};
    else e->incomplete = true;
    break;
  }
  case MS_E_LIST: {
    const MsSpan lsort = smt_sort_of(e, ty);
    if (lsort.len == 0) { e->incomplete = true; break; }
    if (expr->u.list.len == 0) {
      out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(as seq.empty %S)", lsort)};
      break;
    }
    MsSpan acc = {0};
    bool ok = true;
    for (uint32_t i = 0; i < expr->u.list.len; i++) {
      const SVal el = smt_eval_expr(e, expr->u.list.ptr[i]);
      if (!el.valid || el.atom.len == 0) { ok = false; break; }
      const MsSpan unit = ms_message_format(e->ctx->arena, "(seq.unit %S)", el.atom);
      acc = acc.len == 0 ? unit : ms_message_format(e->ctx->arena, "(seq.++ %S %S)", acc, unit);
    }
    if (ok) out = (SVal){.valid = true, .ty = ty, .atom = acc};
    else e->incomplete = true;
    break;
  }
  case MS_E_MAP: {
    if (!ms_ty_is(&e->ctx->program->types, ty, MS_BUILTIN_Map)) { e->incomplete = true; break; }
    const MsSpan ks = smt_sort_of(e, ms_ty_args(&e->ctx->program->types, ty)[0]);
    const MsSpan vs = smt_sort_of(e, ms_ty_args(&e->ctx->program->types, ty)[1]);
    if (ks.len == 0 || vs.len == 0) { e->incomplete = true; break; }
    MsSpan pres = ms_message_format(e->ctx->arena, "((as const (Array %S Bool)) false)", ks);
    MsSpan vals = smt_fresh_sym_span(e, ms_message_format(e->ctx->arena, "(Array %S %S)", ks, vs), (MsSpan){0}, ty, false);
    MsSpan sz = smt_lit("0");
    bool ok = true;
    for (uint32_t i = 0; i < expr->u.map.len; i++) {
      const SVal kv = smt_eval_expr(e, expr->u.map.ptr[i].key);
      const SVal vv = smt_eval_expr(e, expr->u.map.ptr[i].value);
      if (!kv.valid || !vv.valid || kv.atom.len == 0 || vv.atom.len == 0) { ok = false; break; }
      const MsSpan had = ms_message_format(e->ctx->arena, "(select %S %S)", pres, kv.atom);
      pres = ms_message_format(e->ctx->arena, "(store %S %S true)", pres, kv.atom);
      vals = ms_message_format(e->ctx->arena, "(store %S %S %S)", vals, kv.atom, vv.atom);
      sz = ms_message_format(e->ctx->arena, "(ite %S %S (+ %S 1))", had, sz, sz);
    }
    if (ok) out = (SVal){.valid = true, .ty = ty, .present = pres, .atom = vals, .size = sz};
    else e->incomplete = true;
    break;
  }
  case MS_E_NAME: {
    const MsSpan name = ms_names_span(e->ctx->program->names, expr->u.sym);
    if (ms_span_is_text(name, "null")) {
      out = (SVal){.valid = true, .ty = ty, .present = smt_lit("false"), .inner = MS_ARENA_NEW(e->ctx->arena, SVal)};
      *out.inner = (SVal){.valid = true, .atom = smt_lit("0")};
      break;
    }
    const MsRef *ref = expr->id < facts->node_count ? ms_facts_ref(facts, expr->id) : NULL;
    if (ref != NULL && ref->kind == MS_REF_CASE) {
      out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "%u", ref->index)};
      break;
    }
    Binding *b = smt_find_local(e, expr->u.sym);
    if (b != NULL) out = b->val;
    break;
  }
  case MS_E_MEMBER: {
    const MsRef *ref = expr->id < facts->node_count ? ms_facts_ref(facts, expr->id) : NULL;
    if (ref != NULL && ref->kind == MS_REF_CASE) {
      out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "%u", ref->index)};
      break;
    }
    const SVal left = smt_eval_expr(e, expr->u.member.left);
    if (left.valid && left.field_count > 0) {
      const int32_t fi = smt_field_index(e->ctx->program, left.ty, expr->u.member.name);
      if (fi >= 0 && (uint32_t)fi < left.field_count) out = left.fields[fi];
    }
    break;
  }
  case MS_E_UNARY: {
    const SVal inner = smt_eval_expr(e, expr->u.bin.left);
    if (!inner.valid) break;
    if (expr->op == MS_U_NOT && inner.atom.len > 0) {
      out = (SVal){.valid = true, .ty = ty, .atom = smt_not(e, inner.atom)};
    } else if (expr->op == MS_U_NEG && inner.atom.len > 0) {
      const char *neg = smt_is_float_ty(e->ctx->program, ty) ? "(fp.neg %S)" : "(- %S)";
      out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, neg, inner.atom)};
    } else if (expr->op == MS_U_PLUS) {
      out = inner;
    } else if (expr->op == MS_U_TRY && inner.present.len > 0 && inner.inner != NULL) {
      const MsSpan fail_path = smt_and(e, smt_active(e), smt_not(e, inner.present));
      SVal err_val = {.valid = true, .ty = e->ret_ty, .present = smt_lit("false"), .inner = MS_ARENA_NEW(e->ctx->arena, SVal)};
      *err_val.inner = (SVal){.valid = true, .atom = smt_lit("0")};
      e->ret_val = e->has_ret ? sval_ite(e, fail_path, err_val, e->ret_val) : err_val;
      e->has_ret = true;
      e->returned = smt_or(e, e->returned, fail_path);
      out = *inner.inner;
    }
    break;
  }
  case MS_E_BINARY: {
    const SVal l = smt_eval_expr(e, expr->u.bin.left);
    const SVal r = smt_eval_expr(e, expr->u.bin.right);
    if (!l.valid || !r.valid) break;
    if (expr->op == MS_B_EQ || expr->op == MS_B_NE) {
      const MsSpan eq = sval_eq(e, l, r);
      if (eq.len > 0) out = (SVal){.valid = true, .ty = ty, .atom = expr->op == MS_B_EQ ? eq : smt_not(e, eq)};
      break;
    }
    if (l.atom.len == 0 || r.atom.len == 0) break;
    if (l.ty != MS_TY_NONE && ms_ty_is(&e->ctx->program->types, l.ty, MS_BUILTIN_String)) {
      if (expr->op == MS_B_ADD) out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(str.++ %S %S)", l.atom, r.atom)};
      else if (expr->op == MS_B_LT) out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(str.< %S %S)", l.atom, r.atom)};
      else if (expr->op == MS_B_LE) out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(str.<= %S %S)", l.atom, r.atom)};
      else if (expr->op == MS_B_GT) out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(str.< %S %S)", r.atom, l.atom)};
      else if (expr->op == MS_B_GE) out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(str.<= %S %S)", r.atom, l.atom)};
      else e->incomplete = true;
      break;
    }
    if (smt_is_float_ty(e->ctx->program, l.ty)) {
      const char *fop = expr->op == MS_B_ADD ? "fp.add RNE" : expr->op == MS_B_SUB ? "fp.sub RNE"
                        : expr->op == MS_B_MUL ? "fp.mul RNE" : expr->op == MS_B_DIV ? "fp.div RNE"
                        : expr->op == MS_B_LT ? "fp.lt" : expr->op == MS_B_LE ? "fp.leq"
                        : expr->op == MS_B_GT ? "fp.gt" : expr->op == MS_B_GE ? "fp.geq" : NULL;
      if (fop != NULL) out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(%s %S %S)", fop, l.atom, r.atom)};
      else e->incomplete = true;
      break;
    }
    if (expr->op == MS_B_DIV || expr->op == MS_B_REM) {
      const MsSpan nonzero = ms_message_format(e->ctx->arena, "(not (= %S 0))", r.atom);
      smt_emit_vc(e, e->ctx->program->modules.ptr[e->module].file, expr->pos, smt_lit("division by zero"),
                  smt_and(e, smt_active(e), smt_not(e, nonzero)), false);
      out = (SVal){.valid = true, .ty = ty, .atom = expr->op == MS_B_DIV ? smt_trunc_div(e, l.atom, r.atom) : smt_trunc_rem(e, l.atom, r.atom)};
      break;
    }
    const char *op = expr->op == MS_B_AND ? "and" : expr->op == MS_B_OR ? "or"
                     : expr->op == MS_B_LT ? "<" : expr->op == MS_B_LE ? "<="
                     : expr->op == MS_B_GT ? ">" : expr->op == MS_B_GE ? ">="
                     : expr->op == MS_B_ADD ? "+" : expr->op == MS_B_SUB ? "-"
                     : expr->op == MS_B_MUL ? "*" : NULL;
    if (op != NULL) out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(%s %S %S)", op, l.atom, r.atom)};
    break;
  }
  case MS_E_CALL: out = eval_call(e, expr, ty); break;
  case MS_E_MATCH: out = eval_match(e, expr, ty); break;
  default: break;
  }
  if (out.valid && conv != NULL && conv->kind == MS_CONV_OPTIONAL_WRAP && out.present.len == 0) {
    SVal wrapped = {.valid = true, .ty = conv->to, .present = smt_lit("true"), .inner = MS_ARENA_NEW(e->ctx->arena, SVal)};
    *wrapped.inner = out;
    out = wrapped;
  }
  return out;
}
