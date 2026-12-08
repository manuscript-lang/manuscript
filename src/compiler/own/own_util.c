/* compiler/own/own_util.c: shared AST, binding, callable, and diagnostic helpers for ownership passes. */
#include "compiler/own/own_internal.h"

#include "compiler/check/methods.h"
#include "compiler/natives/native_sigs.h"

bool ms_bind_of(const MsFacts *facts, MsNode node, uint32_t *binding) {
  const MsRef *ref = ms_facts_ref(facts, node);
  if (ref == NULL || (ref->kind != MS_REF_LOCAL && ref->kind != MS_REF_PARAM)) {
    return false;
  }
  *binding = ref->decl.node;
  return true;
}

typedef struct CaptureScan {
  const MsFacts *facts;
  MsBindIdList seen;
  MsBindIdList used;
} CaptureScan;

static void note_pattern_id(void *context, const MsPattern *pattern) {
  CaptureScan *scan = context;
  ms_bind_id_list_push(&scan->seen, pattern->id);
}

static void scan_capture_stmt(void *context, const MsStmt *stmt) {
  CaptureScan *scan = context;
  ms_bind_id_list_push(&scan->seen, stmt->id);
  if (stmt->kind == MS_S_BIND) {
    ms_walk_pattern(stmt->u.bind.pattern, note_pattern_id, scan);
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    ms_walk_pattern(stmt->u.branch.binding, note_pattern_id, scan);
  }
}

static void scan_capture_expr(void *context, const MsExpr *expr) {
  CaptureScan *scan = context;
  ms_bind_id_list_push(&scan->seen, expr->id);
  if (expr->kind == MS_E_LAMBDA) {
    for (uint32_t i = 0; i < expr->u.lambda.params.len; i++) {
      ms_bind_id_list_push(&scan->seen, expr->u.lambda.params.ptr[i]->id);
    }
  } else if (expr->kind == MS_E_MATCH) {
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      for (uint32_t at = 0; at < expr->u.match.arms.ptr[i]->bindings.len; at++) {
        ms_bind_id_list_push(&scan->seen, expr->u.match.arms.ptr[i]->bindings.ptr[at].id);
      }
    }
  } else if (expr->kind == MS_E_NAME) {
    uint32_t binding = 0;
    if (ms_bind_of(scan->facts, expr->id, &binding)) {
      ms_bind_id_list_push(&scan->used, binding);
    }
  }
}

MsBindIdList ms_bind_captures(const MsFacts *facts, const MsExpr *lambda) {
  CaptureScan scan = {.facts = facts};
  const MsVisitor visitor = {.ctx = &scan, .stmt = scan_capture_stmt, .expr = scan_capture_expr};
  ms_walk_expr(&visitor, lambda);
  MsBindIdList captures = {0};
  for (size_t i = 0; i < scan.used.len; i++) {
    const uint32_t binding = scan.used.ptr[i];
    if (!ms_bind_id_list_contains(&scan.seen, binding) && !ms_bind_id_list_contains(&captures, binding)) {
      ms_bind_id_list_push(&captures, binding);
    }
  }
  ms_bind_id_list_free(&scan.used);
  ms_bind_id_list_free(&scan.seen);
  return captures;
}

bool ms_bind_is_constructor(const MsFacts *facts, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind == MS_E_APPLY && callee->u.apply.types.len != 0) {
    callee = callee->u.apply.left;
  }
  const MsRef *ref = ms_facts_ref(facts, callee->id);
  return ref != NULL && (ref->kind == MS_REF_TYPE || ref->kind == MS_REF_CASE);
}

const MsExpr *ms_own_unwrap_callable(const MsExpr *expr) {
  return expr != NULL && expr->kind == MS_E_APPLY ? expr->u.apply.left : expr;
}

bool ms_own_is_method_value(const MsFacts *facts, const MsExpr *expr) {
  const MsExpr *inner = ms_own_unwrap_callable(expr);
  if (inner == NULL || inner->kind != MS_E_MEMBER) {
    return false;
  }
  const MsRef *ref = ms_facts_ref(facts, inner->id);
  return ref != NULL && (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE || ref->kind == MS_REF_OPERATION);
}

