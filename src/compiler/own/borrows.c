/* compiler/own/borrows.c: views put where an owner is needed (see own_table.h). */
#include "compiler/own/own_table.h"

#include "compiler/check/properties.h"

/* ---- views kept by a position that would own them ---- */

void own_kept_closures(const Own *pass, const MsExpr *call, MsExprPtrList *out) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL || !ms_own_is_fn_or_method(fact->callee.kind)) return;
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *value = call->u.call.args.ptr[i].value;
    uint32_t at = 0;
    if (value->kind == MS_E_LAMBDA && ms_facts_use(pass->facts, value->id) == MS_USE_BORROW &&
        ms_own_call_arg_for(fact, value, &at) != NULL && (fact->args[at].flags & MS_PARAM_MOVE) != 0) {
      ms_expr_ptr_list_push(out, value);
    }
  }
}

bool own_declares_view(const Own *pass, const MsExpr *value) {
  const MsCall *called = value != NULL && value->kind == MS_E_CALL ? ms_facts_call(pass->facts, value->id) : NULL;
  if (called != NULL && ms_own_fn_returns_ref(&pass->program->types, called->callee_ty)) return true;
  const MsFunc *declared = called != NULL ? ms_own_find_func(pass->program, &called->callee) : NULL;
  return declared != NULL && declared->result != NULL &&
         (declared->result->is_ref ||
          ((ms_own_type_named(pass->program, declared->result, "Result") ||
            ms_own_type_named(pass->program, declared->result, "Nullable")) &&
           ms_own_written_ok_is_ref(pass->program, declared->result)));
}

bool own_declared_view_call(Own *pass, const MsExpr *value, bool written_only) {
  if (value != NULL && (ms_own_is_try(value) || (value->kind == MS_E_BINARY && value->op == MS_B_OR))) {
    return own_declared_view_call(pass, value->u.bin.left, written_only);
  }
  const MsCall *called = value != NULL && value->kind == MS_E_CALL ? ms_facts_call(pass->facts, value->id) : NULL;
  if (called == NULL) return false;
  if (own_declares_view(pass, value)) return true;
  if (called->callee.kind != MS_REF_FUNCTION && value->u.call.callee->kind == MS_E_MEMBER &&
      ms_own_is_value_ref(called->callee.kind) && ms_own_call_borrows(pass->program, called, 0) &&
      own_declared_view_call(pass, value->u.call.callee->u.member.left, written_only)) {
    return true;
  }
  return !written_only && ms_own_is_fn_or_method(called->callee.kind) &&
         ms_own_result_is_borrowed(pass->program, called->callee.decl.module, called->callee.decl.node);
}

static const MsExpr *kept_call(const MsExpr *expr) {
  expr = ms_own_strip_try(expr);
  return expr->kind == MS_E_CALL ? expr : NULL;
}

static bool rooted_at_self(const Own *pass, const MsExpr *place) {
  place = ms_own_member_root(place);
  return ms_own_is_name(place) && ms_span_is_text(ms_names_span(pass->program->names, place->u.sym), "self");
}

static bool borrows_temporary(Own *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  const MsExpr *recv_expr = ms_own_call_receiver(call);
  if (fact == NULL || !ms_own_is_value_ref(fact->callee.kind) || recv_expr == NULL ||
      !ms_own_call_borrows(pass->program, fact, 0) || ms_own_takes_payload(pass->program, pass->facts, call)) {
    return false;
  }
  const MsExpr *receiver = kept_call(recv_expr);
  const MsCall *made = receiver != NULL ? ms_facts_call(pass->facts, receiver->id) : NULL;
  OwnLeaf ignored = {0};
  return made != NULL && ms_own_is_value_ref(made->callee.kind) && ms_class_owns_memory(pass->facts, pass->classes, receiver) &&
         !own_origin(pass, receiver, &ignored);
}

