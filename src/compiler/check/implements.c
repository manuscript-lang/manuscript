/* compiler/check/implements.c: whether a type satisfies an interface.
 *
 * No declaration names the relationship: a type satisfies an interface when its own methods supply every
 * operation with the interface's exact signature, parameter names and `var`/`move` receiver mode. A type
 * variable satisfies the interfaces it is bounded by, a type set admits its members, and the built-in
 * scalars satisfy Comparable. Equal, Hashable, Clonable and Data are structural properties (properties.c). */
#include <stdio.h>

#include "base/alloc.h"
#include "base/cstr.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/methods.h"
#include "compiler/check/program.h"
#include "compiler/check/properties.h"

/* ---- types ---- */

MsTy ms_check_replace_type(MsTyTable *types, MsTy ty, MsTy from, MsTy to) {
  if (ty == from) {
    return to;
  }
  const MsTyRow row = *ms_ty_row(types, ty);
  if (row.arg_count == 0 && row.param_count == 0 && row.result == MS_TY_NONE) {
    return ty;
  }
  MsTyList args = {0};
  MsTyParamList params = {0};
  bool changed = false;
  for (uint32_t index = 0; index < row.arg_count; index++) {
    const MsTy before = types->args_pool.ptr[row.args_at + index];
    const MsTy after = ms_check_replace_type(types, before, from, to);
    changed = changed || after != before;
    ms_ty_list_push(&args, after);
  }
  for (uint32_t index = 0; index < row.param_count; index++) {
    MsTyParam param = types->params_pool.ptr[row.params_at + index];
    const MsTy after = ms_check_replace_type(types, param.ty, from, to);
    changed = changed || after != param.ty;
    param.ty = after;
    ms_ty_param_list_push(&params, param);
  }
  const MsTy result = row.result == MS_TY_NONE ? MS_TY_NONE : ms_check_replace_type(types, row.result, from, to);
  MsTy out = ty;
  if (changed || result != row.result) {
    const MsTyDesc desc = {.name = row.name, .id = row.id, .kind = (MsTyKind)row.kind,
                           .builtin = (MsBuiltin)row.builtin, .def = row.def, .args = args.ptr,
                           .arg_count = row.arg_count, .params = params.ptr, .param_count = row.param_count,
                           .result = result, .result_ref = row.result_ref};
    out = ms_ty_intern(types, &desc);
  }
  ms_ty_list_free(&args);
  ms_ty_param_list_free(&params);
  return out;
}

/* The definition of an interface type, or NULL for any other type. */
static const MsDef *contract_def(const MsCheckProgram *program, MsTy contract) {
  const MsTyRow *row = ms_ty_row(&program->types, contract);
  return row->kind == MS_TY_CONTRACT && row->def != 0 ? ms_defs_get(&program->defs, row->def) : NULL;
}

const MsOperation *ms_check_find_operation(const MsCheckProgram *program, MsTy contract, MsName name) {
  const MsDef *def = contract_def(program, contract);
  for (size_t index = 0; def != NULL && index < def->operations.len; index++) {
    if (def->operations.ptr[index].name == name) {
      return &def->operations.ptr[index];
    }
  }
  return NULL;
}

/* `Self` is the interface's own type, and may stand only as a whole parameter or result: the interface's name written
 * inside another type (`Transport!`) names the interface itself, and an implementation spells it the same way. */
static MsTy replace_self(MsTyTable *types, MsTy ty, MsTy own, MsTy implementor) {
  if (ty == own) {
    return implementor;
  }
  if (ms_ty_kind(types, ty) != MS_TY_FUNCTION) {
    return ty;
  }
  const MsTyRow row = *ms_ty_row(types, ty);
  MsTyParamList params = {0};
  for (uint32_t index = 0; index < row.param_count; index++) {
    MsTyParam param = types->params_pool.ptr[row.params_at + index];
    param.ty = param.ty == own ? implementor : param.ty;
    ms_ty_param_list_push(&params, param);
  }
  const MsTyDesc desc = {.name = row.name, .id = row.id, .kind = (MsTyKind)row.kind, .builtin = (MsBuiltin)row.builtin,
                         .def = row.def, .params = params.ptr, .param_count = row.param_count,
                         .result = row.result == own ? implementor : row.result, .result_ref = row.result_ref};
  const MsTy out = ms_ty_intern(types, &desc);
  ms_ty_param_list_free(&params);
  return out;
}

