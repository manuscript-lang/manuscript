/* Owns the match-shape rules of lint.h: capitalized payload shadowing (MSL106), nested matches (MSL107), and
 * two-arm matches on an Optional (MSL108) or a Result (MSL109). */
#include "base/message.h"
#include "compiler/syntax/walk.h"
#include "tooling/lint.h"

typedef struct Scan {
  MsArena *arena;
  const MsCheckProgram *program;
  const MsModuleInfo *module;
  MsSpan file;
  MsName enclosing; /* the name of the function being walked, 0 outside one */
  size_t depth;
  MsLintFindingList *findings;
} Scan;

/* A written `match`, not the Bool match an `if` expression stands for. */
static bool is_written_match(const MsExpr *expr) {
  return expr->kind == MS_E_MATCH && !(expr->u.match.arms.len > 0 && expr->u.match.arms.ptr[0]->from_if);
}

/* The final written segment of an arm path: `some` for `Optional.some`. */
static MsSpan path_text(const Scan *scan, const MsExpr *path) {
  if (path->kind == MS_E_NAME) {
    return ms_names_span(scan->program->names, path->u.sym);
  }
  if (path->kind == MS_E_MEMBER) {
    return ms_names_span(scan->program->names, path->u.member.name);
  }
  return (MsSpan){0};
}

static bool scope_has_type_or_case(const MsCheckProgram *program, const MsScope *scope, MsName name) {
  const MsSymbolId *direct = ms_scope_get(scope, name);
  if (direct != NULL && *direct != 0) {
    const MsSymbol *sym = &program->symbols.ptr[*direct];
    if (sym->kind == MS_SYMBOL_TYPE || sym->kind == MS_SYMBOL_ALIAS) {
      return true;
    }
  }
  size_t cursor = 0;
  uint32_t key = 0;
  MsSymbolId *val = NULL;
  while (ms_scope_next(scope, &cursor, &key, &val)) {
    const MsSymbolId id = *val;
    if (id == 0) {
      continue;
    }
    const MsSymbol *sym = &program->symbols.ptr[id];
    if (sym->kind != MS_SYMBOL_TYPE || sym->def == 0) {
      continue;
    }
    const MsDef *def = ms_defs_get(&program->defs, sym->def);
    size_t ci = 0;
    if (def->kind == MS_TY_ALTERNATIVE && ms_def_find_case(def, name, &ci)) {
      return true;
    }
  }
  return false;
}

static bool payload_type_has_case(const Scan *scan, MsTy scrutinee, const MsArm *arm, uint32_t binding_index,
                                  MsName name) {
  const MsCheckProgram *program = scan->program;
  const MsDef *def = ms_check_def_of(program, scrutinee);
  if (def == NULL || def->kind != MS_TY_ALTERNATIVE) {
    return false;
  }
  size_t ci = 0;
  if (ms_def_find_case(def, name, &ci)) {
    return true;
  }
  const MsSpan arm_name = path_text(scan, arm->path);
  for (size_t i = 0; i < def->cases.len; i++) {
    const MsTyCase *kase = &def->cases.ptr[i];
    if (!ms_span_equal(ms_names_span(program->names, kase->name), arm_name)) {
      continue;
    }
    if (binding_index < kase->fields.len) {
      const MsTy field_ty = kase->fields.ptr[binding_index].ty;
      const MsDef *field_def = ms_check_def_of(program, field_ty);
      if (field_def != NULL && field_def->kind == MS_TY_ALTERNATIVE && ms_def_find_case(field_def, name, &ci)) {
        return true;
      }
      /* For Result[T, E] / generic enums where the payload is a type parameter, check the corresponding type argument. */
      const MsTyTable *types = &program->types;
      if (ms_ty_kind(types, field_ty) == MS_TY_VARIABLE) {
        const size_t nargs = ms_ty_arg_count(types, scrutinee);
        const MsTy *args = ms_ty_args(types, scrutinee);
        for (size_t v = 0; v < def->variables.len && v < nargs; v++) {
          if (def->variables.ptr[v] == field_ty) {
            const MsDef *arg_def = ms_check_def_of(program, args[v]);
            if (arg_def != NULL && arg_def->kind == MS_TY_ALTERNATIVE && ms_def_find_case(arg_def, name, &ci)) {
              return true;
            }
          }
        }
      }
    }
    break;
  }
  return false;
}

