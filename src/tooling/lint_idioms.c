/* Owns the idiom rules of lint.h: an integer literal converted at run time instead of written with its type (MSL156),
 * constant text parsed at run time (MSL157), and a private function that only forwards to another (MSL158). */
#include "base/message.h"
#include "compiler/syntax/walk.h"
#include "tooling/lint.h"

typedef struct Scan {
  MsArena *arena;
  const MsCheckProgram *program;
  const MsModuleInfo *module;
  MsSpan file;
  MsLintFindingList *findings;
} Scan;

/* `1.to_uint8()`, `300.to_int16_wrapping()`: an integer conversion method. */
static bool is_int_conversion(MsSpan name) {
  return ms_span_starts_with_text(name, "to_int") || ms_span_starts_with_text(name, "to_uint");
}

static void literal_conversion(const Scan *scan, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind != MS_E_MEMBER || callee->u.member.left->kind != MS_E_NUMBER || call->u.call.args.len != 0) {
    return;
  }
  const MsSpan method = ms_names_span(scan->program->names, callee->u.member.name);
  if (!is_int_conversion(method)) {
    return;
  }
  const MsSpan digits = ms_names_span(scan->program->names, callee->u.member.left->u.sym);
  ms_lint_add(scan->findings, "MSL156", scan->file, ms_expr_start(call),
              ms_message_format(scan->arena,
                                "`%S.%S()` converts a literal at run time; give the binding or parameter the type "
                                "(`x UInt8 := %S`) so the literal takes it and is range-checked at compile time",
                                digits, method, digits));
}

static bool is_plain_text(const MsExpr *expr) {
  if (expr->kind != MS_E_TEXT) {
    return false;
  }
  for (uint32_t i = 0; i < expr->u.text.len; i++) {
    if (expr->u.text.ptr[i].expr != NULL) {
      return false;
    }
  }
  return true;
}

/* Whether `expr` is text fixed at compile time: a literal without interpolation, or a top-level `const` of one. */
static bool is_constant_text(const Scan *scan, const MsExpr *expr) {
  if (is_plain_text(expr)) {
    return true;
  }
  if (expr->kind != MS_E_NAME || ms_facts_ref(&scan->module->facts, expr->id)->kind != MS_REF_CONSTANT) {
    return false;
  }
  for (uint32_t i = 0; i < scan->module->tree->ndecls; i++) {
    const MsDecl *decl = scan->module->tree->decls[i];
    if (decl->kind == MS_D_CONST && decl->u.konst.name == expr->u.sym && decl->u.konst.value != NULL) {
      return is_plain_text(decl->u.konst.value);
    }
  }
  return false;
}

static void parsed_constant(const Scan *scan, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind != MS_E_MEMBER) {
    return;
  }
  const MsSpan method = ms_names_span(scan->program->names, callee->u.member.name);
  if ((!ms_span_is_text(method, "lines") && !ms_span_is_text(method, "split")) ||
      !is_constant_text(scan, callee->u.member.left)) {
    return;
  }
  ms_lint_add(scan->findings, "MSL157", scan->file, ms_expr_start(call),
              ms_message_format(scan->arena,
                                "`%S()` splits fixed text every time it runs; write the pieces as a List or Map `const` "
                                "so nothing is parsed at run time",
                                method));
}

/* The root identifier of a dotted path (`x`, `x.a.b`), or 0 for any other expression. */
static MsName path_root(const MsExpr *expr) {
  while (expr != NULL && expr->kind == MS_E_MEMBER) {
    expr = expr->u.member.left;
  }
  return expr != NULL && expr->kind == MS_E_NAME ? expr->u.sym : 0;
}

/* Receiver of a written zero-argument `expr.method()` call, or NULL (skips parser-synthesized calls). */
static const MsExpr *zero_arg_method(const Scan *scan, const MsExpr *expr, const char *method) {
  if (expr == NULL || expr->kind != MS_E_CALL || expr->u.call.args.len != 0 ||
      expr->u.call.callee->kind != MS_E_MEMBER) {
    return NULL;
  }
  const MsSpan name = ms_names_span(scan->program->names, expr->u.call.callee->u.member.name);
  if (!ms_span_is_text(name, method)) {
    return NULL;
  }
  const MsExpr *recv = expr->u.call.callee->u.member.left;
  const MsSpan src = scan->module->source;
  size_t at = recv->end.offset;
  while (at < expr->end.offset && expr->end.offset <= src.len && src.ptr[at] == ')') {
    at++;
  }
  return at < expr->end.offset && expr->end.offset <= src.len && src.ptr[at] == '.' ? recv : NULL;
}