/* `ty` as an operation of `contract` sees it on `implementor`: `Self` is the implementor, the interface's type
 * arguments are bound. */
static MsTy bind_contract(MsCheckProgram *program, MsTy contract, MsTy ty, MsTy implementor) {
  const MsDef *def = contract_def(program, contract);
  const MsTy own = program->symbols.ptr[def->symbol].ty;
  const MsTy bound = replace_self(&program->types, ty, own, implementor);
  if (def->variables.len != ms_ty_arg_count(&program->types, contract)) {
    return bound;
  }
  return ms_ty_subst(&program->types, bound, def->variables.ptr, ms_ty_args(&program->types, contract),
                     def->variables.len);
}

MsTy ms_check_operation_type(MsCheckProgram *program, MsTy contract, const MsOperation *operation, MsTy implementor) {
  return bind_contract(program, contract, operation->ty, implementor);
}

/* ---- shape ---- */

/* The declaration of an interface operation: the method of the interface's syntax with the operation's node. */
static const MsMethod *operation_method(const MsCheckProgram *program, const MsDef *def, const MsOperation *operation) {
  const MsDecl *decl = program->symbols.ptr[def->symbol].decl;
  for (uint32_t index = 0; decl != NULL && index < decl->u.iface.methods.len; index++) {
    if (decl->u.iface.methods.ptr[index]->id == operation->decl.node) {
      return decl->u.iface.methods.ptr[index];
    }
  }
  return NULL;
}

const MsMethod *ms_check_operation_declaration(const MsCheckProgram *program, MsTy contract, const MsOperation *operation) {
  const MsDef *def = contract_def(program, contract);
  return def == NULL ? NULL : operation_method(program, def, operation);
}

/* `(name Type, ...) Result`, with `T!` for a Result over Error. */
static void append_signature(const MsCheckProgram *program, MsTy ty, MsStrBuild *out) {
  const MsTyTable *types = &program->types;
  ms_strbuild_append_byte(out, '(');
  for (size_t index = 0; index < ms_ty_param_count(types, ty); index++) {
    const MsTyParam *param = &ms_ty_params(types, ty)[index];
    ms_strbuild_append_text(out, index > 0 ? ", " : "");
    ms_strbuild_append_text(out, (param->flags & MS_PARAM_HOLD) != 0 ? "hold " : "");
    ms_strbuild_append_text(out, (param->flags & MS_PARAM_MOVE) != 0 ? "move " : "");
    ms_strbuild_append_text(out, (param->flags & MS_PARAM_VAR) != 0 ? "var " : "");
    ms_strbuild_append(out, ms_names_span(program->names, param->name));
    ms_strbuild_append_byte(out, ' ');
    ms_ty_show(out, program->names, types, param->ty);
  }
  ms_strbuild_append_text(out, ") ");
  ms_strbuild_append_text(out, ms_ty_result_ref(types, ty) ? "&" : "");
  const MsTy result = ms_ty_result(types, ty);
  if (ms_ty_is(types, result, MS_BUILTIN_Result) && ms_ty_arg_count(types, result) == 2 &&
      ms_ty_is(types, ms_ty_args(types, result)[1], MS_BUILTIN_Error)) {
    ms_ty_show(out, program->names, types, ms_ty_args(types, result)[0]);
    ms_strbuild_append_byte(out, '!');
    return;
  }
  ms_ty_show(out, program->names, types, result);
}

static void say(MsStrBuild *why, MsName name, const MsCheckProgram *program, const char *text) {
  if (why == NULL) {
    return;
  }
  ms_strbuild_append(why, ms_names_span(program->names, name));
  ms_strbuild_append_text(why, text);
}

static bool same_parameter_names(const MsMethod *left, const MsMethod *right) {
  if (left->func.params.len != right->func.params.len) {
    return true; /* the signatures differ in count: the type comparison reports it */
  }
  for (uint32_t index = 0; index < left->func.params.len; index++) {
    if (left->func.params.ptr[index]->name != right->func.params.ptr[index]->name) {
      return false;
    }
  }
  return true;
}