bool ms_own_method_mutates(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr, bool include_consuming) {
  const MsExpr *inner = ms_own_unwrap_callable(expr);
  if (inner == NULL || inner->kind != MS_E_MEMBER) {
    return false;
  }
  const MsRef *ref = ms_facts_ref(facts, inner->id);
  if (ref == NULL) {
    return false;
  }
  if (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE) {
    const MsMethodEntry *entry = ms_check_method_at(program, ref->decl.module, ref->decl.node);
    if (entry != NULL) {
      return entry->source->mutating || (include_consuming && entry->source->consuming);
    }
    const MsTy receiver = ms_facts_type(facts, inner->u.member.left->id);
    const char *type_name = receiver == MS_TY_NONE ? NULL : ms_builtin_name(ms_ty_builtin(&program->types, receiver));
    const MsNativeSig *sig =
        type_name == NULL ? NULL
                          : ms_native_sig_find_method(ms_span_of_text(type_name),
                                                      ms_names_span(program->names, inner->u.member.name));
    return sig != NULL &&
           (sig->keeps || (sig->count > 0 && (sig->kinds[0] == NS_VEC_MUT || sig->kinds[0] == NS_STR_MUT ||
                                             sig->kinds[0] == NS_MAP_MUT || sig->kinds[0] == NS_ADDR_MUT)));
  }
  if (ref->kind == MS_REF_OPERATION && ref->decl.module < program->modules.len) {
    const MsModule *tree = program->modules.ptr[ref->decl.module].tree;
    for (uint32_t i = 0; i < tree->ndecls; i++) {
      const MsDecl *decl = tree->decls[i];
      if (decl->kind == MS_D_INTERFACE && decl->id == ref->decl.node && ref->index < decl->u.iface.methods.len) {
        const MsMethod *op = decl->u.iface.methods.ptr[ref->index];
        return op->mutating || (include_consuming && op->consuming);
      }
    }
  }
  return false;
}

bool ms_own_fresh_value(const MsFacts *facts, const MsExpr *value) {
  while (value->kind == MS_E_UNARY && value->op == MS_U_TRY) {
    value = value->u.bin.left;
  }
  if (value->kind == MS_E_MATCH) {
    bool yields = false;
    for (uint32_t arm = 0; arm < value->u.match.arms.len; arm++) {
      const MsExpr *arm_value = value->u.match.arms.ptr[arm]->value;
      if (arm_value == NULL) {
        continue;
      }
      if (!ms_own_fresh_value(facts, arm_value)) {
        return false;
      }
      yields = true;
    }
    return yields;
  }
  if (value->kind == MS_E_NAME) {
    const MsRef *ref = ms_facts_ref(facts, value->id);
    return ref == NULL || ref->kind == MS_REF_NONE || ref->kind == MS_REF_CASE;
  }
  return value->kind == MS_E_CALL || value->kind == MS_E_LIST || value->kind == MS_E_MAP || value->kind == MS_E_TEXT;
}

void ms_own_expr_text(MsStrBuild *out, const MsNames *names, const MsExpr *expr) {
  MsExpr *left = NULL;
  MsExpr *index = NULL;
  if (expr->kind == MS_E_NAME) {
    ms_strbuild_append(out, ms_names_span(names, expr->u.sym));
  } else if (expr->kind == MS_E_MEMBER) {
    ms_own_expr_text(out, names, expr->u.member.left);
    ms_strbuild_append_text(out, ".");
    ms_strbuild_append(out, ms_names_span(names, expr->u.member.name));
  } else if (expr->kind == MS_E_CALL) {
    ms_own_expr_text(out, names, expr->u.call.callee);
    ms_strbuild_append_text(out, "(..)");
  } else if (ms_expr_index(expr, &left, &index)) {
    ms_own_expr_text(out, names, left);
    ms_strbuild_append_text(out, "[..]");
  } else {
    ms_strbuild_append_text(out, "this value");
  }
}

static bool own_fmt_ext(MsStrBuild *out, const MsCheckProgram *program, char verb, va_list *ap) {
  if (verb != 'E') {
    return false;
  }
  ms_own_expr_text(out, program->names, va_arg(*ap, const MsExpr *));
  return true;
}

void ms_own_appendf(const MsCheckProgram *program, MsStrBuild *out, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(program, out, own_fmt_ext, fmt, &ap);
  va_end(ap);
}

