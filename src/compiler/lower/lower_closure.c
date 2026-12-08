/* compiler/lower/lower_closure.c: lambdas and calls of function values.
 *
 * A lambda becomes a closure function whose first parameter is the environment and whose captures are copies of
 * the parameters and locals it reads from the function around it. The maker finds the captures, builds the
 * `closure.new`, and queues the body; the body is lowered after the maker (lower_lambda_bodies), with each capture
 * read once from the environment at its start. A lambda that changes a captured variable, or holds a lambda,
 * is not lowered yet. */
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/own/own.h"
#include "compiler/syntax/walk.h"

/* ---- making the closure ---- */

uint32_t lower_closure_func(Lower *cx, MirTy fn_ty, const LowerCapture *captures, uint32_t count) {
  const MirTyData *data = mir_ty_data(cx->module, fn_ty);
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)data->nargs + 1);
  params[0] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  for (uint32_t index = 0; index < data->nargs; index++) {
    params[index + 1] = (MirParam){data->args[index], (uint8_t)(mir_owns(data->owned, index) ? MM_MOVE : MM_BORROW)};
  }
  const MsName name = lower_fmt_name(cx, "closure.%zu", (size_t)cx->module->funcs.len);
  MirFunc func;
  mir_func_init(cx->module, &func, name, params, data->nargs + 1, data->elem);
  func.kind = MFK_CLOSURE;
  func.linkage = ML_INTERNAL;
  func.ret_borrowed = data->ret_borrowed;
  func.captures = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirTy, (size_t)count + 1);
  for (uint32_t index = 0; index < count; index++) {
    func.captures[index] = captures[index].ty;
  }
  func.ncaptures = count;
  return mir_add_func(cx->module, &func);
}

/* ---- finding the captures and shared variables ---- */

typedef struct Scan {
  LowerFn *fn;
  const MsExpr *root;
  uint8_t *declared; /* by local id: bound inside the lambda */
  uint32_t nvars;
  const MsExpr **names;
  const MsRef **refs; /* parallel to names: the ref a call fact holds for a callee, else NULL */
  MsName *syms;       /* parallel to names: the name written, which an assignment's bare-name target has no expression for */
  uint32_t nnames, cnames;
  const MsExpr **inner; /* lambdas written inside the root: their parameters are bound there */
  uint32_t ninner, cinner;
  const LowerCapture *captures;
  uint32_t ncaptures;
  bool *changed; /* parallel to captures: the lambda changes it */
} Scan;

static void declare(Scan *scan, uint32_t local) {
  if (local < scan->nvars) {
    scan->declared[local] = 1;
  }
}

static void declare_pattern(Scan *scan, const MsPattern *pattern) {
  const MsRef *ref = ms_facts_ref(scan->fn->facts, pattern->id);
  if (pattern->kind == MS_P_NAME && ref != NULL && ref->kind == MS_REF_LOCAL) {
    declare(scan, ref->local);
  }
  for (uint32_t index = 0; pattern->kind == MS_P_LIST && index < pattern->u.list.len; index++) {
    declare_pattern(scan, pattern->u.list.ptr[index]);
  }
  for (uint32_t index = 0; pattern->kind == MS_P_TYPE && index < pattern->u.fields.len; index++) {
    declare_pattern(scan, pattern->u.fields.ptr[index].pattern);
  }
}

static const MsExpr *strip_place_root(const MsExpr *root, bool unwrap_try) {
  for (;;) {
    MsExpr *left = NULL, *at = NULL;
    if (root != NULL && root->kind == MS_E_MEMBER) {
      root = root->u.member.left;
    } else if (unwrap_try && root != NULL && root->kind == MS_E_UNARY && root->op == MS_U_TRY) {
      root = root->u.bin.left;
    } else if (root != NULL && ms_expr_index(root, &left, &at)) {
      root = left;
    } else {
      return root;
    }
  }
}

/* Notes that the lambda changes the captured variable `ref` names (`name`, 0 for a statement's own target). */
static void mark_changed(Scan *scan, const MsRef *ref, MsName name) {
  for (uint32_t at = 0; ref != NULL && scan->changed != NULL && at < scan->ncaptures; at++) {
    const LowerCapture *capture = &scan->captures[at];
    scan->changed[at] = scan->changed[at] ||
                        (capture->kind == ref->kind && capture->index == ref->local && (name == 0 || capture->name == name));
  }
}

