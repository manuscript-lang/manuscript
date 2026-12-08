/* compiler/check/types.c: type interning, built-in lookups, display/substitution, and nominal definitions. */
#include "compiler/check/types.h"
#include "compiler/check/check_internal.h"

#include "base/alloc.h"
#include "base/fatal.h"

/* ---- types and interning ---- */

const char *ms_ty_kind_name(MsTyKind kind) {
  switch (kind) {
  case MS_TY_PRIMITIVE:
    return "primitive";
  case MS_TY_INVALID:
    return "invalid";
  case MS_TY_VARIABLE:
    return "variable";
  case MS_TY_TYPE:
    return "type";
  case MS_TY_ALTERNATIVE:
    return "alternative";
  case MS_TY_CONTRACT:
    return "contract";
  case MS_TY_FUNCTION:
    return "function";
  case MS_TY_NATIVE:
    return "native";
  }
  return "invalid";
}

void ms_tys_init(MsTyTable *table) {
  *table = (MsTyTable){0};
  ms_names_init(&table->keys);
  ms_ty_row_list_push(&table->rows, (MsTyRow){.kind = MS_TY_INVALID, .open = false, .has_invalid = true});
  ms_ty_variable_list_push(&table->variables, (MsTyVariable){0});
}

void ms_tys_free(MsTyTable *table) {
  for (size_t index = 0; index < table->variables.len; index++) {
    ms_ty_list_free(&table->variables.ptr[index].bounds);
  }
  ms_names_free(&table->keys);
  ms_ty_row_list_free(&table->rows);
  ms_ty_list_free(&table->args_pool);
  ms_ty_param_list_free(&table->params_pool);
  ms_ty_variable_list_free(&table->variables);
  ms_word_list_free(&table->key_words);
  ms_ty_list_free(&table->scratch);
  ms_ty_param_list_free(&table->param_scratch);
}

/* Packs the identity of `desc` into table->key_words: id, kind, counts, parameters, result, arguments. */
static MsSpan pack_key(MsTyTable *table, const MsTyDesc *desc) {
  MsWordList *words = &table->key_words;
  ms_word_list_clear(words);
  ms_word_list_push(words, desc->id);
  ms_word_list_push(words, (uint32_t)desc->kind);
  ms_word_list_push(words, desc->param_count);
  ms_word_list_push(words, desc->arg_count);
  for (uint32_t index = 0; index < desc->param_count; index++) {
    ms_word_list_push(words, desc->params[index].ty);
    ms_word_list_push(words, (uint32_t)desc->params[index].flags);
  }
  ms_word_list_push(words, desc->result);
  ms_word_list_push(words, (uint32_t)desc->result_ref);
  for (uint32_t index = 0; index < desc->arg_count; index++) {
    ms_word_list_push(words, desc->args[index]);
  }
  return ms_span_of((const uint8_t *)words->ptr, words->len * sizeof(uint32_t));
}

static void scan_desc_flags(const MsTyTable *table, const MsTyDesc *desc, bool *open_out, bool *invalid_out) {
  bool open = desc->kind == MS_TY_VARIABLE || ms_ty_row(table, desc->result)->open;
  bool invalid = desc->kind == MS_TY_INVALID ||
                 (desc->kind == MS_TY_FUNCTION && ms_ty_row(table, desc->result)->has_invalid);
  for (uint32_t index = 0; index < desc->arg_count; index++) {
    const MsTyRow *r = ms_ty_row(table, desc->args[index]);
    open = open || r->open;
    invalid = invalid || r->has_invalid;
  }
  for (uint32_t index = 0; index < desc->param_count; index++) {
    const MsTyRow *r = ms_ty_row(table, desc->params[index].ty);
    open = open || r->open;
    invalid = invalid || r->has_invalid;
  }
  *open_out = open;
  *invalid_out = invalid;
}

static void add_row(MsTyTable *table, const MsTyDesc *desc) {
  bool open = false, has_invalid = false;
  scan_desc_flags(table, desc, &open, &has_invalid);
  MsTyRow row = {.name = desc->name, .id = desc->id, .kind = (uint8_t)desc->kind,
                 .builtin = (uint8_t)desc->builtin, .open = open, .has_invalid = has_invalid,
                 .result_ref = desc->result_ref, .def = desc->def, .result = desc->result,
                 .arg_count = desc->arg_count, .param_count = desc->param_count};
  row.args_at = (uint32_t)table->args_pool.len;
  row.params_at = (uint32_t)table->params_pool.len;
  for (uint32_t index = 0; index < desc->arg_count; index++) {
    ms_ty_list_push(&table->args_pool, desc->args[index]);
  }
  for (uint32_t index = 0; index < desc->param_count; index++) {
    ms_ty_param_list_push(&table->params_pool, desc->params[index]);
  }
  ms_ty_row_list_push(&table->rows, row);
}

