/* Owns the idiom rules of lint.h: an integer literal converted at run time instead of written with its type (MSL156),
 * constant text parsed at run time (MSL157), and a private function that only forwards to another (MSL158). */
#include "base/message.h"
#include "compiler/syntax/walk.h"
#include "tooling/lint.h"

typedef struct Scan {
  MsArena *arena;
  const MsCheckProgram *program;
  const MsModuleInfo *module;
  const MsReach *reach;
  const MsDecl *decl;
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

/* Source slice of an expression (for MS_E_NAME, return the interned identifier directly). */
static MsSpan expr_source(const Scan *scan, const MsExpr *expr) {
  if (expr->kind == MS_E_NAME) {
    return ms_names_span(scan->program->names, expr->u.sym);
  }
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
    const MsTy arg_ty = ms_ty_unref(&scan->program->types, ms_facts_type(&scan->module->facts, arg->id));
    if (cloned != NULL && !is_scalar_expr(scan, cloned) && arg_ty != MS_TY_NONE &&
        ms_ty_unref(&scan->program->types, ms_facts_type(&scan->module->facts, cloned->id)) == arg_ty &&
        !ms_lint_call_may_mutate(scan->module, call, info, cloned, arg)) {
      add_suffix_fix(scan, "MSL164", ms_expr_start(arg),
                     ms_span_of_text("`.clone()` copies a value passed to a read-only `&` parameter; pass it directly"),
                     cloned, arg, (MsSpan){0});
      continue;
    }
    const MsExpr *str = zero_arg_method(scan, arg, "to_bytes");
    if (str != NULL && ms_ty_is(&scan->program->types, ms_facts_type(&scan->module->facts, str->id), MS_BUILTIN_String) &&
        !ms_lint_call_may_mutate(scan->module, call, info, str, arg)) {
      add_suffix_fix(scan, "MSL165", ms_expr_start(arg), bytes_msg, str, arg, view_fix);
    }
  }
  if (call->u.call.callee->kind == MS_E_MEMBER) {
    const MsExpr *recv = call->u.call.callee->u.member.left;
    const MsCallArg *rarg = find_call_arg(info, recv);
    if (rarg != NULL && (rarg->flags & keep_or_mut) == 0) {
      const MsExpr *cloned = zero_arg_method(scan, recv, "clone");
      const MsTy recv_ty = ms_ty_unref(&scan->program->types, ms_facts_type(&scan->module->facts, recv->id));
      if (cloned != NULL && !is_scalar_expr(scan, cloned) && recv_ty != MS_TY_NONE &&
          ms_ty_unref(&scan->program->types, ms_facts_type(&scan->module->facts, cloned->id)) == recv_ty &&
          !ms_lint_call_may_mutate(scan->module, call, info, cloned, recv)) {
        add_suffix_fix(scan, "MSL164", ms_expr_start(recv),
                       ms_span_of_text("`.clone()` copies a value only to call a read-only method; drop `.clone()`"),
                       cloned, recv, (MsSpan){0});
      }
      const MsExpr *str = zero_arg_method(scan, recv, "to_bytes");
      if (str != NULL &&
          ms_ty_is(&scan->program->types, ms_facts_type(&scan->module->facts, str->id), MS_BUILTIN_String) &&
          !ms_lint_call_may_mutate(scan->module, call, info, str, recv)) {
        add_suffix_fix(scan, "MSL165", ms_expr_start(recv), bytes_msg, str, recv, view_fix);
      }
    }
  }
}

static bool value_indistinguishable_elem(const MsCheckProgram *program, MsTy elem) {
  const MsBuiltin b = ms_ty_builtin(&program->types, elem);
  return ms_builtin_is_int(b) || b == MS_BUILTIN_Bool || b == MS_BUILTIN_String || b == MS_BUILTIN_Bytes;
}

/* `s.chars().length()` -> `s.scalar_length()` (MSL170); `xs.filter(p).length()` -> `xs.count(p)`,
 * `xs.filter(p).is_empty()` -> `not xs.any(p)`, `xs.filter(p).first()` -> `xs.find(p)` (MSL166);
 * `xs.sorted().first()`/`.last()` -> `min()`/`max()` (MSL167). */
