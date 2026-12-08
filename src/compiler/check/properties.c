/* compiler/check/properties.c: Equal, Hashable, Clonable and Data from a type's shape (see properties.h). */
#include "compiler/check/properties.h"
#include "base/alloc.h"
#include "base/chars.h"
#include "compiler/check/effects_directives.h"
#include "compiler/check/program.h"
#include "compiler/project/project.h"

bool ms_property_of_builtin(MsBuiltin builtin, MsProperty *out) {
  switch (builtin) {
  case MS_BUILTIN_Equal:
    *out = MS_PROPERTY_EQUAL;
    return true;
  case MS_BUILTIN_Hashable:
    *out = MS_PROPERTY_HASHABLE;
    return true;
  case MS_BUILTIN_Clonable:
    *out = MS_PROPERTY_CLONABLE;
    return true;
  case MS_BUILTIN_Data:
    *out = MS_PROPERTY_DATA;
    return true;
  default:
    return false;
  }
}

void ms_property_memo_free(MsPropertyMemo *memo) {
  ms_property_key_list_free(&memo->active);
  ms_property_key_list_free(&memo->done);
  ms_held_list_free(&memo->held);
  ms_shape_map_free(&memo->shapes);
  ms_ty_list_free(&memo->shared_sets);
  ms_word_list_free(&memo->std_types);
}

/* ---- the parts of a type ---- */

const MsDef *ms_check_def_of(const MsCheckProgram *program, MsTy ty) {
  const MsTyRow *row = ms_ty_row(&program->types, ty);
  const bool nominal = row->kind == MS_TY_TYPE || row->kind == MS_TY_ALTERNATIVE || row->kind == MS_TY_NATIVE;
  return nominal && row->def != 0 ? ms_defs_get(&program->defs, row->def) : NULL;
}

/* `field` as the type `ty` has it: the definition's variables replaced by `ty`'s arguments. */
MsTy ms_check_part_type(MsCheckProgram *program, MsTy ty, const MsDef *def, MsTy field) {
  if (def->variables.len == 0 || def->variables.len != ms_ty_arg_count(&program->types, ty)) {
    return field;
  }
  return ms_ty_subst(&program->types, field, def->variables.ptr, ms_ty_args(&program->types, ty),
                     def->variables.len);
}

bool ms_check_def_opaque(const MsCheckProgram *program, const MsDef *def) {
  const MsDecl *decl = def != NULL ? program->symbols.ptr[def->symbol].decl : NULL;
  return decl != NULL &&
         ((decl->kind == MS_D_TYPE && decl->u.type.opaque) || (decl->kind == MS_D_ENUM && decl->u.enumeration.opaque));
}

/* Whether a bundled type carries `// ms: <word>` among the comment lines directly above its declaration. */
static bool has_marker(const MsCheckProgram *program, const MsDef *def, const char *word) {
  const MsSymbol *symbol = &program->symbols.ptr[def->symbol];
  const MsSpan file = ms_names_span(program->names, program->modules.ptr[symbol->module].id);
  MsSpan name = {0};
  MsStdSource source = {0};
  if (!ms_span_starts_with_text(file, "@std/") || !ms_span_slice(file, 5, file.len, &name) ||
      !ms_std_source_find(name, &source) || symbol->decl == NULL) {
    return false;
  }
  size_t end = symbol->decl->pos.offset < source.text.len ? symbol->decl->pos.offset : source.text.len;
  while (end > 0 && source.text.ptr[end - 1] != '\n') {
    end--;
  }
  while (end > 0) {
    size_t start = end - 1;
    while (start > 0 && source.text.ptr[start - 1] != '\n') {
      start--;
    }
    const MsSpan line = ms_span_trim(ms_span_of(source.text.ptr + start, end - 1 - start));
    if (!ms_span_starts_with_text(line, "//")) {
      return false;
    }
    const MsSpan text = ms_span_trim(ms_span_of(line.ptr + 2, line.len - 2));
    MsStrBuild marker = ms_strbuild_new();
    ms_strbuild_append_text(&marker, "ms: ");
    ms_strbuild_append_text(&marker, word);
    const bool found = ms_span_equal(text, ms_strbuild_span(&marker));
    ms_strbuild_free(&marker);
    if (found) {
      return true;
    }
    end = start;
  }
  return false;
}