/* Matching MsCallArg for a written receiver or argument expression, or NULL. */
static const MsCallArg *find_call_arg(const MsCall *info, const MsExpr *expr) {
  for (uint32_t k = 0; k < info->arg_count; k++) {
    if (info->args[k].source == MS_ARG_WRITTEN && info->args[k].node.node == expr->id) {
      return &info->args[k];
    }
  }
  return NULL;
}

/* Whether `call` mutably borrows (`var`) any argument (or receiver) that could alias `target`. */
static bool call_may_mutate(const MsExpr *call, const MsCall *info, const MsExpr *target) {
  const MsName root = path_root(target);
  if (call->u.call.callee->kind == MS_E_MEMBER) {
    const MsExpr *recv = call->u.call.callee->u.member.left;
    const MsCallArg *rarg = find_call_arg(info, recv);
    if (rarg != NULL && (rarg->flags & MS_PARAM_VAR) != 0) {
      const MsName recv_root = path_root(recv);
      if (root == 0 || recv_root == 0 || recv_root == root) {
        return true;
      }
    }
  }
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *arg = call->u.call.args.ptr[i].value;
    const MsCallArg *matched = find_call_arg(info, arg);
    if (matched != NULL && (matched->flags & MS_PARAM_VAR) != 0) {
      const MsName arg_root = path_root(arg);
      if (root == 0 || arg_root == 0 || arg_root == root) {
        return true;
      }
    }
  }
  return false;
}

static void add_suffix_fix(const Scan *scan, const char *code, MsPos pos, MsSpan message, const MsExpr *recv,
                           const MsExpr *call, MsSpan replacement) {
  MsLintFinding *found = ms_lint_add(scan->findings, code, scan->file, pos, message);
  const MsSpan src = scan->module->source;
  size_t from = recv->end.offset;
  const size_t to = call->end.offset;
  while (from < to && to <= src.len && src.ptr[from] == ')') {
    from++;
  }
  if (from < to && to <= src.len && src.ptr[from] == '.') {
    found->has_fix = true;
    found->fix_pos = ms_lint_pos_at(src, from);
    found->fix_end = ms_lint_pos_at(src, to);
    found->replacement = replacement;
  }
}

/* Source slice of an expression, or empty span if out of bounds. */
static MsSpan expr_source(const Scan *scan, const MsExpr *expr) {
  const MsSpan src = scan->module->source;
  const size_t from = ms_expr_start(expr).offset;
  const size_t to = expr->end.offset;
  return from < to && to <= src.len ? ms_span_of(src.ptr + from, to - from) : (MsSpan){0};
}

static bool is_scalar_expr(const Scan *scan, const MsExpr *expr) {
  const MsTy ty = ms_facts_type(&scan->module->facts, expr->id);
  return ty != MS_TY_NONE && ms_ty_is_plain_scalar(&scan->program->types, ty);
}

/* `n.clone()` on a plain scalar (`Int`, `Float`, `Bool`, payload-free enum) is always redundant. */
static void scalar_clone(const Scan *scan, const MsExpr *call) {
  const MsExpr *recv = zero_arg_method(scan, call, "clone");
  if (recv != NULL && is_scalar_expr(scan, recv)) {
    add_suffix_fix(scan, "MSL164", ms_expr_start(call),
                   ms_span_of_text("`.clone()` on a scalar is redundant: scalars copy directly; drop `.clone()`"),
                   recv, call, (MsSpan){0});
  }
}

/* `f(x.clone())` or `f(s.to_bytes())` where the parameter borrows read-only (`&T`, not `var`/`move`/`hold`),
 * or `x.clone().read_only_method(...)` / `s.to_bytes().read_only_method(...)`. */
