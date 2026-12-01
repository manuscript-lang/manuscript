/* compiler/own/taken.c: see taken.h. */
#include "compiler/own/taken.h"

#include "compiler/check/properties.h"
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

/* The parameter bit at the root of a field path: `param`, `param.a`, `param.a.b`. */
static uint64_t roots_at_param(const Scan *scan, const MsExpr *expr) {
  while (expr != NULL && expr->kind == MS_E_MEMBER) {
    expr = expr->u.member.left;
  }
  return param_bit(scan, expr);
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
    /* A field of the parameter handed to a consumer that takes it leaves the parameter: the caller's argument moves in. */
    if (expr->kind == MS_E_MEMBER) {
      scan->found |= roots_at_param(scan, expr->u.member.left) & scan->closed_eligible;
    }
  }
  /* A generic parameter a constructor stores (`ok(value)`) is handed on: its type may be a resource. */
  if (scan->open_eligible != 0 && expr->kind == MS_E_CALL) {
    const MsRef *callee = ms_facts_ref(scan->facts, expr->u.call.callee->id);
    for (uint32_t index = 0; callee != NULL && (callee->kind == MS_REF_TYPE || callee->kind == MS_REF_CASE) &&
                             index < expr->u.call.args.len; index++) {
      scan->found |= param_bit(scan, expr->u.call.args.ptr[index].value) & scan->open_eligible;
    }
  }
}

/* A parameter bound to a name or assigned is handed on, though a plain bind only borrows it in the source. */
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
    /* A container of a generic payload (`T?`) is judged as a generic parameter is: by what stores or extracts it. */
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

bool ms_own_taken(MsCheckProgram *program) {
  bool changed = false;
  for (uint32_t module = 0; module < program->modules.len; module++) {
    MsFacts *facts = &program->modules.ptr[module].facts;
    const MsModule *tree = program->modules.ptr[module].tree;
    for (uint32_t index = 0; facts->taken != NULL && index < tree->ndecls; index++) {
      const MsDecl *decl = tree->decls[index];
      if (decl->kind == MS_D_FN) {
        changed |= set(facts, decl->id, mask_of(program, facts, decl->u.fn.params, decl->u.fn.body));
      }
      for (uint32_t at = 0; decl->kind == MS_D_IMPL && at < decl->u.impl.methods.len; at++) {
        const MsMethod *method = decl->u.impl.methods.ptr[at];
        changed |= set(facts, method->id, mask_of(program, facts, method->func.params, method->func.body));
      }
    }
  }
  return changed;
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

/* A function is not an owned value, so a parameter of function type has no argument mode to write. */
static void report_function_modes(MsCheckProgram *program, uint32_t module, MsParams params) {
  for (uint32_t index = 0; index < params.len; index++) {
    const MsParam *param = params.ptr[index];
    const MsTy ty = ms_facts_type(&program->modules.ptr[module].facts, param->id);
    if ((!param->moving && !param->holding) || ty == MS_TY_NONE || ms_ty_kind(&program->types, ty) != MS_TY_FUNCTION) {
      continue;
    }
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "a function is not an owned value, so `");
    ms_strbuild_append(&text, ms_names_span(program->names, param->name));
    ms_strbuild_append_text(&text, "` takes no `move` or `hold`; write the parameter as `");
    ms_strbuild_append(&text, ms_names_span(program->names, param->name));
    ms_strbuild_append_text(&text, " fn(...) Type`");
    ms_check_report(program, module, param->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
  }
}

static void report_params(MsCheckProgram *program, uint32_t module, MsNode node, MsParams params, bool modes) {
  if (modes) {
    report_function_modes(program, module, params);
  }
  const uint64_t mask = ms_own_taken_mask(program, module, node);
  for (uint32_t index = 0; mask != 0 && index < params.len && index < 64; index++) {
    const MsParam *param = params.ptr[index];
    const MsTy ty = ms_facts_type(&program->modules.ptr[module].facts, param->id);
    /* A `var` parameter is the caller's own value and cannot move out; what a function-typed parameter's closure
     * holds is a separate fact (see escapes.c). */
    if (param->moving || param->is_mutable || (mask >> index & UINT64_C(1)) == 0 || ty == MS_TY_NONE ||
        ms_ty_kind(&program->types, ty) == MS_TY_FUNCTION) {
      continue;
    }
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "the body keeps `");
    ms_strbuild_append(&text, ms_names_span(program->names, param->name));
    ms_strbuild_append_text(&text, "`, so the signature must say so: write `move ");
    ms_strbuild_append(&text, ms_names_span(program->names, param->name));
    ms_strbuild_append_text(&text, " Type`, or keep `.clone()` of it");
    ms_check_report(program, module, param->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
  }
}

void ms_own_taken_report(MsCheckProgram *program) {
  for (uint32_t module = 0; module < program->modules.len; module++) {
    const MsModule *tree = program->modules.ptr[module].tree;
    for (uint32_t index = 0; index < tree->ndecls; index++) {
      const MsDecl *decl = tree->decls[index];
      if (decl->kind == MS_D_FN) {
        report_params(program, module, decl->id, decl->u.fn.params, !decl->u.fn.external);
      }
      for (uint32_t at = 0; decl->kind == MS_D_IMPL && at < decl->u.impl.methods.len; at++) {
        const MsMethod *method = decl->u.impl.methods.ptr[at];
        report_params(program, module, method->id, method->func.params, true);
      }
    }
  }
}
