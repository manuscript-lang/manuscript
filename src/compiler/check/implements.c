/* compiler/check/implements.c: whether a type satisfies an interface, native operations, and bound messages. */
#include <stdio.h>

#include "base/alloc.h"
#include "base/cstr.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/methods.h"
#include "compiler/check/program.h"
#include "compiler/check/properties.h"

/* ---- types & operations ---- */

static const MsDef *contract_def(const MsCheckProgram *program, MsTy contract) {
  const MsTyRow *row = ms_ty_row(&program->types, contract);
  return row->kind == MS_TY_CONTRACT && row->def != 0 ? ms_defs_get(&program->defs, row->def) : NULL;
}

const MsOperation *ms_check_find_operation(const MsCheckProgram *program, MsTy contract, MsName name) {
  const MsDef *def = contract_def(program, contract);
  for (size_t i = 0; def != NULL && i < def->operations.len; i++) if (def->operations.ptr[i].name == name) return &def->operations.ptr[i];
  return NULL;
}

static MsTy replace_self(MsTyTable *types, MsTy ty, MsTy own, MsTy implementor) {
  if (ty == own) return implementor;
  if (ms_ty_kind(types, ty) != MS_TY_FUNCTION) return ty;
  const MsTyRow row = *ms_ty_row(types, ty);
  MsTyParamList params = {0};
  for (uint32_t i = 0; i < row.param_count; i++) {
    MsTyParam p = types->params_pool.ptr[row.params_at + i];
    if (p.ty == own) p.ty = implementor;
    ms_ty_param_list_push(&params, p);
  }
  const MsTy out = ms_ty_intern(types, &(MsTyDesc){
      .name = row.name, .id = row.id, .kind = (MsTyKind)row.kind, .builtin = (MsBuiltin)row.builtin, .def = row.def,
      .params = params.ptr, .param_count = row.param_count, .result = row.result == own ? implementor : row.result,
      .result_ref = row.result_ref});
  ms_ty_param_list_free(&params);
  return out;
}

static MsTy bind_contract(MsCheckProgram *program, MsTy contract, MsTy ty, MsTy implementor) {
  const MsDef *def = contract_def(program, contract);
  const MsTy bound = replace_self(&program->types, ty, program->symbols.ptr[def->symbol].ty, implementor);
  if (def->variables.len != ms_ty_arg_count(&program->types, contract)) return bound;
  return ms_ty_subst(&program->types, bound, def->variables.ptr, ms_ty_args(&program->types, contract), def->variables.len);
}

MsTy ms_check_operation_type(MsCheckProgram *program, MsTy contract, const MsOperation *op, MsTy implementor) {
  return bind_contract(program, contract, op->ty, implementor);
}

/* ---- shape ---- */

static const MsMethod *operation_method(const MsCheckProgram *program, const MsDef *def, const MsOperation *op) {
  const MsDecl *decl = program->symbols.ptr[def->symbol].decl;
  for (uint32_t i = 0; decl != NULL && i < decl->u.iface.methods.len; i++) {
    if (decl->u.iface.methods.ptr[i]->id == op->decl.node) return decl->u.iface.methods.ptr[i];
  }
  return NULL;
}

const MsMethod *ms_check_operation_declaration(const MsCheckProgram *program, MsTy contract, const MsOperation *op) {
  const MsDef *def = contract_def(program, contract);
  return def == NULL ? NULL : operation_method(program, def, op);
}

static void append_signature(const MsCheckProgram *program, MsTy ty, MsStrBuild *out) {
  const MsTyTable *types = &program->types;
  ms_strbuild_append_byte(out, '(');
  for (size_t i = 0; i < ms_ty_param_count(types, ty); i++) {
    const MsTyParam *p = &ms_ty_params(types, ty)[i];
    ms_strbuild_append_text(out, i > 0 ? ", " : "");
    ms_strbuild_append_text(out, (p->flags & MS_PARAM_HOLD) != 0 ? "hold " : "");
    ms_strbuild_append_text(out, ms_ty_kind(types, p->ty) == MS_TY_FUNCTION && (p->flags & MS_PARAM_MOVE) != 0 ? "move " : "");
    ms_strbuild_append_text(out, (p->flags & MS_PARAM_VAR) != 0 ? "var " : "");
    ms_strbuild_append(out, ms_names_span(program->names, p->name));
    ms_strbuild_append_byte(out, ' ');
    ms_strbuild_append_text(out, ms_ty_param_borrows(types, p->flags, p->ty) ? "&" : "");
    ms_ty_show(out, program->names, types, p->ty);
  }
  ms_strbuild_append_text(out, ") ");
  ms_strbuild_append_text(out, ms_ty_result_ref(types, ty) ? "&" : "");
  const MsTy result = ms_ty_result(types, ty);
  ms_ty_show(out, program->names, types, result);
}

