/* compiler/own/taken.c: see taken.h. */
#include "compiler/own/taken.h"

#include "compiler/check/properties.h"
#include "compiler/own/own_internal.h"
#include "compiler/own/result_borrows.h"
#include "compiler/syntax/walk.h"

typedef struct Scan {
  const MsFacts *facts;
  MsNode param_nodes[64]; /* declaration node of each parameter position */
  uint32_t count;
  uint64_t closed_eligible; /* non-open eligible parameter bits */
  uint64_t open_eligible;   /* generic/container-of-generic eligible parameter bits */
  uint64_t found;
} Scan;

static uint64_t param_bit(const Scan *scan, const MsExpr *expr) {
  const MsRef *ref = expr != NULL && expr->kind == MS_E_NAME ? ms_facts_ref(scan->facts, expr->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_PARAM) {
    return 0;
  }
  for (uint32_t index = 0; index < scan->count; index++) {
    if (scan->param_nodes[index] == ref->decl.node) {
      return UINT64_C(1) << index;
    }
  }
  return 0;
}

static uint64_t roots_at_param(const Scan *scan, const MsExpr *expr) {
  return param_bit(scan, ms_own_member_root(expr));
}

/* `param.get()` or `param or d` handed on (the expression carries the move): the payload leaves the parameter. */
static void scan_payload(Scan *scan, const MsExpr *expr) {
  const uint64_t all = scan->closed_eligible | scan->open_eligible;
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR && ms_facts_use(scan->facts, expr->id) == MS_USE_MOVE) {
    scan->found |= param_bit(scan, expr->u.bin.left) & all;
  }
  if (expr->kind == MS_E_CALL && ms_facts_use(scan->facts, expr->id) == MS_USE_MOVE &&
      expr->u.call.callee->kind == MS_E_MEMBER) {
    scan->found |= param_bit(scan, expr->u.call.callee->u.member.left) & all;
  }
}

static void scan_expr(void *ctx, const MsExpr *expr) {
  Scan *scan = ctx;
  scan_payload(scan, expr);
  if (scan->closed_eligible != 0 && ms_facts_use(scan->facts, expr->id) == MS_USE_MOVE) {
    scan->found |= param_bit(scan, expr) & scan->closed_eligible;
    if (expr->kind == MS_E_MEMBER) {
      scan->found |= roots_at_param(scan, expr->u.member.left) & scan->closed_eligible;
    }
  }
  if (scan->open_eligible != 0 && expr->kind == MS_E_CALL) {
    const MsRef *callee = ms_facts_ref(scan->facts, expr->u.call.callee->id);
    for (uint32_t index = 0; callee != NULL && (callee->kind == MS_REF_TYPE || callee->kind == MS_REF_CASE) &&
                             index < expr->u.call.args.len;
         index++) {
      scan->found |= param_bit(scan, expr->u.call.args.ptr[index].value) & scan->open_eligible;
    }
  }
}

static void scan_stmt(void *ctx, const MsStmt *stmt) {
  Scan *scan = ctx;
  const MsExpr *value = stmt->kind == MS_S_BIND ? stmt->u.bind.value : stmt->kind == MS_S_ASSIGN ? stmt->u.assign.value : NULL;
  scan->found |= param_bit(scan, value) & scan->closed_eligible;
}

static uint64_t mask_of(MsCheckProgram *program, const MsFacts *facts, MsParams params, MsStmts body) {
  Scan scan = {.facts = facts, .count = params.len < 64 ? params.len : 64};
  for (uint32_t index = 0; index < scan.count; index++) {
    const MsParam *param = params.ptr[index];
    scan.param_nodes[index] = param->id;
    const MsRef *ref = ms_facts_ref(facts, param->id);
    const MsTy ty = ms_facts_type(facts, param->id);
    if (param->moving || ref == NULL || ref->kind != MS_REF_PARAM || ty == MS_TY_NONE ||
        (ms_ty_kind(&program->types, ty) != MS_TY_VARIABLE && ms_ty_kind(&program->types, ty) != MS_TY_FUNCTION &&
         !ms_ty_has_variable(&program->types, ty) && !ms_check_holds_resource(program, ty))) {
      continue;
    }
    const bool generic = ms_ty_kind(&program->types, ty) == MS_TY_VARIABLE;
    const bool open = generic || (ms_ty_has_variable(&program->types, ty) && !ms_check_holds_resource(program, ty));
    if (open) {
      scan.open_eligible |= UINT64_C(1) << index;
    } else {
      scan.closed_eligible |= UINT64_C(1) << index;
    }
  }
  if (scan.closed_eligible == 0 && scan.open_eligible == 0) {
    return 0;
  }
  const MsVisitor visitor = {.ctx = &scan, .stmt = scan.closed_eligible != 0 ? scan_stmt : NULL, .expr = scan_expr};
  ms_walk_callable(&visitor, params, body);
  return scan.found;
}