static void borrow_copy(const Scan *scan, const MsExpr *call) {
  const MsCall *info = ms_facts_call(&scan->module->facts, call->id);
  if (info == NULL || info->constructor) {
    return;
  }
  const MsRefKind kind = info->callee.kind;
  if (kind != MS_REF_FUNCTION && kind != MS_REF_METHOD && kind != MS_REF_OPERATION && kind != MS_REF_NATIVE) {
    return;
  }
  const uint8_t keep_or_mut = MS_PARAM_VAR | MS_PARAM_MOVE | MS_PARAM_HOLD;
  const MsSpan bytes_msg = ms_span_of_text("`to_bytes()` copies the string into a new `Bytes`; use `view_bytes()` to "
                                           "borrow the UTF-8 bytes without copying");
  const MsSpan view_fix = ms_span_of_text(".view_bytes()");
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *arg = call->u.call.args.ptr[i].value;
    const MsCallArg *matched = find_call_arg(info, arg);
    if (matched == NULL || (matched->flags & keep_or_mut) != 0) {
      continue;
    }
    const MsExpr *cloned = zero_arg_method(scan, arg, "clone");
    if (cloned != NULL && !is_scalar_expr(scan, cloned) && !call_may_mutate(call, info, cloned)) {
      add_suffix_fix(scan, "MSL164", ms_expr_start(arg),
                     ms_span_of_text("`.clone()` copies a value passed to a read-only `&` parameter; pass it directly"),
                     cloned, arg, (MsSpan){0});
      continue;
    }
    const MsExpr *str = zero_arg_method(scan, arg, "to_bytes");
    if (str != NULL && ms_ty_is(&scan->program->types, ms_facts_type(&scan->module->facts, str->id), MS_BUILTIN_String) &&
        !call_may_mutate(call, info, str)) {
      add_suffix_fix(scan, "MSL165", ms_expr_start(arg), bytes_msg, str, arg, view_fix);
    }
  }
  if (call->u.call.callee->kind == MS_E_MEMBER) {
    const MsExpr *recv = call->u.call.callee->u.member.left;
    const MsCallArg *rarg = find_call_arg(info, recv);
    if (rarg != NULL && (rarg->flags & keep_or_mut) == 0) {
      const MsExpr *cloned = zero_arg_method(scan, recv, "clone");
      if (cloned != NULL && !is_scalar_expr(scan, cloned)) {
        add_suffix_fix(scan, "MSL164", ms_expr_start(recv),
                       ms_span_of_text("`.clone()` copies a value only to call a read-only method; drop `.clone()`"),
                       cloned, recv, (MsSpan){0});
      }
      const MsExpr *str = zero_arg_method(scan, recv, "to_bytes");
      if (str != NULL &&
          ms_ty_is(&scan->program->types, ms_facts_type(&scan->module->facts, str->id), MS_BUILTIN_String)) {
        add_suffix_fix(scan, "MSL165", ms_expr_start(recv), bytes_msg, str, recv, view_fix);
      }
    }
  }
}

/* `xs.filter(p).length()` -> `xs.count(p)`, `xs.filter(p).is_empty()` -> `not xs.any(p)`,
 * `xs.filter(p).first()` -> `xs.find(p)` (MSL166); `xs.sorted().first()`/`.last()` -> `min()`/`max()` (MSL167). */
