/* compiler/own/relays.c: borrowed results that would leave as owned ones (see relays.h). */
#include "compiler/own/relays.h"

#include "compiler/own/bind.h"
#include "compiler/own/class.h"
#include "compiler/own/expr_text.h"
#include "compiler/own/result_borrows.h"
#include "compiler/syntax/walk.h"

typedef struct ErrorMemoEntry {
  uint64_t key;
  uint8_t state; /* 1 = visiting, 2 = false, 3 = true */
} ErrorMemoEntry;

MS_LIST_DEFINE(ErrorMemoList, error_memo_list, ErrorMemoEntry)

typedef struct Relays {
  MsCheckProgram *program;
  MsClassifier *classes;
  uint32_t module;
  const MsFacts *facts;
  const MsExpr *callee; /* the name of the call just entered: written as a callee, not used as a value */
  const MsExpr *applied; /* the name of the type application just entered, which checks as a whole */
  MsBindingList views;   /* locals bound to a borrowed part of a parameter: they borrow it too */
  ErrorMemoList *memo;   /* shared across modules: memoized callee_may_hold_error results */
  uint64_t moving;       /* parameters (and `fn move` receiver 0) owned by the callable */
  bool ref_result;       /* the callable being walked answers a `&` result: a borrowed error leaves as a borrow */
} Relays;

static uint64_t moving_mask(const MsFacts *facts, MsParams params, bool consuming) {
  uint64_t moving = consuming ? UINT64_C(1) : 0; /* the receiver of a consuming method is parameter 0 */
  for (uint32_t at = 0; at < params.len; at++) {
    const MsRef *ref = ms_facts_ref(facts, params.ptr[at]->id);
    if (params.ptr[at]->moving && ref != NULL && ref->kind == MS_REF_PARAM && ref->local < 64) {
      moving |= UINT64_C(1) << ref->local;
    }
  }
  return moving;
}

static bool owns_memory(const Relays *pass, MsTy ty) {
  return ty != MS_TY_NONE && ms_class_of(pass->classes, ty) != MS_CLASS_COPY;
}

/* A parameter, a field of one, or a local bound to one, that the function only borrows. */
static bool is_borrowed_param_place(const Relays *pass, const MsExpr *place) {
  const MsExpr *root = place;
  while (root->kind == MS_E_MEMBER) {
    root = root->u.member.left;
  }
  const MsRef *ref = root->kind == MS_E_NAME ? ms_facts_ref(pass->facts, root->id) : NULL;
  if (ref == NULL) {
    return false;
  }
  if (ref->kind == MS_REF_LOCAL) {
    uint32_t binding = 0;
    for (size_t index = 0; ms_bind_of(pass->facts, root->id, &binding) && index < pass->views.len; index++) {
      if (pass->views.ptr[index] == binding) {
        return true;
      }
    }
    return false;
  }
  return ref->kind == MS_REF_PARAM && !(ref->local < 64 && (pass->moving >> ref->local & 1u) != 0);
}

/* A name, a field or an element: storage that keeps its value after the call, whoever owns it. A borrowed error in
 * the call's result is part of it, so a `?` that moved the error out would take it from that storage. */
static bool is_named_place(const Relays *pass, const MsExpr *place) {
  MsExpr *left = NULL;
  MsExpr *at = NULL;
  return is_borrowed_param_place(pass, place) || place->kind == MS_E_NAME || place->kind == MS_E_MEMBER ||
         ms_expr_index(place, &left, &at);
}

/* Whether a callee can answer a Result whose error is a part of one of its arguments, not an error it built: it writes
 * `error(place)` of a name it does not move, returns such a Result whole, or relays one through `?` or a returned call.
 * A callee that only builds its errors hands `?` an error nobody else owns, so `?` takes it without a copy. */
typedef struct ErrorScan {
  const MsCheckProgram *program;
  const MsFacts *facts;
  MsParams params;
  ErrorMemoList *memo;
  bool found;
} ErrorScan;

