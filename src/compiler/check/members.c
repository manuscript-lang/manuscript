/* compiler/check/members.c: the diagnostic for a member a value does not have.
 *
 * The message names the receiver, then the hint the oracle gives first of: an optional or result used as its
 * payload, a near miss, the members the type has (all of them when there are at most 40, else those that start
 * with the same letter). */
#include "compiler/syntax/parse.h"
#include "compiler/check/body.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/call_internal.h"
#include "compiler/check/methods.h"

/* The fields, operations and methods of `receiver`. */
static void member_names(Body *body, MsTy receiver, MsSpanList *out) {
  MsCheckProgram *program = body->program;
  const size_t first = out->len;
  const MsDef *def = body_def(body, receiver);
  if (def != NULL && ms_ty_kind(&program->types, receiver) == MS_TY_TYPE) {
    for (size_t index = 0; index < def->fields.len; index++) {
      ms_span_list_push(out, ms_names_span(program->names, def->fields.ptr[index].name));
    }
  }
  for (size_t index = 0; def != NULL && index < def->operations.len; index++) {
    ms_span_list_push(out, ms_names_span(program->names, def->operations.ptr[index].name));
  }
  ms_check_native_names(program, receiver, out);
  for (size_t index = 0; index < program->methods.len; index++) {
    const MsMethodEntry *entry = &program->methods.ptr[index];
    MsTyList bound = {0};
    for (uint32_t at = 0; at < entry->shared; at++) {
      ms_ty_list_push(&bound, MS_TY_NONE);
    }
    if (ms_check_unify(&program->types, entry->receiver, receiver, entry->variables.ptr, entry->shared, bound.ptr) &&
        ms_check_bounds_satisfied(program, entry->variables.ptr, entry->shared, bound.ptr)) {
      ms_span_list_push(out, ms_names_span(program->names, entry->name));
    }
    ms_ty_list_free(&bound);
  }
  /* A primitive has no `clone` member (it is copied), and a String is its own text, so `to_string` is not listed. */
  const bool primitive = ms_ty_kind(&program->types, receiver) == MS_TY_PRIMITIVE;
  const bool text = ms_ty_is(&program->types, receiver, MS_BUILTIN_String);
  size_t kept = first;
  for (size_t index = first; index < out->len; index++) {
    if (!(primitive && ms_span_is_text(out->ptr[index], "clone")) &&
        !(text && ms_span_is_text(out->ptr[index], "to_string"))) {
      out->ptr[kept++] = out->ptr[index];
    }
  }
  out->len = kept;
}

/* Whether `names` holds `name`. */
static bool has_name(const MsSpanList *names, MsSpan name) {
  for (size_t index = 0; index < names->len; index++) {
    if (ms_span_equal(names->ptr[index], name)) {
      return true;
    }
  }
  return false;
}

static size_t unique_count(const MsSpanList *names) {
  size_t count = 0;
  for (size_t index = 0; index < names->len; index++) {
    bool seen = false;
    for (size_t at = 0; at < index && !seen; at++) {
      seen = ms_span_equal(names->ptr[at], names->ptr[index]);
    }
    count += seen ? 0 : 1;
  }
  return count;
}

/* The hint for an optional or result whose payload has the member: unwrap it first. */
static bool payload_hint(Body *body, MsTy receiver, MsSpan name, bool field, MsStrBuild *out) {
  const MsTyTable *types = &body->program->types;
  const bool optional = ms_ty_is(types, receiver, MS_BUILTIN_Nullable);
  if ((!optional && !ms_ty_is(types, receiver, MS_BUILTIN_Result)) || ms_ty_arg_count(types, receiver) == 0) {
    return false;
  }
  const MsTy payload = ms_ty_args(types, receiver)[0];
  MsSpanList names = {0};
  member_names(body, payload, &names);
  const bool has = has_name(&names, name);
  ms_span_list_free(&names);
  if (!has) {
    return false;
  }
  ms_check_appendf(body->program, out, "; the value is a %s of %T, which has %S",
                   optional ? "nullable" : "Result", payload, name);
  if (optional && field) { /* only a name narrows */
    ms_check_appendf(body->program, out,
                     ": a field is not narrowed by a null test, so bind it to a name first, as in `x := a.b` then `if x != null { x.%S }`, or write `x or default`",
                     name);
    return true;
  }
  ms_strbuild_append_text(out, ": unwrap it first with ");
  ms_strbuild_append_text(out, optional ? "`if x != null { ... }` or `x or default`"
                                        : "`x?` inside a fn that returns Result, `if value := x { ... }` or x.get_or(default)");
  return true;
}