static void say(MsStrBuild *why, MsName name, const MsCheckProgram *program, const char *text) {
  if (why == NULL) return;
  ms_strbuild_append(why, ms_names_span(program->names, name));
  ms_strbuild_append_text(why, text);
}

static bool same_parameter_names(const MsMethod *l, const MsMethod *r) {
  if (l->func.params.len != r->func.params.len) return true;
  for (uint32_t i = 0; i < l->func.params.len; i++) if (l->func.params.ptr[i]->name != r->func.params.ptr[i]->name) return false;
  return true;
}

static bool matches_declaration(const MsCheckProgram *program, MsName name, const MsMethod *own, const MsMethod *want, MsStrBuild *why) {
  if (own == NULL || want == NULL) { say(why, name, program, " has no declaration to compare"); return false; }
  if (own->consuming != want->consuming) {
    say(why, name, program, want->consuming ? " must take its receiver with `move`, as the interface does" : " must not take its receiver with `move`; the interface borrows it");
    return false;
  }
  const bool want_ref = want->func.result != NULL && want->func.result->is_ref, own_ref = own->func.result != NULL && own->func.result->is_ref;
  if (want_ref && !own_ref) { say(why, name, program, " must return a `&` result, as the interface does"); return false; }
  if (!same_parameter_names(own, want)) { say(why, name, program, " must name its parameters like the interface"); return false; }
  if (own->mutating && !want->mutating) { say(why, name, program, " must not be `fn var`"); return false; }
  return true;
}

static bool bounds_match(MsCheckProgram *program, MsTy receiver, MsTy contract, const MsOperation *op, const MsMethodEntry *entry) {
  const MsTy *own = entry->variables.ptr + entry->shared;
  for (size_t i = 0; i < op->variables.len; i++) {
    const MsTyVariable *want = ms_ty_variable(&program->types, op->variables.ptr[i]), *have = ms_ty_variable(&program->types, own[i]);
    if (want->bounds.len != have->bounds.len) return false;
    for (size_t at = 0; at < want->bounds.len; at++) {
      MsTy b = bind_contract(program, contract, want->bounds.ptr[at], receiver);
      b = ms_ty_subst(&program->types, b, op->variables.ptr, own, op->variables.len);
      if (b != have->bounds.ptr[at]) return false;
    }
  }
  return true;
}

static bool operation_type_matches(const MsTyTable *types, MsTy actual, MsTy wanted) {
  if (actual == wanted) return true;
  if (ms_ty_kind(types, actual) != MS_TY_FUNCTION || ms_ty_kind(types, wanted) != MS_TY_FUNCTION ||
      ms_ty_param_count(types, actual) != ms_ty_param_count(types, wanted) || ms_ty_result(types, actual) != ms_ty_result(types, wanted)) {
    return false;
  }
  const MsTyParam *a = ms_ty_params(types, actual), *w = ms_ty_params(types, wanted);
  for (size_t i = 0; i < ms_ty_param_count(types, actual); i++) {
    if (a[i].ty != w[i].ty || (a[i].flags & ~MS_PARAM_HOLD) != (w[i].flags & ~MS_PARAM_HOLD) ||
        ((a[i].flags & MS_PARAM_HOLD) != 0 && (w[i].flags & MS_PARAM_HOLD) == 0)) return false;
  }
  return true;
}