static void push_sym(Scan *scan, const MsExpr *name, const MsRef *ref, MsName sym) {
  if (ref == NULL) {
    return;
  }
  if (scan->nnames == scan->cnames) {
    uint32_t next = scan->cnames;
    scan->names = fn_grow(scan->fn, scan->names, &next, scan->nnames, sizeof(const MsExpr *));
    next = scan->cnames;
    scan->refs = fn_grow(scan->fn, scan->refs, &next, scan->nnames, sizeof(const MsRef *));
    scan->syms = fn_grow(scan->fn, scan->syms, &scan->cnames, scan->nnames, sizeof(MsName));
  }
  scan->names[scan->nnames] = name;
  scan->syms[scan->nnames] = sym;
  scan->refs[scan->nnames++] = ref;
}

static void push_name(Scan *scan, const MsExpr *name, const MsRef *ref) {
  push_sym(scan, name, ref, name->u.sym);
}

static void scan_stmt(void *ctx, const MsStmt *stmt) {
  Scan *scan = ctx;
  const MsRef *ref = ms_facts_ref(scan->fn->facts, stmt->id);
  if (stmt->kind == MS_S_BIND) {
    declare_pattern(scan, stmt->u.bind.pattern);
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    declare_pattern(scan, stmt->u.branch.binding);
  } else if (stmt->kind == MS_S_FOR && ref != NULL) {
    declare(scan, ref->local);
  } else if (stmt->kind == MS_S_ASSIGN && !(stmt->u.assign.target != NULL && fn_is_c_place(scan->fn, stmt->u.assign.target))) {
    /* a write through a captured pointer changes C memory, not the capture */
    const MsExpr *root = strip_place_root(stmt->u.assign.target, false);
    const MsRef *target = ms_facts_ref(scan->fn->facts, root != NULL && root->kind == MS_E_NAME ? root->id : stmt->id);
    /* A target that is a bare name is kept in the statement's `name`, not as an expression. */
    mark_changed(scan, target, root != NULL && root->kind == MS_E_NAME ? root->u.sym : (stmt->u.assign.member_target ? 0 : stmt->u.assign.name));
    if (root == NULL && !stmt->u.assign.member_target && scan->root != NULL) { /* a bare name no expression stands for: still a capture */
      push_sym(scan, NULL, ms_facts_ref(scan->fn->facts, stmt->id), stmt->u.assign.name);
    }
  }
}

static void scan_expr(void *ctx, const MsExpr *expr) {
  Scan *scan = ctx;
  if (expr->kind == MS_E_LAMBDA && expr != scan->root) {
    FN_PUSH(scan->fn, scan->inner, scan->ninner, scan->cinner, expr);
  } else if (expr->kind == MS_E_MATCH) {
    for (uint32_t index = 0; index < expr->u.match.arms.len; index++) {
      const MsArm *arm = expr->u.match.arms.ptr[index];
      const MsRef *ref = ms_facts_ref(scan->fn->facts, arm->id);
      for (uint32_t at = 0; ref != NULL && at < arm->bindings.len; at++) {
        declare(scan, ref->local + at);
      }
    }
  } else if (expr->kind == MS_E_NAME) {
    push_name(scan, expr, ms_facts_ref(scan->fn->facts, expr->id));
  } else if (expr->kind == MS_E_CALL && expr->u.call.callee->kind == MS_E_NAME) {
    const MsCall *call = ms_facts_call(scan->fn->facts, expr->id);
    if (call != NULL && (call->callee.kind == MS_REF_PARAM || call->callee.kind == MS_REF_LOCAL)) {
      push_name(scan, expr->u.call.callee, &call->callee);
    }
  }
}

/* Whether the parameter reference `expr` names a parameter of the lambda itself. */
static bool is_own_param(const LowerFn *fn, const MsExpr *lambda, MsName sym, const MsRef *ref) {
  (void)fn;
  const MsParams *params = (const MsParams *)&lambda->u.lambda.params;
  return ref->local < params->len && params->ptr[ref->local]->name == sym;
}

static bool have_capture(const LowerCapture *captures, uint32_t count, uint8_t kind, uint32_t index, MsName name) {
  for (uint32_t at = 0; at < count; at++) {
    if (captures[at].kind == kind && captures[at].index == index && captures[at].name == name) {
      return true;
    }
  }
  return false;
}