MsTy ms_ty_intern(MsTyTable *table, const MsTyDesc *desc) {
  /* `T??` is `T?`: a nullable of a nullable is the same type. */
  if (desc->builtin == MS_BUILTIN_Nullable && desc->arg_count == 1 &&
      ms_ty_row(table, desc->args[0])->builtin == (uint8_t)MS_BUILTIN_Nullable) {
    return desc->args[0];
  }
  const MsName row = ms_names_intern(&table->keys, pack_key(table, desc));
  if (row == table->rows.len) {
    add_row(table, desc);
  }
  return row;
}

MsTy ms_ty_function(MsTyTable *table, MsNames *names, const MsTyParam *params, uint32_t param_count,
                    MsTy result, bool result_ref) {
  const MsName fn = ms_names_intern(names, ms_span_of_text("fn"));
  const MsTyDesc desc = {.name = fn, .id = fn, .kind = MS_TY_FUNCTION, .params = params,
                         .param_count = param_count, .result = result, .result_ref = result_ref};
  return ms_ty_intern(table, &desc);
}

MsTy ms_ty_shape(MsTyTable *table, MsTy ty) {
  const MsTyRow *row = ms_ty_row(table, ty);
  bool lifted = false;
  for (uint32_t index = 0; index < row->param_count; index++) {
    lifted = lifted || (table->params_pool.ptr[row->params_at + index].flags & MS_PARAM_LIFTED) != 0;
  }
  if (!lifted) {
    return ty;
  }
  const size_t mark = table->param_scratch.len;
  for (uint32_t index = 0; index < row->param_count; index++) {
    MsTyParam param = table->params_pool.ptr[row->params_at + index];
    param.flags = (uint8_t)(param.flags & ~MS_PARAM_LIFTED);
    ms_ty_param_list_push(&table->param_scratch, param);
  }
  row = ms_ty_row(table, ty);
  const MsTyDesc desc = {.name = row->name, .id = row->id, .kind = (MsTyKind)row->kind,
                         .builtin = (MsBuiltin)row->builtin, .def = row->def,
                         .args = table->args_pool.ptr + row->args_at, .arg_count = row->arg_count,
                         .params = table->param_scratch.ptr + mark, .param_count = row->param_count,
                         .result = row->result, .result_ref = row->result_ref};
  const MsTy shaped = ms_ty_intern(table, &desc);
  ms_ty_param_list_truncate(&table->param_scratch, mark);
  return shaped;
}

MsTy ms_ty_variable_new(MsTyTable *table, MsName name, MsName id) {
  const uint32_t slot = (uint32_t)table->variables.len;
  const MsTyDesc desc = {.name = name, .id = id, .kind = MS_TY_VARIABLE, .def = slot};
  const size_t before = table->rows.len;
  const MsTy ty = ms_ty_intern(table, &desc);
  if (ty == before) {
    ms_ty_variable_list_push(&table->variables, (MsTyVariable){0});
  }
  return ty;
}

MsTyVariable *ms_ty_variable(MsTyTable *table, MsTy ty) {
  const MsTyRow *row = ms_ty_row(table, ty);
  return row->kind == MS_TY_VARIABLE ? &table->variables.ptr[row->def] : NULL;
}

/* ---- definitions ---- */

void ms_defs_init(MsDefs *defs) {
  *defs = (MsDefs){.arena = ms_arena_new()};
  defs->capacity = 16;
  defs->by_index = ms_alloc_zeroed(defs->capacity * sizeof(MsDef *));
  defs->count = 1;
}

void ms_defs_free(MsDefs *defs) {
  for (size_t index = 1; index < defs->count; index++) {
    MsDef *def = defs->by_index[index];
    ms_ty_list_free(&def->variables);
    ms_ty_param_list_free(&def->fields);
    for (size_t at = 0; at < def->cases.len; at++) {
      ms_ty_param_list_free(&def->cases.ptr[at].fields);
    }
    ms_ty_case_list_free(&def->cases);
    for (size_t at = 0; at < def->operations.len; at++) {
      ms_ty_list_free(&def->operations.ptr[at].variables);
    }
    ms_operation_list_free(&def->operations);
  }
  ms_free(defs->by_index);
  ms_arena_free(&defs->arena);
  *defs = (MsDefs){0};
}