/* Why the method `own` does not meet the operation's declaration; false with the reason appended. */
static bool matches_declaration(const MsCheckProgram *program, MsName name, const MsMethod *own,
                                const MsMethod *want, MsStrBuild *why) {
  if (own == NULL || want == NULL) {
    say(why, name, program, " has no declaration to compare");
    return false;
  }
  if (own->consuming != want->consuming) {
    say(why, name, program,
        want->consuming ? " must take its receiver with `move`, as the interface does"
                        : " must not take its receiver with `move`; the interface borrows it");
    return false;
  }
  const bool want_ref = want->func.result != NULL && want->func.result->is_ref;
  const bool own_ref = own->func.result != NULL && own->func.result->is_ref;
  if (want_ref && !own_ref) { /* an implementation may borrow where the interface answers an owned value: the call copies */
    say(why, name, program, " must return a `&` result, as the interface does");
    return false;
  }
  if (!same_parameter_names(own, want)) {
    say(why, name, program, " must name its parameters like the interface");
    return false;
  }
  if (own->mutating && !want->mutating) {
    say(why, name, program, " must not be `fn var`");
    return false;
  }
  return true;
}

/* Whether the method's own type parameters carry the operation's bounds, position by position. */
static bool bounds_match(MsCheckProgram *program, MsTy receiver, MsTy contract, const MsOperation *operation,
                         const MsMethodEntry *entry) {
  const MsTy *own = entry->variables.ptr + entry->shared;
  for (size_t index = 0; index < operation->variables.len; index++) {
    const MsTyVariable *want = ms_ty_variable(&program->types, operation->variables.ptr[index]);
    const MsTyVariable *have = ms_ty_variable(&program->types, own[index]);
    if (want->bounds.len != have->bounds.len) {
      return false;
    }
    for (size_t at = 0; at < want->bounds.len; at++) {
      MsTy bound = bind_contract(program, contract, want->bounds.ptr[at], receiver);
      bound = ms_ty_subst(&program->types, bound, operation->variables.ptr, own, operation->variables.len);
      if (bound != have->bounds.ptr[at]) {
        return false;
      }
    }
  }
  return true;
}

/* Whether method type `actual` meets operation type `wanted`: exact parameter and result types, same `var`/`move`,
 * `actual` may borrow (`&`) where `wanted` owns (the call copies), and `actual` may omit `hold` where `wanted` holds. */
static bool operation_type_matches(const MsTyTable *types, MsTy actual, MsTy wanted) {
  if (actual == wanted) {
    return true;
  }
  if (ms_ty_kind(types, actual) != MS_TY_FUNCTION || ms_ty_kind(types, wanted) != MS_TY_FUNCTION ||
      ms_ty_param_count(types, actual) != ms_ty_param_count(types, wanted) ||
      ms_ty_result(types, actual) != ms_ty_result(types, wanted)) {
    return false;
  }
  const MsTyParam *a = ms_ty_params(types, actual);
  const MsTyParam *w = ms_ty_params(types, wanted);
  for (size_t index = 0; index < ms_ty_param_count(types, actual); index++) {
    if (a[index].ty != w[index].ty ||
        (a[index].flags & ~MS_PARAM_HOLD) != (w[index].flags & ~MS_PARAM_HOLD) ||
        ((a[index].flags & MS_PARAM_HOLD) != 0 && (w[index].flags & MS_PARAM_HOLD) == 0)) {
      return false;
    }
  }
  return true;
}