static bool name_in_list(MsSpan name, const char *const *names) {
  for (size_t index = 0; names[index] != NULL; index++) {
    if (ms_span_is_text(name, names[index])) {
      return true;
    }
  }
  return false;
}

#define NAME_IN(name, ...) name_in_list(name, (const char *const[]){__VA_ARGS__, NULL})

/* Habits from other languages, in the order the oracle tries them: a name the module declares as a function, an
 * optional or result read as in other languages, `is_none` on a value that cannot be none. */
static bool habit_before_payload(Body *body, MsTy receiver, MsName id, MsSpan name, MsStrBuild *out) {
  const MsTyTable *types = &body->program->types;
  const MsSymbol *symbol = body_find_symbol(body, id);
  if (symbol != NULL && symbol->kind == MS_SYMBOL_FN) {
    ms_check_appendf(body->program, out,
                     "; %S is a function here, not a method of %T: call it as %S(value) with the value as an argument, or declare it as a method with `fn %T.%S()`",
                     name, receiver, name, receiver, name);
    return true;
  }
  const bool optional = ms_ty_is(types, receiver, MS_BUILTIN_Nullable);
  const bool result = ms_ty_is(types, receiver, MS_BUILTIN_Result);
  const char *fix = NULL;
  if (optional && (NAME_IN(name, "unwrap", "expect", "value", "unwrap_or") || NAME_IN(name, "unwrap_or_else", "or_default", "unwrap_or_default"))) {
    fix = "read a nullable with `x or default` or `if x != null { ... }`";
  } else if (optional && NAME_IN(name, "map_or", "is_some_and", "flatten", "filter")) {
    fix = "test a nullable with `if x != null { ... }` or give it a default with `x or default`";
  } else if (result && (NAME_IN(name, "unwrap", "expect", "unwrap_or", "unwrap_or_else") || NAME_IN(name, "unwrap_or_default"))) {
    fix = "read a Result with `x?` inside a fn that returns Result, x.get_or(default), x.get_or_else(create) for a lazy fallback, or `if value := x { ... }`";
  } else if (result && NAME_IN(name, "unwrap_err", "err", "ok")) {
    fix = "inspect a Result with `if value := x { ... }` or is_error()";
  }
  if (fix != NULL) {
    ms_check_appendf(body->program, out, "; %s", fix);
    return true;
  }
  if (!optional && !result && NAME_IN(name, "is_none", "is_some")) {
    ms_check_appendf(body->program, out,
                     "; a value of type %T is never null here. xs[i] returns the element and faults when i is out of range: use xs.get_or(i, default) for a fallback, or check i against xs.length() first",
                     receiver);
    return true;
  }
  return false;
}

static const char *const MEMBER_SYNONYMS[][4] = {
    {"byte_length", "length"}, {"len", "length", "scalar_length"}, {"size", "length", "scalar_length"},
    {"count", "length", "scalar_length"}, {"length", "scalar_length"}, {"push", "append", "add"}, {"add", "append"},
    {"insert", "append", "add"}, {"delete", "remove"}, {"decode", "to_string"}, {"toString", "to_string"},
    {"to_text", "to_string"}, {"includes", "contains"}, {"has", "contains"}, {"indexOf", "index_of"},
    {"find_index", "index_of"}, {"reduce", "fold"}, {"each", "for_each"}, {"substring", "slice", "view"},
    {"substr", "slice", "view"}, {"charAt", "scalar_at"}, {"char_at", "scalar_at"}, {"sort", "sorted"},
    {"trim_left", "trim_start"}, {"trim_right", "trim_end"}, {"to_upper", "upper"}, {"to_lower", "lower"},
    {"to_uppercase", "upper"}, {"to_lowercase", "lower"}, {"toUpperCase", "upper"}, {"toLowerCase", "lower"},
    {"trimStart", "trim_start"}, {"trimEnd", "trim_end"}, {"to_int", "parse_int", "truncate_to_int"},
    {"replace_all", "replace"}, {"replace_n", "replace", "replace_first"},
};