uint32_t ms_defs_add(MsDefs *defs, MsTyKind kind, uint32_t symbol) {
  if (defs->count == defs->capacity) {
    size_t bytes = 0;
    if (!ms_size_mul(defs->capacity * 2, sizeof(MsDef *), &bytes)) {
      ms_fatal(MS_FATAL_OVERFLOW, "too many definitions");
    }
    defs->by_index = ms_realloc(defs->by_index, bytes);
    defs->capacity *= 2;
  }
  MsDef *def = MS_ARENA_NEW(&defs->arena, MsDef);
  def->kind = kind;
  def->symbol = symbol;
  defs->by_index[defs->count] = def;
  return (uint32_t)defs->count++;
}

MsDef *ms_defs_get(const MsDefs *defs, uint32_t index) {
  if (index == 0 || index >= defs->count) {
    ms_fatal(MS_FATAL_OUT_OF_RANGE, "definition index out of range");
  }
  return defs->by_index[index];
}

bool ms_def_find_case(const MsDef *def, MsName name, size_t *index) {
  for (size_t at = 0; at < def->cases.len; at++) {
    if (def->cases.ptr[at].name == name) {
      *index = at;
      return true;
    }
  }
  return false;
}

/* ---- built-ins ---- */

typedef enum Origin { ORIGIN_STD, ORIGIN_MARKER, ORIGIN_PRIMITIVE, ORIGIN_SOURCE } Origin;

typedef struct BuiltinInfo {
  Origin origin;
  const char *module;
  const char *text;
} BuiltinInfo;

static const BuiltinInfo INFO[MS_BUILTIN_COUNT] = {
#define MS_BUILTIN(id, origin, module, text) [MS_BUILTIN_##id] = {ORIGIN_##origin, module, text},
#include "compiler/check/builtins.def"
#undef MS_BUILTIN
};

const char *ms_builtin_name(MsBuiltin builtin) {
  return builtin == MS_BUILTIN_NONE || builtin >= MS_BUILTIN_COUNT ? "" : INFO[builtin].text;
}

static MsBuiltin builtin_find(Origin origin, MsSpan text) {
  for (size_t index = 1; index < MS_BUILTIN_COUNT; index++) {
    const BuiltinInfo *info = &INFO[index];
    if (info->origin == origin && ms_span_is_text(text, info->text)) {
      return (MsBuiltin)index;
    }
  }
  return MS_BUILTIN_NONE;
}

MsBuiltin ms_builtin_primitive(MsSpan name) {
  return builtin_find(ORIGIN_PRIMITIVE, name);
}

MsBuiltin ms_builtin_from_id(MsSpan id) {
  MsSpan name = {0};
  if (!ms_span_starts_with_text(id, "@std/") || !ms_span_slice(id, 5, id.len, &name)) {
    return MS_BUILTIN_NONE;
  }
  return builtin_find(ORIGIN_STD, name);
}

MsBuiltin ms_builtin_source(MsSpan module, MsSpan name) {
  for (size_t index = 1; index < MS_BUILTIN_COUNT; index++) {
    const BuiltinInfo *info = &INFO[index];
    if (info->origin == ORIGIN_SOURCE && ms_span_is_text(name, info->text) &&
        ms_span_is_text(module, info->module)) {
      return (MsBuiltin)index;
    }
  }
  return MS_BUILTIN_NONE;
}

bool ms_builtin_is_int(MsBuiltin builtin) {
  return builtin >= MS_BUILTIN_Int && builtin <= MS_BUILTIN_UInt64;
}

bool ms_builtin_is_float(MsBuiltin builtin) {
  return builtin >= MS_BUILTIN_Float && builtin <= MS_BUILTIN_Float64;
}

/* ---- type display & substitution ---- */

enum { SHOW_NODE_BUDGET = 64 };

/* The node budget of one rendering. */
typedef struct Show {
  int budget;
  bool sugar; /* write `Result[T, Error]` as `T!` */
} Show;

static void show_node(MsStrBuild *out, const MsNames *names, const MsTyTable *table, MsTy ty, Show *show);

