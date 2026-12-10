/* compiler/check/types.c: type interning, definitions, built-ins, properties, and effect directives. */
#include "compiler/check/types.h"
#include "base/alloc.h"
#include "base/chars.h"
#include "base/fatal.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/effects_directives.h"
#include "compiler/check/program.h"
#include "compiler/check/properties.h"
#include "compiler/project/project.h"

/* ---- types and interning ---- */

const char *ms_ty_kind_name(MsTyKind kind) {
  switch (kind) {
  case MS_TY_PRIMITIVE: return "primitive";
  case MS_TY_INVALID: return "invalid";
  case MS_TY_VARIABLE: return "variable";
  case MS_TY_TYPE: return "type";
  case MS_TY_ALTERNATIVE: return "alternative";
  case MS_TY_CONTRACT: return "contract";
  case MS_TY_FUNCTION: return "function";
  case MS_TY_NATIVE: return "native";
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
  for (size_t i = 0; i < table->variables.len; i++) ms_ty_list_free(&table->variables.ptr[i].bounds);
  ms_names_free(&table->keys);
  ms_ty_row_list_free(&table->rows);
  ms_ty_list_free(&table->args_pool);
  ms_ty_param_list_free(&table->params_pool);
  ms_ty_variable_list_free(&table->variables);
  ms_word_list_free(&table->key_words);
  ms_ty_list_free(&table->scratch);
  ms_ty_param_list_free(&table->param_scratch);
}

static MsSpan pack_key(MsTyTable *table, const MsTyDesc *desc) {
  MsWordList *w = &table->key_words;
  ms_word_list_clear(w);
  ms_word_list_push(w, desc->id);
  ms_word_list_push(w, (uint32_t)desc->kind);
  ms_word_list_push(w, desc->param_count);
  ms_word_list_push(w, desc->arg_count);
  for (uint32_t i = 0; i < desc->param_count; i++) {
    ms_word_list_push(w, desc->params[i].ty);
    ms_word_list_push(w, (uint32_t)desc->params[i].flags);
  }
  ms_word_list_push(w, desc->result);
  ms_word_list_push(w, (uint32_t)desc->result_ref);
  for (uint32_t i = 0; i < desc->arg_count; i++) ms_word_list_push(w, desc->args[i]);
  return ms_span_of((const uint8_t *)w->ptr, w->len * sizeof(uint32_t));
}

static void add_row(MsTyTable *table, const MsTyDesc *desc) {
  bool open = desc->kind == MS_TY_VARIABLE || ms_ty_row(table, desc->result)->open;
  bool invalid = desc->kind == MS_TY_INVALID || (desc->kind == MS_TY_FUNCTION && ms_ty_row(table, desc->result)->has_invalid);
  for (uint32_t i = 0; i < desc->arg_count; i++) {
    const MsTyRow *r = ms_ty_row(table, desc->args[i]);
    open = open || r->open; invalid = invalid || r->has_invalid;
  }
  for (uint32_t i = 0; i < desc->param_count; i++) {
    const MsTyRow *r = ms_ty_row(table, desc->params[i].ty);
    open = open || r->open; invalid = invalid || r->has_invalid;
  }
  MsTyRow row = {.name = desc->name, .id = desc->id, .kind = (uint8_t)desc->kind, .builtin = (uint8_t)desc->builtin,
                 .open = open, .has_invalid = invalid, .result_ref = desc->result_ref, .def = desc->def,
                 .result = desc->result, .arg_count = desc->arg_count, .param_count = desc->param_count,
                 .args_at = (uint32_t)table->args_pool.len, .params_at = (uint32_t)table->params_pool.len};
  /* The arrays may point into the pools themselves (a type applied to its own arguments): grow the pools first and
   * follow the move, so the copy never reads a buffer that was freed. */
  const MsTy *args = desc->args;
  const MsTyParam *params = desc->params;
  const uintptr_t old_args = (uintptr_t)table->args_pool.ptr, old_params = (uintptr_t)table->params_pool.ptr;
  const size_t old_args_bytes = table->args_pool.len * sizeof(MsTy), old_params_bytes = table->params_pool.len * sizeof(MsTyParam);
  ms_ty_list_reserve(&table->args_pool, desc->arg_count);
  ms_ty_param_list_reserve(&table->params_pool, desc->param_count);
  if ((uintptr_t)args - old_args < old_args_bytes) args = (const MsTy *)((uintptr_t)table->args_pool.ptr + ((uintptr_t)args - old_args));
  if ((uintptr_t)params - old_params < old_params_bytes) params = (const MsTyParam *)((uintptr_t)table->params_pool.ptr + ((uintptr_t)params - old_params));
  for (uint32_t i = 0; i < desc->arg_count; i++) ms_ty_list_push(&table->args_pool, args[i]);
  for (uint32_t i = 0; i < desc->param_count; i++) ms_ty_param_list_push(&table->params_pool, params[i]);
  ms_ty_row_list_push(&table->rows, row);
}

MsTy ms_ty_intern(MsTyTable *table, const MsTyDesc *desc) {
  if (desc->builtin == MS_BUILTIN_Nullable && desc->arg_count == 1 &&
      ms_ty_row(table, desc->args[0])->builtin == (uint8_t)MS_BUILTIN_Nullable) {
    return desc->args[0];
  }
  if (desc->builtin == MS_BUILTIN_Ref && desc->arg_count == 1) {
    /* A borrow of a borrow is the borrow. Text, bytes and interface values are views by nature (own/places.c):
     * a borrow of one is the view itself. So is the type an invalid one stands for. */
    if (ms_ty_ref_is_itself(table, desc->args[0])) return desc->args[0];
  }
  const MsName row = ms_names_intern(&table->keys, pack_key(table, desc));
  if (row == table->rows.len) add_row(table, desc);
  return row;
}

MsTy ms_ty_ref(MsTyTable *table, MsNames *names, MsTy of) {
  const MsName ref = ms_names_intern(names, ms_span_of_text("Ref"));
  return ms_ty_intern(table, &(MsTyDesc){.name = ref, .id = ref, .kind = MS_TY_TYPE, .builtin = MS_BUILTIN_Ref, .args = &of, .arg_count = 1});
}

uint8_t ms_ty_param_flags(const MsTyTable *table, uint8_t flags, MsTy ty) {
  const bool plain = (flags & MS_PARAM_MOVE) != 0 && ty != MS_TY_NONE && ms_ty_kind(table, ty) != MS_TY_FUNCTION &&
                     ms_ty_is_plain_scalar(table, ty);
  return plain ? (uint8_t)(flags & ~MS_PARAM_MOVE) : flags;
}

static bool takes_plain_value(const MsTyTable *table, const MsTyParam *param) {
  return ms_ty_param_flags(table, param->flags, param->ty) != param->flags;
}

MsTy ms_ty_function(MsTyTable *table, MsNames *names, const MsTyParam *params, uint32_t param_count, MsTy result, bool result_ref) {
  const MsName fn = ms_names_intern(names, ms_span_of_text("fn"));
  bool plain = false;
  for (uint32_t i = 0; i < param_count; i++) plain = plain || takes_plain_value(table, &params[i]);
  MsTyParamList normal = {0};
  if (plain) {
    for (uint32_t i = 0; i < param_count; i++) {
      MsTyParam entry = params[i];
      entry.flags = ms_ty_param_flags(table, entry.flags, entry.ty);
      ms_ty_param_list_push(&normal, entry);
    }
    params = normal.ptr;
  }
  const MsTy ty = ms_ty_intern(table, &(MsTyDesc){.name = fn, .id = fn, .kind = MS_TY_FUNCTION, .params = params,
                                                  .param_count = param_count, .result = result, .result_ref = result_ref});
  ms_ty_param_list_free(&normal);
  return ty;
}

MsTy ms_ty_shape(MsTyTable *table, MsTy ty) {
  const MsTyRow *row = ms_ty_row(table, ty);
  bool lifted = false;
  for (uint32_t i = 0; i < row->param_count; i++) lifted = lifted || (table->params_pool.ptr[row->params_at + i].flags & MS_PARAM_LIFTED) != 0;
  if (!lifted) return ty;
  const size_t mark = table->param_scratch.len;
  for (uint32_t i = 0; i < row->param_count; i++) {
    MsTyParam p = table->params_pool.ptr[row->params_at + i];
    p.flags = (uint8_t)(p.flags & ~MS_PARAM_LIFTED);
    ms_ty_param_list_push(&table->param_scratch, p);
  }
  row = ms_ty_row(table, ty);
  const MsTy shaped = ms_ty_intern(table, &(MsTyDesc){
      .name = row->name, .id = row->id, .kind = (MsTyKind)row->kind, .builtin = (MsBuiltin)row->builtin,
      .def = row->def, .args = table->args_pool.ptr + row->args_at, .arg_count = row->arg_count,
      .params = table->param_scratch.ptr + mark, .param_count = row->param_count,
      .result = row->result, .result_ref = row->result_ref});
  ms_ty_param_list_truncate(&table->param_scratch, mark);
  return shaped;
}

MsTy ms_ty_variable_new(MsTyTable *table, MsName name, MsName id) {
  const uint32_t slot = (uint32_t)table->variables.len;
  const size_t before = table->rows.len;
  const MsTy ty = ms_ty_intern(table, &(MsTyDesc){.name = name, .id = id, .kind = MS_TY_VARIABLE, .def = slot});
  if (ty == before) ms_ty_variable_list_push(&table->variables, (MsTyVariable){0});
  return ty;
}

MsTyVariable *ms_ty_variable(MsTyTable *table, MsTy ty) {
  const MsTyRow *row = ms_ty_row(table, ty);
  return row->kind == MS_TY_VARIABLE ? &table->variables.ptr[row->def] : NULL;
}

/* ---- definitions & built-ins ---- */

void ms_defs_init(MsDefs *defs) {
  *defs = (MsDefs){.arena = ms_arena_new(), .capacity = 16, .count = 1};
  defs->by_index = ms_alloc_zeroed(defs->capacity * sizeof(MsDef *));
}

void ms_defs_free(MsDefs *defs) {
  for (size_t i = 1; i < defs->count; i++) {
    MsDef *def = defs->by_index[i];
    ms_ty_list_free(&def->variables);
    ms_ty_param_list_free(&def->fields);
    for (size_t at = 0; at < def->cases.len; at++) ms_ty_param_list_free(&def->cases.ptr[at].fields);
    ms_ty_case_list_free(&def->cases);
    for (size_t at = 0; at < def->operations.len; at++) ms_ty_list_free(&def->operations.ptr[at].variables);
    ms_operation_list_free(&def->operations);
  }
  ms_free(defs->by_index);
  ms_arena_free(&defs->arena);
  *defs = (MsDefs){0};
}

uint32_t ms_defs_add(MsDefs *defs, MsTyKind kind, uint32_t symbol) {
  if (defs->count == defs->capacity) {
    size_t bytes = 0;
    if (!ms_size_mul(defs->capacity * 2, sizeof(MsDef *), &bytes)) ms_fatal(MS_FATAL_OVERFLOW, "too many definitions");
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
  if (index == 0 || index >= defs->count) ms_fatal(MS_FATAL_OUT_OF_RANGE, "definition index out of range");
  return defs->by_index[index];
}

bool ms_def_find_case(const MsDef *def, MsName name, size_t *index) {
  for (size_t at = 0; at < def->cases.len; at++) if (def->cases.ptr[at].name == name) { *index = at; return true; }
  return false;
}

typedef enum Origin { ORIGIN_STD, ORIGIN_MARKER, ORIGIN_PRIMITIVE, ORIGIN_SOURCE } Origin;
typedef struct BuiltinInfo { Origin origin; const char *module, *text; } BuiltinInfo;
static const BuiltinInfo INFO[MS_BUILTIN_COUNT] = {
#define MS_BUILTIN(id, origin, module, text) [MS_BUILTIN_##id] = {ORIGIN_##origin, module, text},
#include "compiler/check/builtins.def"
#undef MS_BUILTIN
};

const char *ms_builtin_name(MsBuiltin builtin) {
  return builtin == MS_BUILTIN_NONE || builtin >= MS_BUILTIN_COUNT ? "" : INFO[builtin].text;
}

static MsBuiltin builtin_find(Origin origin, MsSpan text) {
  for (size_t i = 1; i < MS_BUILTIN_COUNT; i++) if (INFO[i].origin == origin && ms_span_is_text(text, INFO[i].text)) return (MsBuiltin)i;
  return MS_BUILTIN_NONE;
}

MsBuiltin ms_builtin_primitive(MsSpan name) { return builtin_find(ORIGIN_PRIMITIVE, name); }

MsBuiltin ms_builtin_from_id(MsSpan id) {
  MsSpan name = {0};
  return ms_span_starts_with_text(id, "@std/") && ms_span_slice(id, 5, id.len, &name) ? builtin_find(ORIGIN_STD, name) : MS_BUILTIN_NONE;
}

MsBuiltin ms_builtin_source(MsSpan module, MsSpan name) {
  for (size_t i = 1; i < MS_BUILTIN_COUNT; i++) {
    if (INFO[i].origin == ORIGIN_SOURCE && ms_span_is_text(name, INFO[i].text) && ms_span_is_text(module, INFO[i].module)) return (MsBuiltin)i;
  }
  return MS_BUILTIN_NONE;
}

bool ms_builtin_is_int(MsBuiltin b) { return b >= MS_BUILTIN_Int && b <= MS_BUILTIN_UInt64; }
bool ms_builtin_is_float(MsBuiltin b) { return b >= MS_BUILTIN_Float && b <= MS_BUILTIN_Float64; }

/* ---- type display & substitution ---- */

enum { SHOW_NODE_BUDGET = 64 };
typedef struct Show { int budget; bool sugar; } Show;
static void show_node(MsStrBuild *out, const MsNames *names, const MsTyTable *table, MsTy ty, Show *show);

bool ms_ty_is_plain_scalar(const MsTyTable *table, MsTy ty) {
  if (ms_ty_is(table, ty, MS_BUILTIN_Nullable) && ms_ty_arg_count(table, ty) == 1)
    return ms_ty_is_plain_scalar(table, ms_ty_args(table, ty)[0]);
  const MsTyKind kind = ms_ty_kind(table, ty);
  if (kind == MS_TY_PRIMITIVE) return !ms_ty_is(table, ty, MS_BUILTIN_String);
  return kind == MS_TY_NATIVE && (ms_ty_is(table, ty, MS_BUILTIN_Decimal) || ms_ty_is(table, ty, MS_BUILTIN_Ptr) ||
                                  ms_ty_is(table, ty, MS_BUILTIN_ConstPtr) || ms_ty_is(table, ty, MS_BUILTIN_CFn));
}

bool ms_ty_param_borrows(const MsTyTable *table, uint8_t flags, MsTy ty) {
  return ty != MS_TY_NONE && ms_ty_kind(table, ty) != MS_TY_FUNCTION && (flags & (MS_PARAM_MOVE | MS_PARAM_VAR)) == 0 &&
         !ms_ty_is_plain_scalar(table, ty);
}

void ms_ty_show_param_mode(MsStrBuild *out, const MsTyTable *table, uint8_t flags, MsTy ty) {
  const bool callback = ty != MS_TY_NONE && ms_ty_kind(table, ty) == MS_TY_FUNCTION;
  ms_strbuild_append_text(out, (flags & MS_PARAM_HOLD) != 0 ? "hold " : "");
  ms_strbuild_append_text(out, callback && (flags & MS_PARAM_MOVE) != 0 ? "move " : "");
  if ((flags & MS_PARAM_VAR) != 0) ms_strbuild_append_text(out, callback ? "var " : "var &");
  else ms_strbuild_append_text(out, ms_ty_param_borrows(table, flags, ty) ? "&" : "");
}

static void show_node(MsStrBuild *out, const MsNames *names, const MsTyTable *table, MsTy ty, Show *show) {
  if (show->budget == 0) { ms_strbuild_append_utf8(out, 0x2026); return; }
  show->budget--;
  if (ms_ty_kind(table, ty) == MS_TY_INVALID) { ms_strbuild_append_text(out, "<invalid>"); return; }
  if (ms_ty_kind(table, ty) == MS_TY_FUNCTION) {
    ms_strbuild_append_text(out, "fn(");
    const MsTyParam *params = ms_ty_params(table, ty);
    for (size_t i = 0; i < ms_ty_param_count(table, ty); i++) {
      if (i > 0) ms_strbuild_append_text(out, ", ");
      ms_ty_show_param_mode(out, table, params[i].flags, params[i].ty);
      show_node(out, names, table, params[i].ty, show);
    }
    ms_strbuild_append_text(out, ") ");
    if (ms_ty_result(table, ty) == MS_TY_NONE) { ms_strbuild_append_text(out, "<unknown>"); return; }
    ms_strbuild_append_text(out, ms_ty_result_ref(table, ty) ? "&" : "");
    show_node(out, names, table, ms_ty_result(table, ty), show);
    return;
  }
  const MsTy *args = ms_ty_args(table, ty);
  const size_t count = ms_ty_arg_count(table, ty);
  if (show->sugar && ms_ty_is(table, ty, MS_BUILTIN_Result) && count == 1) {
    const bool wrap = ms_ty_kind(table, args[0]) == MS_TY_FUNCTION;
    ms_strbuild_append_text(out, wrap ? "(" : "");
    show_node(out, names, table, args[0], show);
    ms_strbuild_append_text(out, wrap ? ")!" : "!");
    return;
  }
  if (ms_ty_is(table, ty, MS_BUILTIN_Nullable) && count == 1) {
    const bool wrap = ms_ty_kind(table, args[0]) == MS_TY_FUNCTION;
    ms_strbuild_append_text(out, wrap ? "(" : "");
    show_node(out, names, table, args[0], show);
    ms_strbuild_append_text(out, wrap ? ")?" : "?");
    return;
  }
  if (ms_ty_is(table, ty, MS_BUILTIN_Ref) && count == 1) {
    ms_strbuild_append_byte(out, '&');
    show_node(out, names, table, args[0], show);
    return;
  }
  ms_strbuild_append(out, ms_names_span(names, ms_ty_row(table, ty)->name));
  if (count == 0) return;
  ms_strbuild_append_byte(out, '[');
  for (size_t i = 0; i < count; i++) { ms_strbuild_append_text(out, i > 0 ? ", " : ""); show_node(out, names, table, args[i], show); }
  ms_strbuild_append_byte(out, ']');
}

void ms_ty_show(MsStrBuild *out, const MsNames *names, const MsTyTable *table, MsTy ty) { Show s = {SHOW_NODE_BUDGET, true}; show_node(out, names, table, ty, &s); }
void ms_ty_show_canonical(MsStrBuild *out, const MsNames *names, const MsTyTable *table, MsTy ty) { Show s = {SHOW_NODE_BUDGET, false}; show_node(out, names, table, ty, &s); }

typedef struct Binding { const MsTy *vars, *args; size_t count; bool any; } Binding;
static MsTy substitute(MsTyTable *table, MsTy ty, const Binding *binding) {
  if (!binding->any && !ms_ty_has_variable(table, ty)) return ty;
  for (size_t i = 0; i < binding->count; i++) if (binding->vars[i] == ty) return binding->args[i];
  const MsTyRow row = *ms_ty_row(table, ty);
  if (binding->any && row.arg_count == 0 && row.param_count == 0 && row.result == MS_TY_NONE) return ty;
  const size_t arg_mark = table->scratch.len;
  bool changed = false;
  for (size_t i = 0; i < row.arg_count; i++) {
    const MsTy before = table->args_pool.ptr[row.args_at + i], after = substitute(table, before, binding);
    ms_ty_list_push(&table->scratch, after);
    changed = changed || after != before;
  }
  const size_t param_mark = table->param_scratch.len;
  for (uint32_t i = 0; i < row.param_count; i++) {
    MsTyParam p = table->params_pool.ptr[row.params_at + i];
    const MsTy after = substitute(table, p.ty, binding);
    changed = changed || after != p.ty;
    p.ty = after;
    p.flags = ms_ty_param_flags(table, p.flags, after);
    ms_ty_param_list_push(&table->param_scratch, p);
  }
  const MsTy result = row.result == MS_TY_NONE ? MS_TY_NONE : substitute(table, row.result, binding);
  MsTy out = ty;
  if (changed || result != row.result) {
    out = ms_ty_intern(table, &(MsTyDesc){
        .name = row.name, .id = row.id, .kind = (MsTyKind)row.kind, .builtin = (MsBuiltin)row.builtin, .def = row.def,
        .args = row.arg_count == 0 ? NULL : table->scratch.ptr + arg_mark, .arg_count = row.arg_count,
        .params = row.param_count == 0 ? NULL : table->param_scratch.ptr + param_mark, .param_count = row.param_count,
        .result = result, .result_ref = row.result_ref});
  }
  ms_ty_param_list_truncate(&table->param_scratch, param_mark);
  ms_ty_list_truncate(&table->scratch, arg_mark);
  return out;
}

MsTy ms_ty_subst(MsTyTable *table, MsTy ty, const MsTy *vars, const MsTy *args, size_t count) {
  return substitute(table, ty, &(Binding){.vars = vars, .args = args, .count = count});
}

MsTy ms_ty_replace(MsTyTable *table, MsTy ty, MsTy from, MsTy to) {
  return substitute(table, ty, &(Binding){.vars = &from, .args = &to, .count = 1, .any = true});
}

bool ms_ty_mentions(const MsTyTable *table, MsTy ty, MsTy target) {
  if (ty == target) return true;
  if (ms_ty_kind(table, target) == MS_TY_VARIABLE && !ms_ty_has_variable(table, ty)) return false;
  for (size_t i = 0; i < ms_ty_arg_count(table, ty); i++) if (ms_ty_mentions(table, ms_ty_args(table, ty)[i], target)) return true;
  for (size_t i = 0; i < ms_ty_param_count(table, ty); i++) if (ms_ty_mentions(table, ms_ty_params(table, ty)[i].ty, target)) return true;
  return ms_ty_result(table, ty) != MS_TY_NONE && ms_ty_mentions(table, ms_ty_result(table, ty), target);
}

bool ms_ty_holds_kind(const MsTyTable *table, MsTy ty, MsTyKind kind) {
  if (ms_ty_kind(table, ty) == kind) return true;
  const MsTy *args = ms_ty_args(table, ty);
  for (size_t i = 0; i < ms_ty_arg_count(table, ty); i++) if (ms_ty_holds_kind(table, args[i], kind)) return true;
  return false;
}

/* ---- structural properties (from properties.c) ---- */

bool ms_property_of_builtin(MsBuiltin builtin, MsProperty *out) {
  switch (builtin) {
  case MS_BUILTIN_Equal: *out = MS_PROPERTY_EQUAL; return true;
  case MS_BUILTIN_Hashable: *out = MS_PROPERTY_HASHABLE; return true;
  case MS_BUILTIN_Clonable: *out = MS_PROPERTY_CLONABLE; return true;
  case MS_BUILTIN_Data: *out = MS_PROPERTY_DATA; return true;
  default: return false;
  }
}

void ms_property_memo_free(MsPropertyMemo *memo) {
  ms_property_key_list_free(&memo->active);
  ms_property_answers_free(&memo->done);
  ms_held_list_free(&memo->held);
  ms_shape_map_free(&memo->shapes);
  ms_ty_list_free(&memo->shared_sets);
  ms_word_list_free(&memo->std_types);
}

const MsDef *ms_check_def_of(const MsCheckProgram *program, MsTy ty) {
  const MsTyRow *row = ms_ty_row(&program->types, ty);
  const bool nominal = row->kind == MS_TY_TYPE || row->kind == MS_TY_ALTERNATIVE || row->kind == MS_TY_NATIVE;
  return nominal && row->def != 0 ? ms_defs_get(&program->defs, row->def) : NULL;
}

MsTy ms_check_part_type(MsCheckProgram *program, MsTy ty, const MsDef *def, MsTy field) {
  if (def->variables.len == 0 || def->variables.len != ms_ty_arg_count(&program->types, ty)) return field;
  return ms_ty_subst(&program->types, field, def->variables.ptr, ms_ty_args(&program->types, ty), def->variables.len);
}

bool ms_check_def_opaque(const MsCheckProgram *program, const MsDef *def) {
  const MsDecl *decl = def != NULL ? program->symbols.ptr[def->symbol].decl : NULL;
  return decl != NULL && ((decl->kind == MS_D_TYPE && decl->u.type.opaque) || (decl->kind == MS_D_ENUM && decl->u.enumeration.opaque));
}

static bool has_marker(const MsCheckProgram *program, const MsDef *def, const char *word) {
  const MsSymbol *sym = &program->symbols.ptr[def->symbol];
  const MsSpan file = ms_names_span(program->names, program->modules.ptr[sym->module].id);
  MsSpan name = {0};
  MsStdSource source = {0};
  if (!ms_span_starts_with_text(file, "@std/") || !ms_span_slice(file, 5, file.len, &name) ||
      !ms_std_source_find(name, &source) || sym->decl == NULL) {
    return false;
  }
  size_t end = sym->decl->pos.offset < source.text.len ? sym->decl->pos.offset : source.text.len;
  while (end > 0 && source.text.ptr[end - 1] != '\n') end--;
  while (end > 0) {
    size_t start = end - 1;
    while (start > 0 && source.text.ptr[start - 1] != '\n') start--;
    const MsSpan line = ms_span_trim(ms_span_of(source.text.ptr + start, end - 1 - start));
    if (!ms_span_starts_with_text(line, "//")) return false;
    MsStrBuild marker = ms_strbuild_new();
    ms_strbuild_append_text(&marker, "ms: ");
    ms_strbuild_append_text(&marker, word);
    const bool found = ms_span_equal(ms_span_trim(ms_span_of(line.ptr + 2, line.len - 2)), ms_strbuild_span(&marker));
    ms_strbuild_free(&marker);
    if (found) return true;
    end = start;
  }
  return false;
}

static MsName name_of(MsCheckProgram *program, const char *text) { return ms_names_intern(program->names, ms_span_of_text(text)); }

static bool has_own_method(MsCheckProgram *program, MsTy ty, const char *name, size_t params, MsBuiltin result, bool param_is_self) {
  MsMethodMatchList found = {0};
  bool any = false;
  ms_check_find_method(program, ty, name_of(program, name), &found);
  for (size_t i = 0; i < found.len && !any; i++) {
    const MsTy sig = found.ptr[i].ty;
    any = found.ptr[i].entry != NULL && ms_ty_param_count(&program->types, sig) == params &&
          ms_ty_is(&program->types, ms_ty_result(&program->types, sig), result) &&
          (!param_is_self || ms_ty_params(&program->types, sig)[0].ty == ty);
  }
  ms_method_match_list_free(&found);
  return any;
}

bool ms_check_close_shape(const MsCheckProgram *program, MsTy sig) {
  const MsTy res = ms_ty_result(&program->types, sig);
  return ms_ty_param_count(&program->types, sig) == 0 && ms_ty_is(&program->types, res, MS_BUILTIN_Result) &&
         ms_ty_arg_count(&program->types, res) == 1 && ms_ty_is(&program->types, ms_ty_args(&program->types, res)[0], MS_BUILTIN_Void);
}

static bool close_method(MsCheckProgram *program, MsTy ty) {
  MsMethodMatchList found = {0};
  bool any = false;
  ms_check_find_method(program, ty, name_of(program, "close"), &found);
  for (size_t i = 0; i < found.len && !any; i++) any = ms_check_close_shape(program, found.ptr[i].ty);
  ms_method_match_list_free(&found);
  return any;
}

bool ms_check_drops(MsCheckProgram *program, MsTy ty) {
  const MsDef *def = ms_check_def_of(program, ty);
  return def != NULL && def->symbol != 0 && !ms_check_is_user_module(program, program->symbols.ptr[def->symbol].module) &&
         has_own_method(program, ty, "drop", 0, MS_BUILTIN_Void, false);
}

bool ms_check_closeable(MsCheckProgram *program, MsTy ty) {
  const MsTyKind kind = ms_ty_kind(&program->types, ty);
  if (kind == MS_TY_CONTRACT || kind == MS_TY_VARIABLE) return close_method(program, ty);
  if (program->properties.closeable == MS_TY_NONE) {
    for (MsSymbolId id = 1; id < program->symbols.len; id++) {
      if (program->symbols.ptr[id].kind == MS_SYMBOL_TYPE && ms_ty_is(&program->types, program->symbols.ptr[id].ty, MS_BUILTIN_Closeable)) {
        program->properties.closeable = program->symbols.ptr[id].ty;
        break;
      }
    }
  }
  return program->properties.closeable != MS_TY_NONE && ms_check_implements(program, ty, program->properties.closeable);
}

static bool holds_resource(MsCheckProgram *program, MsTy ty, MsTyList *seen) {
  for (size_t i = 0; i < seen->len; i++) if (seen->ptr[i] == ty) return false;
  ms_ty_list_push(seen, ty);
  bool found = ms_check_closeable(program, ty);
  for (size_t i = 0; !found && i < ms_ty_arg_count(&program->types, ty); i++) found = holds_resource(program, ms_ty_args(&program->types, ty)[i], seen);
  const MsDef *def = ms_check_def_of(program, ty);
  for (size_t i = 0; !found && def != NULL && i < def->fields.len; i++) {
    found = holds_resource(program, ms_check_part_type(program, ty, def, def->fields.ptr[i].ty), seen);
  }
  for (size_t i = 0; !found && def != NULL && i < def->cases.len; i++) {
    for (size_t at = 0; !found && at < def->cases.ptr[i].fields.len; at++) {
      found = holds_resource(program, ms_check_part_type(program, ty, def, def->cases.ptr[i].fields.ptr[at].ty), seen);
    }
  }
  return found;
}

bool ms_check_holds_resource(MsCheckProgram *program, MsTy ty) {
  MsHeldList *held = &program->properties.held;
  const uint32_t stamp = (uint32_t)program->methods.len + 1;
  if (ty < held->len && held->ptr[ty].stamp == stamp) return held->ptr[ty].result;
  MsTyList seen = {0};
  const bool found = holds_resource(program, ty, &seen);
  ms_ty_list_free(&seen);
  while (held->len <= ty) ms_held_list_push(held, (MsHeld){0});
  held->ptr[ty] = (MsHeld){.stamp = stamp, .result = found};
  return found;
}

/* ---- Data ---- */

static bool blocked(MsDataReason why, MsTy ty, MsDataReason *reason, MsTy *part) { *reason = why; *part = ty; return true; }
static bool data_walk(MsCheckProgram *program, MsTy ty, MsStrBuild *path, MsTyList *visiting, MsDataReason *reason, MsTy *part);

static bool data_field(MsCheckProgram *program, MsTy owner, const MsDef *def, const MsTyParam *field, MsStrBuild *path,
                       MsTyList *visiting, MsDataReason *reason, MsTy *part) {
  const size_t mark = ms_strbuild_length(path);
  if (mark > 0) ms_strbuild_append_byte(path, '.');
  ms_strbuild_append(path, ms_names_span(program->names, field->name));
  if (data_walk(program, ms_check_part_type(program, owner, def, field->ty), path, visiting, reason, part)) return true;
  path->bytes.len = mark;
  return false;
}

static bool data_walk(MsCheckProgram *program, MsTy ty, MsStrBuild *path, MsTyList *visiting, MsDataReason *reason, MsTy *part) {
  const MsTyTable *types = &program->types;
  if (ms_ty_is_invalid(types, ty) || ty == MS_TY_NONE) return false;
  switch (ms_ty_kind(types, ty)) {
  case MS_TY_VARIABLE: {
    const MsTyVariable *rec = ms_ty_variable(&program->types, ty);
    for (size_t i = 0; i < rec->bounds.len; i++) if (ms_ty_is(types, rec->bounds.ptr[i], MS_BUILTIN_Data)) return false;
    return blocked(MS_DATA_UNBOUNDED, ty, reason, part);
  }
  case MS_TY_PRIMITIVE: return ms_ty_is(types, ty, MS_BUILTIN_Never) ? blocked(MS_DATA_NEVER, ty, reason, part) : false;
  case MS_TY_FUNCTION: return blocked(MS_DATA_FUNCTION, ty, reason, part);
  case MS_TY_CONTRACT: return blocked(MS_DATA_INTERFACE, ty, reason, part);
  default: break;
  }
  const MsTy *args = ms_ty_args(types, ty);
  const size_t count = ms_ty_arg_count(types, ty);
  if (ms_ty_is(types, ty, MS_BUILTIN_List)) return count > 0 && data_walk(program, args[0], path, visiting, reason, part);
  if (ms_ty_is(types, ty, MS_BUILTIN_Map) && count > 0 && ms_ty_is(types, args[0], MS_BUILTIN_String)) {
    return count > 1 && data_walk(program, args[1], path, visiting, reason, part);
  }
  if (ms_ty_is(types, ty, MS_BUILTIN_Map) || ms_ty_is(types, ty, MS_BUILTIN_Set)) return blocked(MS_DATA_COLLECTION, ty, reason, part);
  const MsDef *def = ms_check_def_of(program, ty);
  if (ms_ty_kind(types, ty) == MS_TY_NATIVE) return def != NULL && has_marker(program, def, "data") ? false : blocked(MS_DATA_HANDLE, ty, reason, part);
  if (ms_check_def_opaque(program, def)) return blocked(MS_DATA_OPAQUE, ty, reason, part);
  if (ms_check_closeable(program, ty)) return blocked(MS_DATA_RESOURCE, ty, reason, part);
  if ((def != NULL && has_marker(program, def, "data")) || has_own_method(program, ty, "to_json", 0, MS_BUILTIN_JsonValue, false)) return false;
  for (size_t i = 0; i < visiting->len; i++) if (visiting->ptr[i] == ty) return false;
  ms_ty_list_push(visiting, ty);
  bool found = false;
  for (size_t i = 0; def != NULL && !found && i < def->fields.len; i++) found = data_field(program, ty, def, &def->fields.ptr[i], path, visiting, reason, part);
  for (size_t i = 0; def != NULL && !found && i < def->cases.len; i++) {
    for (size_t at = 0; !found && at < def->cases.ptr[i].fields.len; at++) found = data_field(program, ty, def, &def->cases.ptr[i].fields.ptr[at], path, visiting, reason, part);
  }
  ms_ty_list_truncate(visiting, visiting->len - 1);
  return found;
}

bool ms_check_data_blocker(MsCheckProgram *program, MsTy ty, MsStrBuild *path, MsDataReason *reason, MsTy *part) {
  MsTyList visiting = {0};
  const bool found = data_walk(program, ty, path, &visiting, reason, part);
  ms_ty_list_free(&visiting);
  return found;
}

void ms_check_data_message(const MsCheckProgram *program, MsTy ty, MsDataReason reason, MsTy part, MsSpan path, MsStrBuild *out) {
  static const char *const WHAT[] = {"a resource (Closeable)", "a function", "an interface value", "a runtime handle",
                                     "a type parameter with no Data bound", "a Set or a Map whose key is not a String, which has no portable form",
                                     "Never, which has no value", "opaque"};
  static const char *const FIX[] = {"send a path or an id and reopen it on the other side", "send the data the function would compute",
                                    "send the plain data behind it", "send plain data instead", NULL,
                                    "send a List, a Map[String, T], or a JsonValue object", "use Void or a real type",
                                    "return a plain value from the module that declares it"};
  ms_ty_show(out, program->names, &program->types, ty);
  ms_strbuild_append_text(out, " does not satisfy Data; ");
  if (path.len > 0) {
    ms_strbuild_append_text(out, "field "); ms_strbuild_append(out, path); ms_strbuild_append_text(out, " is ");
    ms_ty_show(out, program->names, &program->types, part); ms_strbuild_append_text(out, ", ");
  } else ms_strbuild_append_text(out, "it is ");
  ms_strbuild_append_text(out, WHAT[reason]);
  ms_strbuild_append_text(out, "; ");
  if (FIX[reason] != NULL) { ms_strbuild_append_text(out, FIX[reason]); return; }
  ms_strbuild_append_text(out, "add `"); ms_ty_show(out, program->names, &program->types, part);
  ms_strbuild_append_text(out, ": Data` to the type parameter");
}

/* ---- Equal / Hashable / Clonable / look_record ---- */

static bool property_in(MsCheckProgram *program, MsTy ty, MsProperty property);

/* A field or payload written as a borrow copies as that borrow when its record is cloned: the copy is the same
 * record type, looking at the same value. */
static bool part_has(MsCheckProgram *program, MsTy part, MsProperty prop) {
  if (prop == MS_PROPERTY_CLONABLE && ms_ty_unref(&program->types, part) != part) return true;
  return property_in(program, part, prop);
}

static bool parts_have(MsCheckProgram *program, MsTy ty, MsProperty prop) {
  const MsDef *def = ms_check_def_of(program, ty);
  for (size_t i = 0; def != NULL && i < def->fields.len; i++) {
    if (!part_has(program, ms_check_part_type(program, ty, def, def->fields.ptr[i].ty), prop)) return false;
  }
  for (size_t i = 0; def != NULL && i < def->cases.len; i++) {
    for (size_t at = 0; at < def->cases.ptr[i].fields.len; at++) {
      if (!part_has(program, ms_check_part_type(program, ty, def, def->cases.ptr[i].fields.ptr[at].ty), prop)) return false;
    }
  }
  return true;
}

static bool args_have(MsCheckProgram *program, MsTy ty, MsProperty prop) {
  for (size_t i = 0; i < ms_ty_arg_count(&program->types, ty); i++) {
    if (!property_in(program, ms_ty_args(&program->types, ty)[i], prop)) return false;
  }
  return true;
}

static bool declares_clone(MsCheckProgram *program, MsTy ty) {
  const MsDef *def = ms_check_def_of(program, ty);
  const MsName clone = name_of(program, "clone");
  for (size_t i = 0; def != NULL && i < def->operations.len; i++) {
    const MsOperation *op = &def->operations.ptr[i];
    if (op->name == clone && ms_ty_result(&program->types, op->ty) == program->symbols.ptr[def->symbol].ty) return true;
  }
  MsMethodMatchList found = {0};
  bool any = false;
  ms_check_find_source_method(program, ty, clone, &found);
  for (size_t i = 0; i < found.len && !any; i++) any = found.ptr[i].entry != NULL && ms_ty_result(&program->types, found.ptr[i].ty) == ty;
  ms_method_match_list_free(&found);
  return any;
}

static bool look_record_within(const MsCheckProgram *program, MsTy ty, int depth) {
  if (depth > 8) return false;
  if (ms_ty_is(&program->types, ty, MS_BUILTIN_Ref)) return true; /* a stored borrow, wherever it is written */
  for (size_t i = 0; i < ms_ty_arg_count(&program->types, ty); i++) {
    if (look_record_within(program, ms_ty_args(&program->types, ty)[i], depth + 1)) return true;
  }
  const MsTyRow *row = ms_ty_row(&program->types, ty);
  if ((row->kind != MS_TY_TYPE && row->kind != MS_TY_ALTERNATIVE) || row->def == 0) return false;
  const MsDef *def = ms_defs_get(&program->defs, row->def);
  if (row->kind == MS_TY_ALTERNATIVE) {
    for (size_t k = 0; k < def->cases.len; k++) {
      for (size_t f = 0; f < def->cases.ptr[k].fields.len; f++) {
        if (look_record_within(program, def->cases.ptr[k].fields.ptr[f].ty, depth + 1)) return true;
      }
    }
    return false;
  }
  const MsDecl *decl = program->symbols.ptr[def->symbol].decl;
  for (uint32_t i = 0; decl != NULL && decl->kind == MS_D_TYPE && i < decl->u.type.fields.len; i++) {
    const MsTypeRef *w = decl->u.type.fields.ptr[i]->ty;
    if ((w != NULL && w->is_ref) || (i < def->fields.len && look_record_within(program, def->fields.ptr[i].ty, depth + 1))) return true;
  }
  return false;
}

bool ms_check_look_record(const MsCheckProgram *program, MsTy ty) { return look_record_within(program, ty, 0); }

static bool clonable(MsCheckProgram *program, MsTy ty) {
  const MsTyTable *types = &program->types;
  switch (ms_ty_kind(types, ty)) {
  case MS_TY_VARIABLE: {
    const MsTyVariable *rec = ms_ty_variable(&program->types, ty);
    for (size_t i = 0; i < rec->bounds.len; i++) {
      const MsTy b = rec->bounds.ptr[i];
      if (ms_ty_is(types, b, MS_BUILTIN_Clonable) || ms_ty_is(types, b, MS_BUILTIN_Data) || ms_ty_is(types, b, MS_BUILTIN_Hashable)) return true;
    }
    return false;
  }
  case MS_TY_CONTRACT: return !ms_ty_is(types, ty, MS_BUILTIN_Closeable);
  case MS_TY_FUNCTION: case MS_TY_PRIMITIVE: return true;
  default: break;
  }
  const MsDef *def = ms_check_def_of(program, ty);
  if (def != NULL && (has_marker(program, def, "clonable") || has_marker(program, def, "data"))) return true;
  if (ms_check_closeable(program, ty) || ms_check_look_record(program, ty)) return false;
  if (ms_ty_kind(types, ty) == MS_TY_NATIVE) return (ms_ty_is(types, ty, MS_BUILTIN_Decimal) || declares_clone(program, ty)) && args_have(program, ty, MS_PROPERTY_CLONABLE);
  if (ms_check_drops(program, ty)) return declares_clone(program, ty) && args_have(program, ty, MS_PROPERTY_CLONABLE);
  return def != NULL ? parts_have(program, ty, MS_PROPERTY_CLONABLE) : true;
}

bool ms_check_decided_by_method(MsCheckProgram *program, MsTy ty, MsProperty property) {
  return property == MS_PROPERTY_EQUAL ? has_own_method(program, ty, "equals", 1, MS_BUILTIN_Bool, true)
                                       : has_own_method(program, ty, "hash", 0, MS_BUILTIN_Int, false);
}

static bool compute(MsCheckProgram *program, MsTy ty, MsProperty prop) {
  static const MsBuiltin BUILTINS[] = {MS_BUILTIN_Equal, MS_BUILTIN_Hashable, MS_BUILTIN_Clonable, MS_BUILTIN_Data};
  const MsTyTable *types = &program->types;
  if (prop == MS_PROPERTY_CLONABLE) return clonable(program, ty);
  if (ms_ty_kind(types, ty) == MS_TY_VARIABLE) {
    const MsTyVariable *rec = ms_ty_variable(&program->types, ty);
    for (size_t i = 0; i < rec->bounds.len; i++) {
      const MsTy b = rec->bounds.ptr[i];
      if (ms_ty_is(types, b, BUILTINS[prop]) || (ms_ty_is(types, b, MS_BUILTIN_Hashable) && prop == MS_PROPERTY_EQUAL)) return true;
    }
    return false;
  }
  if (ms_check_decided_by_method(program, ty, prop)) {
    return prop != MS_PROPERTY_HASHABLE || (!ms_check_holds_resource(program, ty) && property_in(program, ty, MS_PROPERTY_EQUAL));
  }
  if (prop == MS_PROPERTY_HASHABLE && ms_check_decided_by_method(program, ty, MS_PROPERTY_EQUAL)) return false;
  switch (ms_ty_kind(types, ty)) {
  case MS_TY_FUNCTION: case MS_TY_CONTRACT: return false;
  case MS_TY_PRIMITIVE: return !ms_builtin_is_float(ms_ty_builtin(types, ty)) || prop != MS_PROPERTY_HASHABLE;
  default: break;
  }
  const MsBuiltin b = ms_ty_builtin(types, ty);
  if (b == MS_BUILTIN_Decimal || b == MS_BUILTIN_Bytes) return true;
  if (b == MS_BUILTIN_Array) return args_have(program, ty, prop);
  if (b == MS_BUILTIN_List || b == MS_BUILTIN_Map || b == MS_BUILTIN_Set) return prop != MS_PROPERTY_HASHABLE && args_have(program, ty, prop);
  if (b == MS_BUILTIN_BigInt || b == MS_BUILTIN_Regex || b == MS_BUILTIN_Timestamp) return prop == MS_PROPERTY_EQUAL && b != MS_BUILTIN_Regex;
  if (ms_ty_kind(types, ty) == MS_TY_NATIVE) return false;
  return ms_check_def_of(program, ty) != NULL && parts_have(program, ty, prop);
}

static const MsPropertyKey *find_key(const MsPropertyKeyList *list, MsTy ty, MsProperty prop) {
  for (size_t i = 0; i < list->len; i++) if (list->ptr[i].ty == ty && list->ptr[i].property == (uint8_t)prop) return &list->ptr[i];
  return NULL;
}

static bool property_in(MsCheckProgram *program, MsTy ty, MsProperty property) {
  if (ms_ty_is_invalid(&program->types, ty) || ty == MS_TY_NONE) return true;
  /* A borrow reads the value it borrows, so it compares and hashes as that value. It makes no copy of it: a list
   * of borrows is cloned by the method that copies each value (`List[&T].clone()`). */
  const MsTy borrowed = ms_ty_unref(&program->types, ty);
  if (borrowed != ty) return (property == MS_PROPERTY_EQUAL || property == MS_PROPERTY_HASHABLE) && property_in(program, borrowed, property);
  if (property == MS_PROPERTY_DATA) {
    MsStrBuild path = ms_strbuild_new();
    MsDataReason reason;
    MsTy part;
    const bool held = !ms_check_data_blocker(program, ty, &path, &reason, &part);
    ms_strbuild_free(&path);
    return held;
  }
  if ((property == MS_PROPERTY_HASHABLE || property == MS_PROPERTY_CLONABLE) && ms_check_holds_resource(program, ty)) return false;
  MsPropertyMemo *memo = &program->properties;
  const uint64_t key = (uint64_t)ty << 2 | (uint64_t)property;
  const MsHeld *known = ms_property_answers_get(&memo->done, key);
  if (known != NULL && known->stamp == program->methods.len) return known->result;
  if (find_key(&memo->active, ty, property) != NULL) return property != MS_PROPERTY_HASHABLE;
  ms_property_key_list_push(&memo->active, (MsPropertyKey){.ty = ty, .property = (uint8_t)property});
  const bool result = compute(program, ty, property);
  ms_property_key_list_truncate(&memo->active, memo->active.len - 1);
  if (memo->active.len == 0) {
    ms_property_answers_put(&memo->done, key, (MsHeld){.stamp = (uint32_t)program->methods.len, .result = result});
  }
  return result;
}

bool ms_check_property(MsCheckProgram *program, MsTy ty, MsProperty property) { return property_in(program, ty, property); }

/* ---- effect directive reading ---- */

void ms_directives_free(MsDirectives *d) {
  ms_span_list_free(&d->declared);
  ms_span_list_free(&d->allow);
  ms_span_list_free(&d->words);
  ms_directive_bad_list_free(&d->bad);
}

static MsSpan after_prefix(MsSpan text, const char *prefix) {
  const size_t len = ms_span_of_text(prefix).len;
  return ms_span_of(text.ptr + len, text.len - len);
}

static void push_bad(MsDirectives *d, size_t offset, uint32_t line_no, MsSpan rest) {
  ms_directive_bad_list_push(&d->bad, (MsDirectiveBad){.pos = {(uint32_t)offset, line_no, 1}, .text = rest});
}

static void read_line(MsDirectives *d, MsSpan line, size_t offset, uint32_t line_no) {
  const MsSpan text = ms_span_trim(line);
  if (!ms_span_starts_with_text(text, "// ms:")) return;
  const MsSpan rest = ms_span_trim(after_prefix(text, "// ms:"));
  if (ms_span_starts_with_text(rest, "allow_effect ")) {
    const MsSpan arg = ms_span_trim(after_prefix(rest, "allow_effect "));
    if (arg.len == 0) { push_bad(d, offset, line_no, rest); return; }
    ms_span_list_push(&d->allow, arg);
    d->has_allow = true;
  } else if (ms_span_starts_with_text(rest, "words ")) {
    ms_span_list_push(&d->words, ms_span_trim(after_prefix(rest, "words ")));
  } else if (ms_span_starts_with_text(rest, "effect ")) {
    const MsSpan arg = ms_span_trim(after_prefix(rest, "effect "));
    if (arg.len == 0) { push_bad(d, offset, line_no, rest); return; }
    ms_span_list_push(&d->declared, arg);
  } else if (!ms_span_is_text(rest, "data") && !ms_span_is_text(rest, "clonable") &&
             !ms_span_starts_with_text(rest, "status ") && !ms_span_starts_with_text(rest, "words ") &&
             !ms_span_starts_with_text(rest, "allow ")) {  /* `allow <lint code> <reason>`: read by tooling/lint_settings.c */
    push_bad(d, offset, line_no, rest);
  }
}

static MsSpan line_at(MsSpan source, size_t at, size_t *next) {
  size_t end = at;
  while (end < source.len && source.ptr[end] != '\n') end++;
  *next = end < source.len ? end + 1 : source.len + 1;
  size_t len = end - at;
  if (len > 0 && source.ptr[at + len - 1] == '\r') len--;
  return ms_span_of(source.ptr + at, len);
}

MsDirectives ms_directives_header(MsSpan source) {
  MsDirectives found = {0};
  size_t end = 0, next = 0;
  while (end <= source.len && ms_span_starts_with_text(ms_span_trim(line_at(source, end, &next)), "//")) end = next;
  if (end == 0 || end > source.len || ms_span_trim(line_at(source, end, &next)).len != 0) return found;
  uint32_t line_no = 1;
  for (size_t cursor = 0; cursor < end; line_no++) { read_line(&found, line_at(source, cursor, &next), cursor, line_no); cursor = next; }
  return found;
}

uint32_t *ms_line_starts(MsArena *arena, MsSpan source, uint32_t *count) {
  const uint8_t *const text = (const uint8_t *)source.ptr, *const end = source.len == 0 ? text : text + source.len;
  uint32_t lines = 1;
  for (const uint8_t *nl = text; nl < end && (nl = __builtin_memchr(nl, '\n', (size_t)(end - nl))) != NULL; nl++) lines++;
  uint32_t *starts = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, lines);
  uint32_t line = 1;
  starts[0] = 0;
  for (const uint8_t *nl = text; nl < end && (nl = __builtin_memchr(nl, '\n', (size_t)(end - nl))) != NULL; nl++) {
    starts[line++] = (uint32_t)(nl + 1 - text);
  }
  *count = lines;
  return starts;
}

MsDirectives ms_directives_above(MsSpan source, const uint32_t *line_starts, uint32_t line_count, uint32_t line) {
  MsDirectives found = {0};
  const size_t above = line > 0 ? line - 1 : 0;
  if (above == 0) return found;
  uint32_t cur_line = (uint32_t)above;
  size_t start = above - 1 < line_count ? line_starts[above - 1] : SIZE_MAX;
  while (start != SIZE_MAX) {
    size_t next = 0;
    const MsSpan text = line_at(source, start, &next);
    if (!ms_span_starts_with_text(ms_span_trim(text), "//")) break;
    read_line(&found, text, start, cur_line);
    if (start == 0) break;
    start--;
    while (start > 0 && source.ptr[start - 1] != '\n') start--;
    if (cur_line > 1) cur_line--;
  }
  return found;
}