static void list_chain_waste(const Scan *scan, const MsExpr *call) {
  if (call->u.call.args.len != 0 || call->u.call.callee->kind != MS_E_MEMBER) {
    return;
  }
  const MsSpan outer = ms_names_span(scan->program->names, call->u.call.callee->u.member.name);
  const MsExpr *recv = call->u.call.callee->u.member.left;
  const MsExpr *sorted_recv = zero_arg_method(scan, recv, "sorted");
  if (sorted_recv != NULL &&
      ms_ty_is(&scan->program->types, ms_facts_type(&scan->module->facts, sorted_recv->id), MS_BUILTIN_List)) {
    if (ms_span_is_text(outer, "first")) {
      add_suffix_fix(scan, "MSL167", ms_expr_start(call),
                     ms_span_of_text("`sorted().first()` copies and sorts the whole list in O(n log n); use `min()` "
                                     "for O(n) with no allocation"),
                     sorted_recv, call, ms_span_of_text(".min()"));
      return;
    }
    if (ms_span_is_text(outer, "last")) {
      add_suffix_fix(scan, "MSL167", ms_expr_start(call),
                     ms_span_of_text("`sorted().last()` copies and sorts the whole list in O(n log n); use `max()` "
                                     "for O(n) with no allocation"),
                     sorted_recv, call, ms_span_of_text(".max()"));
      return;
    }
  }
  if (recv->kind != MS_E_CALL || recv->u.call.args.len != 1 || recv->u.call.args.ptr[0].has_name ||
      recv->u.call.callee->kind != MS_E_MEMBER) {
    return;
  }
  if (!ms_span_is_text(ms_names_span(scan->program->names, recv->u.call.callee->u.member.name), "filter")) {
    return;
  }
  const MsExpr *list = recv->u.call.callee->u.member.left;
  if (!ms_ty_is(&scan->program->types, ms_facts_type(&scan->module->facts, list->id), MS_BUILTIN_List)) {
    return;
  }
  const MsSpan pred = expr_source(scan, recv->u.call.args.ptr[0].value);
  if (ms_span_is_text(outer, "length")) {
    const MsSpan fix = pred.len > 0 ? ms_message_format(scan->arena, ".count(%S)", pred) : (MsSpan){0};
    if (fix.len > 0) {
      add_suffix_fix(scan, "MSL166", ms_expr_start(call),
                     ms_span_of_text("`filter(...).length()` allocates a filtered list just to count it; use `count(...)`"),
                     list, call, fix);
    } else {
      ms_lint_add(scan->findings, "MSL166", scan->file, ms_expr_start(call),
                  ms_span_of_text("`filter(...).length()` allocates a filtered list just to count it; use `count(...)`"));
    }
  } else if (ms_span_is_text(outer, "first")) {
    const MsSpan fix = pred.len > 0 ? ms_message_format(scan->arena, ".find(%S)", pred) : (MsSpan){0};
    if (fix.len > 0) {
      add_suffix_fix(scan, "MSL166", ms_expr_start(call),
                     ms_span_of_text("`filter(...).first()` allocates a filtered list just to get the first match; "
                                     "use `find(...)`"),
                     list, call, fix);
    } else {
      ms_lint_add(scan->findings, "MSL166", scan->file, ms_expr_start(call),
                  ms_span_of_text("`filter(...).first()` allocates a filtered list just to get the first match; "
                                  "use `find(...)`"));
    }
  } else if (ms_span_is_text(outer, "is_empty")) {
    ms_lint_add(scan->findings, "MSL166", scan->file, ms_expr_start(call),
                ms_span_of_text("`filter(...).is_empty()` allocates a filtered list just to test it; use `not xs.any(...)`"));
  }
}

/* `m[k.clone()] = m.get_or(k, init) op v` or `m.add(k.clone(), m.get_or(k, init) op v)` hashes twice and clones `k`
 * on every hit (MSL168). */
static void map_get_or_update(const Scan *scan, const MsExpr *call) {
  if (call->u.call.args.len != 2 || call->u.call.callee->kind != MS_E_MEMBER ||
      call->u.call.args.ptr[0].has_name || call->u.call.args.ptr[1].has_name) {
    return;
  }
  const MsSpan method = ms_names_span(scan->program->names, call->u.call.callee->u.member.name);
  if (!ms_span_is_text(method, MS_INDEX_SET) && !ms_span_is_text(method, "add")) {
    return;
  }
  const MsExpr *map = call->u.call.callee->u.member.left;
  if (!ms_ty_is(&scan->program->types, ms_facts_type(&scan->module->facts, map->id), MS_BUILTIN_Map)) {
    return;
  }
  const MsExpr *cloned_key = zero_arg_method(scan, call->u.call.args.ptr[0].value, "clone");
  if (cloned_key == NULL) {
    return;
  }
  const MsExpr *val = call->u.call.args.ptr[1].value;
  if (val->kind != MS_E_BINARY || val->op < MS_B_ADD || val->op > MS_B_REM) {
    return;
  }
  const MsExpr *lhs = val->u.bin.left;
  if (lhs->kind != MS_E_CALL || lhs->u.call.args.len != 2 || lhs->u.call.callee->kind != MS_E_MEMBER ||
      !ms_span_is_text(ms_names_span(scan->program->names, lhs->u.call.callee->u.member.name), "get_or")) {
    return;
  }
  const MsSpan map_src = expr_source(scan, map);
  const MsSpan lhs_map_src = expr_source(scan, lhs->u.call.callee->u.member.left);
  const MsSpan key_src = expr_source(scan, cloned_key);
  const MsSpan lhs_key_src = expr_source(scan, lhs->u.call.args.ptr[0].value);
  if (map_src.len > 0 && key_src.len > 0 && ms_span_equal(map_src, lhs_map_src) &&
      ms_span_equal(key_src, lhs_key_src)) {
    ms_lint_add(scan->findings, "MSL168", scan->file, ms_expr_start(call),
                ms_span_of_text("updating a map via `get_or` with `.clone()` hashes twice and clones the key on "
                                "every hit; update in place with `if var v = m[k]? { v += ... } else { m[k.clone()] = ... }`"));
  }
}