static void list_chain_waste(const Scan *scan, const MsExpr *call) {
  if (call->u.call.args.len != 0 || call->u.call.callee->kind != MS_E_MEMBER) {
    return;
  }
  const MsSpan outer = ms_names_span(scan->program->names, call->u.call.callee->u.member.name);
  const MsExpr *recv = call->u.call.callee->u.member.left;
  if (ms_span_is_text(outer, "length")) {
    const MsExpr *chars_recv = zero_arg_method(scan, recv, "chars");
    if (chars_recv != NULL &&
        ms_ty_is(&scan->program->types, ms_facts_type(&scan->module->facts, chars_recv->id), MS_BUILTIN_String)) {
      add_suffix_fix(scan, "MSL170", ms_expr_start(call),
                     ms_span_of_text("`chars().length()` allocates a list of every character just to count them; "
                                     "use `scalar_length()`"),
                     chars_recv, call, ms_span_of_text(".scalar_length()"));
      return;
    }
  }
  const MsExpr *sorted_recv = zero_arg_method(scan, recv, "sorted");
  const MsTy sorted_ty = sorted_recv != NULL ? ms_facts_type(&scan->module->facts, sorted_recv->id) : MS_TY_NONE;
  if (sorted_recv != NULL && ms_ty_is(&scan->program->types, sorted_ty, MS_BUILTIN_List) &&
      ms_ty_arg_count(&scan->program->types, sorted_ty) == 1) {
    const MsTy elem_ty = ms_ty_args(&scan->program->types, sorted_ty)[0];
    if (!ms_ty_is(&scan->program->types, elem_ty, MS_BUILTIN_Ref) &&
        ms_lint_view_replace_safe(scan->program, scan->module, scan->decl, call, sorted_recv)) {
      if (ms_span_is_text(outer, "first")) {
        add_suffix_fix(scan, "MSL167", ms_expr_start(call),
                       ms_span_of_text("`sorted().first()` copies and sorts the whole list in O(n log n); use `min()` "
                                       "for O(n) with no allocation"),
                       sorted_recv, call, ms_span_of_text(".min()"));
        return;
      }
      if (ms_span_is_text(outer, "last") && value_indistinguishable_elem(scan->program, elem_ty)) {
        add_suffix_fix(scan, "MSL167", ms_expr_start(call),
                       ms_span_of_text("`sorted().last()` copies and sorts the whole list in O(n log n); use `max()` "
                                       "for O(n) with no allocation"),
                       sorted_recv, call, ms_span_of_text(".max()"));
        return;
      }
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
  const MsExpr *pred_expr = recv->u.call.args.ptr[0].value;
  const MsSpan pred = expr_source(scan, pred_expr);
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
    if (!ms_lint_pred_is_pure(scan->program, scan->module, scan->reach, pred_expr) ||
        !ms_lint_view_replace_safe(scan->program, scan->module, scan->decl, call, list)) {
      return;
    }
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
    if (!ms_lint_pred_is_pure(scan->program, scan->module, scan->reach, pred_expr)) return;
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

/* ---- MSL169: reserve capacity before a known-length loop that unconditionally appends ---- */

typedef enum ContainerKind { CK_NONE, CK_LIST, CK_MAP, CK_SET, CK_BYTES_BUILDER } ContainerKind;

static bool is_type_ctor_call(const Scan *scan, const MsExpr *expr) {
  if (expr->kind != MS_E_CALL) {
    return false;
  }
  const MsCall *call = ms_facts_call(&scan->module->facts, expr->id);
  return call != NULL && call->callee.kind == MS_REF_TYPE;
}

static ContainerKind fresh_container(const Scan *scan, const MsExpr *value) {
  const MsTy ty = ms_facts_type(&scan->module->facts, value->id);
  if (ty == MS_TY_NONE) {
    return CK_NONE;
  }
  if (ms_ty_is(&scan->program->types, ty, MS_BUILTIN_List)) {
    const bool empty_lit = value->kind == MS_E_LIST && value->u.list.len == 0;
    const bool empty_ctor = is_type_ctor_call(scan, value) && value->u.call.args.len == 0;
    return empty_lit || empty_ctor ? CK_LIST : CK_NONE;
  }
  if (!is_type_ctor_call(scan, value) || value->u.call.args.len != 0) {
    return CK_NONE;
  }
  if (ms_ty_is(&scan->program->types, ty, MS_BUILTIN_Map)) {
    return CK_MAP;
  }
  if (ms_ty_is(&scan->program->types, ty, MS_BUILTIN_Set)) {
    return CK_SET;
  }
  const MsTyRow *row = ms_ty_row(&scan->program->types, ty);
  if (row != NULL && ms_span_is_text(ms_names_span(scan->program->names, row->name), "BytesBuilder")) {
    return CK_BYTES_BUILDER;
  }
  return CK_NONE;
}

typedef struct MentionScan {
  MsName name;
  bool found;
} MentionScan;

static void check_mention_expr(void *context, const MsExpr *expr) {
  MentionScan *m = context;
  if (expr->kind == MS_E_NAME && expr->u.sym == m->name) {
    m->found = true;
  }
}

static void check_mention_stmt(void *context, const MsStmt *stmt) {
  MentionScan *m = context;
  if (stmt->kind == MS_S_ASSIGN && !stmt->u.assign.member_target && stmt->u.assign.name == m->name) {
    m->found = true;
  }
}

static bool stmt_mentions(const MsStmt *stmt, MsName name) {
  MentionScan m = {.name = name};
  const MsVisitor v = {.ctx = &m, .stmt = check_mention_stmt, .expr = check_mention_expr};
  ms_walk_stmt(&v, stmt);
  return m.found;
}

static void check_skip_stmt(void *context, const MsStmt *stmt) {
  if (stmt->kind == MS_S_CONTINUE || stmt->kind == MS_S_BREAK || stmt->kind == MS_S_RETURN) {
    *(bool *)context = true;
  }
}

static bool stmt_may_skip(const MsStmt *stmt) {
  bool skips = false;
  const MsVisitor v = {.ctx = &skips, .stmt = check_skip_stmt};
  ms_walk_stmt(&v, stmt);
  return skips;
}

static void check_probe_expr(void *context, const MsExpr *expr) {
  if (expr->kind == MS_E_PROBE || (expr->kind == MS_E_UNARY && expr->op == MS_U_TRY)) {
    *(bool *)context = true;
  }
}

static bool loop_has_probe(const MsStmt *loop) {
  bool found = false;
  const MsVisitor v = {.ctx = &found, .expr = check_probe_expr};
  ms_walk_stmt(&v, loop);
  return found;
}

static bool is_small_number(const Scan *scan, const MsExpr *expr, uint64_t limit) {
  if (expr->kind != MS_E_NUMBER) {
    return false;
  }
  const MsSpan text = ms_names_span(scan->program->names, expr->u.sym);
  uint64_t v = 0;
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == '_') {
      continue;
    }
    if (text.ptr[i] < '0' || text.ptr[i] > '9') {
      return false;
    }
    v = v * 10 + (uint64_t)(text.ptr[i] - '0');
    if (v > limit) {
      return false;
    }
  }
  return v <= limit;
}

/* At the initializer the destination is not in scope. Rebuild dotted paths from names:
 * the source span of (limit).xs starts at limit, leaving an unmatched ')' in a copied edit. */
static MsSpan reserve_path(const Scan *scan, const MsExpr *path, MsName destination) {
  const MsExpr *root = path;
  size_t count = 1;
  while (root->kind == MS_E_MEMBER) {
    root = root->u.member.left;
    count += 2;
  }
  if (root->kind != MS_E_NAME || root->u.sym == destination) return (MsSpan){0};
  if (root == path) return ms_names_span(scan->program->names, root->u.sym);
  MsSpan *parts = MS_ARENA_NEW_ARRAY(scan->arena, MsSpan, count);
  parts[0] = ms_names_span(scan->program->names, root->u.sym);
  for (size_t i = count - 1; i > 0; i -= 2) {
    parts[i] = ms_names_span(scan->program->names, path->u.member.name);
    parts[i - 1] = ms_span_of_text(".");
    path = path->u.member.left;
  }
  return ms_message_join(scan->arena, parts, count);
}

/* Known iteration count for `for x in iter`: returns size expression text (e.g. `xs.length()` or `n`) or empty. */
static MsSpan known_loop_size(const Scan *scan, const MsExpr *iter, MsName destination, bool *is_uint) {
  const MsExpr *base = iter;
  const bool range = iter->kind == MS_E_CALL && iter->u.call.callee->kind == MS_E_NAME &&
                     ms_span_is_text(ms_names_span(scan->program->names, iter->u.call.callee->u.sym), "..") &&
                     iter->u.call.args.len == 2;
  if (range) {
    const MsExpr *lo = iter->u.call.args.ptr[0].value;
    const MsExpr *hi = iter->u.call.args.ptr[1].value;
    if (lo->kind != MS_E_NUMBER || !ms_span_is_text(ms_names_span(scan->program->names, lo->u.sym), "0") ||
        is_small_number(scan, hi, 8)) return (MsSpan){0};
    if (hi->kind != MS_E_CALL) {
      const MsTy hty = ms_facts_type(&scan->module->facts, hi->id);
      const MsSpan size = hi->kind == MS_E_NUMBER ? expr_source(scan, hi) : reserve_path(scan, hi, destination);
      const bool literal = hi->kind == MS_E_NUMBER && size.len > 0 && size.ptr[0] >= '0' && size.ptr[0] <= '9';
      *is_uint = literal || (hty != MS_TY_NONE && ms_ty_is(&scan->program->types, hty, MS_BUILTIN_UInt64));
      return size;
    }
    base = zero_arg_method(scan, hi, "length");
    if (base == NULL) return (MsSpan){0};
  } else if (iter->kind == MS_E_CALL && iter->u.call.args.len == 0 && iter->u.call.callee->kind == MS_E_MEMBER) {
    const MsSpan m = ms_names_span(scan->program->names, iter->u.call.callee->u.member.name);
    if (ms_span_is_text(m, "values") || ms_span_is_text(m, "entries") || ms_span_is_text(m, "keys")) {
      base = iter->u.call.callee->u.member.left;
    }
  }
  /* A user-defined length() can have effects. Only repeat known built-in length queries. */
  const MsBuiltin kind = ms_ty_builtin(&scan->program->types, ms_facts_type(&scan->module->facts, base->id));
  if (kind != MS_BUILTIN_List && kind != MS_BUILTIN_Map && kind != MS_BUILTIN_Set && kind != MS_BUILTIN_Bytes &&
      !(range && kind == MS_BUILTIN_String)) return (MsSpan){0};
  const MsSpan path = reserve_path(scan, base, destination);
  if (path.len == 0) return (MsSpan){0};
  *is_uint = true;
  return ms_message_format(scan->arena, "%S.length()", path);
}

static bool is_container_append(const Scan *scan, const MsStmt *stmt, MsName name, ContainerKind kind) {
  if (stmt->kind != MS_S_CALL || stmt->u.expr == NULL || stmt->u.expr->kind != MS_E_CALL) {
    return false;
  }
  const MsExpr *call = stmt->u.expr;
  if (call->u.call.callee->kind != MS_E_MEMBER) {
    return false;
  }
  const MsExpr *recv = call->u.call.callee->u.member.left;
  if (recv->kind != MS_E_NAME || recv->u.sym != name) {
    return false;
  }
  const MsSpan m = ms_names_span(scan->program->names, call->u.call.callee->u.member.name);
  if (kind == CK_LIST || kind == CK_BYTES_BUILDER) {
    return call->u.call.args.len == 1 && ms_span_is_text(m, "append");
  }
  if (kind == CK_SET) {
    return call->u.call.args.len == 1 && ms_span_is_text(m, "add");
  }
  if (kind == CK_MAP) {
    return call->u.call.args.len == 2 && (ms_span_is_text(m, MS_INDEX_SET) || ms_span_is_text(m, "add"));
  }
  return false;
}

static bool expr_mentions(const MsExpr *expr, MsName name) {
  if (expr == NULL || name == 0) {
    return false;
  }
  MentionScan m = {.name = name};
  const MsVisitor v = {.ctx = &m, .expr = check_mention_expr};
  ms_walk_expr(&v, expr);
  return m.found;
}

static bool pattern_affects_expr(const MsPattern *pat, const MsExpr *expr) {
  if (pat == NULL) {
    return false;
  }
  switch ((MsPatternKind)pat->kind) {
  case MS_P_NAME: return expr_mentions(expr, pat->u.name);
  case MS_P_LIST:
    for (uint32_t i = 0; i < pat->u.list.len; i++) {
      if (pattern_affects_expr(pat->u.list.ptr[i], expr)) {
        return true;
      }
    }
    return false;
  case MS_P_TYPE:
    for (uint32_t i = 0; i < pat->u.fields.len; i++) {
      if (pattern_affects_expr(pat->u.fields.ptr[i].pattern, expr)) {
        return true;
      }
    }
    return false;
  }
  return false;
}

typedef struct AffectsWalk {
  const Scan *scan;
  const MsExpr *expr;
  bool found;
} AffectsWalk;

static void check_affects_expr(void *ctx, const MsExpr *e) {
  AffectsWalk *w = ctx;
  if (w->found) return;
  if (e->kind == MS_E_PROBE || (e->kind == MS_E_UNARY && e->op == MS_U_TRY)) { w->found = true; return; }
  if (e->kind != MS_E_CALL) return;
  const MsCall *info = ms_facts_call(&w->scan->module->facts, e->id);
  if (info == NULL) return;
  if (e->u.call.callee->kind == MS_E_MEMBER) {
    const MsExpr *recv = e->u.call.callee->u.member.left;
    const MsCallArg *rarg = find_call_arg(info, recv);
    if (rarg != NULL && (rarg->flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) != 0 && expr_mentions(w->expr, path_root(recv))) {
      w->found = true;
      return;
    }
  }
  for (uint32_t i = 0; i < e->u.call.args.len; i++) {
    const MsExpr *arg = e->u.call.args.ptr[i].value;
    const MsCallArg *a = find_call_arg(info, arg);
    if (a != NULL && (a->flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) != 0 && expr_mentions(w->expr, path_root(arg))) {
      w->found = true;
      return;
    }
  }
}

static void check_affects_stmt(void *ctx, const MsStmt *s) {
  AffectsWalk *w = ctx;
  if (w->found) return;
  if (s->kind == MS_S_ASSIGN &&
      expr_mentions(w->expr, s->u.assign.member_target ? path_root(s->u.assign.target) : s->u.assign.name)) {
    w->found = true;
  } else if (s->kind == MS_S_RETURN) {
    w->found = true;
  }
}

static bool stmt_affects_expr(const Scan *scan, const MsStmt *s, const MsExpr *expr) {
  if (s->kind == MS_S_BIND && pattern_affects_expr(s->u.bind.pattern, expr)) return true;
  AffectsWalk w = {scan, expr, false};
  ms_walk_stmt(&(const MsVisitor){.ctx = &w, .expr = check_affects_expr, .stmt = check_affects_stmt}, s);
  return w.found;
}

static void reserve_before_append(const Scan *scan, MsStmts body, size_t at) {
  const MsStmt *first = body.ptr[at];
  if (first->kind != MS_S_BIND || !first->u.bind.is_mutable || first->u.bind.pattern->kind != MS_P_NAME ||
      first->u.bind.has_group || first->u.bind.value == NULL) return;
  const MsName name = first->u.bind.pattern->u.name;
  const ContainerKind kind = fresh_container(scan, first->u.bind.value);
  if (kind == CK_NONE) return;
  const MsStmt *loop = NULL;
  size_t loop_at = 0;
  for (size_t j = at + 1; j < body.len; j++) {
    const MsStmt *s = body.ptr[j];
    if (s->kind == MS_S_FOR) { loop = s; loop_at = j; break; }
    if (s->kind == MS_S_IF || s->kind == MS_S_WHILE || s->kind == MS_S_RETURN ||
        (s->kind == MS_S_CALL && s->u.expr != NULL && s->u.expr->kind == MS_E_MATCH) || stmt_mentions(s, name)) return;
  }
  if (loop == NULL || loop->u.each.body.len == 0) {
    return;
  }
  /* Skip single-statement List append loops without `?` — MSL124/MSL125 already cover them. */
  if (kind == CK_LIST && loop == body.ptr[at + 1] && loop->u.each.body.len == 1 && !loop_has_probe(loop)) {
    return;
  }
  bool size_is_uint = false;
  const MsSpan size = known_loop_size(scan, loop->u.each.iter, name, &size_is_uint);
  if (size.len == 0) {
    return;
  }
  for (size_t j = at + 1; j < loop_at; j++) {
    if (stmt_affects_expr(scan, body.ptr[j], loop->u.each.iter)) {
      return;
    }
  }
  bool appends = false;
  for (uint32_t i = 0; i < loop->u.each.body.len; i++) {
    const MsStmt *s = loop->u.each.body.ptr[i];
    if (is_container_append(scan, s, name, kind)) {
      appends = true;
      break;
    }
    if (stmt_may_skip(s)) {
      return;
    }
  }
  if (!appends) {
    return;
  }
  const MsSpan var_name = ms_names_span(scan->program->names, name);
  const MsSpan hint_size = size_is_uint ? size : ms_message_format(scan->arena, "%S.to_uint64() or 0", size);
  if (kind == CK_LIST) {
    const MsSpan msg = ms_message_format(scan->arena,
                                         "reserve capacity up front with `List[...](reserve: %S)` before this loop "
                                         "appends into `%S`",
                                         hint_size, var_name);
    MsLintFinding *found = ms_lint_add(scan->findings, "MSL169", scan->file, first->pos, msg);
    const MsExpr *val = first->u.bind.value;
    const MsSpan src = scan->module->source;
    if (size_is_uint && val->kind == MS_E_CALL && val->end.offset >= 2 && val->end.offset <= src.len &&
        src.ptr[val->end.offset - 2] == '(' && src.ptr[val->end.offset - 1] == ')') {
      found->has_fix = true;
      found->fix_pos = ms_lint_pos_at(src, val->end.offset - 2);
      found->fix_end = ms_lint_pos_at(src, val->end.offset);
      found->replacement = ms_message_format(scan->arena, "(reserve: %S)", size);
    }
  } else {
    ms_lint_add(scan->findings, "MSL169", scan->file, first->pos,
                ms_message_format(scan->arena,
                                  "reserve capacity up front with `%S.reserve(%S)` before this loop inserts into `%S`",
                                  var_name, hint_size, var_name));
  }
}

/* ---- MSL171: `if m.contains(k) { ... m[k] / m.get(k) ... }` hashes twice ---- */

typedef struct MapLookupScan {
  const Scan *scan;
  MsSpan map_src;
  MsSpan key_src;
  bool found;
} MapLookupScan;

static void check_map_lookup_expr(void *context, const MsExpr *expr) {
  MapLookupScan *s = context;
  if (s->found) {
    return;
  }
  MsExpr *idx_left = NULL;
  MsExpr *idx_key = NULL;
  if (ms_expr_index(expr, &idx_left, &idx_key)) {
    const MsSpan recv = expr_source(s->scan, idx_left);
    const MsSpan key = expr_source(s->scan, idx_key);
    if (ms_span_equal(recv, s->map_src) && ms_span_equal(key, s->key_src)) {
      s->found = true;
    }
    return;
  }
  if (expr->kind != MS_E_CALL || expr->u.call.args.len != 1 || expr->u.call.args.ptr[0].has_name ||
      expr->u.call.callee->kind != MS_E_MEMBER) {
    return;
  }
  const MsSpan method = ms_names_span(s->scan->program->names, expr->u.call.callee->u.member.name);
  if (!ms_span_is_text(method, "get")) {
    return;
  }
  const MsSpan recv = expr_source(s->scan, expr->u.call.callee->u.member.left);
  const MsSpan key = expr_source(s->scan, expr->u.call.args.ptr[0].value);
  if (ms_span_equal(recv, s->map_src) && ms_span_equal(key, s->key_src)) {
    s->found = true;
  }
}

static void map_contains_then_lookup(const Scan *scan, const MsStmt *stmt) {
  if (stmt->kind != MS_S_IF || stmt->u.branch.binding != NULL || stmt->u.branch.cond == NULL) {
    return;
  }
  const MsExpr *cond = stmt->u.branch.cond;
  if (cond->kind != MS_E_CALL || cond->u.call.args.len != 1 || cond->u.call.args.ptr[0].has_name ||
      cond->u.call.callee->kind != MS_E_MEMBER) {
    return;
  }
  if (!ms_span_is_text(ms_names_span(scan->program->names, cond->u.call.callee->u.member.name), "contains")) {
    return;
  }
  const MsExpr *map = cond->u.call.callee->u.member.left;
  if (!ms_ty_is(&scan->program->types, ms_facts_type(&scan->module->facts, map->id), MS_BUILTIN_Map)) {
    return;
  }
  const MsSpan map_src = expr_source(scan, map);
  const MsSpan key_src = expr_source(scan, cond->u.call.args.ptr[0].value);
  if (map_src.len == 0 || key_src.len == 0) {
    return;
  }
  MapLookupScan lookup = {.scan = scan, .map_src = map_src, .key_src = key_src};
  const MsVisitor v = {.ctx = &lookup, .expr = check_map_lookup_expr};
  for (uint32_t i = 0; i < stmt->u.branch.body.len && !lookup.found; i++) {
    ms_walk_stmt(&v, stmt->u.branch.body.ptr[i]);
  }
  if (lookup.found) {
    ms_lint_add(scan->findings, "MSL171", scan->file, ms_expr_start(cond),
                ms_message_format(scan->arena,
                                  "`%S.contains(%S)` followed by a lookup hashes twice; bind `v := %S.get(%S)` and "
                                  "test `if v != null`, or use `if var v = %S[%S]?` to mutate in place",
                                  map_src, key_src, map_src, key_src, map_src, key_src));
  }
}

/* ---- MSL172: fresh `List[String]` built only to call `join("")` ---- */

static bool is_empty_text(const MsExpr *expr) {
  if (!is_plain_text(expr)) {
    return false;
  }
  for (uint32_t i = 0; i < expr->u.text.len; i++) {
    if (expr->u.text.ptr[i].lit.len != 0) {
      return false;
    }
  }
  return true;
}

typedef struct JoinScan {
  const Scan *scan;
  MsName name;
  size_t total_refs;
  size_t appends;
  size_t empty_joins;
  bool reassigned;
} JoinScan;

static void join_scan_stmt(void *context, const MsStmt *stmt) {
  JoinScan *j = context;
  if (stmt->kind == MS_S_ASSIGN && !stmt->u.assign.member_target && stmt->u.assign.name == j->name) {
    j->reassigned = true;
  }
}

static void join_scan_expr(void *context, const MsExpr *expr) {
  JoinScan *j = context;
  if (expr->kind == MS_E_NAME && expr->u.sym == j->name) {
    j->total_refs++;
    return;
  }
  if (expr->kind != MS_E_CALL || expr->u.call.callee->kind != MS_E_MEMBER || expr->u.call.args.len != 1 ||
      expr->u.call.args.ptr[0].has_name) {
    return;
  }
  const MsExpr *recv = expr->u.call.callee->u.member.left;
  if (recv->kind != MS_E_NAME || recv->u.sym != j->name) {
    return;
  }
  const MsSpan method = ms_names_span(j->scan->program->names, expr->u.call.callee->u.member.name);
  if (ms_span_is_text(method, "append")) {
    j->appends++;
  } else if (ms_span_is_text(method, "join") && is_empty_text(expr->u.call.args.ptr[0].value)) {
    j->empty_joins++;
  }
}

static void list_join_empty(const Scan *scan, MsStmts body, size_t at) {
  const MsStmt *first = body.ptr[at];
  if (first->kind != MS_S_BIND || !first->u.bind.is_mutable || first->u.bind.pattern->kind != MS_P_NAME ||
      first->u.bind.has_group || first->u.bind.value == NULL) {
    return;
  }
  const MsExpr *val = first->u.bind.value;
  const MsTy ty = ms_facts_type(&scan->module->facts, val->id);
  if (ty == MS_TY_NONE || !ms_ty_is(&scan->program->types, ty, MS_BUILTIN_List) ||
      ms_ty_arg_count(&scan->program->types, ty) != 1 ||
      !ms_ty_is(&scan->program->types, ms_ty_args(&scan->program->types, ty)[0], MS_BUILTIN_String)) {
    return;
  }
  const bool empty_lit = val->kind == MS_E_LIST && val->u.list.len == 0;
  const bool list_ctor = is_type_ctor_call(scan, val) &&
                         (val->u.call.args.len == 0 ||
                          (val->u.call.args.len == 1 && val->u.call.args.ptr[0].has_name &&
                           ms_span_is_text(ms_names_span(scan->program->names, val->u.call.args.ptr[0].name),
                                           "reserve")));
  if (!empty_lit && !list_ctor) {
    return;
  }
  JoinScan js = {.scan = scan, .name = first->u.bind.pattern->u.name};
  const MsVisitor v = {.ctx = &js, .stmt = join_scan_stmt, .expr = join_scan_expr};
  for (size_t i = at + 1; i < body.len; i++) {
    ms_walk_stmt(&v, body.ptr[i]);
  }
  if (!js.reassigned && js.appends > 0 && js.empty_joins > 0 && js.total_refs == js.appends + js.empty_joins) {
    const MsSpan var_name = ms_names_span(scan->program->names, js.name);
    ms_lint_add(scan->findings, "MSL172", scan->file, first->pos,
                ms_message_format(scan->arena,
                                  "building `%S` only to call `%S.join(\"\")` allocates a list and copies each piece; "
                                  "grow a `var text = \"\"` in place with `+=` instead",
                                  var_name, var_name));
  }
}

static void visit_stmt(void *context, const MsStmt *stmt) {
  const Scan *scan = context;
  map_contains_then_lookup(scan, stmt);
}

static void visit_block(void *context, MsStmts body) {
  const Scan *scan = context;
  for (size_t at = 0; at < body.len; at++) {
    reserve_before_append(scan, body, at);
    list_join_empty(scan, body, at);
  }
}

static bool is_test_file(MsSpan file) {
  return file.len >= 8 && ms_span_is_text(ms_span_of(file.ptr + file.len - 8, 8), "_test.ms");
}

void ms_lint_idioms(MsArena *arena, const MsCheckProgram *program, uint32_t module_index, const MsReach *reach,
                    MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  const MsSpan file = ms_names_span(program->names, module->file);
  if (module->tree == NULL || is_test_file(file)) {
    return;
  }
  Scan scan = {arena, program, module, reach, NULL, file, findings};
  const MsVisitor visitor = {.ctx = &scan, .block = visit_block, .stmt = visit_stmt, .expr = visit};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    const MsDecl *decl = module->tree->decls[i];
    scan.decl = decl;
    if (decl->kind == MS_D_FN) {
      forwarding_wrapper(&scan, decl);
    }
    if (decl->kind != MS_D_TEST) {
      ms_walk_decl(&visitor, decl);
    }
  }
}
