/* compiler/check/names.c: near-miss suggestions, name resolution over function bodies, and unknown-name hints. */
#include "abi/prelude.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/scope_walk.h"

#include "base/chars.h"
#include "base/sort.h"

/* ---- near-miss suggestions ---- */

/* Levenshtein distance of the two spans compared case-insensitively; names longer than 64 bytes are far. */
static size_t edit_distance(MsSpan a, MsSpan b) {
  enum { MAX = 64 };
  if (a.len > MAX || b.len > MAX) {
    return MAX;
  }
  size_t previous[MAX + 1];
  size_t current[MAX + 1];
  for (size_t j = 0; j <= b.len; j++) {
    previous[j] = j;
  }
  for (size_t i = 1; i <= a.len; i++) {
    current[0] = i;
    for (size_t j = 1; j <= b.len; j++) {
      const size_t cost = ms_ascii_to_lower(a.ptr[i - 1]) != ms_ascii_to_lower(b.ptr[j - 1]);
      size_t best = previous[j] + 1;
      best = current[j - 1] + 1 < best ? current[j - 1] + 1 : best;
      best = previous[j - 1] + cost < best ? previous[j - 1] + cost : best;
      current[j] = best;
    }
    for (size_t j = 0; j <= b.len; j++) {
      previous[j] = current[j];
    }
  }
  return previous[b.len];
}

/* Whether one span, lower-cased, starts with the other. */
static bool related(MsSpan a, MsSpan b) {
  const size_t common = a.len < b.len ? a.len : b.len;
  for (size_t index = 0; index < common; index++) {
    if (ms_ascii_to_lower(a.ptr[index]) != ms_ascii_to_lower(b.ptr[index])) {
      return false;
    }
  }
  return true;
}

bool ms_suggest_closest(MsSpan name, const MsSpanList *candidates, MsSpan *best) {
  if (name.len < 3) {
    return false;
  }
  const size_t limit = (name.len + 1) / 3 < 3 ? (name.len + 1) / 3 : 3;
  const size_t prefix_limit = (name.len + 2) / 3 < 3 ? (name.len + 2) / 3 : 3;
  bool found = false;
  size_t best_distance = 0;
  bool best_unrelated = false;
  for (size_t index = 0; index < candidates->len; index++) {
    const MsSpan candidate = candidates->ptr[index];
    if (ms_span_equal(candidate, name)) {
      continue;
    }
    const size_t distance = edit_distance(name, candidate);
    const bool unrelated = !related(name, candidate);
    if (distance > (unrelated ? limit : prefix_limit)) {
      continue;
    }
    const bool smaller = distance < best_distance || (distance == best_distance && !unrelated && best_unrelated);
    const bool equal = distance == best_distance && unrelated == best_unrelated;
    if (!found || smaller || (equal && ms_span_compare(candidate, *best) < 0)) {
      *best = candidate;
      found = true;
      best_distance = distance;
      best_unrelated = unrelated;
    }
  }
  return found;
}

bool ms_suggest_did_you_mean(MsStrBuild *out, MsSpan name, const MsSpanList *candidates) {
  MsSpan best = {0};
  if (!ms_suggest_closest(name, candidates, &best)) {
    return false;
  }
  ms_strbuild_append_text(out, "; did you mean '");
  ms_strbuild_append(out, best);
  ms_strbuild_append_text(out, "'?");
  return true;
}

void ms_suggest_list(MsStrBuild *out, const MsSpanList *names, size_t limit) {
  MsSpanList sorted = {0};
  for (size_t index = 0; index < names->len; index++) {
    if (names->ptr[index].len != 0) {
      ms_span_list_push(&sorted, names->ptr[index]);
    }
  }
  ms_sort((uint8_t *)(void *)sorted.ptr, sorted.len, sizeof(MsSpan), ms_sort_compare_spans, NULL);
  size_t written = 0;
  bool more = false;
  for (size_t index = 0; index < sorted.len; index++) {
    if (index != 0 && ms_span_equal(sorted.ptr[index], sorted.ptr[index - 1])) {
      continue;
    }
    if (written == limit) {
      more = true;
      break;
    }
    if (written != 0) {
      ms_strbuild_append_text(out, ", ");
    }
    ms_strbuild_append(out, sorted.ptr[index]);
    written++;
  }
  if (more) {
    ms_strbuild_append_text(out, ", ...");
  }
  ms_span_list_free(&sorted);
}