void ms_own_reportf(MsCheckProgram *program, uint32_t module, MsPos pos, const char *fmt, ...) {
  MsStrBuild text = ms_strbuild_new();
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(program, &text, own_fmt_ext, fmt, &ap);
  va_end(ap);
  ms_check_report(program, module, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

const MsExpr *ms_own_member_root(const MsExpr *expr) {
  while (expr != NULL && expr->kind == MS_E_MEMBER) {
    expr = expr->u.member.left;
  }
  return expr;
}

const MsExpr *ms_own_place_root(const MsExpr *expr, bool *indexed) {
  MsExpr *left = NULL;
  MsExpr *index = NULL;
  while (expr != NULL) {
    if (expr->kind == MS_E_MEMBER) {
      expr = expr->u.member.left;
    } else if (ms_expr_index(expr, &left, &index)) {
      if (indexed != NULL) {
        *indexed = true;
      }
      expr = left;
    } else {
      break;
    }
  }
  return expr;
}

const MsExpr *ms_own_call_arg_expr(const MsExpr *call, const MsCallArg *arg, bool *is_receiver) {
  if (is_receiver != NULL) {
    *is_receiver = false;
  }
  if (arg->source != MS_ARG_WRITTEN) {
    return NULL;
  }
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind == MS_E_MEMBER && arg->node.node == callee->u.member.left->id) {
    if (is_receiver != NULL) {
      *is_receiver = true;
    }
    return callee->u.member.left;
  }
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    if (call->u.call.args.ptr[at].value->id == arg->node.node) {
      return call->u.call.args.ptr[at].value;
    }
  }
  return NULL;
}

const MsCallArg *ms_own_call_arg_for(const MsCall *fact, const MsExpr *value, uint32_t *index) {
  for (uint32_t at = 0; at < fact->arg_count; at++) {
    if (fact->args[at].source == MS_ARG_WRITTEN && fact->args[at].node.node == value->id) {
      if (index != NULL) {
        *index = at;
      }
      return &fact->args[at];
    }
  }
  return NULL;
}

uint64_t ms_own_moving_mask(const MsFacts *facts, MsParams params, bool consuming) {
  uint64_t moving = consuming ? UINT64_C(1) : 0;
  for (uint32_t at = 0; at < params.len; at++) {
    const MsRef *ref = ms_facts_ref(facts, params.ptr[at]->id);
    if (params.ptr[at]->moving && ref != NULL && ref->kind == MS_REF_PARAM && ref->local < 64) {
      moving |= UINT64_C(1) << ref->local;
    }
  }
  return moving;
}

bool ms_own_decl_callables(const MsDecl *decl, unsigned flags, MsOwnCallableFn fn, void *ctx) {
  const bool deferred = (flags & MS_OWN_CALL_DEFERRED) != 0;
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN:
    if (deferred || !decl->u.fn.deferred) {
      const MsOwnCallable c = {.decl = decl, .func = &decl->u.fn, .node = decl->id,
                               .params = decl->u.fn.params, .body = decl->u.fn.body};
      fn(ctx, &c);
    }
    return true;
  case MS_D_IMPL:
    for (uint32_t at = 0; at < decl->u.impl.methods.len; at++) {
      const MsMethod *method = decl->u.impl.methods.ptr[at];
      if (deferred || !method->func.deferred) {
        const MsOwnCallable c = {.decl = decl, .func = &method->func, .method = method, .node = method->id,
                                 .params = method->func.params, .body = method->func.body,
                                 .consuming = method->consuming};
        fn(ctx, &c);
      }
    }
    return true;
  case MS_D_TEST:
    if ((flags & MS_OWN_CALL_TESTS) != 0) {
      const MsOwnCallable c = {.decl = decl, .node = decl->id, .body = decl->u.test.body};
      fn(ctx, &c);
      return true;
    }
    return false;
  case MS_D_CONST:
  case MS_D_TYPE:
  case MS_D_ENUM:
  case MS_D_ALIAS:
  case MS_D_INTERFACE:
    return false;
  }
  return false;
}

void ms_own_module_callables(const MsModule *tree, unsigned flags, MsOwnCallableFn fn, void *ctx) {
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    (void)ms_own_decl_callables(tree->decls[i], flags, fn, ctx);
  }
}