/* ---- methods that decide a property ---- */

static MsName name_of(MsCheckProgram *program, const char *text) {
  return ms_names_intern(program->names, ms_span_of_text(text));
}

/* Matches of the method `name` on `ty` that are its own. */
static bool has_own_method(MsCheckProgram *program, MsTy ty, const char *name, size_t params, MsBuiltin result,
                           bool param_is_self) {
  MsMethodMatchList found = {0};
  bool any = false;
  ms_check_find_method(program, ty, name_of(program, name), &found);
  for (size_t index = 0; index < found.len && !any; index++) {
    const MsTy signature = found.ptr[index].ty;
    any = found.ptr[index].entry != NULL && ms_ty_param_count(&program->types, signature) == params &&
          ms_ty_is(&program->types, ms_ty_result(&program->types, signature), result) &&
          (!param_is_self || ms_ty_params(&program->types, signature)[0].ty == ty);
  }
  ms_method_match_list_free(&found);
  return any;
}

static bool has_json_encoder(MsCheckProgram *program, MsTy ty) {
  return has_own_method(program, ty, "to_json", 0, MS_BUILTIN_JsonValue, false);
}

/* A `close` that takes nothing and returns Void or `Void!`. */
static bool close_method(MsCheckProgram *program, MsTy ty) {
  MsMethodMatchList found = {0};
  bool any = false;
  ms_check_find_method(program, ty, name_of(program, "close"), &found);
  for (size_t index = 0; index < found.len && !any; index++) {
    const MsTy signature = found.ptr[index].ty;
    const MsTy result = ms_ty_result(&program->types, signature);
    any = ms_ty_param_count(&program->types, signature) == 0 && ms_ty_is(&program->types, result, MS_BUILTIN_Result) &&
          ms_ty_arg_count(&program->types, result) == 2 &&
          ms_ty_is(&program->types, ms_ty_args(&program->types, result)[0], MS_BUILTIN_Void) &&
          ms_ty_is(&program->types, ms_ty_args(&program->types, result)[1], MS_BUILTIN_Error);
  }
  ms_method_match_list_free(&found);
  return any;
}

bool ms_check_closeable(MsCheckProgram *program, MsTy ty) {
  const MsTyKind kind = ms_ty_kind(&program->types, ty);
  if (kind == MS_TY_CONTRACT || kind == MS_TY_VARIABLE) {
    return close_method(program, ty);
  }
  if (program->properties.closeable == MS_TY_NONE) {
    for (MsSymbolId id = 1; id < program->symbols.len; id++) {
      if (program->symbols.ptr[id].kind == MS_SYMBOL_TYPE &&
          ms_ty_is(&program->types, program->symbols.ptr[id].ty, MS_BUILTIN_Closeable)) {
        program->properties.closeable = program->symbols.ptr[id].ty;
        break;
      }
    }
  }
  return program->properties.closeable != MS_TY_NONE && ms_check_implements(program, ty, program->properties.closeable);
}