/* Whether the one operation is met; false with the reason appended (when `why` is non-NULL). */
static bool operation_met(MsCheckProgram *program, MsTy receiver, MsTy contract, const MsDef *def,
                          const MsOperation *operation, MsStrBuild *why) {
  MsMethodMatchList own = {0};
  ms_check_find_source_method(program, receiver, operation->name, &own);
  const MsMethod *declared = operation_method(program, def, operation);
  const size_t declared_count = operation->variables.len;
  const MsMethodMatch *chosen = NULL;
  bool met = false;
  if (own.len == 0 || (declared_count > 0 && own.len != 1)) {
    say(why, operation->name, program, " is missing");
  } else if (declared_count > 0 && own.ptr[0].entry->variables.len - own.ptr[0].entry->shared != declared_count) {
    say(why, operation->name, program, " must declare the same type parameters as the interface");
  } else if (declared_count > 0 && !bounds_match(program, receiver, contract, operation, own.ptr[0].entry)) {
    say(why, operation->name, program, " must bound its type parameters like the interface");
  } else {
    MsTy wanted = ms_check_operation_type(program, contract, operation, receiver);
    if (declared_count > 0) { /* the operation's variables are met by the method's, position by position */
      wanted = ms_ty_subst(&program->types, wanted, operation->variables.ptr,
                           own.ptr[0].entry->variables.ptr + own.ptr[0].entry->shared, declared_count);
    }
    for (size_t index = 0; index < own.len && chosen == NULL; index++) {
      if (operation_type_matches(&program->types, own.ptr[index].ty, wanted)) {
        chosen = &own.ptr[index]; /* methods of one name may differ by their receiver's bounds: the exact one wins */
      }
    }
    chosen = chosen != NULL ? chosen : (own.len == 1 ? &own.ptr[0] : NULL);
    if (chosen == NULL) {
      say(why, operation->name, program, " is missing");
    } else if (!operation_type_matches(&program->types, chosen->ty, wanted)) {
      if (why != NULL) {
        say(why, operation->name, program, " must be declared as fn ");
        ms_strbuild_append(why, ms_names_span(program->names, operation->name));
        append_signature(program, wanted, why);
      }
    } else {
      met = matches_declaration(program, operation->name, chosen->entry->source, declared, why);
    }
  }
  ms_method_match_list_free(&own);
  return met;
}

bool ms_check_shape_gap(MsCheckProgram *program, MsTy receiver, MsTy contract, MsStrBuild *why) {
  const MsTyKind kind = ms_ty_kind(&program->types, receiver);
  const MsDef *def = contract_def(program, contract);
  if ((kind != MS_TY_TYPE && kind != MS_TY_ALTERNATIVE && kind != MS_TY_NATIVE && kind != MS_TY_PRIMITIVE) ||
      def == NULL || def->operations.len == 0 || ms_ty_arg_count(&program->types, contract) != def->variables.len) {
    return false; /* shape does not apply */
  }
  for (size_t index = 0; index < def->operations.len; index++) {
    if (!operation_met(program, receiver, contract, def, &def->operations.ptr[index], why)) {
      return false;
    }
  }
  return true;
}

bool ms_check_shape_optional(MsCheckProgram *program, MsTy receiver, MsTy contract) {
  const MsTyKind kind = ms_ty_kind(&program->types, receiver);
  const MsDef *def = contract_def(program, contract);
  if ((kind != MS_TY_TYPE && kind != MS_TY_ALTERNATIVE && kind != MS_TY_NATIVE && kind != MS_TY_PRIMITIVE) || def == NULL) {
    return false;
  }
  bool met = true;
  for (size_t index = 0; met && index < def->operations.len; index++) {
    MsMethodMatchList own = {0};
    ms_check_find_source_method(program, receiver, def->operations.ptr[index].name, &own);
    const bool declared = own.len > 0;
    ms_method_match_list_free(&own);
    met = !declared || operation_met(program, receiver, contract, def, &def->operations.ptr[index], NULL);
  }
  return met;
}

/* ---- implements ---- */

static bool type_set_admits(MsTyTable *types, MsTy ty, MsTy set) {
  const MsTy *members = ms_ty_args(types, set);
  const size_t count = ms_ty_arg_count(types, set);
  if (ms_ty_kind(types, ty) == MS_TY_VARIABLE) {
    const MsTyVariable *record = ms_ty_variable(types, ty);
    for (size_t index = 0; index < record->bounds.len; index++) {
      const MsTy bound = record->bounds.ptr[index];
      bool all = ms_ty_is(types, bound, MS_BUILTIN_TypeSet) && ms_ty_arg_count(types, bound) > 0;
      for (size_t at = 0; all && at < ms_ty_arg_count(types, bound); at++) {
        bool found = false;
        for (size_t member = 0; member < count; member++) {
          found = found || members[member] == ms_ty_args(types, bound)[at];
        }
        all = found;
      }
      if (all) {
        return true;
      }
    }
    return false;
  }
  for (size_t index = 0; index < count; index++) {
    if (members[index] == ty) {
      return true;
    }
  }
  return false;
}