static bool set(MsFacts *facts, MsNode node, uint64_t mask) {
  if (node >= facts->node_count) {
    return false;
  }
  const uint64_t next = facts->taken[node] | mask;
  const bool changed = facts->taken[node] != next;
  facts->taken[node] = next;
  return changed;
}

typedef struct TakenCtx {
  MsCheckProgram *program;
  uint32_t module;
  MsFacts *facts;
  bool changed;
} TakenCtx;

static void take_callable(void *ctx, const MsOwnCallable *c) {
  TakenCtx *tc = ctx;
  tc->changed |= set(tc->facts, c->node, mask_of(tc->program, tc->facts, c->params, c->body));
}

bool ms_own_taken(MsCheckProgram *program) {
  TakenCtx tc = {.program = program};
  for (uint32_t module = 0; module < program->modules.len; module++) {
    tc.facts = &program->modules.ptr[module].facts;
    if (tc.facts->taken != NULL) {
      ms_own_module_callables(program->modules.ptr[module].tree, MS_OWN_CALL_DEFERRED, take_callable, &tc);
    }
  }
  return tc.changed;
}

uint64_t ms_own_taken_mask(const MsCheckProgram *program, uint32_t module, MsNode node) {
  if (module >= program->modules.len) {
    return 0;
  }
  const MsFacts *facts = &program->modules.ptr[module].facts;
  return facts->taken != NULL && node < facts->node_count ? facts->taken[node] : 0;
}

bool ms_own_call_takes(const MsCheckProgram *program, const MsCall *call, uint32_t index) {
  const bool method = call->callee.kind == MS_REF_METHOD;
  if ((call->callee.kind != MS_REF_FUNCTION && !method) || (method && index == 0)) {
    return false;
  }
  const uint32_t position = method ? index - 1 : index;
  if (position >= 64) {
    return false;
  }
  return (ms_own_taken_mask(program, call->callee.decl.module, call->callee.decl.node) >> position & UINT64_C(1)) != 0;
}

/* ---- report ---- */

static void report_function_modes(MsCheckProgram *program, uint32_t module, MsParams params) {
  for (uint32_t index = 0; index < params.len; index++) {
    const MsParam *param = params.ptr[index];
    const MsTy ty = ms_facts_type(&program->modules.ptr[module].facts, param->id);
    if (!param->holding || ty == MS_TY_NONE || ms_ty_kind(&program->types, ty) != MS_TY_FUNCTION) {
      continue;
    }
    ms_own_reportf(program, module, param->pos,
                   "`&fn` does not exist, so `%N` takes no `hold`; write `%N fn(...) Type` (or `move` if the body keeps it)",
                   param->name, param->name);
  }
}

static void report_callable(void *ctx, const MsOwnCallable *c) {
  const TakenCtx *tc = ctx;
  const bool modes = c->method != NULL || !c->func->external;
  if (modes) {
    report_function_modes(tc->program, tc->module, c->params);
  }
  const uint64_t mask = ms_own_taken_mask(tc->program, tc->module, c->node);
  for (uint32_t index = 0; mask != 0 && index < c->params.len && index < 64; index++) {
    const MsParam *param = c->params.ptr[index];
    const MsTy ty = ms_facts_type(&tc->program->modules.ptr[tc->module].facts, param->id);
    if (param->moving || param->is_mutable || (mask >> index & UINT64_C(1)) == 0 || ty == MS_TY_NONE ||
        ms_ty_kind(&tc->program->types, ty) == MS_TY_FUNCTION) {
      continue;
    }
    ms_own_reportf(tc->program, tc->module, param->pos,
                   "the body keeps `%N`, so the signature must say so: write `move %N Type` so the caller hands it over at its last use",
                   param->name, param->name);
  }
}

void ms_own_taken_report(MsCheckProgram *program) {
  for (uint32_t module = 0; module < program->modules.len; module++) {
    TakenCtx tc = {.program = program, .module = module};
    ms_own_module_callables(program->modules.ptr[module].tree, MS_OWN_CALL_DEFERRED, report_callable, &tc);
  }
}