static void show_function(MsStrBuild *out, const MsNames *names, const MsTyTable *table, MsTy ty,
                          Show *show) {
  ms_strbuild_append_text(out, "fn(");
  const MsTyParam *params = ms_ty_params(table, ty);
  for (size_t index = 0; index < ms_ty_param_count(table, ty); index++) {
    if (index > 0) {
      ms_strbuild_append_text(out, ", ");
    }
    ms_strbuild_append_text(out, (params[index].flags & MS_PARAM_HOLD) != 0 ? "hold " : "");
    ms_strbuild_append_text(out, (params[index].flags & MS_PARAM_MOVE) != 0 ? "move " : "");
    ms_strbuild_append_text(out, (params[index].flags & MS_PARAM_VAR) != 0 ? "var " : "");
    show_node(out, names, table, params[index].ty, show);
  }
  ms_strbuild_append_text(out, ") ");
  if (ms_ty_result(table, ty) == MS_TY_NONE) {
    ms_strbuild_append_text(out, "<unknown>");
    return;
  }
  ms_strbuild_append_text(out, ms_ty_result_ref(table, ty) ? "&" : "");
  show_node(out, names, table, ms_ty_result(table, ty), show);
}

static void show_optional(MsStrBuild *out, const MsNames *names, const MsTyTable *table, MsTy inner,
                          Show *show) {
  const bool wrap = ms_ty_kind(table, inner) == MS_TY_FUNCTION;
  ms_strbuild_append_text(out, wrap ? "(" : "");
  show_node(out, names, table, inner, show);
  ms_strbuild_append_text(out, wrap ? ")?" : "?");
}

/* `Result[T, Error]` is written `T!`, as source spells it; a Result with another error type keeps its name. */
static bool is_error_result(const MsNames *names, const MsTyTable *table, MsTy ty) {
  if (!ms_ty_is(table, ty, MS_BUILTIN_Result) || ms_ty_arg_count(table, ty) != 2) {
    return false;
  }
  const MsTy error = ms_ty_args(table, ty)[1];
  return ms_ty_arg_count(table, error) == 0 && ms_span_is_text(ms_names_span(names, ms_ty_row(table, error)->name), "Error");
}

static void show_node(MsStrBuild *out, const MsNames *names, const MsTyTable *table, MsTy ty, Show *show) {
  if (show->budget == 0) {
    ms_strbuild_append_utf8(out, 0x2026);
    return;
  }
  show->budget--;
  if (ms_ty_kind(table, ty) == MS_TY_INVALID) {
    ms_strbuild_append_text(out, "<invalid>");
    return;
  }
  if (ms_ty_kind(table, ty) == MS_TY_FUNCTION) {
    show_function(out, names, table, ty, show);
    return;
  }
  const MsTy *args = ms_ty_args(table, ty);
  const size_t count = ms_ty_arg_count(table, ty);
  if (show->sugar && is_error_result(names, table, ty)) {
    const bool wrap = ms_ty_kind(table, args[0]) == MS_TY_FUNCTION;
    ms_strbuild_append_text(out, wrap ? "(" : "");
    show_node(out, names, table, args[0], show);
    ms_strbuild_append_text(out, wrap ? ")!" : "!");
    return;
  }
  if (ms_ty_is(table, ty, MS_BUILTIN_Nullable) && count == 1) {
    show_optional(out, names, table, args[0], show);
    return;
  }
  ms_strbuild_append(out, ms_names_span(names, ms_ty_row(table, ty)->name));
  if (count == 0) {
    return;
  }
  ms_strbuild_append_byte(out, '[');
  for (size_t index = 0; index < count; index++) {
    ms_strbuild_append_text(out, index > 0 ? ", " : "");
    show_node(out, names, table, args[index], show);
  }
  ms_strbuild_append_byte(out, ']');
}

void ms_ty_show(MsStrBuild *out, const MsNames *names, const MsTyTable *table, MsTy ty) {
  Show show = {SHOW_NODE_BUDGET, true};
  show_node(out, names, table, ty, &show);
}

void ms_ty_show_canonical(MsStrBuild *out, const MsNames *names, const MsTyTable *table, MsTy ty) {
  Show show = {SHOW_NODE_BUDGET, false};
  show_node(out, names, table, ty, &show);
}

typedef struct Binding {
  const MsTy *vars;
  const MsTy *args;
  size_t count;
  bool any;
} Binding;

static MsTy substitute(MsTyTable *table, MsTy ty, const Binding *binding);