/* The standard types whose native comparison satisfies Comparable. */
static bool builtin_comparable(const MsTyTable *types, MsTy ty) {
  const MsBuiltin builtin = ms_ty_builtin(types, ty);
  return ms_builtin_is_int(builtin) || ms_builtin_is_float(builtin) || builtin == MS_BUILTIN_String ||
         builtin == MS_BUILTIN_Decimal || builtin == MS_BUILTIN_BigInt || builtin == MS_BUILTIN_Timestamp;
}

static size_t shape_slot(const MsPropertyMemo *memo, uint64_t key) {
  size_t at = (size_t)(key * 0x9E3779B97F4A7C15ull >> 32) & (memo->shape_cap - 1);
  while (memo->shapes[at].stamp != 0 && memo->shapes[at].key != key) {
    at = (at + 1) & (memo->shape_cap - 1);
  }
  return at;
}

static void shape_grow(MsPropertyMemo *memo) {
  MsShapeSlot *old = memo->shapes;
  const size_t old_cap = memo->shape_cap;
  memo->shape_cap = old_cap == 0 ? 256 : old_cap * 2;
  memo->shapes = ms_alloc_zeroed(memo->shape_cap * sizeof *memo->shapes);
  for (size_t index = 0; index < old_cap; index++) {
    if (old[index].stamp != 0) {
      memo->shapes[shape_slot(memo, old[index].key)] = old[index];
    }
  }
  ms_free(old);
}

/* Whether `receiver` meets the shape of `contract`, remembered until the method table grows. */
static bool shape_met(MsCheckProgram *program, MsTy receiver, MsTy contract) {
  MsPropertyMemo *memo = &program->properties;
  const uint64_t key = (uint64_t)receiver << 32 | contract;
  const uint32_t stamp = (uint32_t)program->methods.len + 1;
  if (memo->shape_cap != 0) {
    const MsShapeSlot *slot = &memo->shapes[shape_slot(memo, key)];
    if (slot->stamp == stamp && slot->key == key) {
      return slot->result;
    }
  }
  const bool met = ms_check_shape_gap(program, receiver, contract, NULL);
  if ((memo->shape_len + 1) * 2 > memo->shape_cap) {
    shape_grow(memo);
  }
  MsShapeSlot *slot = &memo->shapes[shape_slot(memo, key)];
  memo->shape_len += slot->stamp == 0;
  *slot = (MsShapeSlot){.key = key, .stamp = stamp, .result = met};
  return met;
}

bool ms_check_implements(MsCheckProgram *program, MsTy receiver, MsTy contract) {
  const MsTyTable *types = &program->types;
  if (ms_ty_row(types, receiver)->id == ms_ty_row(types, contract)->id) {
    return receiver == contract;
  }
  const MsBuiltin builtin = ms_ty_builtin(types, contract);
  MsProperty property = MS_PROPERTY_EQUAL;
  if (ms_property_of_builtin(builtin, &property)) {
    return ms_check_property(program, receiver, property);
  }
  if (builtin == MS_BUILTIN_TypeSet) {
    return type_set_admits(&program->types, receiver, contract);
  }
  if (ms_ty_kind(types, receiver) == MS_TY_VARIABLE) {
    const MsTyVariable *record = ms_ty_variable(&program->types, receiver);
    for (size_t index = 0; index < record->bounds.len; index++) {
      if (record->bounds.ptr[index] == contract) {
        return true;
      }
    }
    return false;
  }
  if (builtin == MS_BUILTIN_Comparable && builtin_comparable(types, receiver)) {
    return true;
  }
  return shape_met(program, receiver, contract);
}

/* ---- native operations (from native.c) ---- */

static void collect_shared_sets(MsCheckProgram *program);

/* The interface declared as `name` in the standard library, or MS_TY_NONE. */
static MsTy standard_interface(MsCheckProgram *program, const char *name) {
  MsPropertyMemo *memo = &program->properties;
  if (memo->shared_stamp != program->symbols.len + 1) {
    collect_shared_sets(program);
  }
  MsName wanted = MS_NAME_EMPTY;
  if (!ms_names_find(program->names, ms_span_of_text(name), &wanted)) {
    return MS_TY_NONE;
  }
  for (size_t index = 0; index + 1 < memo->std_types.len; index += 2) {
    const MsSymbol *symbol = &program->symbols.ptr[memo->std_types.ptr[index + 1]];
    if (memo->std_types.ptr[index] == wanted && symbol->ty != MS_TY_NONE &&
        ms_ty_kind(&program->types, symbol->ty) == MS_TY_CONTRACT) {
      return symbol->ty;
    }
  }
  return MS_TY_NONE;
}