static bool operation_met(MsCheckProgram *program, MsTy receiver, MsTy contract, const MsDef *def, const MsOperation *op, MsStrBuild *why) {
  MsMethodMatchList own = {0};
  ms_check_find_source_method(program, receiver, op->name, &own);
  const MsMethod *declared = operation_method(program, def, op);
  const size_t declared_count = op->variables.len;
  const MsMethodMatch *chosen = NULL;
  bool met = false;
  if (own.len == 0 || (declared_count > 0 && own.len != 1)) say(why, op->name, program, " is missing");
  else if (declared_count > 0 && own.ptr[0].entry->variables.len - own.ptr[0].entry->shared != declared_count) {
    say(why, op->name, program, " must declare the same type parameters as the interface");
  } else if (declared_count > 0 && !bounds_match(program, receiver, contract, op, own.ptr[0].entry)) {
    say(why, op->name, program, " must bound its type parameters like the interface");
  } else {
    MsTy wanted = ms_check_operation_type(program, contract, op, receiver);
    if (declared_count > 0) wanted = ms_ty_subst(&program->types, wanted, op->variables.ptr, own.ptr[0].entry->variables.ptr + own.ptr[0].entry->shared, declared_count);
    for (size_t i = 0; i < own.len && chosen == NULL; i++) {
      if (operation_type_matches(&program->types, own.ptr[i].ty, wanted)) chosen = &own.ptr[i];
    }
    chosen = chosen != NULL ? chosen : (own.len == 1 ? &own.ptr[0] : NULL);
    if (chosen == NULL) say(why, op->name, program, " is missing");
    else if (!operation_type_matches(&program->types, chosen->ty, wanted)) {
      if (why != NULL) { say(why, op->name, program, " must be declared as fn "); ms_strbuild_append(why, ms_names_span(program->names, op->name)); append_signature(program, wanted, why); }
    } else met = matches_declaration(program, op->name, chosen->entry->source, declared, why);
  }
  ms_method_match_list_free(&own);
  return met;
}

static bool has_shape_kind(const MsTyTable *types, MsTy ty) {
  const MsTyKind k = ms_ty_kind(types, ty);
  return k == MS_TY_TYPE || k == MS_TY_ALTERNATIVE || k == MS_TY_NATIVE || k == MS_TY_PRIMITIVE;
}

bool ms_check_shape_gap(MsCheckProgram *program, MsTy receiver, MsTy contract, MsStrBuild *why) {
  const MsDef *def = contract_def(program, contract);
  if (!has_shape_kind(&program->types, receiver) || def == NULL || def->operations.len == 0 ||
      ms_ty_arg_count(&program->types, contract) != def->variables.len) return false;
  for (size_t i = 0; i < def->operations.len; i++) if (!operation_met(program, receiver, contract, def, &def->operations.ptr[i], why)) return false;
  return true;
}

bool ms_check_shape_optional(MsCheckProgram *program, MsTy receiver, MsTy contract) {
  const MsDef *def = contract_def(program, contract);
  if (!has_shape_kind(&program->types, receiver) || def == NULL) return false;
  bool met = true;
  for (size_t i = 0; met && i < def->operations.len; i++) {
    MsMethodMatchList own = {0};
    ms_check_find_source_method(program, receiver, def->operations.ptr[i].name, &own);
    const bool declared = own.len > 0;
    ms_method_match_list_free(&own);
    met = !declared || operation_met(program, receiver, contract, def, &def->operations.ptr[i], NULL);
  }
  return met;
}

/* ---- implements ---- */

static bool type_set_admits(MsTyTable *types, MsTy ty, MsTy set) {
  const MsTy *members = ms_ty_args(types, set);
  const size_t count = ms_ty_arg_count(types, set);
  if (ms_ty_kind(types, ty) == MS_TY_VARIABLE) {
    const MsTyVariable *rec = ms_ty_variable(types, ty);
    for (size_t i = 0; i < rec->bounds.len; i++) {
      const MsTy bound = rec->bounds.ptr[i];
      bool all = ms_ty_is(types, bound, MS_BUILTIN_TypeSet) && ms_ty_arg_count(types, bound) > 0;
      for (size_t at = 0; all && at < ms_ty_arg_count(types, bound); at++) {
        bool found = false;
        for (size_t m = 0; m < count; m++) found = found || members[m] == ms_ty_args(types, bound)[at];
        all = found;
      }
      if (all) return true;
    }
    return false;
  }
  for (size_t i = 0; i < count; i++) if (members[i] == ty) return true;
  return false;
}