/* Whether `ty` is, or holds, a closeable value anywhere in its arguments, fields or cases. */
static bool holds_resource(MsCheckProgram *program, MsTy ty, MsTyList *seen) {
  for (size_t index = 0; index < seen->len; index++) {
    if (seen->ptr[index] == ty) {
      return false;
    }
  }
  ms_ty_list_push(seen, ty);
  bool found = ms_check_closeable(program, ty);
  for (size_t index = 0; !found && index < ms_ty_arg_count(&program->types, ty); index++) {
    found = holds_resource(program, ms_ty_args(&program->types, ty)[index], seen);
  }
  const MsDef *def = ms_check_def_of(program, ty);
  for (size_t index = 0; !found && def != NULL && index < def->fields.len; index++) {
    found = holds_resource(program, ms_check_part_type(program, ty, def, def->fields.ptr[index].ty), seen);
  }
  for (size_t index = 0; !found && def != NULL && index < def->cases.len; index++) {
    for (size_t at = 0; !found && at < def->cases.ptr[index].fields.len; at++) {
      found = holds_resource(program, ms_check_part_type(program, ty, def, def->cases.ptr[index].fields.ptr[at].ty), seen);
    }
  }
  return found;
}

bool ms_check_holds_resource(MsCheckProgram *program, MsTy ty) {
  MsHeldList *held = &program->properties.held;
  const uint32_t stamp = (uint32_t)program->methods.len + 1;
  if (ty < held->len && held->ptr[ty].stamp == stamp) {
    return held->ptr[ty].result;
  }
  MsTyList seen = {0};
  const bool found = holds_resource(program, ty, &seen);
  ms_ty_list_free(&seen);
  while (held->len <= ty) {
    ms_held_list_push(held, (MsHeld){0});
  }
  held->ptr[ty] = (MsHeld){.stamp = stamp, .result = found};
  return found;
}

/* ---- Data ---- */

static bool blocked(MsDataReason why, MsTy ty, MsDataReason *reason, MsTy *part) {
  *reason = why;
  *part = ty;
  return true;
}

static bool data_walk(MsCheckProgram *program, MsTy ty, MsStrBuild *path, MsTyList *visiting, MsDataReason *reason,
                      MsTy *part);

/* Walks one field: its name joins the path while it is searched. */
static bool data_field(MsCheckProgram *program, MsTy owner, const MsDef *def, const MsTyParam *field, MsStrBuild *path,
                       MsTyList *visiting, MsDataReason *reason, MsTy *part) {
  const size_t mark = ms_strbuild_length(path);
  if (mark > 0) {
    ms_strbuild_append_byte(path, '.');
  }
  ms_strbuild_append(path, ms_names_span(program->names, field->name));
  if (data_walk(program, ms_check_part_type(program, owner, def, field->ty), path, visiting, reason, part)) {
    return true;
  }
  path->bytes.len = mark;
  return false;
}

