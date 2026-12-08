/* compiler/own/moves.c: a moved value used again (see moves.h). */
#include "compiler/own/look_fields.h"
#include "compiler/own/moves.h"
#include "compiler/own/taken.h"

#include "base/alloc.h"
#include "compiler/check/methods.h"
#include "compiler/own/class.h"
#include "compiler/own/entry.h"
#include "compiler/own/own_internal.h"
#include "compiler/own/result_borrows.h"

enum {
  BF_VAR = 1u << 0,
  BF_READ = 1u << 1,
  BF_MOVING = 1u << 2,
  BF_TAKING = 1u << 3,
  BF_PLAINPARAM = 1u << 4,
  BF_VARPARAM = 1u << 5,
  BF_BORROWED = 1u << 6,
  BF_PART = 1u << 7,
  BF_OWNER = 1u << 8,
};

typedef struct Spot {
  MsNode node;
  MsPos pos;
  bool lambda;
} Spot;

MS_LIST_DEFINE(SpotList, spot_list, Spot)

typedef struct Moves {
  MsCheckProgram *program;
  uint32_t module;
  const MsFacts *facts;
  const MsLiveness *live;
  SpotList spots;
  MsClassifier *classes;
  MsArena *arena;
  uint16_t *flags;
  size_t flags_len;
  MsBindIdList touched;
  MsBindIdList outer;
  MsBindIdList marks;
  uint32_t assigning;
  bool ref_result, hold_result;
  uint64_t taken;
  uint32_t depth;
  bool instance;
  const MsTy *subst_vars, *subst_args;
  uint32_t nsubst;
  bool found;
  MsPos at;
  MsName who;
} Moves;

static void flag_set(Moves *pass, uint32_t id, uint16_t bit) {
  if (id < pass->flags_len) {
    if (pass->flags[id] == 0) {
      ms_bind_id_list_push(&pass->touched, id);
    }
    pass->flags[id] = (uint16_t)(pass->flags[id] | bit);
  }
}

static bool flag_has(const Moves *pass, uint32_t id, uint16_t mask) {
  return id < pass->flags_len && (pass->flags[id] & mask) != 0;
}

static void enter_lambda_outer(Moves *pass, const MsExpr *expr) {
  MsBindIdList captures = ms_bind_captures(pass->facts, expr);
  ms_bind_id_list_push(&pass->marks, (uint32_t)pass->outer.len);
  for (size_t i = 0; i < captures.len; i++) {
    ms_bind_id_list_push(&pass->outer, captures.ptr[i]);
  }
  pass->depth++;
  ms_bind_id_list_free(&captures);
}

static void note_expr(void *ctx, const MsExpr *expr) {
  Moves *pass = ctx;
  if (expr->kind == MS_E_NAME || expr->kind == MS_E_LAMBDA) {
    spot_list_push(&pass->spots, (Spot){expr->id, expr->pos, expr->kind == MS_E_LAMBDA});
  }
  if (expr->kind == MS_E_LAMBDA) {
    enter_lambda_outer(pass, expr);
  }
}

static void leave_expr(void *ctx, const MsExpr *expr) {
  Moves *pass = ctx;
  if (expr->kind == MS_E_LAMBDA && pass->depth > 0) {
    pass->depth--;
    if (pass->marks.len > 0) {
      pass->outer.len = pass->marks.ptr[--pass->marks.len];
    }
  }
}

static Spot spot_of(const Moves *pass, MsNode node) {
  for (size_t i = 0; i < pass->spots.len; i++) {
    if (pass->spots.ptr[i].node == node) {
      return pass->spots.ptr[i];
    }
  }
  return (Spot){0};
}