static bool shape_met(MsCheckProgram *program, MsTy receiver, MsTy contract) {
  MsPropertyMemo *memo = &program->properties;
  const uint64_t key = (uint64_t)receiver << 32 | contract;
  const uint32_t stamp = (uint32_t)program->methods.len + 1;
  if (memo->shape_stamp != stamp) { ms_shape_map_free(&memo->shapes); memo->shape_stamp = stamp; }
  const uint8_t *cached = ms_shape_map_get(&memo->shapes, key);
  if (cached != NULL) return *cached != 0;
  const bool met = ms_check_shape_gap(program, receiver, contract, NULL);
  ms_shape_map_put(&memo->shapes, key, met ? 1 : 0);
  return met;
}

/* Whether everything `contract` asks for only reads the value: it has operations, and none answers a new value of
 * the implementing type. A borrow can do those through the value it borrows; it cannot make a value to borrow. */
bool ms_check_contract_only_reads(MsCheckProgram *program, MsTy contract) {
  const MsTyTable *types = &program->types;
  if (ms_ty_kind(types, contract) != MS_TY_CONTRACT || ms_ty_is(types, contract, MS_BUILTIN_TypeSet)) return false;
  const MsDef *def = contract_def(program, contract);
  const MsTy own = program->symbols.ptr[def->symbol].ty;
  for (size_t i = 0; i < def->operations.len; i++) {
    const MsTy result = ms_ty_row(types, def->operations.ptr[i].ty)->result;
    if (result != MS_TY_NONE && ms_ty_mentions(types, result, own)) return false;
  }
  return def->operations.len != 0;
}

bool ms_check_implements(MsCheckProgram *program, MsTy receiver, MsTy contract) {
  const MsTyTable *types = &program->types;
  const MsTy held = ms_ty_unref(types, receiver);
  /* A borrow meets what only reads the value behind it. It is no key: a map or set owns its keys. */
  if (held != receiver) {
    return !ms_ty_is(types, contract, MS_BUILTIN_Hashable) && ms_check_contract_only_reads(program, contract) &&
           ms_check_implements(program, held, contract);
  }
  if (ms_ty_row(types, receiver)->id == ms_ty_row(types, contract)->id) return receiver == contract;
  const MsBuiltin b = ms_ty_builtin(types, contract);
  MsProperty prop = MS_PROPERTY_EQUAL;
  if (ms_property_of_builtin(b, &prop)) return ms_check_property(program, receiver, prop);
  if (b == MS_BUILTIN_TypeSet) return type_set_admits(&program->types, receiver, contract);
  if (ms_ty_kind(types, receiver) == MS_TY_VARIABLE) {
    const MsTyVariable *rec = ms_ty_variable(&program->types, receiver);
    for (size_t i = 0; i < rec->bounds.len; i++) if (rec->bounds.ptr[i] == contract) return true;
    return false;
  }
  if (b == MS_BUILTIN_Callable) return ms_ty_kind(types, receiver) == MS_TY_FUNCTION;
  const MsBuiltin rb = ms_ty_builtin(types, receiver);
  if (b == MS_BUILTIN_Comparable && (ms_builtin_is_int(rb) || ms_builtin_is_float(rb) || rb == MS_BUILTIN_String ||
                                       rb == MS_BUILTIN_Decimal || rb == MS_BUILTIN_BigInt || rb == MS_BUILTIN_Timestamp)) return true;
  return shape_met(program, receiver, contract);
}

/* ---- native operations & bound checks ---- */

static void ensure_shared_sets(MsCheckProgram *program) {
  MsTyTable *types = &program->types;
  MsPropertyMemo *memo = &program->properties;
  if (memo->shared_stamp == program->symbols.len + 1) return;
  ms_ty_list_clear(&memo->shared_sets);
  ms_word_list_clear(&memo->std_types);
  for (size_t i = 1; i < program->symbols.len; i++) {
    const MsSymbol *sym = &program->symbols.ptr[i];
    if (sym->kind != MS_SYMBOL_TYPE || ms_check_is_user_module(program, sym->module)) continue;
    ms_word_list_push(&memo->std_types, sym->name);
    ms_word_list_push(&memo->std_types, (uint32_t)i);
    if (sym->ty == MS_TY_NONE || ms_ty_kind(types, sym->ty) != MS_TY_CONTRACT || sym->var_count != 1) continue;
    const MsTyVariable *var = ms_ty_variable(types, program->symbol_vars.ptr[sym->var_at]);
    for (size_t at = 0; var != NULL && at < var->bounds.len; at++) {
      if (ms_ty_is(types, var->bounds.ptr[at], MS_BUILTIN_TypeSet)) {
        ms_ty_list_push(&memo->shared_sets, sym->ty);
        ms_ty_list_push(&memo->shared_sets, var->bounds.ptr[at]);
      }
    }
  }
  memo->shared_stamp = program->symbols.len + 1;
}

