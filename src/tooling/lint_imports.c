/* Owns the unused-import rule of lint.h: MSL102, with the edit that removes the import. */
#include "compiler/syntax/lex.h"
#include "compiler/syntax/walk.h"
#include "tooling/lint.h"

/* Names a module writes as types, as a plain list: a module names few. */
MS_LIST_DEFINE(NameSet, name_set, MsName)

static void name_add(NameSet *set, MsName name) {
  for (size_t i = 0; i < set->len; i++) {
    if (set->ptr[i] == name) {
      return;
    }
  }
  name_set_push(set, name);
}

static bool name_has(const NameSet *set, MsName name) {
  for (size_t i = 0; i < set->len; i++) {
    if (set->ptr[i] == name) {
      return true;
    }
  }
  return false;
}

/* What one module's scan found: the types it writes, and which literals need a canonical import. */
typedef struct Scan {
  MsNames *names;
  NameSet types;
  bool list, map, decimal;
} Scan;

/* The first segment of a possibly dotted type name. */
static MsName head_name(const Scan *scan, MsName name) {
  const MsSpan text = ms_names_span(scan->names, name);
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == '.') {
      return ms_names_intern(scan->names, ms_span_of(text.ptr, i));
    }
  }
  return name;
}

static void scan_type(Scan *scan, const MsTypeRef *type);

static void scan_params(Scan *scan, MsParams params) {
  for (uint32_t i = 0; i < params.len; i++) {
    scan_type(scan, params.ptr[i]->ty); /* a default is an expression: the walker reaches it */
  }
}

static void scan_type(Scan *scan, const MsTypeRef *type) {
  if (type == NULL) {
    return;
  }
  if (type->kind == MS_TYPE_NAMED) {
    name_add(&scan->types, head_name(scan, type->name));
    for (uint32_t i = 0; i < type->args.len; i++) {
      scan_type(scan, type->args.ptr[i]);
    }
    return;
  }
  scan_params(scan, type->params);
  scan_type(scan, type->result);
}

static void scan_type_list(Scan *scan, MsTypeRefs types) {
  for (uint32_t i = 0; i < types.len; i++) {
    scan_type(scan, types.ptr[i]);
  }
}

static void scan_type_params(Scan *scan, MsTypeParams params) {
  for (uint32_t i = 0; i < params.len; i++) {
    scan_type_list(scan, params.ptr[i]->bounds);
    scan_type(scan, params.ptr[i]->def);
  }
}

static void scan_func(Scan *scan, const MsFunc *func) {
  scan_type_params(scan, func->type_params);
  scan_params(scan, func->params);
  scan_type(scan, func->result);
}

static void scan_decl_types(Scan *scan, const MsDecl *decl) {
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN:
    scan_func(scan, &decl->u.fn);
    break;
  case MS_D_CONST:
    scan_type(scan, decl->u.konst.ty);
    break;
  case MS_D_TYPE:
    scan_type_params(scan, decl->u.type.type_params);
    scan_params(scan, decl->u.type.fields);
    break;
  case MS_D_ENUM:
    scan_type_params(scan, decl->u.enumeration.type_params);
    for (uint32_t i = 0; i < decl->u.enumeration.cases.len; i++) {
      scan_params(scan, decl->u.enumeration.cases.ptr[i]->fields);
    }
    break;
  case MS_D_ALIAS:
    scan_type_params(scan, decl->u.alias.type_params);
    scan_type_list(scan, decl->u.alias.targets);
    break;
  case MS_D_INTERFACE:
    scan_type_params(scan, decl->u.iface.type_params);
    for (uint32_t i = 0; i < decl->u.iface.methods.len; i++) {
      scan_func(scan, &decl->u.iface.methods.ptr[i]->func);
      scan_type_list(scan, decl->u.iface.methods.ptr[i]->receiver_args);
    }
    break;
  case MS_D_IMPL:
    scan_type(scan, decl->u.impl.receiver);
    scan_type_params(scan, decl->u.impl.bounds);
    for (uint32_t i = 0; i < decl->u.impl.methods.len; i++) {
      scan_func(scan, &decl->u.impl.methods.ptr[i]->func);
      scan_type_list(scan, decl->u.impl.methods.ptr[i]->receiver_args);
    }
    break;
  case MS_D_TEST:
    break;
  }
}