/* A call that hands a captured variable (or a part of it) on as a `var` argument changes it. */
static void scan_var_args(void *ctx, const MsExpr *expr) {
  Scan *scan = ctx;
  if (expr->kind != MS_E_CALL) {
    return;
  }
  const MsCall *call = ms_facts_call(scan->fn->facts, expr->id);
  for (uint32_t index = 0; call != NULL && index < call->arg_count; index++) {
    if ((call->args[index].flags & MS_PARAM_VAR) == 0 || call->args[index].source != MS_ARG_WRITTEN) {
      continue;
    }
    const MsExpr *written = fn_written_arg(expr, call->args[index].node.node);
    if (written != NULL && fn_is_c_place(scan->fn, written)) {
      continue; /* C memory behind a pointer changes, not the capture */
    }
    const MsExpr *root = strip_place_root(written, true);
    mark_changed(scan, root != NULL && root->kind == MS_E_NAME ? ms_facts_ref(scan->fn->facts, root->id) : NULL,
                 root != NULL && root->kind == MS_E_NAME ? root->u.sym : 0);
  }
}

static void scan_lambda(LowerFn *fn, Scan *scan, const MsExpr *lambda, const LowerCapture *captures, uint32_t count,
                        bool *changed) {
  *scan = (Scan){.fn = fn,
                 .root = lambda,
                 .declared = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, uint8_t, (size_t)fn->nvars + 1),
                 .nvars = fn->nvars,
                 .captures = captures,
                 .ncaptures = count,
                 .changed = changed};
  const MsVisitor visitor = {.ctx = scan, .stmt = scan_stmt, .expr = captures != NULL ? scan_var_args : scan_expr};
  for (size_t at = 0; at < lambda->u.lambda.params.len; at++) {
    if (lambda->u.lambda.params.ptr[at]->def != NULL) { /* a default is evaluated in the closure */
      ms_walk_expr(&visitor, lambda->u.lambda.params.ptr[at]->def);
    }
  }
  ms_walk_block(&visitor, lambda->u.lambda.body);
}

static bool find_captures(LowerFn *fn, const MsExpr *lambda, LowerCapture **out, uint32_t *count) {
  Scan scan;
  scan_lambda(fn, &scan, lambda, NULL, 0, NULL);
  LowerCapture *captures = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, LowerCapture, (size_t)scan.nnames + 1);
  uint32_t used = 0;
  for (uint32_t index = 0; index < scan.nnames; index++) {
    const MsExpr *name = scan.names[index];
    const MsName sym = scan.syms[index];
    const MsRef *ref = scan.refs[index];
    if (ref->kind != MS_REF_PARAM && ref->kind != MS_REF_LOCAL) {
      continue;
    }
    bool bound = ref->kind == MS_REF_PARAM ? is_own_param(fn, lambda, sym, ref)
                                            : (ref->local < fn->nvars && scan.declared[ref->local] != 0);
    for (uint32_t at = 0; ref->kind == MS_REF_PARAM && !bound && at < scan.ninner; at++) {
      bound = is_own_param(fn, scan.inner[at], sym, ref);
    }
    if (!bound && !have_capture(captures, used, (uint8_t)ref->kind, ref->local, sym)) {
      captures[used++] = (LowerCapture){(uint8_t)ref->kind, ref->local, sym, name, MIR_VOID, false, MIR_VOID, false};
    }
  }
  *out = captures;
  *count = used;
  return true;
}

/* Which of the captures the lambda changes (assigns, or hands on as a `var` argument): it shares their storage. */
static bool capture_changes(LowerFn *fn, const MsExpr *lambda, const LowerCapture *captures, uint32_t count, bool *changed) {
  Scan scan;
  scan_lambda(fn, &scan, lambda, captures, count, changed);
  bool any = false;
  for (uint32_t at = 0; at < count; at++) {
    any = any || changed[at];
  }
  return any;
}

typedef struct SharedScan {
  LowerFn *fn;
  const MsExpr *callee;  /* the callee of the call visited last: a method named there is called, not a value */
  const MsExpr *applied; /* the type application visited last: it records the type of its member operand */
} SharedScan;

static void mark_shared(LowerFn *fn, uint8_t kind, uint32_t index) {
  if (kind == MS_REF_LOCAL && index < fn->nvars) {
    fn->shared[index] = LOWER_SHARED;
  } else if (kind == MS_REF_PARAM && index < 32) {
    fn->shared_params |= 1u << index;
  }
}