/* MSL106: a capitalized match arm payload binding creates a fresh local rather than matching a case. */
static void shadowed_payloads(Scan *scan, const MsExpr *expr) {
  const MsTy scrutinee = ms_facts_type(&scan->module->facts, expr->u.match.scrutinee->id);
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    for (uint32_t j = 0; j < arm->bindings.len; j++) {
      const MsArmBinding binding = arm->bindings.ptr[j];
      const MsSpan text = ms_names_span(scan->program->names, binding.name);
      if (text.len == 0 || text.ptr[0] < 'A' || text.ptr[0] > 'Z') {
        continue;
      }
      if (scope_has_type_or_case(scan->program, &scan->module->scope, binding.name) ||
          scope_has_type_or_case(scan->program, &scan->module->imports, binding.name) ||
          (scrutinee != MS_TY_NONE && payload_type_has_case(scan, scrutinee, arm, j, binding.name))) {
        ms_lint_add(scan->findings, "MSL106", scan->file, binding.pos,
                    ms_message_format(scan->arena,
                                      "Match arm binding '%S' creates a fresh binding instead of matching a type or "
                                      "case; rename it to a lowercase name, or match the case in a helper",
                                      text));
      }
    }
  }
}

static void two_arm(Scan *scan, const MsExpr *expr) {
  const MsExpr *scrutinee = expr->u.match.scrutinee;
  if (expr->u.match.arms.len != 2) {
    return;
  }
  if (scrutinee->kind == MS_E_NAME && ms_span_is_text(path_text(scan, scrutinee), "self")) {
    return; /* a method of Optional or Result defines itself by its cases; the methods the rule suggests are built on them */
  }
  const MsFacts *facts = &scan->module->facts;
  const MsTy ty = ms_facts_type(facts, scrutinee->id);
  if (ty == MS_TY_NONE) {
    return;
  }
  const MsTyTable *types = &scan->program->types;
  const bool optional = ms_ty_is(types, ty, MS_BUILTIN_Optional);
  if (!optional && !ms_ty_is(types, ty, MS_BUILTIN_Result)) {
    return;
  }
  if (optional && scan->enclosing != 0 && ms_span_is_text(ms_names_span(scan->program->names, scan->enclosing), "get_or")) {
    return; /* `get_or` is the method the rule suggests; its default is a borrowed value that `or` cannot return */
  }
  const char *first = optional ? "some" : "ok";
  const char *second = optional ? "null" : "error";
  bool has_first = false;
  bool has_second = false;
  for (uint32_t i = 0; i < 2; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    const MsSpan text = arm->bare && optional ? ms_span_of_text("some") : path_text(scan, arm->path);
    has_first = has_first || ms_span_is_text(text, first);
    has_second = has_second || ms_span_is_text(text, second);
  }
  if (has_first && has_second) {
    ms_lint_add(scan->findings, optional ? "MSL108" : "MSL109", scan->file, expr->pos,
                optional ? ms_span_of_text("Matching an Optional with only a payload arm and null; bind it with 'v := x' and "
                                           "test 'if v != null { ... }', or use `x or default` or an Optional method such as map")
                         : ms_span_of_text("Matching a Result with only ok and error; use a trailing '?', 'if value "
                                           ":= ... { ... }' with 'else { ... }', or a Result method such as get_or(default), "
                                           "is_error, or err"));
  }
}

static void enter(void *context, const MsExpr *expr) {
  Scan *scan = context;
  if (!is_written_match(expr)) {
    return;
  }
  if (scan->depth > 0 && (scan->module == NULL || !ms_lint_nested_match_allowed(scan->module->source, expr->pos.line))) {
    ms_lint_add(scan->findings, "MSL107", scan->file, expr->pos,
                ms_span_of_text("Nested match obscures control flow; bind the outer payload with an early exit, use "
                                "a compatible trailing '?', or call a small helper"));
  }
  scan->depth++;
  if (scan->program != NULL) {
    shadowed_payloads(scan, expr);
    two_arm(scan, expr);
  }
}

static void leave(void *context, const MsExpr *expr) {
  Scan *scan = context;
  if (is_written_match(expr)) {
    scan->depth--;
  }
}

void ms_lint_matches(MsArena *arena, const MsCheckProgram *program, uint32_t module_index,
                     MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  if (module->tree == NULL) {
    return;
  }
  Scan scan = {arena, program, module, ms_names_span(program->names, module->file), 0, 0, findings};
  const MsVisitor visitor = {.ctx = &scan, .expr = enter, .leave_expr = leave};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    const MsDecl *decl = module->tree->decls[i];
    scan.enclosing = decl->kind == MS_D_FN ? decl->u.fn.name
                     : decl->kind == MS_D_IMPL && decl->u.impl.methods.len == 1 ? decl->u.impl.methods.ptr[0]->func.name
                                                                                : 0;
    ms_walk_decl(&visitor, decl);
  }
}

void ms_lint_nested_matches(const MsModule *tree, MsSpan file, MsLintFindingList *findings) {
  Scan scan = {NULL, NULL, NULL, file, 0, 0, findings};
  const MsVisitor visitor = {.ctx = &scan, .expr = enter, .leave_expr = leave};
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    ms_walk_decl(&visitor, tree->decls[i]);
  }
}