static bool callee_may_hold_error(const MsCheckProgram *program, ErrorMemoList *memo, const MsCall *call);

static ErrorMemoEntry *memo_find(ErrorMemoList *memo, uint64_t key) {
  for (size_t i = 0; i < memo->len; i++) {
    if (memo->ptr[i].key == key) {
      return &memo->ptr[i];
    }
  }
  return NULL;
}

static bool is_unmoved_place(const ErrorScan *scan, const MsExpr *expr) {
  MsExpr *left = NULL;
  MsExpr *at = NULL;
  const bool place = expr->kind == MS_E_NAME || expr->kind == MS_E_MEMBER || ms_expr_index(expr, &left, &at);
  const MsRef *ref = expr->kind == MS_E_NAME ? ms_facts_ref(scan->facts, expr->id) : NULL;
  if (ref != NULL && ref->kind == MS_REF_PARAM && ref->local < scan->params.len && !scan->params.ptr[ref->local]->moving) {
    return true; /* a parameter the callee borrows is never its to give away, at its last read too */
  }
  if (!place || ms_facts_use(scan->facts, expr->id) == MS_USE_MOVE) {
    return false;
  }
  return !(expr->kind == MS_E_NAME && scan->facts->last != NULL && expr->id < scan->facts->node_count && scan->facts->last[expr->id] != 0);
}

static bool is_result_value(const ErrorScan *scan, const MsExpr *expr) {
  return ms_ty_is(&scan->program->types, ms_facts_type(scan->facts, expr->id), MS_BUILTIN_Result);
}

static void scan_call_error(ErrorScan *scan, const MsExpr *call_expr) {
  if (scan->found) {
    return;
  }
  const MsCall *call = ms_facts_call(scan->facts, call_expr->id);
  if (call != NULL && callee_may_hold_error(scan->program, scan->memo, call)) {
    scan->found = true;
  }
}

static void scan_stmt(void *ctx, const MsStmt *stmt) {
  ErrorScan *scan = ctx;
  const MsExpr *value = stmt->kind == MS_S_RETURN ? stmt->u.expr : NULL;
  if (scan->found || value == NULL || !is_result_value(scan, value)) {
    return;
  }
  if (is_unmoved_place(scan, value)) {
    scan->found = true; /* a Result of an argument, returned whole */
  } else if (value->kind == MS_E_CALL) {
    scan_call_error(scan, value);
  }
}

static void scan_expr(void *ctx, const MsExpr *expr) {
  ErrorScan *scan = ctx;
  if (scan->found) {
    return;
  }
  if (expr->kind == MS_E_UNARY && expr->op == MS_U_TRY && expr->u.bin.left->kind == MS_E_CALL) {
    scan_call_error(scan, expr->u.bin.left); /* the relay hands the callee's error on */
    return;
  }
  const MsCall *call = expr->kind == MS_E_CALL ? ms_facts_call(scan->facts, expr->id) : NULL;
  if (call != NULL && call->callee.kind == MS_REF_CASE && call->arg_count == 1 && expr->u.call.args.len == 1 &&
      is_result_value(scan, expr) && is_unmoved_place(scan, expr->u.call.args.ptr[0].value) &&
      call->callee.index != 0) {
    scan->found = true; /* `error(cause)` of a part an argument holds */
  }
}

static bool callee_may_hold_error(const MsCheckProgram *program, ErrorMemoList *memo, const MsCall *call) {
  const MsFunc *func = call->callee.kind == MS_REF_FUNCTION || call->callee.kind == MS_REF_METHOD ? ms_own_find_func(program, &call->callee) : NULL;
  if (func == NULL || func->external || func->bodiless || call->callee.decl.module >= program->modules.len) {
    return false; /* a native builds its errors */
  }
  const uint64_t key = ((uint64_t)call->callee.decl.module << 32) | call->callee.decl.node;
  ErrorMemoEntry *entry = memo_find(memo, key);
  if (entry != NULL) {
    return entry->state == 3; /* a cycle adds no error origin of its own */
  }
  const size_t slot = memo->len;
  error_memo_list_push(memo, (ErrorMemoEntry){.key = key, .state = 1});
  ErrorScan scan = {.program = program, .facts = &program->modules.ptr[call->callee.decl.module].facts,
                    .params = func->params, .memo = memo, .found = false};
  const MsVisitor visitor = {.ctx = &scan, .stmt = scan_stmt, .expr = scan_expr};
  ms_walk_callable(&visitor, func->params, func->body);
  memo->ptr[slot].state = scan.found ? 3 : 2;
  return scan.found;
}