/* `local.method` used as a value where the method changes its receiver: the closure shares the local's slot. */
static void find_shared_method(SharedScan *scan, const MsExpr *expr) {
  LowerFn *fn = scan->fn;
  const MsRef *ref = ms_facts_ref(fn->facts, expr->id);
  const MsExpr *left = expr->u.member.left;
  const MsRef *place = left->kind == MS_E_NAME ? ms_facts_ref(fn->facts, left->id) : NULL;
  const bool local = place != NULL && place->kind == MS_REF_LOCAL && place->local < fn->nvars;
  const bool param = place != NULL && place->kind == MS_REF_PARAM && place->local < 32;
  if (ref == NULL || (ref->kind != MS_REF_METHOD && ref->kind != MS_REF_NATIVE) || (!local && !param)) {
    return;
  }
  const MsCall call = {.callee = *ref};
  LowerTarget target;
  bool changes = false;
  if (ref->kind == MS_REF_METHOD && fn_callee_target(fn, &call, &target)) {
    changes = (target.receiver_flags & MS_PARAM_VAR) != 0;
  } else {
    const MsExpr *typed = scan->applied != NULL && scan->applied->u.apply.left == expr ? scan->applied : expr;
    const MirTy fn_ty = fn_type(fn, ms_facts_type(fn->facts, typed->id));
    const MirTyData *data = mir_ty_data(fn->cx->module, fn_ty);
    const MsTy owner = fn_subst(fn, ms_facts_type(fn->facts, left->id));
    changes = data->kind == MK_FN &&
              fn_native_changes_receiver(fn, owner, ms_names_span(fn->cx->program->names, expr->u.member.name), data->elem);
  }
  if (changes) {
    mark_shared(fn, (uint8_t)place->kind, place->local);
  }
}

static void find_shared_expr(void *ctx, const MsExpr *expr) {
  SharedScan *scan = ctx;
  LowerFn *fn = scan->fn;
  if (expr->kind == MS_E_MEMBER && ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE) {
    /* A field handed on leaves the record partly moved: only a variable keeps the mask of what is left to release. */
    const MsExpr *root = expr;
    while (root->kind == MS_E_MEMBER) {
      root = root->u.member.left;
    }
    const MsRef *held = root->kind == MS_E_NAME ? ms_facts_ref(fn->facts, root->id) : NULL;
    if (held != NULL && held->kind == MS_REF_LOCAL && held->local < fn->nvars) {
      fn->holds_value[held->local] = true;
    }
  }
  if (expr->kind == MS_E_CALL) {
    scan->callee = expr->u.call.callee;
  } else if (expr->kind == MS_E_APPLY && expr->u.apply.types.len != 0) {
    scan->applied = expr;
  } else if (expr->kind == MS_E_MEMBER && expr != scan->callee) {
    find_shared_method(scan, expr);
  }
  LowerCapture *captures = NULL;
  uint32_t count = 0;
  if (expr->kind != MS_E_LAMBDA || fn->failed || !find_captures(fn, expr, &captures, &count) || count == 0) {
    return;
  }
  bool *changed = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, bool, (size_t)count + 1);
  if (!capture_changes(fn, expr, captures, count, changed)) {
    return;
  }
  for (uint32_t at = 0; at < count; at++) {
    if (changed[at]) {
      mark_shared(fn, captures[at].kind, captures[at].index);
    }
  }
}

void fn_find_shared(LowerFn *fn, MsStmts body) {
  fn->shared = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, uint8_t, (size_t)fn->nvars + 1);
  fn->holds_value = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, bool, (size_t)fn->nvars + 1);
  SharedScan scan = {fn, NULL, NULL};
  const MsVisitor visitor = {.ctx = &scan, .expr = find_shared_expr};
  ms_walk_block(&visitor, body);
}

/* Whether an escaping closure takes the capture itself: a local the maker owns, or a parameter it was given.
 * A `var` lives in a slot the maker keeps, and a borrowed parameter is not the maker's to give away. */