/* Appends `'x'` for each name the receiver has that the written name is a habit for, joined by " or ". */
static bool synonym_hint(MsSpan name, const MsSpanList *names, MsStrBuild *out) {
  MsStrBuild snake = ms_strbuild_new();
  for (size_t index = 0; index < name.len; index++) {
    const char c = (char)name.ptr[index];
    if (c >= 'A' && c <= 'Z') {
      ms_strbuild_append_text(&snake, "_");
      const char lower[2] = {(char)(c - 'A' + 'a'), 0};
      ms_strbuild_append_text(&snake, lower);
    } else {
      const char same[2] = {c, 0};
      ms_strbuild_append_text(&snake, same);
    }
  }
  MsStrBuild found = ms_strbuild_new();
  size_t count = 0;
  const bool has_upper = ms_strbuild_length(&snake) != name.len;
  if (has_upper && has_name(names, ms_strbuild_span(&snake))) {
    ms_strbuild_append_text(&found, "'");
    ms_strbuild_append(&found, ms_strbuild_span(&snake));
    ms_strbuild_append_text(&found, "'");
    count++;
  }
  for (size_t row = 0; row < MS_COUNT_OF(MEMBER_SYNONYMS); row++) {
    if (!ms_span_is_text(name, MEMBER_SYNONYMS[row][0])) {
      continue;
    }
    for (size_t at = 1; at < 4 && MEMBER_SYNONYMS[row][at] != NULL; at++) {
      for (size_t index = 0; index < names->len; index++) {
        if (ms_span_is_text(names->ptr[index], MEMBER_SYNONYMS[row][at])) {
          ms_strbuild_append_text(&found, count++ == 0 ? "'" : " or '");
          ms_strbuild_append_text(&found, MEMBER_SYNONYMS[row][at]);
          ms_strbuild_append_text(&found, "'");
        }
      }
    }
  }
  if (count != 0) {
    ms_strbuild_append_text(out, "; did you mean ");
    ms_strbuild_append(out, ms_strbuild_span(&found));
    ms_strbuild_append_text(out, "?");
  }
  ms_strbuild_free(&snake);
  ms_strbuild_free(&found);
  return count != 0;
}

/* The renames and habits that follow the payload hint: `some`/`every`, `Map.set`, then synonyms. */
static bool habit_after_payload(Body *body, MsTy receiver, MsSpan name, const MsSpanList *names, MsStrBuild *out) {
  const MsTyTable *types = &body->program->types;
  const bool collection = ms_ty_is(types, receiver, MS_BUILTIN_List) || ms_ty_is(types, receiver, MS_BUILTIN_Map) ||
                          ms_ty_is(types, receiver, MS_BUILTIN_Set);
  if (collection && (ms_span_is_text(name, "some") || ms_span_is_text(name, "every"))) {
    ms_strbuild_append_text(out, "; ");
    ms_strbuild_append(out, name);
    ms_strbuild_append_text(out, "(predicate) is now ");
    ms_strbuild_append_text(out, ms_span_is_text(name, "some") ? "any" : "all");
    ms_strbuild_append_text(out, "(predicate)");
    return true;
  }
  if (ms_ty_is(types, receiver, MS_BUILTIN_List) && ms_span_is_text(name, "get")) {
    ms_strbuild_append_text(out, "; a List has no `get`, write xs[i] (an index out of range faults), or xs.get_or(i, default) for a fallback");
    return true;
  }
  if (ms_ty_is(types, receiver, MS_BUILTIN_Map) && ms_span_is_text(name, "set")) {
    ms_strbuild_append_text(out, "; write m[key] = value or m.add(key, value) to insert or replace a Map entry; "
                                 "available: ");
    ms_suggest_list(out, names, names->len);
    return true;
  }
  return synonym_hint(name, names, out);
}