/* Whether a call's result borrows an argument that is a place someone else owns: a borrowed result of a temporary the
 * caller made leaves as that temporary's owner. */
static bool borrows_a_place(const Relays *pass, const MsExpr *call_expr) {
  const MsCall *call = ms_facts_call(pass->facts, call_expr->id);
  if (call == NULL || call->callee.kind != MS_REF_FUNCTION ||
      !ms_own_result_is_borrowed(pass->program, call->callee.decl.module, call->callee.decl.node) ||
      !callee_may_hold_error(pass->program, pass->memo, call)) {
    return false;
  }
  const uint64_t mask = ms_own_result_borrow_mask(pass->program, call->callee.decl.module, call->callee.decl.node);
  for (uint32_t index = 0; index < call->arg_count && index < 63; index++) {
    if ((mask & (UINT64_C(1) << index)) == 0 || call->args[index].source != MS_ARG_WRITTEN) {
      continue;
    }
    for (uint32_t at = 0; at < call_expr->u.call.args.len; at++) {
      const MsExpr *written = call_expr->u.call.args.ptr[at].value;
      if (written->id == call->args[index].node.node && is_named_place(pass, written)) {
        return true;
      }
    }
  }
  return false;
}

/* The error type of a `Result` operand that would hand a borrowed error out as an owned one, or MS_TY_NONE. */
static bool relays_borrowed_error(const Relays *pass, const MsExpr *operand) {
  const MsTyTable *types = &pass->program->types;
  const MsTy ty = ms_facts_type(pass->facts, operand->id);
  if (ty == MS_TY_NONE || !ms_ty_is(types, ty, MS_BUILTIN_Result) || ms_ty_arg_count(types, ty) != 2 ||
      !owns_memory(pass, ms_ty_args(types, ty)[1])) {
    return false;
  }
  if (operand->kind == MS_E_CALL) {
    return borrows_a_place(pass, operand);
  }
  return is_borrowed_param_place(pass, operand);
}