static bool fn_capture_moves(const LowerFn *fn, const LowerCapture *capture) {
  if (capture->kind == MS_REF_LOCAL) {
    /* A binding the maker's scope owns; a loop element or pattern binding is a view, a `var` re-owns. */
    return capture->index < fn->nvars && fn->local_owns != NULL && fn->local_owns[capture->index] == 1 &&
           (fn->closing == NULL || !fn->closing_var[capture->index]);
  }
  const uint32_t param_at = capture->index + (fn->lambda != NULL ? 1u : 0u); /* a closure's first parameter is its environment */
  return param_at < fn->b.func.nparams && fn->b.func.params[param_at].mode == MM_MOVE &&
         (fn->closing == NULL || capture->index >= LOWER_MAX_CLOSING_PARAMS ||
          !fn->closing_var[fn->nvars + capture->index]);
}

/* Whether an escaping closure owns the capture: it has something to drop, or a closer that closes it (a resource
 * made of plain fields, such as a `Pipe`, drops nothing but still needs its close). */
static bool capture_owned(LowerFn *fn, const LowerCapture *capture) {
  if (mir_needs_drop(fn->cx->module, capture->ty)) {
    return true;
  }
  if (capture->use == NULL) {
    return false;
  }
  const MsTy concrete = fn_subst(fn, ms_facts_type(fn->facts, capture->use->id));
  MsCloser closer;
  return ms_own_closer_of(fn->cx->program, concrete, &closer) && (closer.flags & MS_CLOSER_DROP) == 0 &&
         ((closer.flags & MS_CLOSER_PARTS) == 0 || lower_parts_supported(fn->cx, concrete));
}

/* The values the closure takes, as the maker reads them (a droppable one is cloned: the closure owns its copy). */
static bool capture_values(LowerFn *fn, LowerCapture *captures, uint32_t count, MirValue *out, const bool *changed,
                           bool escapes, bool *borrows, MirCaptureCloser *closers, uint32_t *nclosers) {
  for (uint32_t index = 0; index < count; index++) {
    if (changed[index] && !escapes) {
      /* A variable the lambda changes stays in the maker's slot, which the closure borrows. */
      const uint32_t at = captures[index].kind == MS_REF_LOCAL ? captures[index].index : fn->nvars + captures[index].index;
      const bool in_range = captures[index].kind == MS_REF_LOCAL ? captures[index].index < fn->nvars
                                                                 : captures[index].index < LOWER_MAX_CLOSING_PARAMS;
      const bool slotted = in_range && fn->closing != NULL && fn->closing_var[at];
      if (!slotted) {
        return fn_fail(fn, "a lambda changes a captured variable that does not live in a slot (%s %u)", captures[index].kind == MS_REF_LOCAL ? "local" : "parameter", captures[index].index);
      }
      captures[index].shared = true;
      captures[index].elem = fn->closing_types[at];
      captures[index].ty = MIR_PTR;
      out[index] = fn->closing[at];
      continue;
    }
    const MsRef ref = {.kind = captures[index].kind, .local = captures[index].index};
    MirValue value = fn_name_ref(fn, captures[index].use, &ref);
    if (value == MIR_NONE) {
      return false;
    }
    captures[index].ty = mir_b_ty(&fn->b, value);
    if (changed[index]) { /* an escaping closure keeps a variable it changes in its own environment */
      captures[index].shared = true;
      captures[index].cell = true;
      captures[index].elem = captures[index].ty;
    }
    if (capture_owned(fn, &captures[index])) {
      MirValue slot_value = MIR_NONE;
      if (!escapes) {
        *borrows = true; /* a closure that stays in its maker reads the value where it lives */
      } else if (!fn_capture_moves(fn, &captures[index])) {
        MirVar owned_var = 0;
        if (fn_closing_take(fn, &ref, value, &slot_value)) {
          value = slot_value; /* a resource or var in a slot gives its value to the closure */
        } else if (captures[index].kind == MS_REF_LOCAL && captures[index].use != NULL &&
                   fn_owned_local(fn, captures[index].use, &owned_var) && fn->b.vars.ptr[owned_var].mode == MM_MOVE) {
          fn_scope_var_released(fn, owned_var, true); /* an owning `var` the maker does not use again goes to the closure */
        } else {
          value = fn_implicit_clone(fn, value, false);
        }
      } else if (mir_ty_data(fn->cx->module, captures[index].ty)->kind == MK_FN && captures[index].use != NULL &&
                 ms_facts_use(fn->facts, captures[index].use->id) == MS_USE_CLONE) {
        value = fn_implicit_clone(fn, value, true); /* a function value is shared: each closure takes its own copy */
      } else if (fn_closing_take(fn, &ref, value, &slot_value)) {
        value = slot_value; /* a resource its scope closes gives its value to the closure, on the paths that build it */
      }
    }
    out[index] = value;
    uint32_t silent = MIR_NONE;
    if (escapes && captures[index].use != NULL && capture_owned(fn, &captures[index]) &&
        fn_capture_closer(fn, ms_facts_type(fn->facts, captures[index].use->id), captures[index].ty, &silent)) {
      closers[(*nclosers)++] = (MirCaptureCloser){index, silent}; /* the closure closes what it owns when it is dropped */
    }
  }
  return true;
}

