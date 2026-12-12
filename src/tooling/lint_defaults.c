/* Owns the redundant default of lint.h (MSL144): `= null` on a `T?` parameter or field, which has that default
 * without it. */
#include "base/message.h"
#include "compiler/syntax/parse.h"
#include "tooling/lint.h"

typedef struct Scan {
  MsArena *arena;
  const MsCheckProgram *program;
  MsSpan file;
  MsSpan source;
  MsLintFindingList *findings;
} Scan;

static bool is_nullable(const Scan *scan, const MsTypeRef *ty) {
  return ty != NULL && ty->kind == MS_TYPE_NAMED && ty->args.len == 1 &&
         ms_span_is_text(ms_names_span(scan->program->names, ty->name), "Nullable");
}

/* The offset where ` = null` starts: the end of the type before the `=`. */
static size_t default_start(MsSpan source, size_t at) {
  size_t i = at;
  while (i > 0 && (source.ptr[i - 1] == ' ' || source.ptr[i - 1] == '\t')) {
    i--;
  }
  if (i == 0 || source.ptr[i - 1] != '=') {
    return at;
  }
  i--;
  while (i > 0 && (source.ptr[i - 1] == ' ' || source.ptr[i - 1] == '\t')) {
    i--;
  }
  return i;
}

static void check_params(const Scan *scan, const MsParams *params) {
  for (size_t i = 0; i < params->len; i++) {
    const MsParam *param = params->ptr[i];
    const MsExpr *def = param->def;
    if (def == NULL || param->implied_default || def->kind != MS_E_NAME || !is_nullable(scan, param->ty) ||
        !ms_span_is_text(ms_names_span(scan->program->names, def->u.sym), "null")) {
      continue;
    }
    const size_t start = default_start(scan->source, def->pos.offset);
    if (start == def->pos.offset) {
      continue;
    }
    MsLintFinding *found = ms_lint_add(scan->findings, "MSL144", scan->file, def->pos,
                                       ms_span_of_text("an optional parameter or field is null without a default"));
    found->has_fix = true;
    found->fix_pos = ms_lint_pos_at(scan->source, start);
    found->fix_end = ms_lint_pos_at(scan->source, def->end.offset);
    found->replacement = (MsSpan){0};
  }
}

static void check_methods(const Scan *scan, MsMethod *const *methods, size_t count) {
  for (size_t i = 0; i < count; i++) {
    check_params(scan, &methods[i]->func.params);
  }
}

void ms_lint_defaults(MsArena *arena, const MsCheckProgram *program, uint32_t module_index, MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  if (module->tree == NULL) {
    return;
  }
  const Scan scan = {arena, program, ms_names_span(program->names, module->file), module->source, findings};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    const MsDecl *decl = module->tree->decls[i];
    switch ((MsDeclKind)decl->kind) {
    case MS_D_FN: check_params(&scan, &decl->u.fn.params); break;
    case MS_D_TYPE: check_params(&scan, &decl->u.type.fields); break;
    case MS_D_IMPL: check_methods(&scan, decl->u.impl.methods.ptr, decl->u.impl.methods.len); break;
    case MS_D_INTERFACE: check_methods(&scan, decl->u.iface.methods.ptr, decl->u.iface.methods.len); break;
    case MS_D_ENUM:
      for (size_t c = 0; c < decl->u.enumeration.cases.len; c++) {
        check_params(&scan, &decl->u.enumeration.cases.ptr[c]->fields);
      }
      break;
    default: break;
    }
  }
}