static void visit(void *context, const MsExpr *expr) {
  const Scan *scan = context;
  if (expr->kind == MS_E_CALL) {
    literal_conversion(scan, expr);
    parsed_constant(scan, expr);
    scalar_clone(scan, expr);
    borrow_copy(scan, expr);
    list_chain_waste(scan, expr);
    map_get_or_update(scan, expr);
  }
}

/* The call a function body consists of, or NULL: the body is one `return call(...)` or one call statement. */
static const MsExpr *only_call(MsStmts body) {
  if (body.len != 1 || (body.ptr[0]->kind != MS_S_RETURN && body.ptr[0]->kind != MS_S_CALL)) {
    return NULL;
  }
  const MsExpr *expr = body.ptr[0]->u.expr;
  return expr != NULL && expr->kind == MS_E_CALL ? expr : NULL;
}

static bool passes_params_in_order(const MsFunc *func, const MsExpr *call) {
  if (func->params.len == 0 || call->u.call.args.len != func->params.len) {
    return false;
  }
  for (uint32_t i = 0; i < func->params.len; i++) {
    const MsParam *param = func->params.ptr[i];
    const MsArg *arg = &call->u.call.args.ptr[i];
    if (param->def != NULL || param->is_mutable || param->holding || arg->has_name ||
        arg->value == NULL || arg->value->kind != MS_E_NAME || arg->value->u.sym != param->name) {
      return false;
    }
  }
  return true;
}

/* Whether the call passes every argument as written, with no default filled in and no conversion applied to an
 * argument or to the result: only then is calling the target directly the same program. */
static bool is_plain_forward(const Scan *scan, const MsExpr *call) {
  const MsFacts *facts = &scan->module->facts;
  const MsCall *info = ms_facts_call(facts, call->id);
  if (info == NULL || info->arg_count != call->u.call.args.len || ms_facts_conversion(facts, call->id) != NULL) {
    return false;
  }
  for (uint32_t i = 0; i < info->arg_count; i++) {
    if (info->args[i].source != MS_ARG_WRITTEN || ms_facts_conversion(facts, call->u.call.args.ptr[i].value->id) != NULL) {
      return false;
    }
  }
  return true;
}

/* Whether the module's function `name` is itself only a call to `back`: two wrappers of each other. */
static bool forwards_back(const Scan *scan, MsName name, MsName back) {
  for (uint32_t i = 0; i < scan->module->tree->ndecls; i++) {
    const MsDecl *decl = scan->module->tree->decls[i];
    if (decl->kind != MS_D_FN || decl->u.fn.name != name) {
      continue;
    }
    const MsExpr *call = only_call(decl->u.fn.body);
    return call != NULL && call->u.call.callee->kind == MS_E_NAME && call->u.call.callee->u.sym == back;
  }
  return false;
}

static void forwarding_wrapper(const Scan *scan, const MsDecl *decl) {
  const MsFunc *func = &decl->u.fn;
  const MsExpr *call = only_call(func->body);
  if (decl->is_exported || call == NULL || func->type_params.len != 0 || call->u.call.callee->kind != MS_E_NAME ||
      call->u.call.callee->u.sym == func->name || !passes_params_in_order(func, call) ||
      !is_plain_forward(scan, call) || forwards_back(scan, call->u.call.callee->u.sym, func->name)) {
    return;
  }
  const MsSpan target = ms_names_span(scan->program->names, call->u.call.callee->u.sym);
  const MsSpan name = ms_names_span(scan->program->names, func->name);
  ms_lint_add(scan->findings, "MSL158", scan->file, decl->pos,
              ms_message_format(scan->arena,
                                "`%S` only passes its parameters to `%S`; call `%S` where `%S` is called, or give the "
                                "wrapper work of its own",
                                name, target, target, name));
}

static bool is_test_file(MsSpan file) {
  return file.len >= 8 && ms_span_is_text(ms_span_of(file.ptr + file.len - 8, 8), "_test.ms");
}

void ms_lint_idioms(MsArena *arena, const MsCheckProgram *program, uint32_t module_index, MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  const MsSpan file = ms_names_span(program->names, module->file);
  if (module->tree == NULL || is_test_file(file)) {
    return;
  }
  Scan scan = {arena, program, module, file, findings};
  const MsVisitor visitor = {.ctx = &scan, .expr = visit};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    const MsDecl *decl = module->tree->decls[i];
    if (decl->kind == MS_D_FN) {
      forwarding_wrapper(&scan, decl);
    }
    if (decl->kind != MS_D_TEST) {
      ms_walk_decl(&visitor, decl);
    }
  }
}