void own_note_keep(Own *pass, const MsExpr *kept) {
  if (kept == NULL) return;
  if (ms_own_is_optional_or(pass->program, pass->facts, kept)) {
    own_note_keep(pass, kept->u.bin.left); own_note_keep(pass, kept->u.bin.right);
    return;
  }
  if (kept->kind == MS_E_MATCH) {
    for (uint32_t arm = 0; arm < kept->u.match.arms.len; arm++) own_note_keep(pass, kept->u.match.arms.ptr[arm]->value);
    return;
  }
  if (!ms_class_owns_memory(pass->facts, pass->classes, kept) ||
      ms_own_look_record(pass->program, ms_facts_type(pass->facts, kept->id))) {
    return;
  }
  const MsExpr *call = kept_call(kept);
  OwnKeep keep = {.kept = call};
  if (call != NULL && own_origin(pass, call, &keep.source) && !rooted_at_self(pass, keep.source.place)) {
    own_keep_list_push(&pass->keeps, keep);
  } else if (call != NULL && ms_own_declared_ref_result(pass->program, &ms_facts_call(pass->facts, call->id)->callee) &&
             borrows_temporary(pass, call)) {
    OWN_REPORT(pass, OWN_TIER_BORROWS, call->pos,
               "`%E` borrows a temporary value that is gone when this statement ends; bind the owner to a name first and borrow from that name, or build the value you keep directly",
               call);
  }
}

static void note_call_keeps(Own *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  const MsExpr *recv = ms_own_call_receiver(call);
  const bool constructor = ms_bind_is_constructor(pass->facts, call);
  if (pass->ref_result && fact != NULL && fact->callee.kind == MS_REF_CASE) return;
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *value = call->u.call.args.ptr[i].value;
    uint32_t at = 0;
    const MsCallArg *arg = fact != NULL ? ms_own_call_arg_for(fact, value, &at) : NULL;
    if (!(constructor && arg != NULL && ms_own_look_arg(pass->program, fact, at)) &&
        (constructor || (arg != NULL && (arg->flags & MS_PARAM_MOVE) != 0))) {
      own_note_keep(pass, value);
    }
  }
  if (fact != NULL && fact->arg_count != 0 && recv != NULL && fact->args[0].source == MS_ARG_WRITTEN &&
      fact->args[0].node.node == recv->id &&
      ((fact->args[0].flags & MS_PARAM_MOVE) != 0 || ms_own_consuming_method(pass->program, &fact->callee)) &&
      !ms_own_result_is_borrowed(pass->program, fact->callee.decl.module, fact->callee.decl.node)) {
    own_note_keep(pass, recv);
  }
}

static bool match_names_places(const Own *pass, const MsExpr *expr) {
  bool yields = false;
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    if (arm->value == NULL) {
      if (arm->body.len == 0 || arm->body.ptr[arm->body.len - 1]->kind != MS_S_RETURN) return false;
      continue;
    }
    const MsExprKind k = (MsExprKind)arm->value->kind;
    const bool lit = k == MS_E_TEXT && (arm->value->u.text.len == 0 || (arm->value->u.text.len == 1 && arm->value->u.text.ptr[0].expr == NULL));
    if (arm->body.len != 0 || (k != MS_E_NAME && k != MS_E_MEMBER && !lit) || ms_facts_use(pass->facts, arm->value->id) == MS_USE_MOVE) {
      return false;
    }
    yields = true;
  }
  return yields;
}

void own_note_keeps(Own *pass, const MsExpr *expr) {
  if (expr->kind == MS_E_CALL) note_call_keeps(pass, expr);
  else if (expr->kind == MS_E_LIST) for (uint32_t i = 0; i < expr->u.list.len; i++) own_note_keep(pass, expr->u.list.ptr[i]);
  else if (expr->kind == MS_E_MAP) {
    for (uint32_t i = 0; i < expr->u.map.len; i++) { own_note_keep(pass, expr->u.map.ptr[i].key); own_note_keep(pass, expr->u.map.ptr[i].value); }
  } else if (expr->kind == MS_E_MATCH && ms_facts_type(pass->facts, expr->id) != MS_TY_NONE && !match_names_places(pass, expr)) {
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      if (expr->u.match.arms.ptr[i]->value != NULL) own_note_keep(pass, expr->u.match.arms.ptr[i]->value);
    }
  }
}