/* ---- unknown-name habit hints ---- */

typedef struct Habit {
  const char *names[10]; /* NULL-terminated */
  const char *text;      /* the hint; "{}" stands for the name */
  const char *edit;      /* the spelling to replace the name with, or NULL */
} Habit;

static const Habit HABITS[] = {
    {{"range"},
     "there is no range function: write start..end for the integers from start up to but excluding end, or "
     "range_by from \"@std/collections/collections.ms\" for a stepped list",
     NULL},
    {{"nil", "none", "None", "undefined"},
     "Manuscript writes absence as null: a nullable `T?` is a `T` or null, and a present value is just the value, "
     "which converts where a nullable is expected",
     "null"},
    {{"Some"},
     "there is no Some: a plain value converts where a nullable is expected, so pass it directly", NULL},
    {{"Ok"}, "write the lowercase ok(value) for a successful Result", "ok"},
    {{"Err", "err", "Error"},
     "write error(cause) for a failed Result, where cause has the Result's error type", "error"},
    {{"True"}, "booleans are lowercase: write true and false", "true"},
    {{"False"}, "booleans are lowercase: write true and false", "false"},
    {{"len"},
     "there is no {}() function: call the length member, e.g. xs.length() (String length is bytes; "
     "scalar_length counts scalars)",
     NULL},
    {{"str", "toString", "repr", "sprintf"},
     "to make text, interpolate: f\"{value}\", or call value.to_string()", NULL},
    {{"int", "parseInt", "atoi", "Number", "parse_int"},
     "parse text with text.parse_int(), which returns Int?; Float has truncate_to_int()", NULL},
    {{"float", "parseFloat", "parse_float"},
     "parse text with parse_float (import parse_float from \"@std/math/math.ms\"), which returns a Result; an "
     "Int converts with value.to_float()",
     NULL},
    {{"Object", "Array", "dict", "list"},
     "use the prelude List[T] and Map[K, V] types without imports; read a Map with m.keys(), m.values() or "
     "m.entries()",
     NULL},
    {{"Math", "math"},
     "the math functions (floor, sqrt, pow, ...) are in \"@std/math/math.ms\": import floor from "
     "\"@std/math/math.ms\"",
     NULL},
    {{"console", "System", "fmt", "os", "println", "printf", "puts", "echo"},
     "there is no {}: use print(value), which writes any value and a newline; for write errors or bytes "
     "import stdout from \"@std/io/io.ms\" and call stdout().write(\"text\\n\")",
     NULL},
    {{"spawn", "Promise", "Future", "Thread", "thread", "setTimeout", "setInterval"},
     "there is no free {}: start concurrent work with promise(() => ...) from "
     "\"@std/concurrency/promise.ms\" and call wait() on the returned Promise",
     NULL},
    {{"filesystem", "network", "commands", "control", "system", "clock", "wall_clock", "entropy", "terminal",
      "files"},
     "host handle getters were removed: import the operation itself, e.g. read_file from \"@std/os/fs.ms\", "
     "connect from \"@std/net/net.ms\", run from \"@std/os/process.ms\", now from \"@std/time.ms\"",
     NULL},
};

static void append_template(MsStrBuild *out, const char *text, MsSpan name) {
  for (const char *at = text; *at != '\0'; at++) {
    if (at[0] == '{' && at[1] == '}') {
      ms_strbuild_append(out, name);
      at++;
    } else {
      ms_strbuild_append_byte(out, (uint8_t)*at);
    }
  }
}

static bool has_name(const Habit *habit, MsSpan name) {
  for (size_t index = 0; index < MS_COUNT_OF(habit->names) && habit->names[index] != NULL; index++) {
    if (ms_span_is_text(name, habit->names[index])) {
      return true;
    }
  }
  return false;
}