static bool is_decimal_literal(MsSpan text) {
  const bool based = text.len > 1 && text.ptr[0] == '0' && (text.ptr[1] == 'x' || text.ptr[1] == 'b');
  return !based && text.len > 0 && text.ptr[text.len - 1] == 'd';
}

static void scan_stmt(void *ctx, const MsStmt *stmt) {
  Scan *scan = ctx;
  if (stmt->kind == MS_S_BIND) {
    scan_type(scan, stmt->u.bind.ty);
  }
}

static void scan_expr(void *ctx, const MsExpr *expr) {
  Scan *scan = ctx;
  switch ((MsExprKind)expr->kind) {
  case MS_E_LIST:
    scan->list = true;
    break;
  case MS_E_MAP:
    scan->map = true;
    break;
  case MS_E_NUMBER:
    scan->decimal = scan->decimal || is_decimal_literal(ms_names_span(scan->names, expr->u.sym));
    break;
  case MS_E_APPLY:
    scan_type_list(scan, expr->u.apply.types);
    break;
  case MS_E_LAMBDA:
    scan_params(scan, expr->u.lambda.params);
    scan_type(scan, expr->u.lambda.result);
    break;
  case MS_E_MATCH:
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      const MsArm *arm = expr->u.match.arms.ptr[i];
      for (uint32_t pi = 0; pi < ms_arm_pat_count(arm); pi++) {
        const MsExpr *p = ms_arm_pat_at(arm, pi).path;
        if (p == NULL) continue;
        if (p->kind == MS_E_MEMBER) p = p->u.member.left;
        if (p->kind == MS_E_APPLY) scan_type_list(scan, p->u.apply.types);
      }
    }
    break;
  default:
    break;
  }
}

static void scan_module(Scan *scan, const MsModule *tree) {
  const MsVisitor visitor = {.ctx = scan, .stmt = scan_stmt, .expr = scan_expr};
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    scan_decl_types(scan, tree->decls[i]);
    ms_walk_decl(&visitor, tree->decls[i]);
  }
}

MS_MAP_DEFINE(DeclUses, decl_uses, uint64_t, uint8_t, ms_hash_u64_key, ms_equal_u64_key)

static uint64_t decl_key(uint32_t module, MsNode node) { return (uint64_t)module << 32 | node; }

/* Marks every imported declaration that some name of the module resolves to, in one pass over its references. */
static void mark_referenced(const MsFacts *facts, DeclUses *uses) {
  if (uses->table.len == 0) {
    return;
  }
  for (uint32_t node = 0; node < facts->node_count; node++) {
    const MsRef *ref = &facts->refs[node];
    if (ref->kind == MS_REF_MODULE) {
      uint8_t *used = decl_uses_get(uses, decl_key(ref->decl.module, 0));
      if (used != NULL) *used = 1;
      continue;
    }
    const bool symbol_kind = ref->kind == MS_REF_FUNCTION || ref->kind == MS_REF_TYPE ||
                             ref->kind == MS_REF_CONSTANT || ref->kind == MS_REF_NATIVE;
    uint8_t *used = symbol_kind ? decl_uses_get(uses, decl_key(ref->decl.module, ref->decl.node)) : NULL;
    if (used != NULL) {
      *used = 1;
    }
  }
}

