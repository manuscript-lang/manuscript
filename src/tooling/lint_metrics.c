/* Owns the size and complexity rules of lint.h, bounded by `[lint.limits]`: file lines (MSL137), function lines
 * (MSL138), parameters (MSL139), nesting depth (MSL140), cyclomatic complexity (MSL141), cognitive complexity
 * (MSL142) and project lines (MSL154). Lines are lines of code: not blank and not only a `//` comment. */
#include "base/message.h"
#include "compiler/syntax/walk.h"
#include "tooling/lint.h"

static size_t code_lines(MsSpan source) {
  size_t count = 0;
  size_t i = 0;
  while (i < source.len) {
    size_t end = i;
    while (end < source.len && source.ptr[end] != '\n') {
      end++;
    }
    size_t at = i;
    while (at < end && (source.ptr[at] == ' ' || source.ptr[at] == '\t' || source.ptr[at] == '\r')) {
      at++;
    }
    if (at < end && !(at + 1 < end && source.ptr[at] == '/' && source.ptr[at + 1] == '/')) {
      count++;
    }
    i = end + 1;
  }
  return count;
}

/* What one walk of a function body counts. */
typedef struct Measure {
  MsVisitor visitor;
  uint32_t depth, deepest, cyclomatic, cognitive;
  size_t last;       /* the furthest source offset of the body's code */
  bool else_if;      /* the next `if` continues an `else` */
  uint8_t *absorbed; /* by expression id: an `and` or `or` that continues the chain of its parent */
} Measure;

static void reach(Measure *m, size_t offset) {
  m->last = offset > m->last ? offset : m->last;
}

static void nest(Measure *m, MsStmts body) {
  m->depth++;
  m->deepest = m->depth > m->deepest ? m->depth : m->deepest;
  ms_walk_block(&m->visitor, body);
  m->depth--;
}

static bool is_lone_if(MsStmts body) {
  return body.len == 1 && body.ptr[0]->kind == MS_S_IF;
}

static void branch_if(Measure *m, const MsStmt *stmt) {
  const MsStmts other = stmt->u.branch.else_body;
  m->cyclomatic++;
  m->cognitive += m->else_if ? 1 : 1 + m->depth;
  m->else_if = false;
  if (stmt->u.branch.cond != NULL) {
    ms_walk_expr(&m->visitor, stmt->u.branch.cond);
  }
  nest(m, stmt->u.branch.body);
  if (is_lone_if(other)) {
    m->else_if = true;
    ms_walk_stmt(&m->visitor, other.ptr[0]);
  } else if (other.len > 0) {
    m->cognitive++;
    nest(m, other);
  }
}

static bool enter_stmt(void *context, const MsStmt *stmt) {
  Measure *m = context;
  reach(m, stmt->pos.offset);
  if (stmt->kind == MS_S_IF) {
    branch_if(m, stmt);
    return true;
  }
  if (stmt->kind != MS_S_WHILE && stmt->kind != MS_S_FOR) {
    return false;
  }
  m->cyclomatic++;
  m->cognitive += 1 + m->depth;
  const bool loop = stmt->kind == MS_S_WHILE;
  ms_walk_expr(&m->visitor, loop ? stmt->u.loop.cond : stmt->u.each.iter);
  nest(m, loop ? stmt->u.loop.body : stmt->u.each.body);
  return true;
}

static void logic(Measure *m, const MsExpr *e) {
  m->cyclomatic++;
  m->cognitive += m->absorbed[e->id] ? 0 : 1;
  const MsExpr *sides[2] = {e->u.bin.left, e->u.bin.right};
  for (size_t i = 0; i < 2; i++) {
    if (sides[i]->kind == MS_E_BINARY && sides[i]->op == e->op) {
      m->absorbed[sides[i]->id] = 1;
    }
  }
}

static bool enter_expr(void *context, const MsExpr *e) {
  Measure *m = context;
  reach(m, e->end.offset);
  if (e->kind == MS_E_BINARY && (e->op == MS_B_AND || e->op == MS_B_OR)) {
    logic(m, e);
  } else if (e->kind == MS_E_UNARY && e->op == MS_U_TRY) {
    m->cyclomatic++;
  } else if (e->kind == MS_E_MATCH) {
    const bool written = !(e->u.match.arms.len > 0 && e->u.match.arms.ptr[0]->from_if);
    m->cyclomatic += written ? e->u.match.arms.len : 1;
    m->cognitive += 1 + m->depth;
    m->depth++;
    m->deepest = m->depth > m->deepest ? m->depth : m->deepest;
  } else if (e->kind == MS_E_LAMBDA) {
    m->depth++;
    m->deepest = m->depth > m->deepest ? m->depth : m->deepest;
  }
  return false;
}

static void leave_expr(void *context, const MsExpr *e) {
  Measure *m = context;
  if (e->kind == MS_E_MATCH || e->kind == MS_E_LAMBDA) {
    m->depth--;
  }
}

typedef struct Scan {
  MsArena *arena;
  const MsCheckProgram *program;
  const MsModuleInfo *module;
  const MsLintConfig *config;
  MsSpan file;
  MsLintFindingList *findings;
  uint8_t *absorbed;
} Scan;