static void report(const Moves *pass, const MsExpr *expr, MsNode next) {
  const Spot spot = spot_of(pass, next);
  const MsTy ty = ms_facts_type(pass->facts, expr->id);
  const MsSpan name = ms_names_span(pass->program->names, expr->u.sym);
  MsStrBuild text = ms_strbuild_new();
  ms_own_appendf(pass->program, &text, "`%S` is moved here but used again", name);
  if (next == expr->id) {
    ms_strbuild_append_text(&text, " on the next loop iteration");
  } else if (spot.pos.line != 0) {
    ms_own_appendf(pass->program, &text, "%s%u:%u%s", spot.lambda ? " when the closure at " : " at ", spot.pos.line,
                   spot.pos.column, spot.lambda ? " that captures it runs again" : "");
  }
  if (ty != MS_TY_NONE && ms_check_holds_resource(pass->program, ty)) {
    ms_strbuild_append_text(
        &text, "; a resource has one owner and cannot be cloned, so move it only at its last use, or pass it where it is only read");
  } else {
    ms_own_appendf(pass->program, &text,
                   "; a value has one owner, so move it only at its last use, borrow it where it is only read, or reorder so the move is last; pass `%S.clone()` only if a second owner is truly needed",
                   name);
  }
  ms_check_report(pass->program, pass->module, expr->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

static void report_borrowed(Moves *pass, const MsExpr *expr) {
  if (pass->instance) {
    if (!pass->found) {
      pass->found = true;
      pass->at = expr->pos;
      pass->who = expr->u.sym;
    }
    return;
  }
  ms_own_reportf(pass->program, pass->module, expr->pos,
                 "`%N` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `%N.clone()` is the last resort",
                 expr->u.sym, expr->u.sym);
}

typedef struct CaptureUseScan {
  const MsFacts *facts;
  uint32_t binding;
  const MsExpr *use;
  bool changed;
} CaptureUseScan;

static void scan_capture_expr(void *ctx, const MsExpr *expr) {
  CaptureUseScan *scan = ctx;
  uint32_t binding = 0;
  if (scan->use == NULL && expr->kind == MS_E_NAME && ms_bind_of(scan->facts, expr->id, &binding) &&
      binding == scan->binding) {
    scan->use = expr;
  }
}

static void scan_capture_stmt(void *ctx, const MsStmt *stmt) {
  CaptureUseScan *scan = ctx;
  uint32_t binding = 0;
  if (stmt->kind != MS_S_ASSIGN || scan->changed) {
    return;
  }
  if (stmt->u.assign.target == NULL) {
    scan->changed = ms_bind_of(scan->facts, stmt->id, &binding) && binding == scan->binding;
  } else if (stmt->u.assign.target->kind == MS_E_MEMBER) {
    const MsExpr *root = ms_own_member_root(stmt->u.assign.target);
    scan->changed = root->kind == MS_E_NAME && ms_bind_of(scan->facts, root->id, &binding) && binding == scan->binding;
  }
}

static void check_lambda(const Moves *pass, const MsExpr *lambda) {
  MsBindIdList captures = ms_bind_captures(pass->facts, lambda);
  for (size_t i = 0; i < captures.len; i++) {
    for (size_t j = i + 1; j < captures.len; j++) {
      if (captures.ptr[j] < captures.ptr[i]) {
        const uint32_t swap = captures.ptr[i];
        captures.ptr[i] = captures.ptr[j];
        captures.ptr[j] = swap;
      }
    }
  }
  for (size_t i = 0; i < captures.len; i++) {
    CaptureUseScan scan = {.facts = pass->facts, .binding = captures.ptr[i]};
    ms_walk_expr(&(MsVisitor){.ctx = &scan, .expr = scan_capture_expr, .stmt = scan_capture_stmt}, lambda);
    const MsRef *ref = scan.use != NULL ? ms_facts_ref(pass->facts, scan.use->id) : NULL;
    const MsTy ty = scan.use != NULL ? ms_facts_type(pass->facts, scan.use->id) : MS_TY_NONE;
    if (ref == NULL || ty == MS_TY_NONE) {
      continue;
    }
    const bool copy = ms_class_of(pass->classes, ty) == MS_CLASS_COPY;
    const MsName sym = scan.use->u.sym;
    if (ms_own_look_record(pass->program, ty)) {
      ms_own_reportf(pass->program, pass->module, lambda->pos,
                     "this closure outlives the statement but captures `%N`, which looks at a value another binding owns; keep the closure local so it borrows, or take the value by `move` into the closure; capture a `.clone()` of the part only as a last resort",
                     sym);
      continue;
    }
    const MsUseLive *use = ms_live_map_get(&pass->live->uses, ms_live_key(lambda->id, scan.binding));
    const bool again = use != NULL && !use->last;
    if (scan.changed) {
      ms_own_reportf(pass->program, pass->module, lambda->pos,
                     "this closure changes captured `%N`, so it cannot be returned, stored or passed to a moving parameter; keep the closure local, or have it return a new value instead of changing `%N`",
                     sym, sym);
    }
    if (!copy && flag_has(pass, scan.binding, BF_VARPARAM)) {
      ms_own_reportf(pass->program, pass->module, lambda->pos,
                     "this closure outlives the statement but captures the `var` parameter `%N`, which the caller keeps; keep the closure local so it borrows, or take the parameter by `move`; bind `own := %N.clone()` only as a last resort",
                     sym, sym);
    } else if (!copy && (ms_bind_id_list_contains(&pass->outer, scan.binding) ||
                         (flag_has(pass, scan.binding, BF_BORROWED | BF_PLAINPARAM) &&
                          ms_ty_kind(&pass->program->types, ty) != MS_TY_FUNCTION))) {
      ms_own_reportf(pass->program, pass->module, lambda->pos,
                     "this closure outlives the statement but captures `%N`, which is borrowed, not owned; keep the closure local so it borrows, or take the parameter by `move`; bind `own := %N.clone()` only as a last resort",
                     sym, sym);
    } else if (again && copy && flag_has(pass, scan.binding, BF_VAR)) {
      const MsPos later = spot_of(pass, use->next).pos;
      MsStrBuild text = ms_strbuild_new();
      ms_own_appendf(pass->program, &text, "this closure outlives the statement but captures the `var` `%N`, which is used again", sym);
      if (later.line != 0) {
        ms_own_appendf(pass->program, &text, " at %u:%u", later.line, later.column);
      }
      ms_own_appendf(pass->program, &text, "; the closure would keep a stale value, so bind an immutable snapshot with `snapshot := %N` before the closure and capture `snapshot`", sym);
      ms_check_report(pass->program, pass->module, lambda->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
    } else if (again && !copy && ms_ty_kind(&pass->program->types, ty) == MS_TY_FUNCTION) {
      pass->facts->uses[scan.use->id] = MS_USE_CLONE;
    } else if (again && !copy) {
      const MsPos later = spot_of(pass, use->next).pos;
      MsStrBuild text = ms_strbuild_new();
      ms_own_appendf(pass->program, &text, "this closure outlives the statement, so it takes `%N` with it, but `%N` is used again", sym, sym);
      if (later.line != 0) {
        ms_own_appendf(pass->program, &text, " at %u:%u", later.line, later.column);
      }
      ms_own_appendf(pass->program, &text, "; move it at its last use, or `%N.clone()` only if the original is still needed", sym);
      ms_check_report(pass->program, pass->module, lambda->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
    }
  }
  ms_bind_id_list_free(&captures);
}

static bool copy_is_written(Moves *pass, MsTy ty) {
  const MsTyKind kind = ms_ty_kind(&pass->program->types, ty);
  return kind != MS_TY_FUNCTION && kind != MS_TY_CONTRACT && kind != MS_TY_NATIVE && ms_class_of(pass->classes, ty) != MS_CLASS_COPY;
}

static bool variable_may_own(Moves *pass, MsTy ty) {
  const MsTyList bounds = ms_ty_variable(&pass->program->types, ty)->bounds;
  for (size_t at = 0; at < bounds.len; at++) {
    const MsTy set = bounds.ptr[at];
    bool owns = false;
    for (size_t member = 0; ms_ty_is(&pass->program->types, set, MS_BUILTIN_TypeSet) &&
                            member < ms_ty_arg_count(&pass->program->types, set);
         member++) {
      owns = owns || copy_is_written(pass, ms_ty_args(&pass->program->types, set)[member]);
    }
    if (ms_ty_is(&pass->program->types, set, MS_BUILTIN_TypeSet) && !owns) {
      return false;
    }
  }
  return true;
}

static void check_handed_on(Moves *pass, const MsExpr *value, bool any_data) {
  uint32_t binding = 0;
  const MsTy ty = ms_facts_type(pass->facts, value->id);
  const MsTy concrete = pass->instance && ty != MS_TY_NONE && ms_ty_has_variable(&pass->program->types, ty)
                            ? ms_ty_subst(&pass->program->types, ty, pass->subst_vars, pass->subst_args, pass->nsubst)
                            : (pass->instance ? MS_TY_NONE : ty);
  const bool view = value->kind == MS_E_NAME && ms_bind_of(pass->facts, value->id, &binding) && flag_has(pass, binding, BF_BORROWED);
  if (pass->depth == 0 && value->kind == MS_E_NAME && ms_bind_of(pass->facts, value->id, &binding) &&
      (view || (any_data && !pass->instance && flag_has(pass, binding, BF_PLAINPARAM))) &&
      concrete != MS_TY_NONE &&
      (ms_check_holds_resource(pass->program, concrete) ||
       ((any_data || (view && !pass->ref_result)) && !pass->instance && !ms_ty_has_variable(&pass->program->types, concrete) &&
        (copy_is_written(pass, concrete) || (ms_ty_kind(&pass->program->types, concrete) == MS_TY_CONTRACT && (any_data || !pass->hold_result)))) ||
       (any_data && !pass->instance && ms_ty_kind(&pass->program->types, concrete) == MS_TY_VARIABLE && view && variable_may_own(pass, concrete)))) {
    report_borrowed(pass, value);
  }
}

static bool owner_at_last_use(Moves *pass, const MsExpr *name, bool allow_var);

static MsSpan place_text(const Moves *pass, const MsExpr *expr) {
  const MsSpan source = pass->program->modules.ptr[pass->module].source;
  const MsPos start = ms_expr_start(expr);
  return (MsSpan){source.ptr + start.offset, expr->end.offset - start.offset};
}

static void check_place_handed_on(Moves *pass, const MsExpr *value) {
  uint32_t binding = 0;
  MsExpr *left = NULL, *at = NULL;
  if (pass->depth != 0 || pass->instance || (value->kind != MS_E_MEMBER && !ms_expr_index(value, &left, &at))) {
    return;
  }
  const MsRef *member = value->kind == MS_E_MEMBER ? ms_facts_ref(pass->facts, value->id) : NULL;
  if (member != NULL && member->kind == MS_REF_CASE) {
    return;
  }
  bool element = false;
  const MsExpr *root = ms_own_place_root(value, &element);
  if (root->kind != MS_E_NAME || !ms_bind_of(pass->facts, root->id, &binding)) {
    return;
  }
  const MsTy ty = ms_facts_type(pass->facts, value->id);
  if (ty == MS_TY_NONE || !(ms_ty_kind(&pass->program->types, ty) == MS_TY_VARIABLE ? variable_may_own(pass, ty) : copy_is_written(pass, ty)) ||
      (ms_ty_has_variable(&pass->program->types, ty) && !flag_has(pass, binding, BF_PLAINPARAM | BF_BORROWED))) {
    return;
  }
  const bool looks = value->kind == MS_E_MEMBER && ms_own_look_member(pass->program, pass->facts, value);
  const bool leaves = !element && !looks && value->kind == MS_E_MEMBER && root == value->u.member.left &&
                      !flag_has(pass, binding, BF_BORROWED | BF_VAR | BF_VARPARAM) && owner_at_last_use(pass, root, false);
  const bool resource = ms_check_holds_resource(pass->program, ty);
  const bool var_kept = flag_has(pass, binding, BF_VAR | BF_VARPARAM) && !owner_at_last_use(pass, root, true);
  if (leaves || (resource && !element && !var_kept && !flag_has(pass, binding, BF_BORROWED))) {
    return;
  }
  const MsSpan place_span = place_text(pass, value);
  MsStrBuild text = ms_strbuild_new();
  if (looks) {
    ms_own_appendf(pass->program, &text,
                   "`%S` looks at a value its record does not own (the field is written `&`), so a new owner needs a copy; use it in place, or write `",
                   place_span);
  } else {
    ms_own_appendf(pass->program, &text, "`%S` belongs to `%N`, so a new owner %s", place_span, root->u.sym,
                   !resource ? "would get a hidden copy; use it in place, or write `"
                             : (element ? "would close it a second time; use it in place, or take it out with `pop`"
                                        : "would close it a second time; use it in place"));
  }
  if (!resource || looks) {
    ms_own_appendf(pass->program, &text, "%S.clone()` only if a second owner is truly needed", place_span);
  }
  if (!element && !looks && !flag_has(pass, binding, BF_BORROWED | BF_PLAINPARAM | BF_VARPARAM)) {
    ms_strbuild_append_text(&text, ", or move it by using the field at the last use of the record");
  }
  ms_check_report(pass->program, pass->module, value->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

static void check_new_owner(Moves *pass, const MsExpr *value);

static bool is_optional_or(const Moves *pass, const MsExpr *value) {
  return value->kind == MS_E_BINARY && value->op == MS_B_OR &&
         ms_ty_is(&pass->program->types, ms_facts_type(pass->facts, value->u.bin.left->id), MS_BUILTIN_Nullable) &&
         !ms_ty_is(&pass->program->types, ms_facts_type(pass->facts, value->u.bin.right->id), MS_BUILTIN_Never);
}

static void check_branch_owner(Moves *pass, const MsExpr *value) {
  if (is_optional_or(pass, value)) {
    check_new_owner(pass, value->u.bin.left);
    check_new_owner(pass, value->u.bin.right);
  } else if (value->kind == MS_E_MATCH) {
    for (uint32_t arm = 0; arm < value->u.match.arms.len; arm++) {
      if (value->u.match.arms.ptr[arm]->value != NULL) {
        check_new_owner(pass, value->u.match.arms.ptr[arm]->value);
      }
    }
  }
}

static void check_new_owner(Moves *pass, const MsExpr *value) {
  check_handed_on(pass, value, true);
  check_place_handed_on(pass, value);
  check_branch_owner(pass, value);
}

static void note_var_borrow(Moves *pass, const MsStmt *stmt);

static void visit_stmt(void *ctx, const MsStmt *stmt) {
  Moves *pass = ctx;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.is_mutable && stmt->u.bind.pattern->kind == MS_P_NAME) {
    note_var_borrow(pass, stmt);
  }
  uint32_t assigned = 0;
  pass->assigning = stmt->kind == MS_S_ASSIGN && stmt->u.assign.target == NULL && !stmt->u.assign.has_compound &&
                            ms_bind_of(pass->facts, stmt->id, &assigned)
                        ? assigned
                        : UINT32_MAX;
  uint32_t returned = 0;
  const bool whole_param = pass->instance && stmt->kind == MS_S_RETURN && stmt->u.expr != NULL &&
                           stmt->u.expr->kind == MS_E_NAME && ms_bind_of(pass->facts, stmt->u.expr->id, &returned) &&
                           (pass->ref_result || flag_has(pass, returned, BF_PLAINPARAM));
  if (stmt->kind == MS_S_RETURN && stmt->u.expr != NULL && !whole_param) {
    check_handed_on(pass, stmt->u.expr, false);
    if (!pass->ref_result) {
      bool el = false;
      uint32_t rb = 0;
      const MsExpr *r = ms_own_place_root(stmt->u.expr, &el);
      if (r->kind == MS_E_NAME && ms_bind_of(pass->facts, r->id, &rb) &&
          ((el && ms_check_holds_resource(pass->program, ms_facts_type(pass->facts, stmt->u.expr->id))) ||
           flag_has(pass, rb, BF_BORROWED))) {
        check_place_handed_on(pass, stmt->u.expr);
      }
      check_branch_owner(pass, stmt->u.expr);
    } else if (is_optional_or(pass, stmt->u.expr)) {
      check_new_owner(pass, stmt->u.expr->u.bin.left);
    }
  }
  if (stmt->kind == MS_S_BIND && !stmt->u.bind.is_mutable && stmt->u.bind.value != NULL && is_optional_or(pass, stmt->u.bind.value)) {
    check_new_owner(pass, stmt->u.bind.value->u.bin.left);
  }
  const bool assign = stmt->kind == MS_S_ASSIGN && stmt->u.assign.value != NULL && !stmt->u.assign.has_compound;
  const MsExpr *owned = assign ? stmt->u.assign.value : (stmt->kind == MS_S_BIND && stmt->u.bind.is_mutable ? stmt->u.bind.value : NULL);
  if (owned != NULL) {
    bool element = false;
    uint32_t root = 0;
    const MsExpr *name = ms_own_place_root(owned, &element);
    const bool named = name->kind == MS_E_NAME && ms_bind_of(pass->facts, name->id, &root);
    const bool mutable_owner = named && flag_has(pass, root, BF_VAR | BF_VARPARAM);
    const bool kept = named && flag_has(pass, root, BF_BORROWED | BF_PLAINPARAM | BF_VARPARAM);
    const bool narrowed = named && ms_facts_conversion(pass->facts, name->id) != NULL &&
                          ms_facts_conversion(pass->facts, name->id)->kind == MS_CONV_NARROW;
    if (assign) {
      check_handed_on(pass, owned, true);
    }
    check_branch_owner(pass, owned);
    if (assign ? element || kept || narrowed
               : named && ((!mutable_owner && (element || flag_has(pass, root, BF_BORROWED))) || narrowed)) {
      check_place_handed_on(pass, owned);
    }
  }
}

static bool owner_at_last_use(Moves *pass, const MsExpr *name, bool allow_var) {
  uint32_t binding = 0;
  if (name->kind != MS_E_NAME || pass->facts->last == NULL || pass->instance || pass->live == NULL ||
      !ms_bind_of(pass->facts, name->id, &binding) || ms_bind_id_list_contains(&pass->outer, binding) ||
      flag_has(pass, binding, BF_BORROWED)) {
    return false;
  }
  const MsRef *ref = ms_facts_ref(pass->facts, name->id);
  const MsUseLive *use = ms_live_map_get(&pass->live->uses, ms_live_key(name->id, binding));
  const bool owner = ref != NULL && (ref->kind == MS_REF_PARAM
                                         ? flag_has(pass, binding, BF_MOVING | BF_TAKING)
                                         : ref->kind == MS_REF_LOCAL &&
                                               flag_has(pass, binding, (uint16_t)(BF_OWNER | (allow_var ? BF_VAR : 0))));
  return owner && use != NULL && use->last && !use->stored;
}

static bool mark_last_use(Moves *pass, const MsExpr *name) {
  if (!owner_at_last_use(pass, name, true)) {
    return false;
  }
  pass->facts->last[name->id] = 1;
  return true;
}

static bool call_borrows_place(Moves *pass, const MsExpr *value, bool consume_last) {
  const MsCall *call = value != NULL && value->kind == MS_E_CALL ? ms_facts_call(pass->facts, value->id) : NULL;
  for (uint32_t pos = 0; call != NULL && pos < call->arg_count; pos++) {
    if (!ms_own_call_borrows(pass->program, call, pos)) {
      continue;
    }
    if (pos == 0 && consume_last) {
      const MsExpr *callee = value->u.call.callee;
      const MsTyTable *types = &pass->program->types;
      const MsTy held = callee->kind == MS_E_MEMBER ? ms_facts_type(pass->facts, callee->u.member.left->id) : MS_TY_NONE;
      const bool unwraps = held != MS_TY_NONE && ms_ty_arg_count(types, held) != 0 &&
                           (ms_ty_is(types, held, MS_BUILTIN_Nullable) || ms_ty_is(types, held, MS_BUILTIN_Result)) &&
                           ms_ty_args(types, held)[0] == ms_facts_type(pass->facts, value->id);
      if (unwraps && mark_last_use(pass, callee->u.member.left)) {
        return false;
      }
    }
    const MsExpr *borrowed = ms_own_call_arg_expr(value, &call->args[pos], NULL);
    if (borrowed != NULL &&
        (ms_own_fresh_value(pass->facts, borrowed) || ms_own_place_root(borrowed, NULL)->kind != MS_E_NAME)) {
      return false;
    }
    return true;
  }
  return false;
}

static void check_move_receiver(Moves *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  const MsExpr *callee = call->u.call.callee;
  uint32_t binding = 0;
  if (pass->instance || pass->depth != 0 || fact == NULL || fact->arg_count == 0 || callee->kind != MS_E_MEMBER ||
      fact->args[0].source != MS_ARG_WRITTEN || fact->args[0].node.node != callee->u.member.left->id ||
      (fact->args[0].flags & MS_PARAM_MOVE) == 0) {
    return;
  }
  const MsExpr *receiver = callee->u.member.left;
  MsExpr *indexed_left = NULL, *indexed_at = NULL;
  if (receiver->kind == MS_E_MEMBER || ms_expr_index(receiver, &indexed_left, &indexed_at)) {
    bool element = false;
    const MsExpr *root = ms_own_place_root(receiver, &element);
    const MsTy field = ms_facts_type(pass->facts, receiver->id);
    if (root->kind == MS_E_NAME && ms_bind_of(pass->facts, root->id, &binding) &&
        (element || flag_has(pass, binding, BF_VAR | BF_VARPARAM)) && field != MS_TY_NONE &&
        ms_check_holds_resource(pass->program, field)) {
      ms_own_reportf(pass->program, pass->module, receiver->pos,
                     "cannot move the resource `%E` out of `%N`: a resource cannot be cloned, and it leaves `%N` only when `%N` is a local binding or a parameter and no type on the path has a `close` of its own; use `%E` in place, move the whole `%N`, or take it with `part := %E` and refill `%E = ...` in the next statement",
                     receiver, root->u.sym, root->u.sym, root->u.sym, receiver, root->u.sym, receiver, receiver);
    }
    return;
  }
  if (receiver->kind != MS_E_NAME || !ms_bind_of(pass->facts, receiver->id, &binding)) {
    return;
  }
  const MsTy ty = ms_facts_type(pass->facts, receiver->id);
  if (ty == MS_TY_NONE || !ms_check_holds_resource(pass->program, ty)) {
    return;
  }
  if (!flag_has(pass, binding, BF_PLAINPARAM)) {
    if (flag_has(pass, binding, BF_BORROWED)) {
      ms_own_reportf(pass->program, pass->module, receiver->pos,
                     "cannot pass `%N` as a `move` receiver: it is a view of a part of another value, which keeps owning it; end the owner itself, or take the part out of it",
                     receiver->u.sym);
    }
    return;
  }
  ms_own_reportf(pass->program, pass->module, receiver->pos,
                 "cannot pass `%N` as a `move` receiver: it is not declared `move`, so the caller keeps it; write `move %N <Type>` in the signature",
                 receiver->u.sym, receiver->u.sym);
}

static void visit_expr(void *ctx, const MsExpr *expr) {
  Moves *pass = ctx;
  uint32_t binding = 0;
  if (expr->kind == MS_E_CALL) {
    check_move_receiver(pass, expr);
  }
  if (!pass->instance && expr->kind == MS_E_MEMBER && pass->facts->last != NULL &&
      expr->u.member.left->kind == MS_E_NAME && expr->id < pass->facts->node_count) {
    pass->facts->last[expr->id] = owner_at_last_use(pass, expr->u.member.left, true);
  }
  const MsCall *call = expr->kind == MS_E_CALL ? ms_facts_call(pass->facts, expr->id) : NULL;
  for (uint32_t i = 0; call != NULL && i < call->arg_count; i++) {
    if ((!call->constructor && (call->args[i].flags & MS_PARAM_MOVE) == 0) ||
        ms_own_look_field(pass->program, call, i) || ms_own_look_carrier(pass->program, call, i) ||
        (pass->ref_result && call->callee.kind == MS_REF_CASE)) {
      continue;
    }
    bool is_recv = false;
    const MsExpr *value = ms_own_call_arg_expr(expr, &call->args[i], &is_recv);
    if (value != NULL && !is_recv) {
      check_new_owner(pass, value);
    }
  }
  const MsExpr *subject = expr->kind == MS_E_MATCH ? ms_own_place_root(expr->u.match.scrutinee, NULL) : NULL;
  const MsTy subject_ty = expr->kind == MS_E_MATCH ? ms_facts_type(pass->facts, expr->u.match.scrutinee->id) : MS_TY_NONE;
  const bool views = subject != NULL &&
                     ((subject_ty != MS_TY_NONE && ms_ty_kind(&pass->program->types, subject_ty) == MS_TY_CONTRACT) ||
                      call_borrows_place(pass, expr->u.match.scrutinee, false) ||
                      (subject->kind == MS_E_NAME && ms_bind_of(pass->facts, subject->id, &binding) &&
                       (flag_has(pass, binding, BF_BORROWED) ||
                        (flag_has(pass, binding, BF_PLAINPARAM | BF_VARPARAM) && !flag_has(pass, binding, BF_TAKING)))));
  const bool owns = !views && subject != NULL && subject == expr->u.match.scrutinee && mark_last_use(pass, subject);
  for (uint32_t arm = 0; (views || owns) && arm < expr->u.match.arms.len; arm++) {
    for (uint32_t at = 0; at < expr->u.match.arms.ptr[arm]->bindings.len; at++) {
      flag_set(pass, expr->u.match.arms.ptr[arm]->bindings.ptr[at].id, (uint16_t)(views ? BF_BORROWED | BF_PART : BF_OWNER));
    }
  }
  for (uint32_t at = 0; expr->kind == MS_E_LIST && at < expr->u.list.len; at++) {
    check_new_owner(pass, expr->u.list.ptr[at]);
  }
  for (uint32_t at = 0; expr->kind == MS_E_MAP && at < expr->u.map.len; at++) {
    check_new_owner(pass, expr->u.map.ptr[at].key);
    check_new_owner(pass, expr->u.map.ptr[at].value);
  }
  if (pass->instance) {
    return;
  }
  if (expr->kind == MS_E_LAMBDA) {
    if (ms_facts_use(pass->facts, expr->id) == MS_USE_MOVE) {
      check_lambda(pass, expr);
    }
    enter_lambda_outer(pass, expr);
    const MsTyParam *typed = ms_ty_params(&pass->program->types, ms_facts_type(pass->facts, expr->id));
    for (uint32_t at = 0; at < expr->u.lambda.params.len; at++) {
      if (typed != NULL && (typed[at].flags & MS_PARAM_MOVE) != 0) {
        flag_set(pass, expr->u.lambda.params.ptr[at]->id, BF_MOVING);
      }
    }
    return;
  }
  if (expr->kind == MS_E_NAME && ms_facts_use(pass->facts, expr->id) == MS_USE_BORROW) {
    (void)mark_last_use(pass, expr);
  }
  if (expr->kind != MS_E_NAME || ms_facts_use(pass->facts, expr->id) != MS_USE_MOVE || flag_has(pass, expr->id, BF_READ) ||
      !ms_bind_of(pass->facts, expr->id, &binding)) {
    return;
  }
  if (pass->depth == 0 && binding != pass->assigning && flag_has(pass, binding, BF_VARPARAM)) {
    const MsTy held = ms_facts_type(pass->facts, expr->id);
    const bool resource = held != MS_TY_NONE && ms_check_holds_resource(pass->program, held);
    if (held != MS_TY_NONE && ms_class_of(pass->classes, held) != MS_CLASS_COPY &&
        ms_ty_kind(&pass->program->types, held) != MS_TY_FUNCTION) {
      ms_own_reportf(pass->program, pass->module, expr->pos,
                     resource
                         ? "cannot move `%N` out of the function: the caller keeps ownership of a var parameter and closes it; a resource cannot be cloned, so change it in place"
                         : "cannot move `%N` out of the function: the caller keeps ownership of a var parameter; change the value in place, or return a new value built from it",
                     expr->u.sym, expr->u.sym);
      return;
    }
  }
  const MsUseLive *use = ms_live_map_get(&pass->live->uses, ms_live_key(expr->id, binding));
  if (use != NULL && !use->last) {
    const MsTy ty = ms_facts_type(pass->facts, expr->id);
    if (ty != MS_TY_NONE && ms_ty_kind(&pass->program->types, ty) == MS_TY_FUNCTION) {
      pass->facts->uses[expr->id] = MS_USE_BORROW;
      return;
    }
    report(pass, expr, use->next);
  }
}

static void mark_borrowed_name(void *ctx, const MsPattern *pattern) {
  flag_set(ctx, pattern->id, BF_BORROWED);
}

static void note_place_view(Moves *pass, const MsStmt *stmt) {
  MsExpr *left = NULL, *at = NULL;
  const MsExpr *value = stmt->u.bind.value;
  const MsTy ty = ms_facts_type(pass->facts, value->id);
  if (pass->depth != 0 || ty == MS_TY_NONE || ms_ty_has_variable(&pass->program->types, ty)) {
    return;
  }
  if (stmt->u.bind.pattern->kind == MS_P_LIST) {
    ms_walk_pattern(stmt->u.bind.pattern, mark_borrowed_name, pass);
    return;
  }
  uint32_t binding = 0;
  const bool named = value->kind == MS_E_NAME && ms_bind_of(pass->facts, value->id, &binding);
  const bool borrowed_name = named && flag_has(pass, binding, BF_BORROWED | BF_PLAINPARAM | BF_VARPARAM);
  const MsConversion *conv = ms_facts_conversion(pass->facts, value->id);
  const bool iface_view = conv != NULL && conv->kind == MS_CONV_INTERFACE_VIEW && ms_facts_use(pass->facts, value->id) != MS_USE_MOVE;
  if (stmt->u.bind.pattern->kind == MS_P_NAME && named) {
    if (!borrowed_name && !iface_view &&
        (ms_facts_use(pass->facts, value->id) == MS_USE_MOVE || owner_at_last_use(pass, value, true))) {
      return;
    }
    flag_set(pass, stmt->u.bind.pattern->id, BF_BORROWED | BF_PART);
    return;
  }
  const MsRef *member = value->kind == MS_E_MEMBER ? ms_facts_ref(pass->facts, value->id) : NULL;
  const bool parts = stmt->u.bind.pattern->kind != MS_P_NAME && value->kind == MS_E_NAME &&
                     (borrowed_name || ms_facts_use(pass->facts, value->id) != MS_USE_MOVE);
  if ((!parts && value->kind != MS_E_MEMBER && !ms_expr_index(value, &left, &at)) ||
      (member != NULL && member->kind == MS_REF_CASE) ||
      (value->kind == MS_E_MEMBER && ms_facts_use(pass->facts, value->id) == MS_USE_MOVE)) {
    return;
  }
  const MsExpr *root = ms_own_place_root(value, NULL);
  if (root->kind == MS_E_NAME && ms_bind_of(pass->facts, root->id, &binding)) {
    ms_walk_pattern(stmt->u.bind.pattern, mark_borrowed_name, pass);
  }
}

static void note_var_borrow(Moves *pass, const MsStmt *stmt) {
  const MsExpr *value = stmt->u.bind.value;
  const MsExpr *root = ms_own_member_root(value);
  uint32_t binding = 0;
  const MsTy ty = value != NULL ? ms_facts_type(pass->facts, value->id) : MS_TY_NONE;
  if (pass->instance || pass->depth != 0 || value == NULL || (value->kind != MS_E_MEMBER && value->kind != MS_E_NAME) ||
      root->kind != MS_E_NAME || !ms_bind_of(pass->facts, root->id, &binding) || ty == MS_TY_NONE ||
      ms_class_of(pass->classes, ty) == MS_CLASS_COPY || ms_ty_kind(&pass->program->types, ty) == MS_TY_FUNCTION) {
    return;
  }
  if (value->kind == MS_E_NAME && (flag_has(pass, binding, BF_TAKING) || ms_ty_has_variable(&pass->program->types, ty) ||
                                   !ms_class_holds_memory(pass->classes, ty))) {
    return;
  }
  if (value->kind == MS_E_MEMBER && flag_has(pass, binding, BF_VAR) && ms_check_holds_resource(pass->program, ty)) {
    const MsSpan place = place_text(pass, value);
    ms_own_reportf(pass->program, pass->module, value->pos,
                   "`var %N` cannot take the resource `%S`: it would leave `%N` with a hole; use it in place, or take it with `part := %S` and refill `%S = ...` in the next statement",
                   stmt->u.bind.pattern->u.name, place, root->u.sym, place, place);
    return;
  }
  const bool part = value->kind == MS_E_NAME && flag_has(pass, binding, BF_PART);
  if (!part && !flag_has(pass, binding, BF_VARPARAM | BF_PLAINPARAM)) {
    return;
  }
  const MsSpan place = place_text(pass, value);
  MsStrBuild text = ms_strbuild_new();
  ms_own_appendf(pass->program, &text, "`var %N` cannot take `%S`%s, and a `var` is a value of its own; ",
                 stmt->u.bind.pattern->u.name, place, part ? ": it is borrowed" : ": the caller keeps it");
  if (!copy_is_written(pass, ty)) {
    ms_own_appendf(pass->program, &text, "it has no `.clone()`, so use `%S` in place%s", place,
                   part ? "" : ", or take it with a `move` parameter");
  } else {
    ms_own_appendf(pass->program, &text, "use `%S` in place%s%S%s, or copy it with `.clone()` as a last resort", place,
                   part ? "" : ", change it in place through `",
                   part ? ms_span_of_text("") : ms_names_span(pass->program->names, root->u.sym), part ? "" : "`");
  }
  ms_check_report(pass->program, pass->module, value->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

static void note_var(void *ctx, const MsStmt *stmt) {
  Moves *pass = ctx;
  if (stmt->kind == MS_S_FOR) {
    const MsExpr *iter = stmt->u.each.iter;
    const MsTy source = ms_facts_type(pass->facts, iter->id);
    const MsTyTable *types = &pass->program->types;
    const bool list = source != MS_TY_NONE && ms_ty_is(types, source, MS_BUILTIN_List) && ms_ty_arg_count(types, source) == 1;
    const bool owns_elem = list && (ms_class_of(pass->classes, ms_ty_args(types, source)[0]) != MS_CLASS_COPY ||
                                    ms_check_holds_resource(pass->program, ms_ty_args(types, source)[0]));
    const bool consumes = list && ((iter->kind == MS_E_NAME && (ms_facts_use(pass->facts, iter->id) == MS_USE_MOVE ||
                                                                (owns_elem && mark_last_use(pass, iter)))) ||
                                   (iter->kind != MS_E_NAME && ms_own_fresh_value(pass->facts, iter) &&
                                    !call_borrows_place(pass, iter, false)));
    if (consumes) {
      flag_set(pass, stmt->id, BF_OWNER);
    } else if (source != MS_TY_NONE && ms_facts_use(pass->facts, iter->id) != MS_USE_MOVE &&
               ms_own_place_root(iter, NULL)->kind == MS_E_NAME &&
               (list || ms_ty_is(types, source, MS_BUILTIN_Set) || ms_ty_is(types, source, MS_BUILTIN_Map))) {
      flag_set(pass, stmt->id, BF_PART | BF_BORROWED);
    }
  }
  if (stmt->kind == MS_S_BIND && !stmt->u.bind.is_mutable) {
    note_place_view(pass, stmt);
    if (stmt->u.bind.pattern->kind == MS_P_NAME) {
      const MsExpr *or_val = stmt->u.bind.value;
      if (or_val != NULL && or_val->kind == MS_E_BINARY && or_val->op == MS_B_OR) {
        or_val = or_val->u.bin.left;
      }
      if (call_borrows_place(pass, or_val, true)) {
        flag_set(pass, stmt->u.bind.pattern->id, BF_BORROWED);
      }
      const MsExpr *v = stmt->u.bind.value;
      if ((ms_own_fresh_value(pass->facts, v) ||
           (owner_at_last_use(pass, v, true) && ms_check_holds_resource(pass->program, ms_facts_type(pass->facts, v->id)))) &&
          !flag_has(pass, stmt->u.bind.pattern->id, BF_BORROWED)) {
        flag_set(pass, stmt->u.bind.pattern->id, BF_OWNER);
      }
    }
  } else if (stmt->kind == MS_S_BIND && stmt->u.bind.is_mutable && stmt->u.bind.pattern->kind == MS_P_NAME) {
    flag_set(pass, stmt->u.bind.pattern->id, BF_VAR);
    MsExpr *src = NULL, *key = NULL;
    if (ms_own_entry_read_parts(pass->program, pass->facts, stmt->u.bind.value, &src, &key) &&
        ms_own_place_root(src, NULL)->kind == MS_E_NAME) {
      flag_set(pass, stmt->u.bind.pattern->id, BF_BORROWED);
    }
  }
  if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    const MsExpr *c = stmt->u.branch.cond;
    MsExpr *probe = NULL, *probe_key = NULL;
    uint32_t cb = 0;
    const bool name_view = c->kind == MS_E_NAME && ms_bind_of(pass->facts, c->id, &cb) &&
                           (flag_has(pass, cb, BF_BORROWED | BF_PLAINPARAM | BF_VARPARAM) ||
                            (!pass->instance && ms_facts_use(pass->facts, c->id) != MS_USE_MOVE));
    if (stmt->u.branch.is_mutable && c->kind == MS_E_NAME && !pass->instance && !mark_last_use(pass, c)) {
      ms_own_reportf(pass->program, pass->module, stmt->u.branch.binding->pos,
                     "`if var` borrows an entry written as `place[key]?` or `map.get(key)`, but `%E` is not one; read the payload by testing `if value != null { ... }`, then write the changed value back with `place[key] = value`, or use `var copy = x.clone()` only if you need an independent mutable copy",
                     c);
    } else if (stmt->u.branch.is_mutable && stmt->u.branch.binding->kind == MS_P_NAME &&
               ms_own_probe_parts(pass->program, pass->facts, stmt, &probe, &probe_key)) {
      flag_set(pass, stmt->u.branch.binding->id, BF_BORROWED);
    } else if (!stmt->u.branch.is_mutable && c->kind == MS_E_NAME && mark_last_use(pass, c)) {
      if (stmt->u.branch.binding->kind == MS_P_NAME) {
        flag_set(pass, stmt->u.branch.binding->id, BF_OWNER);
      }
    } else if (!stmt->u.branch.is_mutable &&
               (call_borrows_place(pass, c, true) || name_view || c->kind == MS_E_MEMBER || c->kind == MS_E_INDEX)) {
      ms_walk_pattern(stmt->u.branch.binding, mark_borrowed_name, pass);
    }
    if (c->kind == MS_E_NAME && !ms_check_holds_resource(pass->program, ms_facts_type(pass->facts, c->id))) {
      flag_set(pass, c->id, BF_READ);
    }
  }
}

static void release(Moves *pass, bool drop) {
  for (size_t i = 0; i < pass->touched.len; i++) {
    const uint32_t id = pass->touched.ptr[i];
    if (id < pass->flags_len) {
      pass->flags[id] = 0;
    }
  }
  ms_bind_id_list_clear(&pass->touched);
  ms_bind_id_list_clear(&pass->outer);
  ms_bind_id_list_clear(&pass->marks);
  spot_list_clear(&pass->spots);
  if (drop) {
    ms_free(pass->flags);
    ms_bind_id_list_free(&pass->touched);
    ms_bind_id_list_free(&pass->outer);
    ms_bind_id_list_free(&pass->marks);
    spot_list_free(&pass->spots);
  }
}

static void check_callable(void *ctx, const MsOwnCallable *c) {
  Moves *pass = ctx;
  if (c->body.len == 0) {
    release(pass, false);
    return;
  }
  pass->taken = c->func != NULL ? ms_own_taken_mask(pass->program, pass->module, c->node) : 0;
  pass->ref_result = c->func != NULL && ms_own_result_is_borrowed(pass->program, pass->module, c->node);
  pass->hold_result = c->func != NULL && ms_own_result_borrow_mask(pass->program, pass->module, c->node) != 0;
  if (c->method != NULL && c->method->consuming) {
    flag_set(pass, c->node, BF_MOVING);
  }
  for (uint32_t i = 0; i < c->params.len; i++) {
    if (!c->params.ptr[i]->moving && i < 64 && (pass->taken >> i & UINT64_C(1)) != 0) {
      flag_set(pass, c->params.ptr[i]->id, BF_TAKING);
    }
    flag_set(pass, c->params.ptr[i]->id,
             c->params.ptr[i]->moving ? BF_MOVING : (c->params.ptr[i]->is_mutable ? BF_VARPARAM : BF_PLAINPARAM));
  }
  MsLiveness live = ms_live_compute(pass->facts, pass->program->names, pass->arena, c->body);
  pass->live = &live;
  ms_walk_callable(&(MsVisitor){.ctx = pass, .stmt = note_var, .expr = note_expr, .leave_expr = leave_expr}, c->params,
                   c->body);
  ms_walk_callable(&(MsVisitor){.ctx = pass, .expr = visit_expr, .stmt = visit_stmt, .leave_expr = leave_expr}, c->params,
                   c->body);
  release(pass, false);
  pass->depth = 0;
  pass->live = NULL;
  ms_liveness_free(&live);
}

bool ms_own_moves_instance(MsCheckProgram *program, uint32_t module, MsNode node, const MsFunc *func, const MsTy *vars,
                           const MsTy *args, uint32_t count, MsPos *at, MsName *who) {
  MsClassifier classes = ms_class_new(program);
  const MsFacts *facts = &program->modules.ptr[module].facts;
  Moves pass = {.program = program, .module = module, .facts = facts, .classes = &classes,
                .flags_len = facts->node_count,
                .flags = facts->node_count ? ms_alloc_zeroed((size_t)facts->node_count * sizeof *pass.flags) : NULL,
                .instance = true, .ref_result = ms_own_result_is_borrowed(program, module, node),
                .subst_vars = vars, .subst_args = args, .nsubst = count};
  for (uint32_t i = 0; i < func->params.len; i++) {
    if (!func->params.ptr[i]->moving && !func->params.ptr[i]->is_mutable) {
      flag_set(&pass, func->params.ptr[i]->id, BF_BORROWED | BF_PLAINPARAM);
    }
  }
  ms_walk_callable(&(MsVisitor){.ctx = &pass, .stmt = note_var}, func->params, func->body);
  ms_walk_callable(&(MsVisitor){.ctx = &pass, .expr = visit_expr, .stmt = visit_stmt, .leave_expr = leave_expr},
                   func->params, func->body);
  *at = pass.at;
  *who = pass.who;
  release(&pass, true);
  ms_class_free(&classes);
  return pass.found;
}

void ms_own_moves(MsCheckProgram *program, MsClassifier *classes) {
  MsArena arena = ms_arena_new();
  for (uint32_t module = 0; module < program->modules.len; module++) {
    const MsFacts *facts = &program->modules.ptr[module].facts;
    Moves pass = {.program = program, .module = module, .facts = facts, .classes = classes, .arena = &arena,
                  .flags_len = facts->node_count,
                  .flags = facts->node_count ? ms_alloc_zeroed((size_t)facts->node_count * sizeof *pass.flags) : NULL};
    ms_own_module_callables(program->modules.ptr[module].tree, MS_OWN_CALL_TESTS, check_callable, &pass);
    release(&pass, true);
  }
  ms_arena_free(&arena);
}