/* The operation `name` of the standard interface `contract` applied to `receiver`, appended as a native match. */
static bool add_contract_operation(MsCheckProgram *program, MsTy contract, MsTy receiver, MsName name,
                                   MsMethodMatchList *out) {
  if (contract == MS_TY_NONE) {
    return false;
  }
  const MsDef *def = contract_def(program, contract);
  if (def != NULL && def->variables.len != 0) {
    contract = resolver_apply(program, contract, &receiver, 1);
  }
  const MsOperation *operation = ms_check_find_operation(program, contract, name);
  if (operation == NULL) {
    return false;
  }
  ms_method_match_list_push(out, (MsMethodMatch){
      .ty = ms_check_operation_type(program, contract, operation, receiver), .contract = contract,
      .operation = operation, .native = true});
  return true;
}

static bool add_operation(MsCheckProgram *program, const char *interface, MsTy receiver, MsName name,
                          MsMethodMatchList *out) {
  return add_contract_operation(program, standard_interface(program, interface), receiver, name, out);
}

/* The standard library's type symbols, by name in declaration order, and the standard interfaces bounded by a type set. */
static void collect_shared_sets(MsCheckProgram *program) {
  MsTyTable *types = &program->types;
  MsPropertyMemo *memo = &program->properties;
  ms_ty_list_clear(&memo->shared_sets);
  ms_word_list_clear(&memo->std_types);
  for (size_t index = 1; index < program->symbols.len; index++) {
    const MsSymbol *symbol = &program->symbols.ptr[index];
    if (symbol->kind != MS_SYMBOL_TYPE || ms_check_is_user_module(program, symbol->module)) {
      continue;
    }
    ms_word_list_push(&memo->std_types, symbol->name);
    ms_word_list_push(&memo->std_types, (uint32_t)index);
    if (symbol->ty == MS_TY_NONE || ms_ty_kind(types, symbol->ty) != MS_TY_CONTRACT || symbol->var_count != 1) {
      continue;
    }
    const MsTyVariable *variable = ms_ty_variable(types, program->symbol_vars.ptr[symbol->var_at]);
    for (size_t at = 0; variable != NULL && at < variable->bounds.len; at++) {
      if (ms_ty_is(types, variable->bounds.ptr[at], MS_BUILTIN_TypeSet)) {
        ms_ty_list_push(&memo->shared_sets, symbol->ty);
        ms_ty_list_push(&memo->shared_sets, variable->bounds.ptr[at]);
      }
    }
  }
  memo->shared_stamp = program->symbols.len + 1;
}

static void shared_contracts(MsCheckProgram *program, MsTy receiver, MsTyList *out) {
  MsTyTable *types = &program->types;
  MsPropertyMemo *memo = &program->properties;
  if (memo->shared_stamp != program->symbols.len + 1) {
    collect_shared_sets(program);
  }
  for (size_t index = 0; index + 1 < memo->shared_sets.len; index += 2) {
    const MsTy bound = memo->shared_sets.ptr[index + 1];
    for (size_t member = 0; member < ms_ty_arg_count(types, bound); member++) {
      if (ms_ty_args(types, bound)[member] == receiver) {
        ms_ty_list_push(out, memo->shared_sets.ptr[index]);
      }
    }
  }
}

static bool is_name(const MsCheckProgram *program, MsName name, const char *text) {
  return ms_span_is_text(ms_names_span(program->names, name), text);
}

static void add_primitive(MsCheckProgram *program, MsTy receiver, MsName name, MsMethodMatchList *out) {
  const char *text = ms_builtin_name((MsBuiltin)program->types.rows.ptr[receiver].builtin);
  char own[48];
  snprintf(own, sizeof own, "%sOperations", text);
  if (add_operation(program, own, receiver, name, out)) {
    return;
  }
  MsTyList shared = {0};
  shared_contracts(program, receiver, &shared);
  for (size_t index = 0; index < shared.len; index++) {
    if (add_contract_operation(program, shared.ptr[index], receiver, name, out)) {
      break;
    }
  }
  ms_ty_list_free(&shared);
}