static void append_available(MsStrBuild *out, const MsSpanList *names, MsSpan name) {
  const size_t total = unique_count(names);
  if (total <= 40) {
    ms_strbuild_append_text(out, "; available: ");
    ms_suggest_list(out, names, 40);
    return;
  }
  MsSpanList same = {0};
  for (size_t index = 0; index < names->len; index++) {
    if (name.len != 0 && names->ptr[index].len != 0 && names->ptr[index].ptr[0] == name.ptr[0]) {
      ms_span_list_push(&same, names->ptr[index]);
    }
  }
  if (same.len != 0) {
    ms_strbuild_append_text(out, "; available starting with '");
    ms_strbuild_append(out, (MsSpan){name.ptr, 1});
    ms_strbuild_append_text(out, "': ");
    ms_suggest_list(out, &same, same.len);
    ms_strbuild_printf(out, "; %zu members in total", total);
  } else {
    ms_strbuild_append_text(out, "; available: ");
    ms_suggest_list(out, names, 40);
  }
  ms_span_list_free(&same);
}

/* A method of the receiver's type constructor whose implementation needs a bound the receiver's arguments lack:
 * "max requires Plain to be Comparable; ...". Appends the reason and returns true when it finds one. */
/* The name of an interface in scope that declares the operation `name` (`Clonable` for `clone`), or `Contract` as a
 * placeholder when none does. An interface the type variable's own name hides (`Box[Named Named]`) is out of scope. */
static MsSpan declaring_interface(const Body *body, MsTy variable, MsName name) {
  const MsCheckProgram *program = body->program;
  for (size_t index = 1; index < program->symbols.len; index++) {
    const MsSymbol *symbol = &program->symbols.ptr[index];
    const MsDef *def = symbol->kind == MS_SYMBOL_TYPE && symbol->def != 0 ? ms_defs_get(&program->defs, symbol->def) : NULL;
    if (def == NULL || def->kind != MS_TY_CONTRACT || body_find_symbol(body, symbol->name) != symbol ||
        symbol->name == ms_ty_row(&program->types, variable)->name) {
      continue;
    }
    for (size_t at = 0; at < def->operations.len; at++) {
      if (def->operations.ptr[at].name == name) {
        return ms_names_span(program->names, symbol->name);
      }
    }
  }
  return (MsSpan){0};
}

static bool unmet_member_bound(Body *body, MsTy receiver, MsName name, MsStrBuild *out) {
  MsCheckProgram *program = body->program;
  MsTyTable *types = &program->types;
  for (size_t index = 0; index < program->methods.len; index++) {
    const MsMethodEntry *entry = &program->methods.ptr[index];
    if (entry->name != name) {
      continue;
    }
    MsTyList bound = {0};
    for (uint32_t at = 0; at < entry->shared; at++) {
      ms_ty_list_push(&bound, MS_TY_NONE);
    }
    if (!ms_check_unify(types, entry->receiver, receiver, entry->variables.ptr, entry->shared, bound.ptr)) {
      ms_ty_list_free(&bound);
      continue;
    }
    for (uint32_t at = 0; at < entry->shared; at++) {
      const MsTy actual = bound.ptr[at];
      const MsTyVariable *record = ms_ty_variable(types, entry->variables.ptr[at]);
      for (size_t each = 0; actual != MS_TY_NONE && record != NULL && each < record->bounds.len; each++) {
        const MsTy wanted = ms_ty_subst(types, record->bounds.ptr[each], entry->variables.ptr, bound.ptr, entry->shared);
        if (ms_check_implements(program, actual, wanted)) {
          continue;
        }
        ms_check_appendf(program, out, "; %N requires %T to be %T; ", name, actual, wanted);
        if (ms_ty_kind(types, actual) == MS_TY_VARIABLE) {
          ms_check_appendf(program, out, "declare %T %T on the enclosing function", actual, wanted);
        } else {
          ms_check_unsatisfied_message(program, actual, wanted, "use a type that implements it", out);
        }
        ms_ty_list_free(&bound);
        return true;
      }
    }
    ms_ty_list_free(&bound);
  }
  return false;
}