static bool name_habit(MsSpan name, MsStrBuild *hint, const char **edit) {
  for (size_t index = 0; index < MS_COUNT_OF(HABITS); index++) {
    if (has_name(&HABITS[index], name)) {
      append_template(hint, HABITS[index].text, name);
      *edit = HABITS[index].edit;
      return true;
    }
  }
  return false;
}

/* ---- unknown-name diagnostic and hints ---- */

typedef struct Hint {
  MsStrBuild text;      /* after the "unknown binding NAME" part, starting with "; " */
  const char *edit;     /* the spelling replacing the name, or NULL */
  MsStrBuild near_edit; /* the replacement of a "did you mean" hint */
  bool near;
  bool import;
  MsStrBuild statement; /* "import NAME from \"MODULE\"" for an import hint */
} Hint;

/* The two hints about `this`/`pass`, which no other lookup precedes. */
static bool keyword_hint(MsSpan name, bool has_self, Hint *hint) {
  if (ms_span_is_text(name, "this")) {
    ms_strbuild_append_text(&hint->text, has_self ? "; the receiver in a method is 'self'; write self instead of this"
                                                  : "; there is no 'this'; inside a method the receiver is 'self'");
    hint->edit = has_self ? "self" : NULL;
    return true;
  }
  if (ms_span_is_text(name, "pass")) {
    ms_strbuild_append_text(&hint->text, "; 'pass' is not a keyword, so write 'void' for an empty block or match arm");
    return true;
  }
  return false;
}

/* Whether the type `impl` extends declares a field `name`. */
static bool receiver_has_field(const MsCheckProgram *program, uint32_t module, const MsScopeSite *site,
                               MsName name) {
  if (site->impl == NULL || site->impl->u.impl.receiver == NULL) {
    return false;
  }
  const MsSymbolId *id = ms_scope_get(&program->modules.ptr[module].scope, site->impl->u.impl.receiver->name);
  if (id == NULL || program->symbols.ptr[*id].decl == NULL || program->symbols.ptr[*id].decl->kind != MS_D_TYPE) {
    return false;
  }
  const MsParams fields = program->symbols.ptr[*id].decl->u.type.fields;
  for (uint32_t index = 0; index < fields.len; index++) {
    if (fields.ptr[index]->name == name) {
      return true;
    }
  }
  return false;
}

static void collect_value_names(const MsCheckProgram *program, uint32_t module, const MsBindingList *scope,
                                MsSpanList *names) {
  for (size_t index = 0; index < scope->len; index++) {
    ms_span_list_push(names, ms_names_span(program->names, scope->ptr[index].name));
  }
  const MsModuleInfo *info = &program->modules.ptr[module];
  size_t cursor = 0;
  MsName key = 0;
  MsSymbolId *id = NULL;
  while (ms_scope_next(&info->scope, &cursor, &key, &id)) {
    if (program->symbols.ptr[*id].kind == MS_SYMBOL_FN) {
      ms_span_list_push(names, ms_names_span(program->names, key));
    }
  }
  cursor = 0;
  while (ms_scope_next(&info->imports, &cursor, &key, &id)) {
    if (*id != 0 && program->symbols.ptr[*id].kind == MS_SYMBOL_FN) {
      ms_span_list_push(names, ms_names_span(program->names, key));
    }
  }
  ms_span_list_push(names, ms_span_of_text("print"));
  ms_span_list_push(names, ms_span_of_text("ok_or"));
}

static void free_hint(Hint *hint) {
  ms_strbuild_free(&hint->text);
  ms_strbuild_free(&hint->near_edit);
  ms_strbuild_free(&hint->statement);
}