void ms_check_find_native(MsCheckProgram *program, MsTy receiver, MsName name, MsMethodMatchList *out) {
  const MsTyKind kind = ms_ty_kind(&program->types, receiver);
  if (is_name(program, name, "to_string")) {
    for (size_t index = 0; index < out->len; index++) {
      if (ms_ty_param_count(&program->types, out->ptr[index].ty) == 0) {
        return; /* the type's own `to_string()` is the text form */
      }
    }
    (void)add_operation(program, "ValueOperations", receiver, name, out);
  } else if (is_name(program, name, "clone")) {
    if (out->len == 0 && (ms_check_property(program, receiver, MS_PROPERTY_CLONABLE) || ms_check_look_record(program, receiver))) {
      (void)add_operation(program, "CloneOperations", receiver, name, out);
    }
  } else if (kind == MS_TY_PRIMITIVE && out->len == 0) {
    add_primitive(program, receiver, name, out);
  }
  /* A value with the structural property has the operation that names it, without an implementation. */
  const bool hash = is_name(program, name, "hash");
  if (out->len == 0 && kind != MS_TY_CONTRACT && kind != MS_TY_VARIABLE && (hash || is_name(program, name, "equals")) &&
      ms_check_property(program, receiver, hash ? MS_PROPERTY_HASHABLE : MS_PROPERTY_EQUAL)) {
    (void)add_operation(program, hash ? "Hashable" : "Equal", receiver, name, out);
  }
}

/* Appends the names of the operations a primitive has without declaring them. */
void ms_check_native_names(MsCheckProgram *program, MsTy receiver, MsSpanList *out) {
  if (ms_ty_kind(&program->types, receiver) != MS_TY_PRIMITIVE) {
    return;
  }
  const char *text = ms_builtin_name((MsBuiltin)program->types.rows.ptr[receiver].builtin);
  char own[48];
  snprintf(own, sizeof own, "%sOperations", text);
  MsTyList contracts = {0};
  ms_ty_list_push(&contracts, standard_interface(program, own));
  shared_contracts(program, receiver, &contracts);
  for (size_t index = 0; index < contracts.len; index++) {
    const MsDef *def = contracts.ptr[index] == MS_TY_NONE ? NULL : contract_def(program, contracts.ptr[index]);
    for (size_t op = 0; def != NULL && op < def->operations.len; op++) {
      ms_span_list_push(out, ms_names_span(program->names, def->operations.ptr[op].name));
    }
  }
  ms_ty_list_free(&contracts);
}

/* Whether a standard interface declares an operation `name`: a value that satisfies it has the operation natively
 * (an equality, hash or resource operation) without a method that says so. */
bool ms_check_standard_operation(MsCheckProgram *program, MsName name, MsTy receiver) {
  MsPropertyMemo *memo = &program->properties;
  if (memo->shared_stamp != program->symbols.len + 1) {
    collect_shared_sets(program);
  }
  for (size_t index = 0; index + 1 < memo->std_types.len; index += 2) {
    const MsSymbol *symbol = &program->symbols.ptr[memo->std_types.ptr[index + 1]];
    if (symbol->ty == MS_TY_NONE || ms_ty_kind(&program->types, symbol->ty) != MS_TY_CONTRACT) {
      continue;
    }
    const MsDef *def = contract_def(program, symbol->ty);
    for (size_t op = 0; def != NULL && op < def->operations.len; op++) {
      if (def->operations.ptr[op].name == name && ms_check_implements(program, receiver, symbol->ty)) {
        return true;
      }
    }
  }
  return false;
}

/* ---- bound checks of type arguments (from bounds.c) ---- */

static bool holds_function(const MsTyTable *types, MsTy ty) {
  if (ms_ty_kind(types, ty) == MS_TY_FUNCTION) {
    return true;
  }
  const MsTy *args = ms_ty_args(types, ty);
  for (size_t index = 0; index < ms_ty_arg_count(types, ty); index++) {
    if (holds_function(types, args[index])) {
      return true;
    }
  }
  return false;
}

static bool is_collection(const MsTyTable *types, MsTy ty) {
  return ms_ty_is(types, ty, MS_BUILTIN_List) || ms_ty_is(types, ty, MS_BUILTIN_Map) ||
         ms_ty_is(types, ty, MS_BUILTIN_Set);
}