void body_report_unknown_member(Body *body, const MsExpr *member, MsTy receiver) {
  const MsTyTable *types = &body->program->types;
  if (body->quiet || holds_invalid(types, receiver, 6)) {
    return;
  }
  const MsSpan name = ms_names_span(body->program->names, member->u.member.name);
  if (ms_span_is_text(name, MS_INDEX_SET)) { /* `data[0] = v` on a type with no `set` operation */
    ms_check_reportf(body->program, body->module, member->pos, MS_CHECK_TYPE,
                     "index assignment requires a List[T] or Map[K, V]; Bytes and String are immutable, build a new value instead");
    return;
  }
  MsStrBuild unmet_msg = ms_strbuild_new(); /* a method whose receiver bound is unmet is explained even if the name is standard */
  const bool unmet = unmet_member_bound(body, receiver, member->u.member.name, &unmet_msg);
  if ((name.len != 0 && name.ptr[0] == '[') ||
      (!unmet && ms_ty_kind(types, receiver) != MS_TY_PRIMITIVE && ms_check_standard_operation(body->program, member->u.member.name, receiver))) {
    ms_strbuild_free(&unmet_msg);
    return;
  }
  const char *removed = ms_ty_is(types, receiver, MS_BUILTIN_Nullable) ? body_removed_nullable_method(name) : NULL;
  if (removed != NULL) {
    ms_check_reportf(body->program, body->module, member->pos, MS_CHECK_TYPE,
                     "a nullable has no method `%S`; write `%s`", name, removed);
    ms_strbuild_free(&unmet_msg);
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(body->program, &text, "unknown or ambiguous member %S on %T", name, receiver);
  MsSpanList names = {0};
  member_names(body, receiver, &names);
  if (unmet) {
    ms_strbuild_append(&text, ms_strbuild_span(&unmet_msg));
  } else if (habit_before_payload(body, receiver, member->u.member.name, name, &text)) {
    /* a habit from another language */
  } else if (!payload_hint(body, receiver, name, member->u.member.left->kind == MS_E_MEMBER, &text) && !habit_after_payload(body, receiver, name, &names, &text)) {
    if (ms_suggest_did_you_mean(&text, name, &names)) {
      if (unique_count(&names) <= 40) {
        append_available(&text, &names, name);
      }
    } else if (names.len != 0) {
      append_available(&text, &names, name);
    } else {
      const MsTyVariable *variable =
          ms_ty_kind(types, receiver) == MS_TY_VARIABLE ? ms_ty_variable(&body->program->types, receiver) : NULL;
      const MsSpan bound = variable != NULL ? declaring_interface(body, receiver, member->u.member.name) : (MsSpan){0};
      if (variable != NULL && variable->bounds.len != 0) {
        ms_check_appendf(body->program, &text, "; no bound of %T declares it: add ", receiver);
        if (bound.len == 0) {
          ms_strbuild_append_text(&text, "an interface that does to its bounds");
        } else { /* `Clonable` to its bounds, as in `[T Comparable & Clonable]` */
          ms_check_appendf(body->program, &text, "`%S` to its bounds, as in `[%T", bound, receiver);
          for (size_t at = 0; at < variable->bounds.len; at++) {
            ms_check_appendf(body->program, &text, "%s%T", at == 0 ? " " : " & ", variable->bounds.ptr[at]);
          }
          ms_check_appendf(body->program, &text, " & %S]`", bound);
        }
        ms_strbuild_append_text(&text, ", or call it on a concrete type");
      } else if (variable != NULL) {
        const MsSpan named = bound.len != 0 ? bound : ms_span_of_text("Contract");
        ms_check_appendf(body->program, &text,
                         "; %T has no bound, so it has no operations: bound it where it is declared, as in `fn f[%T %S]` for a function or `fn var Repository[%T %S].add` for a method of a generic type",
                         receiver, receiver, named, receiver, named);
      } else {
        ms_strbuild_append_text(&text, "; this type has no fields or operations");
      }
    }
  }
  ms_span_list_free(&names);
  ms_strbuild_free(&unmet_msg);
  /* An operation that returns its Result directly has nothing to wait for: drop `.wait()`. */
  const bool wait = ms_ty_is(types, receiver, MS_BUILTIN_Result) && ms_span_is_text(name, "wait");
  if (wait) {
    ms_strbuild_append_text(&text, "; this call returns its Result directly, not a Promise, so drop `.wait()`");
  }
  ms_check_report(body->program, body->module, member->pos, MS_CHECK_RESOLUTION, ms_strbuild_finish(&text));
  const MsSpan source = body->program->modules.ptr[body->module].source;
  const size_t after = (size_t)member->pos.offset + name.len;
  if (wait && member->pos.offset > 0 && after + 2 <= source.len && source.ptr[after] == '(' &&
      source.ptr[after + 1] == ')') {
    const MsPos from = {member->pos.offset - 1, member->pos.line, member->pos.column - 1};
    const MsPos to = {(uint32_t)after + 2, member->pos.line, member->pos.column + (uint32_t)name.len + 2};
    ms_check_attach_fix(body->program, from, to, ms_string_from_span(ms_span_of_text("")));
  }
}

/* ---- type-qualified members (`Type.Case`) ---- */

/* `Type.name` or `Type.name(...)` where the type cannot have the case written: an interface, nullable, or a type with no
 * cases (the call form says it has no static members). Reports and returns true; false leaves the name to the caller. */
bool body_report_type_member(Body *body, MsPos pos, MsTy owner, MsName name, bool call) {
  const MsTyTable *types = &body->program->types;
  const MsDef *def = body_def(body, owner);
  const bool optional = ms_ty_is(types, owner, MS_BUILTIN_Nullable);
  const bool contract = ms_ty_kind(types, owner) == MS_TY_CONTRACT;
  /* a primitive (`Int.parse`) has no declaration, so no cases or static members either */
  const bool primitive = def == NULL && ms_builtin_primitive(ms_names_span(body->program->names, ms_ty_row(types, owner)->name)) != MS_BUILTIN_NONE;
  const bool bare = primitive || (call && def != NULL && def->cases.len == 0 && !contract && !optional);
  if (!optional && !contract && !bare) {
    return false;
  }
  if (body->quiet) {
    return true;
  }
  if (optional) {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_RESOLUTION,
                     "Nullable has no qualified cases; write null or the plain value where a T? is expected, and put the type on the binding, e.g. x Int? := null");
  } else if (contract) {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_RESOLUTION,
                     "%T is an interface, not an alternative; declare a concrete type with the methods %T lists, then construct that concrete type",
                     owner, owner);
  } else {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_RESOLUTION,
                     "%T has no cases or static members, so `%T.%N%s does not exist; if %N is a module function, import it and call %N(...); if it is a method, call it on a value",
                     owner, owner, name, call ? "(...)`" : "`", name, name);
  }
  return true;
}