/* Fills the hint after the habits and keywords: receiver field, standard import, near spelling, advice. */
static void lookup_hint(MsCheckProgram *program, uint32_t module, MsName name, const MsBindingList *scope,
                        const MsScopeSite *site, Hint *hint) {
  const MsSpan text = ms_names_span(program->names, name);
  if (ms_scope_lookup(scope, ms_names_intern(program->names, ms_span_of_text("self"))) != NULL &&
      receiver_has_field(program, module, site, name)) {
    ms_strbuild_printf(&hint->text, "; %.*s is a field of this method's receiver, so write self.%.*s",
                       (int)text.len, (const char *)text.ptr, (int)text.len, (const char *)text.ptr);
    ms_strbuild_append_text(&hint->near_edit, "self.");
    ms_strbuild_append(&hint->near_edit, text);
    hint->near = true;
    return;
  }
  MsStrBuild module_path = ms_strbuild_new();
  if (ms_std_exporter(program, text, false, &module_path)) {
    ms_check_appendf(program, &hint->text, "; add: import %S from \"%S\"", text, ms_strbuild_span(&module_path));
    hint->import = true;
    ms_check_appendf(program, &hint->statement, "import %S from \"%S\"\n", text, ms_strbuild_span(&module_path));
    ms_strbuild_free(&module_path);
    return;
  }
  ms_strbuild_free(&module_path);
  MsSpanList candidates = {0};
  collect_value_names(program, module, scope, &candidates);
  MsSpan near_name = {0};
  if (ms_suggest_closest(text, &candidates, &near_name)) {
    ms_check_appendf(program, &hint->text, "; did you mean '%S'?", near_name);
    ms_strbuild_append(&hint->near_edit, near_name);
    hint->near = true;
  } else {
    ms_check_appendf(program, &hint->text,
                     "; declare it with '%S := ...' before use, define 'fn %S(...) T { ... }', or import it from a module",
                     text, text);
  }
  ms_span_list_free(&candidates);
}

static void attach_edit(MsCheckProgram *program, MsPos pos, MsSpan name, const Hint *hint) {
  const MsPos end = {.offset = pos.offset + (uint32_t)name.len, .line = pos.line, .column = pos.column + (uint32_t)name.len};
  if (hint->edit != NULL) {
    ms_check_attach_fix(program, pos, end, ms_string_from_span(ms_span_of_text(hint->edit)));
  } else if (hint->near) {
    ms_check_attach_fix(program, pos, end, ms_string_from_span(ms_strbuild_span(&hint->near_edit)));
  } else if (hint->import) {
    const MsPos start = {.offset = 0, .line = 1, .column = 1};
    ms_check_attach_fix(program, start, start, ms_string_from_span(ms_strbuild_span(&hint->statement)));
  }
}

static void unknown_name_report(MsCheckProgram *program, uint32_t module, MsPos pos, MsName name,
                                const MsBindingList *scope, const MsScopeSite *site) {
  const MsSpan text = ms_names_span(program->names, name);
  if (ms_check_imported_from_missing(program, module, name)) return;
  Hint hint = {.text = ms_strbuild_new(), .near_edit = ms_strbuild_new(), .statement = ms_strbuild_new()};
  const bool has_self =
      ms_scope_lookup(scope, ms_names_intern(program->names, ms_span_of_text("self"))) != NULL;
  MsStrBuild habit = ms_strbuild_new();
  if (keyword_hint(text, has_self, &hint)) {
    /* nothing more */
  } else if (name_habit(text, &habit, &hint.edit)) {
    ms_check_appendf(program, &hint.text, "; %S", ms_strbuild_span(&habit));
  } else {
    lookup_hint(program, module, name, scope, site, &hint);
  }
  ms_strbuild_free(&habit);
  ms_check_reportf(program, module, pos, MS_CHECK_RESOLUTION,
                   "unknown binding %S%S", text, ms_strbuild_span(&hint.text));
  attach_edit(program, pos, text, &hint);
  free_hint(&hint);
}

/* ---- body name resolution pass ---- */

typedef struct Names {
  MsCheckProgram *program;
  uint32_t module;
  const MsExpr *unknown; /* the last name read that was reported unknown */
} Names;

static bool always_known(MsSpan text) {
  static const char *const SPECIAL[] = {"..", "_", "self", "fixture", "print", "ok_or", "__LINE__", "__FILE__"};
  for (size_t index = 0; index < MS_COUNT_OF(SPECIAL); index++) {
    if (ms_span_is_text(text, SPECIAL[index])) {
      return true;
    }
  }
  return ms_is_prelude_type(text);
}