static void report_try(Relays *pass, const MsExpr *try_expr, const MsExpr *operand) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, operand->kind == MS_E_CALL ? "the result of `" : "`");
  ms_own_expr_text(&text, pass->program->names, operand);
  ms_strbuild_append_text(&text, operand->kind == MS_E_CALL ? "` is a borrow of its arguments, so `?` cannot move its error out; write `"
                                                             : "` is a borrow, so `?` cannot move its error out; write `");
  ms_own_expr_text(&text, pass->program->names, operand);
  ms_strbuild_append_text(&text, ".clone()?` to relay a copy, or take it from an owner");
  ms_check_report(pass->program, pass->module, try_expr->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

/* A function that returns a borrow of its arguments, named as a value: the function type's result is owned. */
static void check_function_value(Relays *pass, const MsExpr *name, const MsExpr *value) {
  const MsRef *ref = ms_facts_ref(pass->facts, name->id);
  if (ref == NULL || ref->kind != MS_REF_FUNCTION || !ms_own_result_is_borrowed(pass->program, ref->decl.module, ref->decl.node)) {
    return;
  }
  const MsTy ty = ms_facts_type(pass->facts, value->id);
  const MsTyTable *types = &pass->program->types;
  if (ty == MS_TY_NONE || ms_ty_kind(types, ty) != MS_TY_FUNCTION || ms_ty_result_ref(types, ty) ||
      !owns_memory(pass, ms_ty_result(types, ty))) {
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "`");
  ms_own_expr_text(&text, pass->program->names, name);
  ms_strbuild_append_text(&text, "` returns a borrow of its arguments, so as a function value its result would be a hidden copy; "
                                 "wrap it in a closure that returns `.clone()` of the call");
  ms_check_report(pass->program, pass->module, name->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

static void visit_stmt(void *ctx, const MsStmt *stmt) {
  Relays *pass = ctx;
  uint32_t binding = 0;
  if (stmt->kind == MS_S_BIND && !stmt->u.bind.is_mutable && stmt->u.bind.pattern->kind == MS_P_NAME && stmt->u.bind.value != NULL &&
      (stmt->u.bind.value->kind == MS_E_NAME || stmt->u.bind.value->kind == MS_E_MEMBER) &&
      is_borrowed_param_place(pass, stmt->u.bind.value) && ms_bind_of(pass->facts, stmt->u.bind.pattern->id, &binding)) {
    ms_binding_list_push(&pass->views, binding);
  }
}

static void visit_expr(void *ctx, const MsExpr *expr) {
  Relays *pass = ctx;
  if (expr->kind == MS_E_CALL) {
    const MsExpr *callee = expr->u.call.callee;
    pass->callee = callee->kind == MS_E_APPLY ? callee->u.apply.left : callee;
  }
  if (expr->kind == MS_E_UNARY && expr->op == MS_U_TRY && !pass->ref_result && relays_borrowed_error(pass, expr->u.bin.left)) {
    report_try(pass, expr, expr->u.bin.left);
  }
  if (expr->kind == MS_E_APPLY && expr->u.apply.left->kind == MS_E_NAME && expr->u.apply.left != pass->callee) {
    pass->applied = expr->u.apply.left;
    check_function_value(pass, expr->u.apply.left, expr);
  }
  if (expr->kind == MS_E_NAME && expr != pass->callee && expr != pass->applied) {
    check_function_value(pass, expr, expr);
  }
}

void ms_own_relays(MsCheckProgram *program, MsClassifier *classes) {
  ErrorMemoList memo = {0};
  for (uint32_t module = 0; module < program->user_modules && module < (uint32_t)program->modules.len; module++) {
    if (!ms_check_is_user_module(program, module)) {
      continue;
    }
    Relays pass = {.program = program, .classes = classes, .module = module,
                   .facts = &program->modules.ptr[module].facts, .memo = &memo};
    const MsModule *tree = program->modules.ptr[module].tree;
    const MsVisitor visitor = {.ctx = &pass, .expr = visit_expr, .stmt = visit_stmt};
    for (uint32_t index = 0; index < tree->ndecls; index++) {
      const MsDecl *decl = tree->decls[index];
      if (decl->kind == MS_D_FN && decl->u.fn.deferred) {
        continue;
      }
      if (decl->kind == MS_D_FN) {
        pass.ref_result = ms_own_result_is_borrowed(program, module, decl->id);
        pass.moving = moving_mask(pass.facts, decl->u.fn.params, false);
        ms_walk_callable(&visitor, decl->u.fn.params, decl->u.fn.body);
      } else if (decl->kind == MS_D_IMPL) {
        for (uint32_t at = 0; at < decl->u.impl.methods.len; at++) {
          const MsMethod *method = decl->u.impl.methods.ptr[at];
          if (method->func.deferred) {
            continue;
          }
          pass.ref_result = ms_own_result_is_borrowed(program, module, method->id);
          pass.moving = moving_mask(pass.facts, method->func.params, method->consuming);
          ms_walk_callable(&visitor, method->func.params, method->func.body);
        }
      } else {
        ms_walk_decl(&visitor, decl);
      }
      pass.ref_result = false;
      pass.moving = 0;
    }
    ms_binding_list_free(&pass.views);
  }
  error_memo_list_free(&memo);
}