static MsTy standard_interface(MsCheckProgram *program, const char *name) {
  ensure_shared_sets(program);
  MsName wanted = MS_NAME_EMPTY;
  if (!ms_names_find(program->names, ms_span_of_text(name), &wanted)) return MS_TY_NONE;
  const MsPropertyMemo *memo = &program->properties;
  for (size_t i = 0; i + 1 < memo->std_types.len; i += 2) {
    const MsSymbol *sym = &program->symbols.ptr[memo->std_types.ptr[i + 1]];
    if (memo->std_types.ptr[i] == wanted && sym->ty != MS_TY_NONE && ms_ty_kind(&program->types, sym->ty) == MS_TY_CONTRACT) return sym->ty;
  }
  return MS_TY_NONE;
}

static bool add_contract_op(MsCheckProgram *program, MsTy contract, MsTy receiver, MsName name, MsMethodMatchList *out) {
  if (contract == MS_TY_NONE) return false;
  const MsDef *def = contract_def(program, contract);
  if (def != NULL && def->variables.len != 0) contract = resolver_apply(program, contract, &receiver, 1);
  const MsOperation *op = ms_check_find_operation(program, contract, name);
  if (op == NULL) return false;
  ms_method_match_list_push(out, (MsMethodMatch){.ty = ms_check_operation_type(program, contract, op, receiver), .contract = contract, .operation = op, .native = true});
  return true;
}

static void shared_contracts(MsCheckProgram *program, MsTy receiver, MsTyList *out) {
  ensure_shared_sets(program);
  const MsTyTable *types = &program->types;
  const MsPropertyMemo *memo = &program->properties;
  for (size_t i = 0; i + 1 < memo->shared_sets.len; i += 2) {
    const MsTy b = memo->shared_sets.ptr[i + 1];
    for (size_t m = 0; m < ms_ty_arg_count(types, b); m++) if (ms_ty_args(types, b)[m] == receiver) ms_ty_list_push(out, memo->shared_sets.ptr[i]);
  }
}

static bool is_name(const MsCheckProgram *program, MsName name, const char *text) {
  return ms_span_is_text(ms_names_span(program->names, name), text);
}

static void add_variable_operations(MsCheckProgram *program, MsTy variable, MsName name, MsMethodMatchList *out) {
  ensure_shared_sets(program);
  MsTyTable *types = &program->types;
  const MsPropertyMemo *memo = &program->properties;
  const MsTyVariable *rec = ms_ty_variable(types, variable);
  for (size_t at = 0; rec != NULL && at < rec->bounds.len; at++) {
    const MsTy members = rec->bounds.ptr[at];
    if (!ms_ty_is(types, members, MS_BUILTIN_TypeSet) || ms_ty_arg_count(types, members) == 0) continue;
    for (size_t i = 0; i + 1 < memo->shared_sets.len; i += 2) {
      const MsTy shared = memo->shared_sets.ptr[i + 1];
      bool holds_all = true;
      for (size_t m = 0; holds_all && m < ms_ty_arg_count(types, members); m++) {
        bool found = false;
        for (size_t o = 0; !found && o < ms_ty_arg_count(types, shared); o++) found = ms_ty_args(types, shared)[o] == ms_ty_args(types, members)[m];
        holds_all = found;
      }
      if (holds_all && add_contract_op(program, memo->shared_sets.ptr[i], variable, name, out)) return;
    }
  }
}