static void type_set_message(MsCheckProgram *program, MsTy ty, MsTy set, MsStrBuild *out) {
  const MsTyTable *types = &program->types;
  ms_check_appendf(program, out, "%T is not a member of the type set %N; its members are ",
                   ty, ms_ty_row(types, set)->name);
  for (size_t index = 0; index < ms_ty_arg_count(types, set); index++) {
    ms_check_appendf(program, out, "%s%T", index > 0 ? ", " : "", ms_ty_args(types, set)[index]);
  }
}

void ms_check_unsatisfied_message(MsCheckProgram *program, MsTy ty, MsTy bound, const char *alternative,
                                  MsStrBuild *out) {
  const MsTyTable *types = &program->types;
  if (ms_ty_is(types, bound, MS_BUILTIN_TypeSet)) {
    type_set_message(program, ty, bound, out);
    return;
  }
  MsStrBuild prefix = ms_strbuild_new();
  ms_check_appendf(program, &prefix, "%T does not satisfy %T; ", ty, bound);
  const MsSpan lead = ms_strbuild_span(&prefix);
  const bool variable = ms_ty_kind(types, ty) == MS_TY_VARIABLE;
  MsStrBuild path = ms_strbuild_new();
  MsDataReason reason = MS_DATA_RESOURCE;
  MsTy part = MS_TY_NONE;
  if (ms_ty_is(types, bound, MS_BUILTIN_Data) && ms_check_data_blocker(program, ty, &path, &reason, &part)) {
    ms_check_data_message(program, ty, reason, part, ms_strbuild_span(&path), out);
  } else if (ms_ty_is(types, bound, MS_BUILTIN_Hashable) && ms_builtin_is_float(ms_ty_builtin(types, ty))) {
    ms_check_appendf(program, out, "%T does not satisfy Hashable; Float has no Hashable implementation, so wrap it in a "
                                   "type with an Int or String key, or use Decimal", ty);
  } else if (ms_ty_is(types, bound, MS_BUILTIN_Hashable) && is_collection(types, ty)) {
    ms_check_appendf(program, out, "%Scollections have no Hashable implementation, so use a type as the key or join the "
                                   "elements into a String", lead);
  } else if (ms_ty_is(types, bound, MS_BUILTIN_Hashable) && ms_check_closeable(program, ty)) {
    ms_check_appendf(program, out, "%Sit is or holds a Closeable resource, which is closed once by its owner and cannot "
                                   "be a set element or map key; key on a plain value such as an Int id instead", lead);
  } else if (ms_ty_is(types, bound, MS_BUILTIN_Clonable) && !variable) {
    ms_check_appendf(program, out, "%Sit is or holds %s, so it cannot be cloned; move it, or use it in place", lead,
                     ms_check_closeable(program, ty) ? "a Closeable resource, which has one owner and closes once"
                     : holds_function(types, ty)     ? "a function value, which owns its captures and has one owner"
                                                     : "a native value without a `clone` of its own, which has one owner");
  } else if (ms_ty_kind(types, ty) == MS_TY_TYPE || ms_ty_kind(types, ty) == MS_TY_ALTERNATIVE) {
    ms_check_appendf(program, out, "%Sgive %T the methods %T declares, or %s", lead, ty, bound, alternative);
  } else {
    ms_check_appendf(program, out, "%S%s", lead, alternative);
  }
  ms_strbuild_free(&path);
  ms_strbuild_free(&prefix);
}

bool ms_check_bounds_hold_with(MsCheckProgram *program, MsTy variable, MsTy arg, const MsTy *vars, const MsTy *args,
                               size_t count, const char *alternative, MsString *why) {
  const MsTyVariable *record = ms_ty_variable(&program->types, variable);
  if (record == NULL) {
    return true;
  }
  for (size_t at = 0; at < record->bounds.len; at++) {
    const MsTy wanted = ms_ty_subst(&program->types, record->bounds.ptr[at], vars, args, count);
    if (ms_check_implements(program, arg, wanted)) {
      continue;
    }
    if (why != NULL) {
      MsStrBuild text = ms_strbuild_new();
      ms_check_unsatisfied_message(program, arg, wanted, alternative, &text);
      *why = ms_strbuild_finish(&text);
    }
    return false;
  }
  return true;
}