MirValue fn_lambda(LowerFn *fn, const MsExpr *expr) {
  const MirTy fn_ty = fn_type(fn, ms_facts_type(fn->facts, expr->id));
  if (mir_ty_data(fn->cx->module, fn_ty)->kind != MK_FN) {
    (void)fn_fail(fn, "a lambda is not typed as a function");
    return MIR_NONE;
  }
  LowerCapture *captures = NULL;
  uint32_t count = 0;
  if (!find_captures(fn, expr, &captures, &count)) {
    return MIR_NONE;
  }
  bool *changed = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, bool, (size_t)count + 1);
  (void)capture_changes(fn, expr, captures, count, changed);
  MirValue *values = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, (size_t)count + 1);
  const bool escapes = ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE;

  bool borrows = false;
  MirCaptureCloser *closers = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirCaptureCloser, (size_t)count + 1);
  uint32_t nclosers = 0;
  if (!capture_values(fn, captures, count, values, changed, escapes, &borrows, closers, &nclosers)) {
    return MIR_NONE;
  }
  const uint32_t func = lower_closure_func(fn->cx, fn_ty, captures, count);
  fn->cx->module->funcs.ptr[func].capture_closers = closers;
  fn->cx->module->funcs.ptr[func].ncapture_closers = nclosers;
  fn->cx->module->funcs.ptr[func].scoped = borrows;
  /* An escaping closure of a function that keeps its closure arguments owns what it captured, and so keeps a
   * closure into its caller's frame that it took: whoever builds it holds the same borrow (the promise's start). */
  for (uint32_t index = 0; escapes && fn->keeps_scoped && index < count; index++) {
    fn->cx->module->funcs.ptr[func].keeps_scoped |= mir_ty_data(fn->cx->module, captures[index].ty)->kind == MK_FN;
  }
  /* A fault trace calls a lambda `<enclosing function>.closure`. */
  const MsName enclosing = fn->b.func.display != MS_NAME_EMPTY ? fn->b.func.display : fn->b.func.name;
  const MsSpan prefix = ms_names_span(&fn->cx->module->names, enclosing);
  fn->cx->module->funcs.ptr[func].display = lower_fmt_name(fn->cx, "%.*s.closure", (int)prefix.len, (const char *)prefix.ptr);
  const LowerSubst subst = lower_subst_copy(&fn->cx->program->arena, fn->subst);
  lower_lambda_list_push(&fn->cx->lambdas, (LowerLambda){expr, fn->module_index, func, fn->nvars, subst, captures, count, false});
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  return fn_emit(fn, MOP_ClosureNew, values, count, mir_imm_func(func), fn_ty);
}

/* ---- the body ---- */

/* Reads each capture from the environment once; a local's variable is the one its name resolves to. */
static bool bind_captures(LowerFn *fn, const LowerLambda *lambda, MirValue env) {
  fn->cap_vars = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirVar, (size_t)lambda->ncaptures + 1);
  for (uint32_t index = 0; index < lambda->ncaptures; index++) {
    const LowerCapture *capture = &lambda->captures[index];
    const MirValue value = capture->cell
                               ? mir_b_emit1(&fn->b, MOP_ClosureCapAddr, env, mir_imm_idx(index), MIR_PTR)
                               : mir_b_closure_cap(&fn->b, env, index, capture->ty);
    if (capture->shared && capture->kind == MS_REF_LOCAL && capture->index < fn->nvars) {
      fn->closing[capture->index] = value;
      fn->closing_var[capture->index] = true;
      fn->closing_types[capture->index] = capture->elem;
      fn->shared[capture->index] = LOWER_SHARED_BORROWED;
      continue;
    }
    if (capture->shared && capture->kind == MS_REF_PARAM && capture->index < LOWER_MAX_CLOSING_PARAMS) {
      /* The parameter's index is shared with the lambda's own parameters: the slot table cannot tell them apart. */
      fn->closing[fn->nvars + capture->index] = value;
      fn->closing_var[fn->nvars + capture->index] = true;
      fn->closing_types[fn->nvars + capture->index] = capture->elem;
      continue;
    }
    fn->cap_vars[index] = mir_b_declare_var(&fn->b, capture->ty, MM_BORROW);
    mir_b_def_var(&fn->b, fn->cap_vars[index], value);
    if (capture->kind == MS_REF_LOCAL) {
      if (capture->index >= fn->nvars) {
        return fn_fail(fn, "a captured local is outside the function's locals");
      }
      fn->vars[capture->index] = fn->cap_vars[index] + 1;
    }
  }
  return true;
}