/* Whether any enum of any loaded module has a case called `name` (a case is written without its type). */
bool ms_check_is_case_name(const MsCheckProgram *program, MsName name) {
  for (size_t module = 0; module < program->modules.len; module++) {
    const MsModule *tree = program->modules.ptr[module].tree;
    for (uint32_t index = 0; index < tree->ndecls; index++) {
      const MsDecl *decl = tree->decls[index];
      if (decl->kind != MS_D_ENUM) {
        continue;
      }
      for (uint32_t at = 0; at < decl->u.enumeration.cases.len; at++) {
        if (decl->u.enumeration.cases.ptr[at]->name == name) {
          return true;
        }
      }
    }
  }
  return false;
}

static bool is_declared(const Names *pass, MsName name) {
  const MsModuleInfo *info = &pass->program->modules.ptr[pass->module];
  const MsSymbolId *imported = ms_scope_get(&info->imports, name);
  return ms_scope_has(&info->scope, name) || (imported != NULL && *imported != 0); /* a name whose import failed is unknown */
}

static void read_name(void *context, const MsExpr *expr, const MsBindingList *scope, const MsScopeSite *site) {
  const Names *pass = context;
  if (site->in_constant_call || site->type_reading) {
    return;
  }
  const MsName name = expr->u.sym;
  const MsSpan text = ms_names_span(pass->program->names, name);
  if (ms_scope_lookup(scope, name) != NULL || is_declared(pass, name) || always_known(text) || ms_builtin_primitive(text) != MS_BUILTIN_NONE ||
      ms_check_is_case_name(pass->program, name) || (site->impl != NULL && ms_span_is_text(text, "Self"))) {
    return;
  }
  /* A compound assignment's target is read again in its desugared value; the name is reported once. */
  const MsCheckDiagList *lists[2] = {&pass->program->diagnostics, &pass->program->deferred};
  for (size_t at = 0; at < 2; at++) {
    for (size_t index = 0; index < lists[at]->len; index++) {
      const MsCheckDiag *diag = &lists[at]->ptr[index];
      if (diag->module == pass->module && diag->pos.offset == expr->pos.offset && diag->phase == MS_CHECK_RESOLUTION) {
        ((Names *)context)->unknown = expr;
        return;
      }
    }
  }
  unknown_name_report(pass->program, pass->module, expr->pos, name, scope, site);
  ((Names *)context)->unknown = expr;
}

/* An assignment to a plain name that nothing declares: the same report as reading it. */
static void assign_name(void *context, const MsStmt *stmt, const MsBindingList *scope, const MsScopeSite *site) {
  const Names *pass = context;
  const MsName name = stmt->u.assign.name;
  if (site->in_constant_call || ms_scope_lookup(scope, name) != NULL || is_declared(pass, name)) {
    return;
  }
  unknown_name_report(pass->program, pass->module, stmt->pos, name, scope, site);
}

static bool was_reported(void *context, const MsExpr *expr) {
  return ((const Names *)context)->unknown == expr;
}

/* A parameter whose written type already failed to resolve: a diagnostic sits at the type. */
static bool has_broken_type(void *context, const MsParam *param) {
  const Names *pass = context;
  if (param->ty == NULL) {
    return false;
  }
  for (size_t index = 0; index < pass->program->diagnostics.len; index++) {
    const MsCheckDiag *diag = &pass->program->diagnostics.ptr[index];
    if (diag->module == pass->module && diag->phase == MS_CHECK_RESOLUTION &&
        diag->pos.offset == param->ty->pos.offset) {
      return true;
    }
  }
  return false;
}

void ms_check_names(MsCheckProgram *program, uint32_t module) {
  Names pass = {.program = program, .module = module};
  const MsScopeVisitor visitor = {.context = &pass, .name = read_name, .assign = assign_name, .invalid_param = has_broken_type, .unknown = was_reported};
  ms_scope_walk_module(program->modules.ptr[module].tree, &visitor, program->names);
}