void ms_check_find_native(MsCheckProgram *program, MsTy receiver, MsName name, MsMethodMatchList *out) {
  const MsTyKind kind = ms_ty_kind(&program->types, receiver);
  if (is_name(program, name, "to_string")) {
    for (size_t i = 0; i < out->len; i++) if (ms_ty_param_count(&program->types, out->ptr[i].ty) == 0) return;
    (void)add_contract_op(program, standard_interface(program, "ValueOperations"), receiver, name, out);
  } else if (is_name(program, name, "clone")) {
    if (out->len == 0 && (ms_check_property(program, receiver, MS_PROPERTY_CLONABLE) || ms_check_look_record(program, receiver))) {
      (void)add_contract_op(program, standard_interface(program, "CloneOperations"), receiver, name, out);
    }
  } else if (kind == MS_TY_PRIMITIVE && out->len == 0) {
    char own[48];
    snprintf(own, sizeof own, "%sOperations", ms_builtin_name((MsBuiltin)program->types.rows.ptr[receiver].builtin));
    if (!add_contract_op(program, standard_interface(program, own), receiver, name, out)) {
      MsTyList shared = {0};
      shared_contracts(program, receiver, &shared);
      for (size_t i = 0; i < shared.len; i++) if (add_contract_op(program, shared.ptr[i], receiver, name, out)) break;
      ms_ty_list_free(&shared);
    }
  } else if (kind == MS_TY_VARIABLE && out->len == 0) add_variable_operations(program, receiver, name, out);
  const bool hash = is_name(program, name, "hash");
  if (out->len == 0 && kind != MS_TY_CONTRACT && kind != MS_TY_VARIABLE && (hash || is_name(program, name, "equals")) &&
      ms_check_property(program, receiver, hash ? MS_PROPERTY_HASHABLE : MS_PROPERTY_EQUAL)) {
    (void)add_contract_op(program, standard_interface(program, hash ? "Hashable" : "Equal"), receiver, name, out);
  }
}

void ms_check_native_names(MsCheckProgram *program, MsTy receiver, MsSpanList *out) {
  if (ms_ty_kind(&program->types, receiver) != MS_TY_PRIMITIVE) return;
  char own[48];
  snprintf(own, sizeof own, "%sOperations", ms_builtin_name((MsBuiltin)program->types.rows.ptr[receiver].builtin));
  MsTyList contracts = {0};
  ms_ty_list_push(&contracts, standard_interface(program, own));
  shared_contracts(program, receiver, &contracts);
  for (size_t i = 0; i < contracts.len; i++) {
    const MsDef *def = contracts.ptr[i] == MS_TY_NONE ? NULL : contract_def(program, contracts.ptr[i]);
    for (size_t op = 0; def != NULL && op < def->operations.len; op++) ms_span_list_push(out, ms_names_span(program->names, def->operations.ptr[op].name));
  }
  ms_ty_list_free(&contracts);
}

bool ms_check_standard_operation(MsCheckProgram *program, MsName name, MsTy receiver) {
  ensure_shared_sets(program);
  const MsPropertyMemo *memo = &program->properties;
  for (size_t i = 0; i + 1 < memo->std_types.len; i += 2) {
    const MsSymbol *sym = &program->symbols.ptr[memo->std_types.ptr[i + 1]];
    if (sym->ty == MS_TY_NONE || ms_ty_kind(&program->types, sym->ty) != MS_TY_CONTRACT) continue;
    const MsDef *def = contract_def(program, sym->ty);
    for (size_t op = 0; def != NULL && op < def->operations.len; op++) {
      if (def->operations.ptr[op].name == name && ms_check_implements(program, receiver, sym->ty)) return true;
    }
  }
  return false;
}