/* `Int.name` or `Int.name(...)`: `left` names a primitive type, which has no cases or static members. Reports and
 * returns true; false when `left` names no primitive. */
bool body_report_primitive_member(Body *body, const MsExpr *left, MsPos pos, MsName name, bool call) {
  const MsBuiltin builtin = ms_builtin_primitive(ms_names_span(body->program->names, left->u.sym));
  if (builtin == MS_BUILTIN_NONE) {
    return false;
  }
  const MsTy owner = body_primitive(body, builtin);
  body_set_type(body, left->id, owner);
  return body_report_type_member(body, pos, owner, name, call);
}

/* `Type.name` or `Type.name(...)` where the type has no such case: an enum lists its cases, any other type has none to
 * name. The bare form adds that a case with a payload needs the call. */
void body_report_unknown_case(Body *body, MsPos pos, MsName name, MsTy owner, bool call) {
  const MsDef *def = body_def(body, owner);
  if (body->quiet || (call && (def == NULL || def->cases.len == 0))) {
    return;
  }
  if (def == NULL || def->cases.len == 0) {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_RESOLUTION,
                     "%N has no member %N; a type name is followed only by an enum case",
                     ms_ty_row(&body->program->types, owner)->name, name);
    return;
  }
  MsSpanList names = {0};
  for (size_t index = 0; index < def->cases.len; index++) {
    ms_span_list_push(&names, ms_names_span(body->program->names, def->cases.ptr[index].name));
  }
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(body->program, &text, "%s %N of %T; cases: ",
                   call ? "unknown alternative case" : "unknown or non-nullary alternative case", name, owner);
  ms_suggest_list(&text, &names, 12);
  if (!call) {
    ms_strbuild_append_text(&text, " (cases with payloads need call syntax)");
  }
  ms_check_report(body->program, body->module, pos, MS_CHECK_RESOLUTION, ms_strbuild_finish(&text));
  ms_span_list_free(&names);
}

/* An unapplied case whose type arguments nothing fixes: reported where the statement ends without them. */
void body_report_uninferred_case(Body *body, const MsExpr *expr, MsTy owner) {
  if (body->quiet) {
    return;
  }
  const MsName type_name = ms_ty_row(&body->program->types, owner)->name;
  ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                   "cannot infer the type arguments of %N for this case; annotate the binding or write them, e.g. %N[Int].%N",
                   type_name, type_name, expr->u.member.name);
}