static bool data_walk(MsCheckProgram *program, MsTy ty, MsStrBuild *path, MsTyList *visiting, MsDataReason *reason,
                      MsTy *part) {
  const MsTyTable *types = &program->types;
  if (ms_ty_is_invalid(types, ty) || ty == MS_TY_NONE) {
    return false;
  }
  switch (ms_ty_kind(types, ty)) {
  case MS_TY_VARIABLE: {
    const MsTyVariable *record = ms_ty_variable(&program->types, ty);
    for (size_t index = 0; index < record->bounds.len; index++) {
      if (ms_ty_is(types, record->bounds.ptr[index], MS_BUILTIN_Data)) {
        return false;
      }
    }
    return blocked(MS_DATA_UNBOUNDED, ty, reason, part);
  }
  case MS_TY_PRIMITIVE:
    return ms_ty_is(types, ty, MS_BUILTIN_Never) ? blocked(MS_DATA_NEVER, ty, reason, part) : false;
  case MS_TY_FUNCTION:
    return blocked(MS_DATA_FUNCTION, ty, reason, part);
  case MS_TY_CONTRACT:
    return blocked(MS_DATA_INTERFACE, ty, reason, part);
  default:
    break;
  }
  const MsTy *args = ms_ty_args(types, ty);
  const size_t count = ms_ty_arg_count(types, ty);
  if (ms_ty_is(types, ty, MS_BUILTIN_List)) {
    return count > 0 && data_walk(program, args[0], path, visiting, reason, part);
  }
  if (ms_ty_is(types, ty, MS_BUILTIN_Map) && count > 0 && ms_ty_is(types, args[0], MS_BUILTIN_String)) {
    return count > 1 && data_walk(program, args[1], path, visiting, reason, part);
  }
  if (ms_ty_is(types, ty, MS_BUILTIN_Map) || ms_ty_is(types, ty, MS_BUILTIN_Set)) {
    return blocked(MS_DATA_COLLECTION, ty, reason, part);
  }
  const MsDef *def = ms_check_def_of(program, ty);
  if (ms_ty_kind(types, ty) == MS_TY_NATIVE) {
    return def != NULL && has_marker(program, def, "data") ? false : blocked(MS_DATA_HANDLE, ty, reason, part);
  }
  if (ms_check_def_opaque(program, def)) {
    return blocked(MS_DATA_OPAQUE, ty, reason, part);
  }
  if (ms_check_closeable(program, ty)) {
    return blocked(MS_DATA_RESOURCE, ty, reason, part);
  }
  if ((def != NULL && has_marker(program, def, "data")) || has_json_encoder(program, ty)) {
    return false;
  }
  for (size_t index = 0; index < visiting->len; index++) {
    if (visiting->ptr[index] == ty) {
      return false;
    }
  }
  ms_ty_list_push(visiting, ty);
  bool found = false;
  for (size_t index = 0; def != NULL && !found && index < def->fields.len; index++) {
    found = data_field(program, ty, def, &def->fields.ptr[index], path, visiting, reason, part);
  }
  for (size_t index = 0; def != NULL && !found && index < def->cases.len; index++) {
    for (size_t at = 0; !found && at < def->cases.ptr[index].fields.len; at++) {
      found = data_field(program, ty, def, &def->cases.ptr[index].fields.ptr[at], path, visiting, reason, part);
    }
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

void ms_check_data_message(const MsCheckProgram *program, MsTy ty, MsDataReason reason, MsTy part, MsSpan path,
                           MsStrBuild *out) {
  static const char *const WHAT[] = {"a resource (Closeable)",
                                     "a function",
                                     "an interface value",
                                     "a runtime handle",
                                     "a type parameter with no Data bound",
                                     "a Set or a Map whose key is not a String, which has no portable form",
                                     "Never, which has no value",
                                     "opaque"};
  static const char *const FIX[] = {"send a path or an id and reopen it on the other side",
                                    "send the data the function would compute",
                                    "send the plain data behind it",
                                    "send plain data instead",
                                    NULL,
                                    "send a List, a Map[String, T], or a JsonValue object",
                                    "use Void or a real type",
                                    "return a plain value from the module that declares it"};
  ms_ty_show(out, program->names, &program->types, ty);
  ms_strbuild_append_text(out, " does not satisfy Data; ");
  if (path.len > 0) {
    ms_strbuild_append_text(out, "field ");
    ms_strbuild_append(out, path);
    ms_strbuild_append_text(out, " is ");
    ms_ty_show(out, program->names, &program->types, part);
    ms_strbuild_append_text(out, ", ");
  } else {
    ms_strbuild_append_text(out, "it is ");
  }
  ms_strbuild_append_text(out, WHAT[reason]);
  ms_strbuild_append_text(out, "; ");
  if (FIX[reason] != NULL) {
    ms_strbuild_append_text(out, FIX[reason]);
    return;
  }
  ms_strbuild_append_text(out, "add `");
  ms_ty_show(out, program->names, &program->types, part);
  ms_strbuild_append_text(out, ": Data` to the type parameter");
}

/* ---- the properties ---- */

static bool property_in(MsCheckProgram *program, MsTy ty, MsProperty property);

static MsBuiltin property_builtin(MsProperty property) {
  static const MsBuiltin builtins[] = {MS_BUILTIN_Equal, MS_BUILTIN_Hashable, MS_BUILTIN_Clonable, MS_BUILTIN_Data};
  return builtins[property];
}

/* A bound that makes a variable Clonable: Data and Hashable hold no resource or function either. */
static bool implies_clonable(const MsTyTable *types, MsTy bound) {
  return ms_ty_is(types, bound, MS_BUILTIN_Clonable) || ms_ty_is(types, bound, MS_BUILTIN_Data) ||
         ms_ty_is(types, bound, MS_BUILTIN_Hashable);
}

/* Whether every field and case payload of `ty` has `property`. */
static bool parts_have(MsCheckProgram *program, MsTy ty, MsProperty property) {
  const MsDef *def = ms_check_def_of(program, ty);
  for (size_t index = 0; def != NULL && index < def->fields.len; index++) {
    if (!property_in(program, ms_check_part_type(program, ty, def, def->fields.ptr[index].ty), property)) {
      return false;
    }
  }
  for (size_t index = 0; def != NULL && index < def->cases.len; index++) {
    for (size_t at = 0; at < def->cases.ptr[index].fields.len; at++) {
      if (!property_in(program, ms_check_part_type(program, ty, def, def->cases.ptr[index].fields.ptr[at].ty), property)) {
        return false;
      }
    }
  }
  return true;
}

static bool args_have(MsCheckProgram *program, MsTy ty, MsProperty property) {
  for (size_t index = 0; index < ms_ty_arg_count(&program->types, ty); index++) {
    if (!property_in(program, ms_ty_args(&program->types, ty)[index], property)) {
      return false;
    }
  }
  return true;
}

/* A native declares an infallible `clone` of its own, as an operation of its definition or as a method. */
static bool declares_clone(MsCheckProgram *program, MsTy ty) {
  const MsDef *def = ms_check_def_of(program, ty);
  const MsName clone = name_of(program, "clone");
  for (size_t index = 0; def != NULL && index < def->operations.len; index++) {
    const MsOperation *operation = &def->operations.ptr[index];
    if (operation->name == clone && ms_ty_result(&program->types, operation->ty) == program->symbols.ptr[def->symbol].ty) {
      return true;
    }
  }
  MsMethodMatchList found = {0};
  bool any = false;
  ms_check_find_source_method(program, ty, clone, &found);
  for (size_t index = 0; index < found.len && !any; index++) {
    any = found.ptr[index].entry != NULL && ms_ty_result(&program->types, found.ptr[index].ty) == ty;
  }
  ms_method_match_list_free(&found);
  return any;
}

/* A record looks at another value when a field is written `&T`, or a field is itself such a record. */
static bool look_record_within(const MsCheckProgram *program, MsTy ty, int depth) {
  if (depth > 8) {
    return false;
  }
  /* a list, optional or other generic instance of a look holds views too: `List[Ref]` looks at what its items look at */
  for (size_t index = 0; index < ms_ty_arg_count(&program->types, ty); index++) {
    if (look_record_within(program, ms_ty_args(&program->types, ty)[index], depth + 1)) {
      return true;
    }
  }
  const MsTyRow *row = ms_ty_row(&program->types, ty);
  if ((row->kind != MS_TY_TYPE && row->kind != MS_TY_ALTERNATIVE) || row->def == 0) {
    return false;
  }
  const MsDef *def = ms_defs_get(&program->defs, row->def);
  if (row->kind == MS_TY_ALTERNATIVE) {
    for (size_t kase = 0; kase < def->cases.len; kase++) {
      for (size_t field = 0; field < def->cases.ptr[kase].fields.len; field++) {
        if (look_record_within(program, def->cases.ptr[kase].fields.ptr[field].ty, depth + 1)) {
          return true;
        }
      }
    }
    return false;
  }
  const MsDecl *decl = program->symbols.ptr[def->symbol].decl;
  for (uint32_t index = 0; decl != NULL && decl->kind == MS_D_TYPE && index < decl->u.type.fields.len; index++) {
    const MsTypeRef *written = decl->u.type.fields.ptr[index]->ty;
    if ((written != NULL && written->is_ref) ||
        (index < def->fields.len && look_record_within(program, def->fields.ptr[index].ty, depth + 1))) {
      return true;
    }
  }
  return false;
}

bool ms_check_look_record(const MsCheckProgram *program, MsTy ty) {
  return look_record_within(program, ty, 0);
}

static bool clonable(MsCheckProgram *program, MsTy ty) {
  const MsTyTable *types = &program->types;
  switch (ms_ty_kind(types, ty)) {
  case MS_TY_VARIABLE: {
    const MsTyVariable *record = ms_ty_variable(&program->types, ty);
    for (size_t index = 0; index < record->bounds.len; index++) {
      if (implies_clonable(types, record->bounds.ptr[index])) {
        return true;
      }
    }
    return false;
  }
  case MS_TY_CONTRACT:
    return !ms_ty_is(types, ty, MS_BUILTIN_Closeable);
  case MS_TY_FUNCTION:
    return true; /* a function value never changes once made, so a copy shares it */
  case MS_TY_PRIMITIVE:
    return true;
  default:
    break;
  }
  const MsDef *def = ms_check_def_of(program, ty);
  if (def != NULL && (has_marker(program, def, "clonable") || has_marker(program, def, "data"))) {
    return true;
  }
  if (ms_check_closeable(program, ty) || ms_check_look_record(program, ty)) {
    return false; /* a record with a `&` field looks at a value it does not own, so a copy has nothing to keep */
  }
  if (ms_ty_kind(types, ty) == MS_TY_NATIVE) {
    return (ms_ty_is(types, ty, MS_BUILTIN_Decimal) || declares_clone(program, ty)) &&
           args_have(program, ty, MS_PROPERTY_CLONABLE);
  }
  return def != NULL ? parts_have(program, ty, MS_PROPERTY_CLONABLE) : true;
}

/* The own method `equals(other: Self) Bool` or `hash() Int` decides Equal or Hashable for the type. */
bool ms_check_decided_by_method(MsCheckProgram *program, MsTy ty, MsProperty property) {
  if (property == MS_PROPERTY_EQUAL) {
    return has_own_method(program, ty, "equals", 1, MS_BUILTIN_Bool, true);
  }
  return has_own_method(program, ty, "hash", 0, MS_BUILTIN_Int, false);
}

static bool compute(MsCheckProgram *program, MsTy ty, MsProperty property) {
  const MsTyTable *types = &program->types;
  if (property == MS_PROPERTY_CLONABLE) {
    return clonable(program, ty);
  }
  if (ms_ty_kind(types, ty) == MS_TY_VARIABLE) {
    const MsTyVariable *record = ms_ty_variable(&program->types, ty);
    for (size_t index = 0; index < record->bounds.len; index++) {
      const MsTy bound = record->bounds.ptr[index];
      if (ms_ty_is(types, bound, property_builtin(property)) ||
          (ms_ty_is(types, bound, MS_BUILTIN_Hashable) && property == MS_PROPERTY_EQUAL)) {
        return true;
      }
    }
    return false;
  }
  if (ms_check_decided_by_method(program, ty, property)) {
    return property != MS_PROPERTY_HASHABLE ||
           (!ms_check_holds_resource(program, ty) && property_in(program, ty, MS_PROPERTY_EQUAL));
  }
  if (property == MS_PROPERTY_HASHABLE && ms_check_decided_by_method(program, ty, MS_PROPERTY_EQUAL)) {
    return false; /* its own equality needs its own hash */
  }
  switch (ms_ty_kind(types, ty)) {
  case MS_TY_FUNCTION:
  case MS_TY_CONTRACT:
    return false;
  case MS_TY_PRIMITIVE:
    return !ms_builtin_is_float(ms_ty_builtin(types, ty)) || property != MS_PROPERTY_HASHABLE;
  default:
    break;
  }
  const MsBuiltin builtin = ms_ty_builtin(types, ty);
  if (builtin == MS_BUILTIN_Decimal || builtin == MS_BUILTIN_Bytes) {
    return true;
  }
  if (builtin == MS_BUILTIN_List || builtin == MS_BUILTIN_Map || builtin == MS_BUILTIN_Set) {
    return property != MS_PROPERTY_HASHABLE && args_have(program, ty, property);
  }
  if (builtin == MS_BUILTIN_BigInt || builtin == MS_BUILTIN_Regex || builtin == MS_BUILTIN_Timestamp) {
    return property == MS_PROPERTY_EQUAL && builtin != MS_BUILTIN_Regex;
  }
  if (ms_ty_kind(types, ty) == MS_TY_NATIVE) {
    return false;
  }
  return ms_check_def_of(program, ty) != NULL && parts_have(program, ty, property);
}

static const MsPropertyKey *find_key(const MsPropertyKeyList *list, MsTy ty, MsProperty property) {
  for (size_t index = 0; index < list->len; index++) {
    if (list->ptr[index].ty == ty && list->ptr[index].property == (uint8_t)property) {
      return &list->ptr[index];
    }
  }
  return NULL;
}

static bool property_in(MsCheckProgram *program, MsTy ty, MsProperty property) {
  if (ms_ty_is_invalid(&program->types, ty) || ty == MS_TY_NONE) {
    return true;
  }
  if (property == MS_PROPERTY_DATA) {
    MsStrBuild path = ms_strbuild_new();
    MsDataReason reason;
    MsTy part;
    const bool held = !ms_check_data_blocker(program, ty, &path, &reason, &part);
    ms_strbuild_free(&path);
    return held;
  }
  if ((property == MS_PROPERTY_HASHABLE || property == MS_PROPERTY_CLONABLE) && ms_check_holds_resource(program, ty)) {
    return false;
  }
  MsPropertyMemo *memo = &program->properties;
  const MsPropertyKey *known = find_key(&memo->done, ty, property);
  if (known != NULL && known->methods == program->methods.len) {
    return known->result;
  }
  if (find_key(&memo->active, ty, property) != NULL) {
    return property != MS_PROPERTY_HASHABLE; /* equality copes with cycles; hashing needs an acyclic shape */
  }
  ms_property_key_list_push(&memo->active, (MsPropertyKey){.ty = ty, .property = (uint8_t)property});
  const bool result = compute(program, ty, property);
  ms_property_key_list_truncate(&memo->active, memo->active.len - 1);
  if (memo->active.len == 0) { /* an answer computed under an assumed ancestor must not outlive it */
    ms_property_key_list_push(&memo->done, (MsPropertyKey){.ty = ty, .property = (uint8_t)property, .result = result,
                                                           .methods = (uint32_t)program->methods.len});
  }
  return result;
}

bool ms_check_property(MsCheckProgram *program, MsTy ty, MsProperty property) {
  return property_in(program, ty, property);
}

/* ---- effect directive reading (from effects_directives.c) ---- */

void ms_directives_free(MsDirectives *directives) {
  ms_span_list_free(&directives->declared);
  ms_span_list_free(&directives->allow);
  ms_span_list_free(&directives->words);
  ms_directive_bad_list_free(&directives->bad);
}

static MsSpan after(MsSpan text, const char *prefix) {
  const size_t len = ms_span_of_text(prefix).len;
  return ms_span_of(text.ptr + len, text.len - len);
}

static bool is_known_internal_directive(MsSpan rest) {
  return ms_span_is_text(rest, "data") || ms_span_is_text(rest, "clonable") ||
         ms_span_starts_with_text(rest, "status ") || ms_span_starts_with_text(rest, "words ");
}

static void push_bad(MsDirectives *directives, size_t offset, uint32_t line_no, MsSpan rest) {
  ms_directive_bad_list_push(&directives->bad, (MsDirectiveBad){.pos = {(uint32_t)offset, line_no, 1}, .text = rest});
}

/* Records the directive on one comment line, if it is one. */
static void read_line(MsDirectives *directives, MsSpan line, size_t offset, uint32_t line_no) {
  const MsSpan text = ms_span_trim(line);
  if (!ms_span_starts_with_text(text, "// ms:")) {
    return;
  }
  const MsSpan rest = ms_span_trim(after(text, "// ms:"));
  if (ms_span_starts_with_text(rest, "allow_effect ")) {
    const MsSpan arg = ms_span_trim(after(rest, "allow_effect "));
    if (arg.len == 0) {
      push_bad(directives, offset, line_no, rest);
      return;
    }
    ms_span_list_push(&directives->allow, arg);
    directives->has_allow = true;
  } else if (ms_span_starts_with_text(rest, "words ")) {
    ms_span_list_push(&directives->words, ms_span_trim(after(rest, "words ")));
  } else if (ms_span_starts_with_text(rest, "effect ")) {
    const MsSpan arg = ms_span_trim(after(rest, "effect "));
    if (arg.len == 0) {
      push_bad(directives, offset, line_no, rest);
      return;
    }
    ms_span_list_push(&directives->declared, arg);
  } else if (!is_known_internal_directive(rest)) {
    push_bad(directives, offset, line_no, rest);
  }
}

/* The line starting at `at` without its newline (and CR); `next` is where the following line starts. */
static MsSpan line_at(MsSpan source, size_t at, size_t *next) {
  size_t end = at;
  while (end < source.len && source.ptr[end] != '\n') {
    end++;
  }
  *next = end < source.len ? end + 1 : source.len + 1;
  size_t length = end - at;
  if (length > 0 && source.ptr[at + length - 1] == '\r') {
    length--;
  }
  return ms_span_of(source.ptr + at, length);
}

MsDirectives ms_directives_header(MsSpan source) {
  MsDirectives found = {0};
  size_t end = 0, next = 0;
  while (end <= source.len && ms_span_starts_with_text(ms_span_trim(line_at(source, end, &next)), "//")) {
    end = next;
  }
  if (end == 0 || end > source.len || ms_span_trim(line_at(source, end, &next)).len != 0) {
    return found;
  }
  uint32_t line_no = 1;
  for (size_t cursor = 0; cursor < end; line_no++) {
    read_line(&found, line_at(source, cursor, &next), cursor, line_no);
    cursor = next;
  }
  return found;
}

uint32_t *ms_line_starts(MsArena *arena, MsSpan source, uint32_t *count) {
  uint32_t lines = 1;
  for (size_t at = 0; at < source.len; at++) {
    lines += source.ptr[at] == '\n' ? 1u : 0u;
  }
  uint32_t *starts = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, lines);
  uint32_t line = 1;
  starts[0] = 0;
  for (size_t at = 0; at < source.len; at++) {
    if (source.ptr[at] == '\n') {
      starts[line++] = (uint32_t)at + 1;
    }
  }
  *count = lines;
  return starts;
}

MsDirectives ms_directives_above(MsSpan source, const uint32_t *line_starts, uint32_t line_count, uint32_t line) {
  MsDirectives found = {0};
  const size_t above = line > 0 ? line - 1 : 0; /* the 0-based index of the line above the declaration, plus one */
  if (above == 0) {
    return found;
  }
  uint32_t cur_line = (uint32_t)above;
  size_t start = above - 1 < line_count ? line_starts[above - 1] : SIZE_MAX;
  while (start != SIZE_MAX) {
    size_t next = 0;
    const MsSpan text = line_at(source, start, &next);
    if (!ms_span_starts_with_text(ms_span_trim(text), "//")) {
      break;
    }
    read_line(&found, text, start, cur_line);
    if (start == 0) {
      break;
    }
    start--; /* the newline that ends the line above */
    while (start > 0 && source.ptr[start - 1] != '\n') {
      start--;
    }
    if (cur_line > 1) {
      cur_line--;
    }
  }
  return found;
}