/* Substitutes each of `count` types at `source` (a pool offset) into scratch; true when any changed. */
static bool subst_args(MsTyTable *table, size_t at, size_t count, const Binding *binding, size_t *mark) {
  *mark = table->scratch.len;
  bool changed = false;
  for (size_t index = 0; index < count; index++) {
    const MsTy before = table->args_pool.ptr[at + index];
    const MsTy after = substitute(table, before, binding);
    ms_ty_list_push(&table->scratch, after);
    changed = changed || after != before;
  }
  return changed;
}

static MsTy rebuild(MsTyTable *table, MsTy ty, const Binding *binding) {
  const MsTyRow row = *ms_ty_row(table, ty);
  if (binding->any && row.arg_count == 0 && row.param_count == 0 && row.result == MS_TY_NONE) {
    return ty;
  }
  size_t arg_mark = 0;
  bool changed = subst_args(table, row.args_at, row.arg_count, binding, &arg_mark);
  const size_t param_mark = table->param_scratch.len;
  for (uint32_t index = 0; index < row.param_count; index++) {
    MsTyParam param = table->params_pool.ptr[row.params_at + index];
    const MsTy after = substitute(table, param.ty, binding);
    changed = changed || after != param.ty;
    param.ty = after;
    ms_ty_param_list_push(&table->param_scratch, param);
  }
  const MsTy result = row.result == MS_TY_NONE ? MS_TY_NONE : substitute(table, row.result, binding);
  MsTy out = ty;
  if (changed || result != row.result) {
    const MsTyDesc desc = {.name = row.name, .id = row.id, .kind = (MsTyKind)row.kind,
                           .builtin = (MsBuiltin)row.builtin, .def = row.def,
                           .args = row.arg_count == 0 ? NULL : table->scratch.ptr + arg_mark,
                           .arg_count = row.arg_count,
                           .params = row.param_count == 0 ? NULL : table->param_scratch.ptr + param_mark,
                           .param_count = row.param_count,
                           .result = result, .result_ref = row.result_ref};
    out = ms_ty_intern(table, &desc);
  }
  ms_ty_param_list_truncate(&table->param_scratch, param_mark);
  ms_ty_list_truncate(&table->scratch, arg_mark);
  return out;
}

static MsTy substitute(MsTyTable *table, MsTy ty, const Binding *binding) {
  if (!binding->any && !ms_ty_has_variable(table, ty)) {
    return ty;
  }
  for (size_t index = 0; index < binding->count; index++) {
    if (binding->vars[index] == ty) {
      return binding->args[index];
    }
  }
  return rebuild(table, ty, binding);
}

MsTy ms_ty_subst(MsTyTable *table, MsTy ty, const MsTy *vars, const MsTy *args, size_t count) {
  const Binding binding = {.vars = vars, .args = args, .count = count};
  return substitute(table, ty, &binding);
}

MsTy ms_ty_replace(MsTyTable *table, MsTy ty, MsTy from, MsTy to) {
  const Binding binding = {.vars = &from, .args = &to, .count = 1, .any = true};
  return substitute(table, ty, &binding);
}

bool ms_ty_mentions(const MsTyTable *table, MsTy ty, MsTy target) {
  if (ty == target) {
    return true;
  }
  if (ms_ty_kind(table, target) == MS_TY_VARIABLE && !ms_ty_has_variable(table, ty)) {
    return false;
  }
  for (size_t index = 0; index < ms_ty_arg_count(table, ty); index++) {
    if (ms_ty_mentions(table, ms_ty_args(table, ty)[index], target)) {
      return true;
    }
  }
  for (size_t index = 0; index < ms_ty_param_count(table, ty); index++) {
    if (ms_ty_mentions(table, ms_ty_params(table, ty)[index].ty, target)) {
      return true;
    }
  }
  return ms_ty_result(table, ty) != MS_TY_NONE && ms_ty_mentions(table, ms_ty_result(table, ty), target);
}

bool ms_ty_holds_kind(const MsTyTable *table, MsTy ty, MsTyKind kind) {
  if (ms_ty_kind(table, ty) == kind) {
    return true;
  }
  const MsTy *args = ms_ty_args(table, ty);
  for (size_t index = 0; index < ms_ty_arg_count(table, ty); index++) {
    if (ms_ty_holds_kind(table, args[index], kind)) {
      return true;
    }
  }
  return false;
}