MsCode ms_check_unsatisfied_message(MsCheckProgram *program, MsTy ty, MsTy bound, const char *alternative, MsStrBuild *out) {
  const MsTyTable *types = &program->types;
  const MsCode code = ms_ty_is(types, bound, MS_BUILTIN_Hashable) ? MS_CODE(3021, 0) : MS_CODE(3000, 8);
  if (ms_ty_is(types, bound, MS_BUILTIN_TypeSet)) {
    ms_check_appendf(program, out, "%T is not a member of the type set %N; its members are ", ty, ms_ty_row(types, bound)->name);
    for (size_t i = 0; i < ms_ty_arg_count(types, bound); i++) ms_check_appendf(program, out, "%s%T", i > 0 ? ", " : "", ms_ty_args(types, bound)[i]);
    return MS_CHECK_TYPE;
  }
  MsStrBuild prefix = ms_strbuild_new(), path = ms_strbuild_new();
  ms_check_appendf(program, &prefix, "%T does not satisfy %T; ", ty, bound);
  const MsSpan lead = ms_strbuild_span(&prefix);
  const bool variable = ms_ty_kind(types, ty) == MS_TY_VARIABLE;
  const bool is_coll = ms_ty_is(types, ty, MS_BUILTIN_List) || ms_ty_is(types, ty, MS_BUILTIN_Map) || ms_ty_is(types, ty, MS_BUILTIN_Set);
  MsDataReason reason = MS_DATA_RESOURCE;
  MsTy part = MS_TY_NONE;
  if (ms_ty_is(types, bound, MS_BUILTIN_Data) && ms_check_data_blocker(program, ty, &path, &reason, &part)) {
    ms_check_data_message(program, ty, reason, part, ms_strbuild_span(&path), out);
  } else if (ms_ty_is(types, bound, MS_BUILTIN_Hashable) && ms_builtin_is_float(ms_ty_builtin(types, ty))) {
    ms_check_appendf(program, out, "%T does not satisfy Hashable; Float has no Hashable implementation, so wrap it in a type with an Int or String key, or use Decimal", ty);
  } else if (ms_ty_is(types, bound, MS_BUILTIN_Hashable) && ms_ty_unref(types, ty) != ty) {
    ms_check_appendf(program, out, "%Sa borrow cannot be a map key or a set element, because a map or set owns its keys; key by %T, or by an id", lead, ms_ty_unref(types, ty));
  } else if (ms_ty_is(types, bound, MS_BUILTIN_Clonable) && ms_ty_unref(types, ty) != ty) {
    ms_check_appendf(program, out, "%Sthis needs values it can copy and own, and a borrow is neither; call `.clone()` on the list of borrows first to get owned values", lead);
  } else if (ms_ty_is(types, bound, MS_BUILTIN_Hashable) && is_coll) {
    ms_check_appendf(program, out, "%Scollections have no Hashable implementation, so use a type as the key or join the elements into a String", lead);
  } else if (ms_ty_is(types, bound, MS_BUILTIN_Hashable) && ms_check_closeable(program, ty)) {
    ms_check_appendf(program, out, "%Sit is or holds a Closeable resource, which is closed once by its owner and cannot be a set element or map key; key on a plain value such as an Int id instead", lead);
  } else if (ms_ty_is(types, bound, MS_BUILTIN_Callable)) {
    ms_check_appendf(program, out, "%Swrite a function type, such as fn(Int) Int", lead);
  } else if (ms_ty_is(types, bound, MS_BUILTIN_Clonable) && !variable) {
    ms_check_appendf(program, out, "%Sit is or holds %s, so it cannot be cloned; move it, or use it in place", lead,
                     ms_check_closeable(program, ty) ? "a Closeable resource, which has one owner and closes once"
                     : ms_ty_holds_kind(types, ty, MS_TY_FUNCTION) ? "a function value, which owns its captures and has one owner"
                                                                   : "a native value without a `clone` of its own, which has one owner");
  } else if (ms_ty_kind(types, ty) == MS_TY_TYPE || ms_ty_kind(types, ty) == MS_TY_ALTERNATIVE) {
    ms_check_appendf(program, out, "%Sgive %T the methods %T declares, or %s", lead, ty, bound, alternative);
  } else ms_check_appendf(program, out, "%S%s", lead, alternative);
  ms_strbuild_free(&path);
  ms_strbuild_free(&prefix);
  return code;
}

bool ms_check_bounds_hold_with(MsCheckProgram *program, MsTy variable, MsTy arg, const MsTy *vars, const MsTy *args,
                               size_t count, const char *alternative, MsString *why, MsCode *code) {
  const MsTyVariable *rec = ms_ty_variable(&program->types, variable);
  if (rec == NULL) return true;
  for (size_t at = 0; at < rec->bounds.len; at++) {
    const MsTy wanted = ms_ty_subst(&program->types, rec->bounds.ptr[at], vars, args, count);
    if (ms_check_implements(program, arg, wanted)) continue;
    if (why != NULL) {
      MsStrBuild text = ms_strbuild_new();
      *code = ms_check_unsatisfied_message(program, arg, wanted, alternative, &text);
      *why = ms_strbuild_finish(&text);
    }
    return false;
  }
  return true;
}