static bool returned_view(const Own *pass, const MsExpr *value, MsName *local) {
  const MsExpr *callee = value->kind == MS_E_CALL ? value->u.call.callee : NULL;
  const MsCall *fact = callee != NULL ? ms_facts_call(pass->facts, value->id) : NULL;
  if (fact == NULL || callee->kind != MS_E_MEMBER || ms_own_is_fn_or_method(fact->callee.kind)) return false;
  const MsTyTable *types = &pass->program->types;
  const MsTy ty = ms_facts_type(pass->facts, value->id);
  if (!ms_own_declared_ref_result(pass->program, &fact->callee) || ty == MS_TY_NONE ||
      (!ms_ty_is(types, ty, MS_BUILTIN_Bytes) && !ms_ty_is(types, ty, MS_BUILTIN_String))) {
    return false;
  }
  const MsExpr *root = ms_own_member_root(callee->u.member.left);
  uint32_t binding = 0;
  if (!ms_own_is_name(root) || !ms_bind_of(pass->facts, root->id, &binding)) return false;
  *local = root->u.sym;
  return true;
}

static bool describe_returned(Own *pass, const MsExpr *value, MsStrBuild *text) {
  MsName local = 0;
  const MsTy ty = ms_facts_type(pass->facts, value->id);
  const MsNativeGet get = ty == MS_TY_NONE ? MS_NATIVE_GET_NONE : ms_own_native_get(pass->program, pass->facts, value);
  if (!pass->ref_result && returned_view(pass, value, &local)) {
    const MsSpan name = ms_names_span(pass->program->names, local);
    ms_own_appendf(pass->program, text,
                   "cannot return a view of `%S`: a returned `%s` is owned and a view only borrows `%S`; return the owner itself (`move` it at its last use), build the result directly, or return the view with a `hold` parameter and `&` result so the caller borrows it too",
                   name, ms_ty_is(&pass->program->types, ty, MS_BUILTIN_Bytes) ? "Bytes" : "String", name);
    return true;
  }
  if (!pass->ref_result && value->kind == MS_E_CALL && value->u.call.callee->kind == MS_E_MEMBER &&
      (ms_ty_is(&pass->program->types, ty, MS_BUILTIN_Bytes) || ms_ty_is(&pass->program->types, ty, MS_BUILTIN_String)) &&
      ms_own_declared_ref_result(pass->program, &ms_facts_call(pass->facts, value->id)->callee) && borrows_temporary(pass, value)) {
    ms_own_appendf(pass->program, text,
                   "`%E` borrows a temporary value that is gone when this function returns; return the owner itself or build the result directly, or declare the result `&` with a `hold` parameter so the caller keeps the owner",
                   value);
    return true;
  }
  const bool ref_read = ms_own_call_receiver(value) != NULL && ms_facts_call(pass->facts, value->id) != NULL &&
                        ms_own_declared_ref_result(pass->program, &ms_facts_call(pass->facts, value->id)->callee);
  const MsExpr *receiver = get == MS_NATIVE_GET_NONE && !ref_read ? NULL : value->u.call.callee->u.member.left;
  if ((get == MS_NATIVE_GET_LIST || get == MS_NATIVE_GET_MAP || ref_read) && ms_check_holds_resource(pass->program, ty)) {
    ms_own_appendf(pass->program, text,
                   "`%E` reads an element that `%E` keeps, and this position would close it a second time; use it in place",
                   value, receiver);
    return true;
  }
  const bool nullable_or = value->kind == MS_E_BINARY && value->op == MS_B_OR &&
                           ms_ty_is(&pass->program->types, ms_facts_type(pass->facts, value->u.bin.left->id), MS_BUILTIN_Nullable);
  if (nullable_or) receiver = value->u.bin.left;
  if ((get == MS_NATIVE_GET_PAYLOAD || nullable_or) && receiver->kind == MS_E_MEMBER &&
      ms_own_is_move_ty(pass->classes, ty) && !ms_check_property(pass->program, ty, MS_PROPERTY_CLONABLE)) {
    ms_own_appendf(pass->program, text,
                   "cannot move `%E%s` out: it is read in place from `%E`, which keeps it; it has one owner and no `clone`, so use it in place or move `%E` itself",
                   nullable_or ? receiver : value, nullable_or ? " or .." : "", receiver, receiver);
    return true;
  }
  return false;
}

static bool lends_collection(const Own *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL || call->u.call.callee->kind != MS_E_MEMBER || ms_own_is_fn_or_method(fact->callee.kind)) return false;
  const MsSpan name = ms_names_span(pass->program->names, call->u.call.callee->u.member.name);
  return ms_span_is_text(name, "keys") || ms_span_is_text(name, "values") || ms_span_is_text(name, "slice") ||
         ms_span_is_text(name, "split") || ms_span_is_text(name, "lines") || ms_span_is_text(name, "chars");
}