bool fn_lambda_name(LowerFn *fn, const MsExpr *expr, const MsRef *ref, MirValue *out) {
  const LowerLambda *lambda = fn->lambda;
  if (lambda == NULL || ref == NULL || ref->kind != MS_REF_PARAM) {
    return false;
  }
  if (is_own_param(fn, lambda->expr, expr->u.sym, ref)) {
    return false;
  }
  for (uint32_t index = 0; index < lambda->ncaptures; index++) {
    const LowerCapture *capture = &lambda->captures[index];
    if (capture->kind == MS_REF_PARAM && capture->index == ref->local && capture->name == expr->u.sym && !capture->shared) {
      *out = mir_b_use_var(&fn->b, fn->cap_vars[index]);
      return true;
    }
  }
  return false;
}

static bool lower_lambda_body(Lower *cx, uint32_t index) {
  const LowerLambda lambda = cx->lambdas.ptr[index]; /* a copy: lowering the body may add lambdas */
  const MirFunc reserved = cx->module->funcs.ptr[lambda.func];
  LowerFn fn = lower_fn_begin(cx, lambda.module, &reserved, MFK_CLOSURE, 0, false);
  fn.subst = lambda.subst;
  fn.returns_borrow = reserved.ret_borrowed;
  fn.lambda = &lambda;
  MirValue *values = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved.nparams + 1);
  mir_b_params(&fn.b, values, reserved.nparams);
  fn.param_vars = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirVar, (size_t)reserved.nparams + 1);
  const MirTy lambda_ty = fn_type(&fn, ms_facts_type(fn.facts, lambda.expr->id));
  const MirTyData *lambda_data = mir_ty_data(cx->module, lambda_ty);
  bool lifted[LOWER_MAX_ARGS + 1] = {false};
  bool resource[LOWER_MAX_ARGS + 1] = {false};
  const MsTy source_ty = ms_ty_subst(&cx->program->types, ms_facts_type(fn.facts, lambda.expr->id), lambda.subst.vars,
                                     lambda.subst.args, lambda.subst.count);
  const MirTyData *ret_kind = mir_ty_data(cx->module, reserved.ret);
  const bool iface_view = ret_kind->kind == MK_IFACE ||
                          (ret_kind->kind == MK_OPT && mir_ty_data(cx->module, ret_kind->elem)->kind == MK_IFACE);
  fn.returns_view = !reserved.ret_borrowed && ms_ty_result_ref(&cx->program->types, source_ty) && iface_view;
  for (uint32_t at = 1; at < reserved.nparams; at++) {
    if (mir_param_is_var(lambda_data->owned, at - 1)) {
      fn_bind_var_param(&fn, &fn.param_vars[at - 1], values[at],
                        fn_type(&fn, ms_ty_params(&cx->program->types, source_ty)[at - 1].ty));
      continue;
    }
    MirValue param = values[at];
    MirTy ty = mir_b_ty(&fn.b, param);
    MirMode mode = (MirMode)reserved.params[at].mode;
    const MsParam *written = at - 1 < lambda.expr->u.lambda.params.len ? lambda.expr->u.lambda.params.ptr[at - 1] : NULL;
    const MirTy declared = fn_type(&fn, ms_ty_params(&cx->program->types, source_ty)[at - 1].ty);
    if (written != NULL && written->def != NULL && mir_ty_data(cx->module, ty)->kind == MK_OPT && ty != declared) {
      /* A parameter the function type lets the caller omit arrives as an optional: the default, which may read
       * a capture, fills a none once the captures are bound. */
      fn.param_vars[at - 1] = mir_b_declare_var(&fn.b, declared, mode == MM_MOVE ? MM_MOVE : MM_BORROW);
      lifted[at] = true;
      continue;
    }
    if (written != NULL && mode == MM_MOVE && at - 1 < LOWER_MAX_CLOSING_PARAMS && ms_facts_closer(fn.facts, written->id) != NULL) {
      resource[at] = true; /* may be the body's to close: settled once the closing slots exist */
      fn.param_vars[at - 1] = mir_b_declare_var(&fn.b, ty, MM_BORROW);
      continue;
    }
    fn.param_vars[at - 1] = mir_b_declare_var(&fn.b, ty, mode);
    mir_b_def_var(&fn.b, fn.param_vars[at - 1], param);
    if (reserved.params[at].mode == MM_MOVE && mir_needs_drop(cx->module, ty) && param == values[at]) {
      fn_own(&fn, fn_scope(&fn), values[at]);
    }
  }
  fn.nvars = lambda.nvars;
  fn.vars = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirVar, (size_t)fn.nvars + 1);
  fn.local_owns = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, (size_t)fn.nvars + 1);
  fn_init_closing(&fn);
  for (uint32_t at = 1; at < reserved.nparams && at <= LOWER_MAX_ARGS; at++) {
    if (!resource[at]) {
      continue;
    }
    const MsParam *written = lambda.expr->u.lambda.params.ptr[at - 1];
    const MsTy checked = ms_facts_type(fn.facts, written->id);
    const MirTy ty = mir_b_ty(&fn.b, values[at]);
    if (fn_closer_for(&fn, ms_facts_closer(fn.facts, written->id), checked)) {
      /* A resource parameter is the body's to close: it lives in a slot the body's scope owns. */
      (void)fn_own_param(&fn, at - 1, checked, values[at], fn.param_vars[at - 1], false);
    } else {
      fn.param_vars[at - 1] = mir_b_declare_var(&fn.b, ty, MM_MOVE); /* not the body's to close: a `move` parameter */
      mir_b_def_var(&fn.b, fn.param_vars[at - 1], values[at]);
      if (fn_owns_fields(&fn, ty, checked) && !(mir_ty_data(cx->module, ty)->kind == MK_TYPE && mir_needs_drop(cx->module, ty))) {
        (void)fn_scope_own_var(&fn, fn.param_vars[at - 1], checked); /* its resources close but for the fields it hands on */
      } else if (mir_needs_drop(cx->module, ty)) {
        fn_own(&fn, fn_scope(&fn), values[at]);
      }
    }
  }
  fn_find_shared(&fn, lambda.expr->u.lambda.body);
  bool ok = bind_captures(&fn, &lambda, values[0]);
  for (uint32_t at = 1; ok && at < reserved.nparams && at <= LOWER_MAX_ARGS; at++) {
    if (lifted[at]) {
      const MirTy declared = fn_type(&fn, ms_ty_params(&cx->program->types, source_ty)[at - 1].ty);
      const MirValue filled = fn_unlift(&fn, values[at], lambda.expr->u.lambda.params.ptr[at - 1]->def, declared,
                                   (MirMode)reserved.params[at].mode);
      ok = filled != MIR_NONE;
      if (ok) {
        mir_b_def_var(&fn.b, fn.param_vars[at - 1], filled);
      }
    }
  }
  ok = ok && fn_stmts(&fn, lambda.expr->u.lambda.body) && !fn.failed;
  if (!fn.terminated && !fn_end_is_reachable(&fn)) {
    mir_b_unreachable(&fn.b); /* every path of the body ended in a loop or a call that does not return */
  } else if (!fn.terminated) {
    fn_scope_unwind(&fn, 0);
    mir_b_ret(&fn.b, MIR_NONE);
  }
  fn.b.func.ret_view = fn.returns_view;
  if (!lower_fn_finish(&fn, lambda.func, ok, MFK_CLOSURE, ML_INTERNAL, "a closure could not be built")) {
    return false;
  }
  cx->lambdas.ptr[index].lowered = true;
  return true;
}

bool lower_lambda_bodies(Lower *cx, bool *progressed) {
  for (size_t index = 0; index < cx->lambdas.len; index++) {
    if (!cx->lambdas.ptr[index].lowered) {
      *progressed = true;
      if (!lower_lambda_body(cx, (uint32_t)index)) {
        return lower_user_fail(cx, "  while lowering a lambda at %u:%u", cx->lambdas.ptr[index].expr->pos.line, cx->lambdas.ptr[index].expr->pos.column);
      }
    }
  }
  return true;
}