static void over(const Scan *scan, const char *code, MsPos pos, MsSpan name, const char *what, size_t value,
                 MsLintLimit limit) {
  const uint32_t bound = scan->config->limits[limit];
  if (bound == 0 || value <= bound) {
    return;
  }
  ms_lint_add(scan->findings, code, scan->file, pos,
              ms_message_format(scan->arena, "`%S`: %s %z, limit %u (lint.limits.%s in ms.toml)", name, what,
                                value, bound, MS_LINT_LIMITS[limit].name));
}

/* The offset where the function ends: past the rest of the line holding its last code, then past the closing braces,
 * blank lines and comment lines that follow. */
static size_t function_end(MsSpan source, size_t last) {
  size_t end = last;
  while (end < source.len && source.ptr[end] != '\n') {
    end++;
  }
  size_t at = end;
  while (at < source.len) {
    size_t next = at + 1;
    while (next < source.len && (source.ptr[next] == ' ' || source.ptr[next] == '\t' || source.ptr[next] == '\r')) {
      next++;
    }
    if (next < source.len && source.ptr[next] == '}') {
      end = next + 1;
      at = end;
      while (at < source.len && source.ptr[at] != '\n') {
        at++;
      }
      continue;
    }
    if (next < source.len && (source.ptr[next] == '\n' || (next + 1 < source.len && source.ptr[next] == '/' && source.ptr[next + 1] == '/'))) {
      while (next < source.len && source.ptr[next] != '\n') {
        next++;
      }
      at = next;
      continue;
    }
    break;
  }
  return end;
}

static void check_function(const Scan *scan, MsPos pos, const MsFunc *func) {
  if (!ms_func_has_body(func)) {
    return;
  }
  Measure m = {.cyclomatic = 1, .absorbed = scan->absorbed};
  m.visitor = (MsVisitor){.ctx = &m, .enter_stmt = enter_stmt, .enter_expr = enter_expr, .leave_expr = leave_expr};
  m.last = pos.offset;
  ms_walk_callable(&m.visitor, func->params, func->body);
  const MsSpan name = ms_names_span(scan->program->names, func->name);
  const MsSpan source = scan->module->source;
  over(scan, "MSL138", pos, name, "lines of code", code_lines(ms_span_of(source.ptr + pos.offset, function_end(source, m.last) - pos.offset)),
       MS_LIMIT_FUNCTION_LINES);
  over(scan, "MSL139", pos, name, "parameters", func->params.len, MS_LIMIT_PARAMETERS);
  over(scan, "MSL140", pos, name, "nesting depth", m.deepest, MS_LIMIT_NESTING_DEPTH);
  over(scan, "MSL141", pos, name, "cyclomatic complexity", m.cyclomatic, MS_LIMIT_CYCLOMATIC);
  over(scan, "MSL142", pos, name, "cognitive complexity", m.cognitive, MS_LIMIT_COGNITIVE);
}

static void check_methods(const Scan *scan, MsMethod *const *methods, uint32_t count) {
  for (uint32_t i = 0; i < count; i++) {
    check_function(scan, methods[i]->pos, &methods[i]->func);
  }
}

void ms_lint_metrics(MsArena *arena, const MsCheckProgram *program, uint32_t module_index, const MsLintConfig *config,
                     MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  if (module->tree == NULL) {
    return;
  }
  const MsSpan file = ms_names_span(program->names, module->file);
  const size_t lines = code_lines(module->source);
  if (config->limits[MS_LIMIT_FILE_LINES] != 0 && lines > config->limits[MS_LIMIT_FILE_LINES]) {
    ms_lint_add(findings, "MSL137", file, (MsPos){.offset = 0, .line = 1, .column = 1},
                ms_message_format(arena, "this file has %z lines of code; the limit is %u (lint.limits.file_lines in ms.toml)",
                                  lines, config->limits[MS_LIMIT_FILE_LINES]));
  }
  const Scan scan = {arena, program, module, config, file, findings,
                     MS_ARENA_NEW_ARRAY(arena, uint8_t, module->tree->node_count + 1)};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    const MsDecl *decl = module->tree->decls[i];
    if (decl->kind == MS_D_FN) {
      check_function(&scan, decl->pos, &decl->u.fn);
    } else if (decl->kind == MS_D_IMPL) {
      check_methods(&scan, decl->u.impl.methods.ptr, decl->u.impl.methods.len);
    } else if (decl->kind == MS_D_INTERFACE) {
      check_methods(&scan, decl->u.iface.methods.ptr, decl->u.iface.methods.len);
    }
  }
}

void ms_lint_project_size(MsArena *arena, const MsCheckProgram *program, const MsLintConfig *config,
                          MsLintFindingList *findings) {
  size_t total = 0;
  MsSpan first = {0};
  for (uint32_t i = 0; i < program->user_modules; i++) {
    const MsSpan file = ms_names_span(program->names, program->modules.ptr[i].file);
    if (file.len == 0 || file.ptr[0] == '@') {
      continue;
    }
    total += code_lines(program->modules.ptr[i].source);
    first = first.len == 0 || ms_span_compare(file, first) < 0 ? file : first;
  }
  const uint32_t bound = config->limits[MS_LIMIT_PROJECT_LINES];
  if (bound != 0 && total > bound) {
    ms_lint_add(findings, "MSL154", first, (MsPos){.offset = 0, .line = 1, .column = 1},
                ms_message_format(arena, "the project has %z lines of code; the limit is %u (lint.limits.project_lines in ms.toml)",
                                  total, bound));
  }
}