void own_note_return(Own *pass, const MsStmt *stmt) {
  if (stmt->u.expr == NULL) return;
  if (pass->lambdas != 0) {
    MsName local = 0;
    const bool written_ref = pass->outer != NULL &&
                             ((pass->outer->u.lambda.result != NULL && pass->outer->u.lambda.result->is_ref) ||
                              ms_ty_result_ref(&pass->program->types, ms_facts_type(pass->facts, pass->outer->id)));
    if (!written_ref && returned_view(pass, stmt->u.expr, &local)) {
      own_keep_list_push(&pass->keeps, (OwnKeep){.kept = stmt->u.expr, .returned = true});
    }
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  if (describe_returned(pass, stmt->u.expr, &text)) own_keep_list_push(&pass->keeps, (OwnKeep){.kept = stmt->u.expr, .returned = true});
  else {
    const MsExpr *call = kept_call(stmt->u.expr);
    if (call != NULL && lends_collection(pass, call)) own_note_keep(pass, stmt->u.expr);
  }
  ms_strbuild_free(&text);
}

static MsName call_name(const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  return callee->kind == MS_E_MEMBER ? callee->u.member.name : callee->u.sym;
}

static void report_keep(Own *pass, const OwnKeep *keep) {
  if (keep->returned) {
    MsStrBuild text = ms_strbuild_new();
    if (describe_returned(pass, keep->kept, &text)) {
      ms_check_report(pass->program, pass->module, keep->kept->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
    } else ms_strbuild_free(&text);
    return;
  }
  if (!lends_collection(pass, keep->source.call) && ms_own_native_get(pass->program, pass->facts, keep->kept) != MS_NATIVE_GET_NONE) {
    ms_own_reportf(pass->program, pass->module, keep->kept->pos,
                   "`%E` reads an element that `%E` keeps, and this position would own it too; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort",
                   keep->kept, keep->kept->u.call.callee->u.member.left);
    return;
  }
  const MsExpr *base = keep->source.call;
  const MsCall *fact = ms_facts_call(pass->facts, base->id);
  const bool native = fact != NULL && !ms_own_is_fn_or_method(fact->callee.kind);
  ms_own_reportf(pass->program, pass->module, keep->kept->pos,
                 native ? "`%N` borrows `%S`, which this position would keep; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort"
                        : "`%N` returns a reference into `%S`, which this position would keep; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort",
                 native ? call_name(base) : call_name(keep->kept), ms_own_place_text(pass->source, keep->source.place));
}

void own_report_keeps(Own *pass) {
  const size_t from = pass->program->diagnostics.len;
  for (size_t i = 0; i < pass->keeps.len; i++) report_keep(pass, &pass->keeps.ptr[i]);
  own_hold(pass, OWN_TIER_BORROWS, from);
}

/* `x := owner.part()` where `owner` is a temporary that closes when the statement ends. */
void own_note_borrowed_temporary(Own *pass, const MsStmt *stmt) {
  const MsExpr *call = stmt->u.bind.value != NULL ? kept_call(stmt->u.bind.value) : NULL;
  const MsCall *fact = call != NULL ? ms_facts_call(pass->facts, call->id) : NULL;
  const MsExpr *recv = ms_own_call_receiver(call);
  if (fact == NULL || recv == NULL || !ms_own_declared_ref_result(pass->program, &fact->callee) || !borrows_temporary(pass, call)) return;
  const MsTy part = ms_facts_type(pass->facts, call->id), owner = ms_facts_type(pass->facts, recv->id);
  const MsName close = ms_names_intern(pass->program->names, ms_span_of_text("close"));
  if (part != MS_TY_NONE && owner != MS_TY_NONE && part != owner && ms_own_close_method(pass->program, owner, close) != NULL &&
      ms_check_holds_resource(pass->program, part) && !ms_check_property(pass->program, part, MS_PROPERTY_CLONABLE)) {
    OWN_REPORT(pass, OWN_TIER_BORROWS, call->pos,
               "`%E` borrows a part of a temporary that closes when this statement ends; bind the owner first and borrow from it",
               call);
  }
}