void ms_lint_imports(MsArena *arena, const MsCheckProgram *program, uint32_t module_index,
                     MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  const MsModule *tree = module->tree;
  if (tree == NULL || tree->nimports == 0) {
    return;
  }
  Scan scan = {.names = program->names};
  scan_module(&scan, tree);
  bool *unused = MS_ARENA_NEW_ARRAY(arena, bool, tree->nimports);
  const MsSymbol **symbols = MS_ARENA_NEW_ARRAY(arena, const MsSymbol *, tree->nimports);
  uint32_t *ns_targets = MS_ARENA_NEW_ARRAY(arena, uint32_t, tree->nimports);
  DeclUses uses = {0};
  for (uint32_t i = 0; i < tree->nimports; i++) {
    if (tree->imports[i].is_namespace) {
      symbols[i] = NULL;
      uint32_t target = 0;
      if (ms_check_namespace_target(program, module_index, tree->imports[i].local, &target)) {
        ns_targets[i] = target + 1u;
        decl_uses_put(&uses, decl_key(target, 0), 0);
      } else {
        ns_targets[i] = 0;
      }
      continue;
    }
    ns_targets[i] = 0;
    const MsSymbolId *id = ms_scope_get(&module->imports, tree->imports[i].local);
    symbols[i] = id != NULL && *id != 0 ? &program->symbols.ptr[*id] : NULL;
    if (symbols[i] != NULL && symbols[i]->decl != NULL) {
      decl_uses_put(&uses, decl_key(symbols[i]->module, symbols[i]->decl->id), 0);
    }
  }
  mark_referenced(&module->facts, &uses);
  bool any_unused = false;
  for (uint32_t i = 0; i < tree->nimports; i++) {
    const MsImport *import = &tree->imports[i];
    if (import->is_namespace) {
      bool used = ns_targets[i] == 0;
      if (!used) {
        const uint8_t *hit = decl_uses_get(&uses, decl_key(ns_targets[i] - 1u, 0));
        used = (hit != NULL && *hit != 0) || name_has(&scan.types, import->local);
      }
      unused[i] = !used;
      any_unused = any_unused || unused[i];
      continue;
    }
    const MsSymbol *symbol = symbols[i];
    const MsSpan name = ms_names_span(program->names, import->name);
    /* a symbol with no declaration has nothing to compare with: do not claim it unused */
    bool used = symbol != NULL &&
                (symbol->decl == NULL || *decl_uses_get(&uses, decl_key(symbol->module, symbol->decl->id)) != 0);
    used = used || (symbol != NULL && name_has(&scan.types, import->local));
    used = used || (symbol != NULL && ((scan.list && ms_span_is_text(name, "List")) ||
                                       (scan.map && ms_span_is_text(name, "Map")) ||
                                       (scan.decimal && ms_span_is_text(name, "Decimal"))));
    unused[i] = !used;
    any_unused = any_unused || unused[i];
  }
  decl_uses_free(&uses);
  name_set_free(&scan.types);
  const MsSpan file = ms_names_span(program->names, module->file);
  if (!any_unused) {
    return;
  }
  MsLexed lexed = {0};
  MsDiag diag = {0};
  const bool lexable = ms_lex(arena, module->source, &lexed, &diag);
  for (uint32_t i = 0; i < tree->nimports; i++) {
    if (!unused[i]) {
      continue;
    }
    const MsImport *import = &tree->imports[i];
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "Import ");
    ms_strbuild_append(&text, ms_names_span(program->names, import->local));
    ms_strbuild_append_text(&text, " is never used");
    MsLintFinding *found = ms_lint_add(findings, "MSL102", file, import->local_pos,
                                       ms_arena_copy(arena, ms_strbuild_span(&text)));
    ms_strbuild_free(&text);
    MsImportFix fix = {0};
    if (lexable && ms_check_import_fix(tree, i, module->source, lexed.tokens, lexed.ntokens, unused, &fix)) {
      found->has_fix = true;
      found->fix_pos = fix.pos;
      found->fix_end = fix.end;
      found->replacement = ms_arena_copy(arena, ms_string_span(&fix.text));
      ms_string_release(&fix.text);
    }
  }
}
