/* compiler/check/implements.c: whether a type satisfies an interface, native operations, and bound messages. */
#include <stdio.h>

#include "base/alloc.h"
#include "base/cstr.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/methods.h"
#include "compiler/check/program.h"
#include "compiler/check/properties.h"
#include "abi/prelude.h"
#include "compiler/check/types.h"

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

static bool type_ref_has_ref(const MsTypeRef *t) {
  if (t == NULL) return false;
  if (t->is_ref) return true;
  for (uint32_t i = 0; t->kind == MS_TYPE_NAMED && i < t->args.len; i++) if (type_ref_has_ref(t->args.ptr[i])) return true;
  return false;
}

static bool matches_declaration(MsCheckProgram *program, MsName name, const MsMethod *own, const MsMethod *want, MsTy wanted_ret, MsStrBuild *why) {
  if (own == NULL || want == NULL) { say(why, name, program, " has no declaration to compare"); return false; }
  if (own->consuming != want->consuming) {
    say(why, name, program, want->consuming ? " must take its receiver with `move`, as the interface does" : " must not take its receiver with `move`; the interface borrows it");
    return false;
  }
  const bool want_ref = type_ref_has_ref(want->func.result), own_ref = type_ref_has_ref(own->func.result);
  if (want_ref && !own_ref) { say(why, name, program, " must return a `&` result, as the interface does"); return false; }
  if (own_ref && !want_ref && !ms_check_property(program, wanted_ret, MS_PROPERTY_CLONABLE)) {
    say(why, name, program, " returns a `&` borrow, which cannot be cloned into the interface's non-Clonable owned result");
    return false;
  }
  if (!same_parameter_names(own, want)) { say(why, name, program, " must name its parameters like the interface"); return false; }
  if (own->mutating && !want->mutating) { say(why, name, program, " must not be `fn var`"); return false; }
  if (own->holding && !want->holding && (want_ref || !own_ref)) { say(why, name, program, " must not be `fn hold`"); return false; }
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
  if (own.len == 0 && declared != NULL && ms_func_has_body(&declared->func)) {
    met = true;
  } else if (own.len == 0 || (declared_count > 0 && own.len != 1)) say(why, op->name, program, " is missing");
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
    } else met = matches_declaration(program, op->name, chosen->entry->source, declared, ms_ty_result(&program->types, wanted), why);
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

static bool type_set_subset(const MsTyTable *t, MsTy sub, MsTy sup) {
  const size_t nsub = ms_ty_arg_count(t, sub), nsup = ms_ty_arg_count(t, sup);
  if (nsub == 0) return false;
  const MsTy *a = ms_ty_args(t, sub), *b = ms_ty_args(t, sup);
  for (size_t i = 0; i < nsub; i++) {
    bool found = false;
    for (size_t j = 0; !found && j < nsup; j++) found = b[j] == a[i];
    if (!found) return false;
  }
  return true;
}

static bool type_set_admits(MsTyTable *t, MsTy ty, MsTy set) {
  if (ms_ty_kind(t, ty) == MS_TY_VARIABLE) {
    const MsTyVariable *rec = ms_ty_variable(t, ty);
    for (size_t i = 0; i < rec->bounds.len; i++) {
      if (ms_ty_is(t, rec->bounds.ptr[i], MS_BUILTIN_TypeSet) && type_set_subset(t, rec->bounds.ptr[i], set)) return true;
    }
    return false;
  }
  const MsTy *members = ms_ty_args(t, set);
  for (size_t i = 0; i < ms_ty_arg_count(t, set); i++) if (members[i] == ty) return true;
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

bool ms_check_contract_only_reads(MsCheckProgram *program, MsTy contract) {
  const MsTyTable *t = &program->types;
  if (ms_ty_kind(t, contract) != MS_TY_CONTRACT || ms_ty_is(t, contract, MS_BUILTIN_TypeSet)) return false;
  const MsDef *def = contract_def(program, contract); const MsTy own = program->symbols.ptr[def->symbol].ty;
  for (size_t i = 0; i < def->operations.len; i++) {
    const MsMethod *m = operation_method(program, def, &def->operations.ptr[i]);
    if (m != NULL && (m->mutating || m->consuming)) return false;
    const MsTy result = ms_ty_row(t, def->operations.ptr[i].ty)->result;
    if (result != MS_TY_NONE && ms_ty_mentions(t, result, own)) return false;
  }
  return def->operations.len != 0;
}

bool ms_check_implements(MsCheckProgram *program, MsTy receiver, MsTy contract) {
  const MsTyTable *t = &program->types; const MsTy held = ms_ty_unref(t, receiver);
  if (held != receiver) return !ms_ty_is(t, contract, MS_BUILTIN_Hashable) && ms_check_contract_only_reads(program, contract) && ms_check_implements(program, held, contract);
  if (ms_ty_row(t, receiver)->id == ms_ty_row(t, contract)->id) return receiver == contract;
  const MsBuiltin b = ms_ty_builtin(t, contract); MsProperty prop = MS_PROPERTY_EQUAL;
  if (ms_property_of_builtin(b, &prop)) return ms_check_property(program, receiver, prop);
  if (b == MS_BUILTIN_TypeSet) return type_set_admits(&program->types, receiver, contract);
  if (ms_ty_kind(t, receiver) == MS_TY_VARIABLE) {
    const MsTyVariable *rec = ms_ty_variable(&program->types, receiver);
    for (size_t i = 0; i < rec->bounds.len; i++) if (rec->bounds.ptr[i] == contract) return true;
    return false;
  }
  if (b == MS_BUILTIN_Callable) return ms_ty_kind(t, receiver) == MS_TY_FUNCTION;
  const MsBuiltin rb = ms_ty_builtin(t, receiver);
  if (b == MS_BUILTIN_Comparable && (ms_builtin_is_int(rb) || ms_builtin_is_float(rb) || rb == MS_BUILTIN_String || rb == MS_BUILTIN_Decimal || rb == MS_BUILTIN_BigInt || rb == MS_BUILTIN_Timestamp)) return true;
  return shape_met(program, receiver, contract);
}

/* ---- native operations & bound checks ---- */

static void ensure_shared_sets(MsCheckProgram *program) {
  MsTyTable *t = &program->types; MsPropertyMemo *memo = &program->properties;
  if (memo->shared_stamp == program->symbols.len + 1) return;
  ms_ty_list_clear(&memo->shared_sets); ms_word_list_clear(&memo->std_types);
  for (size_t i = 1; i < program->symbols.len; i++) {
    const MsSymbol *sym = &program->symbols.ptr[i];
    if (sym->kind != MS_SYMBOL_TYPE || ms_check_is_user_module(program, sym->module)) continue;
    ms_word_list_push(&memo->std_types, sym->name); ms_word_list_push(&memo->std_types, (uint32_t)i);
    if (sym->ty == MS_TY_NONE || ms_ty_kind(t, sym->ty) != MS_TY_CONTRACT || sym->var_count != 1) continue;
    const MsTyVariable *var = ms_ty_variable(t, program->symbol_vars.ptr[sym->var_at]);
    for (size_t at = 0; var != NULL && at < var->bounds.len; at++) {
      if (ms_ty_is(t, var->bounds.ptr[at], MS_BUILTIN_TypeSet)) { ms_ty_list_push(&memo->shared_sets, sym->ty); ms_ty_list_push(&memo->shared_sets, var->bounds.ptr[at]); }
    }
  }
  memo->shared_stamp = program->symbols.len + 1;
}

static MsTy standard_interface(MsCheckProgram *program, const char *name) {
  ensure_shared_sets(program); MsName wanted = MS_NAME_EMPTY;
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
  ensure_shared_sets(program); const MsTyTable *t = &program->types; const MsPropertyMemo *memo = &program->properties;
  for (size_t i = 0; i + 1 < memo->shared_sets.len; i += 2) {
    const MsTy b = memo->shared_sets.ptr[i + 1];
    for (size_t m = 0; m < ms_ty_arg_count(t, b); m++) if (ms_ty_args(t, b)[m] == receiver) ms_ty_list_push(out, memo->shared_sets.ptr[i]);
  }
}

static void add_variable_operations(MsCheckProgram *program, MsTy variable, MsName name, MsMethodMatchList *out) {
  ensure_shared_sets(program); MsTyTable *t = &program->types; const MsPropertyMemo *memo = &program->properties;
  const MsTyVariable *rec = ms_ty_variable(t, variable);
  for (size_t at = 0; rec != NULL && at < rec->bounds.len; at++) {
    const MsTy members = rec->bounds.ptr[at];
    if (!ms_ty_is(t, members, MS_BUILTIN_TypeSet)) continue;
    for (size_t i = 0; i + 1 < memo->shared_sets.len; i += 2) {
      if (type_set_subset(t, members, memo->shared_sets.ptr[i + 1]) && add_contract_op(program, memo->shared_sets.ptr[i], variable, name, out)) return;
    }
  }
}

void ms_check_find_native(MsCheckProgram *program, MsTy receiver, MsName name, MsMethodMatchList *out) {
  const MsTyKind kind = ms_ty_kind(&program->types, receiver);
  if (ms_check_name_is(program, name, "to_string")) {
    for (size_t i = 0; i < out->len; i++) if (ms_ty_param_count(&program->types, out->ptr[i].ty) == 0) return;
    (void)add_contract_op(program, standard_interface(program, "ValueOperations"), receiver, name, out);
  } else if (ms_check_name_is(program, name, "clone")) {
    if (out->len == 0 && (ms_check_property(program, receiver, MS_PROPERTY_CLONABLE) || ms_check_look_record(program, receiver))) {
      (void)add_contract_op(program, standard_interface(program, "CloneOperations"), receiver, name, out);
    }
  } else if (kind == MS_TY_PRIMITIVE && out->len == 0) {
    MsTyList shared = {0}; shared_contracts(program, receiver, &shared);
    for (size_t i = 0; i < shared.len; i++) if (add_contract_op(program, shared.ptr[i], receiver, name, out)) break;
    ms_ty_list_free(&shared);
  } else if (kind == MS_TY_VARIABLE && out->len == 0) add_variable_operations(program, receiver, name, out);
  const bool hash = ms_check_name_is(program, name, "hash");
  if (out->len == 0 && kind != MS_TY_CONTRACT && kind != MS_TY_VARIABLE && (hash || ms_check_name_is(program, name, "equals")) &&
      ms_check_property(program, receiver, hash ? MS_PROPERTY_HASHABLE : MS_PROPERTY_EQUAL)) {
    (void)add_contract_op(program, standard_interface(program, hash ? "Hashable" : "Equal"), receiver, name, out);
  }
}

void ms_check_native_names(MsCheckProgram *program, MsTy receiver, MsSpanList *out) {
  if (ms_ty_kind(&program->types, receiver) != MS_TY_PRIMITIVE) return;
  MsTyList contracts = {0}; shared_contracts(program, receiver, &contracts);
  for (size_t i = 0; i < contracts.len; i++) {
    const MsDef *def = contracts.ptr[i] == MS_TY_NONE ? NULL : contract_def(program, contracts.ptr[i]);
    for (size_t op = 0; def != NULL && op < def->operations.len; op++) ms_span_list_push(out, ms_check_span(program, def->operations.ptr[op].name));
  }
  ms_ty_list_free(&contracts);
}

bool ms_check_standard_operation(MsCheckProgram *program, MsName name, MsTy receiver) {
  ensure_shared_sets(program); const MsPropertyMemo *memo = &program->properties;
  for (size_t i = 0; i + 1 < memo->std_types.len; i += 2) {
    const MsSymbol *sym = &program->symbols.ptr[memo->std_types.ptr[i + 1]];
    const MsDef *def = sym->ty != MS_TY_NONE && ms_ty_kind(&program->types, sym->ty) == MS_TY_CONTRACT ? contract_def(program, sym->ty) : NULL;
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

/* ---- module declaration pass (formerly declare.c) ---- */

void ms_check_program_init(MsCheckProgram *program, MsNames *names) {
  *program = (MsCheckProgram){.arena = ms_arena_new(), .names = names};
  ms_tys_init(&program->types); ms_defs_init(&program->defs);
  ms_symbol_list_push(&program->symbols, (MsSymbol){0});
}

static void index_decl_symbols(MsCheckProgram *program, size_t from) {
  for (size_t id = from; id < program->symbols.len; id++) {
    const MsSymbol *sym = &program->symbols.ptr[id];
    if (sym->decl == NULL || sym->module >= program->decl_modules_len) continue;
    const uint32_t base = program->decl_base[sym->module];
    if (sym->decl->id < program->decl_base[sym->module + 1] - base && program->decl_symbols[base + sym->decl->id] == 0)
      program->decl_symbols[base + sym->decl->id] = (MsSymbolId)id;
  }
  program->decl_symbols_len = program->symbols.len;
}

static void build_decl_symbols(MsCheckProgram *program) {
  const size_t nmod = program->modules.len;
  ms_free(program->decl_symbols); ms_free(program->decl_base);
  program->decl_base = ms_alloc((nmod + 1) * sizeof *program->decl_base);
  uint32_t total = 0;
  for (size_t m = 0; m < nmod; m++) {
    program->decl_base[m] = total;
    const MsModule *tree = program->modules.ptr[m].tree;
    total += tree != NULL ? tree->node_count : 0;
  }
  program->decl_base[nmod] = total;
  program->decl_symbols = ms_alloc_zeroed(((size_t)total + 1) * sizeof *program->decl_symbols);
  program->decl_modules_len = nmod;
  index_decl_symbols(program, 1);
}

MsSymbolId ms_check_decl_symbol(MsCheckProgram *program, uint32_t module, uint32_t node) {
  if (program->decl_base == NULL || program->decl_modules_len != program->modules.len) build_decl_symbols(program);
  else if (program->decl_symbols_len != program->symbols.len) index_decl_symbols(program, program->decl_symbols_len);
  return module < program->decl_modules_len && node < program->decl_base[module + 1] - program->decl_base[module]
             ? program->decl_symbols[program->decl_base[module] + node] : 0;
}

static void free_facts(MsFacts *facts) {
  ms_call_list_free(&facts->calls); ms_free(facts->call_at); ms_free(facts->conversion_bits);
  ms_conversion_list_free(&facts->conversions);
}

MsNameIndex ms_name_index_take(MsCheckProgram *program) { const MsNameIndex idx = program->spare_names; program->spare_names = (MsNameIndex){0}; return idx; }
void ms_name_index_give(MsCheckProgram *program, MsNameIndex *index) { if (program->spare_names.at == NULL) program->spare_names = *index; else ms_free(index->at); *index = (MsNameIndex){0}; }

uint32_t *ms_name_index_slot(MsNameIndex *index, MsName name) {
  if (name >= index->len) {
    size_t grown = index->len == 0 ? 64 : index->len;
    while (grown <= name) grown *= 2;
    index->at = ms_realloc(index->at, grown * sizeof *index->at);
    __builtin_memset(index->at + index->len, 0, (grown - index->len) * sizeof *index->at);
    index->len = grown;
  }
  return &index->at[name];
}

static void free_diag_list(MsCheckDiagList *list) {
  for (size_t i = 0; i < list->len; i++) { ms_string_release(&list->ptr[i].message); ms_string_release(&list->ptr[i].fix_text); }
  ms_check_diag_list_free(list);
}

void ms_check_program_free(MsCheckProgram *program) {
  if (program->hir != NULL && program->hir_free != NULL) {
    program->hir_free(program->hir);
    program->hir = NULL;
  }
  ms_free(program->spare_names.at);
  for (size_t i = 0; i < program->modules.len; i++) {
    MsModuleInfo *m = &program->modules.ptr[i];
    ms_scope_free(&m->scope); ms_scope_free(&m->imports); ms_scope_free(&m->namespaces);
    free_facts(&m->facts); free_facts(&m->constant_scratch);
  }
  free_diag_list(&program->diagnostics); free_diag_list(&program->ownership);
  ms_module_list_free(&program->modules); ms_symbol_list_free(&program->symbols); ms_ty_list_free(&program->symbol_vars);
  ms_local_record_list_free(&program->bindings); ms_type_ref_record_list_free(&program->type_refs);
  ms_pending_bound_list_free(&program->pending_bounds); ms_pending_default_list_free(&program->pending_defaults);
  ms_check_lazy_std_free(program); ms_methods_free(&program->methods);
  ms_method_key_list_free(&program->method_index.by_name); ms_method_key_list_free(&program->method_index.by_head);
  for (size_t m = 0; m < program->method_index.decl_modules; m++) ms_free(program->method_index.by_decl[m]);
  ms_free(program->method_index.by_decl); ms_property_memo_free(&program->properties);
  ms_free(program->decl_symbols); ms_free(program->decl_base);
  ms_scope_free(&program->prelude_types); ms_scope_free(&program->prelude_values);
  ms_defs_free(&program->defs); ms_tys_free(&program->types); ms_arena_free(&program->arena);
}

uint32_t ms_check_add_module(MsCheckProgram *program, MsName file, const MsModule *tree) {
  ms_module_list_push(&program->modules, (MsModuleInfo){.file = file, .id = file, .tree = tree});
  return (uint32_t)program->modules.len - 1;
}

/* ---- diagnostic reporting & formatting ---- */

void ms_check_report(MsCheckProgram *program, uint32_t module, MsPos pos, MsCheckPhase phase, MsString message) {
  ms_check_diag_list_push(&program->diagnostics, (MsCheckDiag){.module = module, .pos = pos, .phase = phase, .message = message, .stage = program->stage});
}

void ms_check_appendf_va(const MsCheckProgram *program, MsStrBuild *out, MsCheckFmtExt ext, const char *fmt, va_list *ap) {
  for (const char *p = fmt; *p != '\0'; p++) {
    if (*p != '%') { ms_strbuild_append_byte(out, (uint8_t)*p); continue; }
    if (*++p == '\0') break;
    if (ext != NULL && ext(out, program, *p, ap)) continue;
    switch (*p) {
    case '%': ms_strbuild_append_byte(out, '%'); break;
    case 's': { const char *t = va_arg(*ap, const char *); if (t != NULL) ms_strbuild_append_text(out, t); break; }
    case 'S': ms_strbuild_append(out, *va_arg(*ap, const MsSpan *)); break;
    case 'N': ms_strbuild_append(out, ms_check_span(program, va_arg(*ap, MsName))); break;
    case 'T': ms_ty_show(out, program->names, &program->types, va_arg(*ap, MsTy)); break;
    case 'u': ms_strbuild_append_u64(out, va_arg(*ap, unsigned)); break;
    case 'd': ms_strbuild_append_i64(out, va_arg(*ap, int)); break;
    case 'z': if (p[1] == 'u') { p++; ms_strbuild_append_u64(out, (uint64_t)va_arg(*ap, size_t)); } break;
    case 'l': if (p[1] == 'l' && p[2] == 'u') { p += 2; ms_strbuild_append_u64(out, va_arg(*ap, uint64_t)); } break;
    default: ms_strbuild_append_byte(out, '%'); ms_strbuild_append_byte(out, (uint8_t)*p); break;
    }
  }
}

void ms_check_appendf_(const MsCheckProgram *program, MsStrBuild *out, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); ms_check_appendf_va(program, out, NULL, fmt, &ap); va_end(ap);
}

void ms_check_reportf_(MsCheckProgram *program, uint32_t module, MsPos pos, MsCheckPhase phase, const char *fmt, ...) {
  MsStrBuild text = ms_strbuild_new();
  va_list ap; va_start(ap, fmt); ms_check_appendf_va(program, &text, NULL, fmt, &ap); va_end(ap);
  ms_check_report(program, module, pos, phase, ms_strbuild_finish(&text));
}

void ms_check_attach_end(MsCheckProgram *program, MsPos end) { MsCheckDiag *last = ms_check_diag_list_last(&program->diagnostics); last->has_end = true; last->end = end; }
void ms_check_attach_fix(MsCheckProgram *program, MsPos pos, MsPos end, MsString replacement) {
  MsCheckDiag *last = ms_check_diag_list_last(&program->diagnostics);
  last->has_fix = true; last->fix_pos = pos; last->fix_end = end; last->fix_text = replacement;
}

/* ---- declaration pass ---- */

MsTypeParams ms_check_decl_type_params(const MsDecl *decl) {
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN: return decl->u.fn.type_params;
  case MS_D_TYPE: return decl->u.type.type_params;
  case MS_D_ENUM: return decl->u.enumeration.type_params;
  case MS_D_ALIAS: return decl->u.alias.type_params;
  case MS_D_INTERFACE: return decl->u.iface.type_params;
  case MS_D_CONST: case MS_D_IMPL: case MS_D_TEST: break;
  }
  return (MsTypeParams){0};
}

static bool is_type_like(const MsDecl *decl, bool c_struct, MsTyKind *kind) {
  switch ((MsDeclKind)decl->kind) {
  case MS_D_TYPE: *kind = decl->u.type.external && !c_struct ? MS_TY_NATIVE : MS_TY_TYPE; return true;
  case MS_D_ENUM: *kind = MS_TY_ALTERNATIVE; return true;
  case MS_D_INTERFACE: *kind = MS_TY_CONTRACT; return true;
  case MS_D_FN: case MS_D_CONST: case MS_D_ALIAS: case MS_D_IMPL: case MS_D_TEST: return false;
  }
  return false;
}

static MsSymbolKind symbol_kind(const MsDecl *decl) {
  MsTyKind unused = MS_TY_TYPE;
  return is_type_like(decl, false, &unused) ? MS_SYMBOL_TYPE : (decl->kind == MS_D_ALIAS ? MS_SYMBOL_ALIAS : MS_SYMBOL_FN);
}

MsName ms_check_unique_id(MsCheckProgram *program, const char *prefix) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, prefix); ms_strbuild_append_u64(&text, ++program->serial);
  const MsName id = ms_names_intern(program->names, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return id;
}

static MsBuiltin builtin_of(const MsCheckProgram *program, const MsSymbol *symbol) {
  const MsSpan file = ms_check_span(program, program->modules.ptr[symbol->module].id), sname = ms_check_span(program, symbol->name);
  if (!ms_span_starts_with_text(file, "@std/")) return MS_BUILTIN_NONE;
  const MsBuiltin src = ms_builtin_source(file, sname);
  if (src != MS_BUILTIN_NONE) return src;
  MsStrBuild id = ms_strbuild_new();
  ms_std_path(&id, sname);
  const MsBuiltin by_id = ms_builtin_from_id(ms_strbuild_span(&id));
  ms_strbuild_free(&id);
  return by_id;
}

static bool prelude_case_name(MsSpan text) {
  return ms_span_is_text(text, "some") || ms_span_is_text(text, "null") || ms_span_is_text(text, "ok") || ms_span_is_text(text, "error");
}

/* The type a built-in declaration stands for: the primitive itself, or a bare row of the checker-built type of that name. */
static MsTy declared_builtin(MsCheckProgram *program, MsName name, MsBuiltin primitive) {
  if (primitive != MS_BUILTIN_NONE) return resolver_primitive(program, primitive);
  const MsBuiltin marker = ms_builtin_marker(ms_check_span(program, name));
  return marker == MS_BUILTIN_NONE ? MS_TY_NONE : ms_ty_intern(&program->types, &(MsTyDesc){.name = name, .id = name, .kind = MS_TY_TYPE, .builtin = marker});
}

void ms_check_declare(MsCheckProgram *program, uint32_t module) {
  const MsModule *tree = program->modules.ptr[module].tree;
  program->modules.ptr[module].symbols_from = (uint32_t)program->symbols.len;
  const bool user = ms_check_is_user_module(program, module);
  const bool intrinsics = !user && ms_check_name_is(program, program->modules.ptr[module].id, "@std/intrinsics.ms");
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    const MsDecl *decl = tree->decls[i]; MsName name = MS_NAME_EMPTY;
    if (!ms_decl_name(decl, &name)) continue;
    const MsSpan text = ms_check_span(program, name);
    if (user && prelude_case_name(text)) {
      ms_check_reportf(program, module, decl->pos, MS_CHECK_RESOLUTION,
                       "declaration %N reuses a prelude constructor name; rename it, because %N always refers to the prelude case", name, name);
    }
    if (user && (ms_is_prelude_type(text) || ms_span_is_text(text, "print") || ms_span_is_text(text, "ok_or"))) {
      ms_check_reportf(program, module, decl->pos, MS_CODE(2001, 5),
                       "declaration %N reuses a prelude name; rename it, because %N always refers to the standard declaration", name, name);
      continue;
    }
    for (uint32_t at = 0; user && decl->kind == MS_D_ENUM && at < decl->u.enumeration.cases.len; at++) {
      const MsCase *kase = decl->u.enumeration.cases.ptr[at];
      if (prelude_case_name(ms_check_span(program, kase->name)))
        ms_check_reportf(program, module, kase->pos, MS_CHECK_RESOLUTION,
                         "enum case %N reuses a prelude constructor name; rename it, because %N always refers to the prelude case", kase->name, kase->name);
    }
    const MsBuiltin primitive = ms_builtin_primitive(text);
    if (intrinsics && decl->kind == MS_D_TYPE && decl->u.type.external) {
      /* intrinsics.ms declares each built-in type once for documentation/editors; the name still resolves to the built-in. */
      MsSymbol sym = {.name = name, .id = ms_check_unique_id(program, "symbol"), .kind = MS_SYMBOL_TYPE, .native = MS_NATIVE_SOURCE,
                      .module = module, .decl = decl, .ty = declared_builtin(program, name, primitive)};
      ms_symbol_list_push(&program->symbols, sym);
      ms_scope_put(&program->modules.ptr[module].scope, name, (MsSymbolId)program->symbols.len - 1);
      continue;
    }
    if (primitive != MS_BUILTIN_NONE || ms_scope_has(&program->modules.ptr[module].scope, name)) {
      ms_check_reportf(program, module, decl->pos, MS_CHECK_RESOLUTION,
                       "duplicate or intrinsic name %N; this name is already declared, imported, or built in, so rename one of them", name);
      continue;
    }
    if (user && program->modules.ptr[module].from_package &&
        ((decl->kind == MS_D_FN && decl->u.fn.external) || (decl->kind == MS_D_TYPE && decl->u.type.external))) {
      ms_check_reportf(program, module, decl->pos, MS_CHECK_TYPE,
                       "extern declaration %N is not allowed in a fetched package; packages hold source only", name);
    }
    if (user && decl->kind == MS_D_TYPE && decl->u.type.external && decl->u.type.type_params.len != 0)
      ms_check_reportf(program, module, decl->pos, MS_CHECK_TYPE, "extern type %N cannot be generic; declare one extern type per native handle", name);
    MsSymbol sym = {.name = name, .id = ms_check_unique_id(program, "symbol"), .kind = symbol_kind(decl),
                    .native = decl->kind == MS_D_FN && decl->u.fn.external ? MS_NATIVE_EXTERN : MS_NATIVE_SOURCE,
                    .module = module, .exported = decl->is_exported, .decl = decl};
    MsTyKind kind = MS_TY_TYPE;
    if (is_type_like(decl, ms_check_decl_is_c_struct(decl), &kind)) {
      sym.def = ms_defs_add(&program->defs, kind, (uint32_t)program->symbols.len);
      sym.ty = ms_ty_intern(&program->types, &(MsTyDesc){.name = sym.name, .id = sym.id, .kind = kind, .builtin = builtin_of(program, &sym), .def = sym.def});
    }
    ms_symbol_list_push(&program->symbols, sym);
    ms_scope_put(&program->modules.ptr[module].scope, name, (MsSymbolId)program->symbols.len - 1);
  }
  program->modules.ptr[module].symbols_to = (uint32_t)program->symbols.len;
}

static bool symbol_is_constant(const MsSymbol *sym) { return sym->decl != NULL && sym->decl->kind == MS_D_CONST; }

const char *ms_symbol_description(uint32_t module, const MsSymbol *sym) {
  const bool imp = sym->module != module;
  if (symbol_is_constant(sym)) return imp ? "imported constant" : "constant";
  return sym->kind == MS_SYMBOL_FN ? (imp ? "imported function" : "function")
                                   : (sym->kind == MS_SYMBOL_TYPE ? (imp ? "imported type" : "type") : "declaration");
}

/* ---- export visibility ---- */

MS_LIST_DEFINE(SeenTyList, seen_ty_list, MsTy)
typedef struct Walk { MsCheckProgram *program; uint32_t module; MsPos pos; SeenTyList seen; } Walk;

static void exposes(Walk *walk, MsTy ty) {
  const MsTyTable *types = &walk->program->types;
  if (ty == MS_TY_NONE) return;
  for (size_t i = 0; i < walk->seen.len; i++) if (walk->seen.ptr[i] == ty) return;
  seen_ty_list_push(&walk->seen, ty);
  const MsTyKind kind = ms_ty_kind(types, ty);
  const uint32_t def_index = ms_ty_row(types, ty)->def;
  if (def_index != 0 && (kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE || kind == MS_TY_CONTRACT)) {
    const MsSymbol *sym = &walk->program->symbols.ptr[ms_defs_get(&walk->program->defs, def_index)->symbol];
    if (sym->module == walk->module && !sym->exported)
      ms_check_reportf(walk->program, walk->module, walk->pos, MS_CHECK_TYPE,
                       "public signature exposes private type %N; add 'export' to its declaration or keep the function private", sym->name);
  }
  for (size_t i = 0; i < ms_ty_arg_count(types, ty); i++) exposes(walk, ms_ty_args(types, ty)[i]);
  for (size_t i = 0; i < ms_ty_param_count(types, ty); i++) exposes(walk, ms_ty_params(types, ty)[i].ty);
  if (kind == MS_TY_FUNCTION) exposes(walk, ms_ty_result(types, ty));
}

static void check_export_site(MsCheckProgram *program, uint32_t module, MsPos pos, MsTy ty) {
  Walk walk = {.program = program, .module = module, .pos = pos};
  exposes(&walk, ty); seen_ty_list_free(&walk.seen);
}

static void check_export_fields(MsCheckProgram *program, uint32_t module, MsPos pos, const MsTyParamList *list) {
  for (size_t i = 0; i < list->len; i++) check_export_site(program, module, pos, list->ptr[i].ty);
}

void ms_check_exports(MsCheckProgram *program, uint32_t module) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  for (MsSymbolId id = info->symbols_from; id < info->symbols_to; id++) {
    const MsSymbol *sym = &program->symbols.ptr[id];
    if (!sym->exported || sym->decl == NULL || sym->ty == MS_TY_NONE) continue;
    const MsPos pos = sym->decl->pos;
    if (sym->decl->kind == MS_D_FN || sym->decl->kind == MS_D_ALIAS || sym->decl->kind == MS_D_CONST) check_export_site(program, module, pos, sym->ty);
    else if (sym->def != 0) {
      const MsDef *def = ms_defs_get(&program->defs, sym->def);
      check_export_fields(program, module, pos, &def->fields);
      for (size_t i = 0; i < def->cases.len; i++) check_export_fields(program, module, pos, &def->cases.ptr[i].fields);
      for (size_t i = 0; i < def->operations.len; i++) check_export_site(program, module, pos, def->operations.ptr[i].ty);
    }
  }
}

/* ---- module-level constants ---- */

typedef struct Constants { MsCheckProgram *program; uint32_t module; uint8_t *state; bool *reported; } Constants;

static const MsSymbol *find_const_symbol(const Constants *pass, MsName name) {
  const MsModuleInfo *mod = &pass->program->modules.ptr[pass->module];
  const MsSymbolId *id = ms_scope_get(&mod->scope, name);
  if (id == NULL) id = ms_scope_get(&mod->imports, name);
  return id == NULL || *id == 0 ? NULL : &pass->program->symbols.ptr[*id];
}

static bool acceptable(Constants *pass, const MsExpr *expr) {
  switch ((MsExprKind)expr->kind) {
  case MS_E_NUMBER: case MS_E_BOOL: case MS_E_VOID: return true;
  case MS_E_TEXT:
    for (uint32_t i = 0; i < expr->u.text.len; i++) if (expr->u.text.ptr[i].expr != NULL && !acceptable(pass, expr->u.text.ptr[i].expr)) return false;
    return true;
  case MS_E_LIST:
    for (uint32_t i = 0; i < expr->u.list.len; i++) if (!acceptable(pass, expr->u.list.ptr[i])) return false;
    return true;
  case MS_E_MAP:
    for (uint32_t i = 0; i < expr->u.map.len; i++) if (!acceptable(pass, expr->u.map.ptr[i].key) || !acceptable(pass, expr->u.map.ptr[i].value)) return false;
    return true;
  case MS_E_UNARY: return acceptable(pass, expr->u.bin.left);
  case MS_E_BINARY: return acceptable(pass, expr->u.bin.left) && acceptable(pass, expr->u.bin.right);
  case MS_E_MEMBER: {
    const MsExpr *left = expr->u.member.left;
    const MsSymbol *sym = left->kind == MS_E_NAME ? find_const_symbol(pass, left->u.sym) : NULL;
    if (sym != NULL && sym->kind == MS_SYMBOL_TYPE) return true;
    break;
  }
  case MS_E_NAME: {
    const MsSymbol *sym = find_const_symbol(pass, expr->u.sym);
    if (sym == NULL || symbol_is_constant(sym)) return true;
    ms_check_reportf(pass->program, pass->module, expr->pos, MS_CHECK_TYPE,
                     "a constant can refer only to other constants, but %N is a %s; compute the value in a function",
                     expr->u.sym, ms_symbol_description(pass->module, sym));
    return false;
  }
  case MS_E_APPLY: case MS_E_INDEX: case MS_E_PROBE: case MS_E_LAMBDA: case MS_E_CALL: case MS_E_MATCH: break;
  }
  ms_check_reportf(pass->program, pass->module, expr->pos, MS_CODE(3070, 0),
                   "a constant takes literals, operators, collections, and other constants; compute this value in a function");
  return false;
}

static void visit_const(Constants *pass, MsSymbolId id);

static void walk_references(Constants *pass, const MsExpr *expr) {
  switch ((MsExprKind)expr->kind) {
  case MS_E_NAME: {
    const MsSymbol *sym = find_const_symbol(pass, expr->u.sym);
    if (sym != NULL && symbol_is_constant(sym) && sym->module == pass->module) visit_const(pass, (MsSymbolId)(sym - pass->program->symbols.ptr));
    return;
  }
  case MS_E_MEMBER: walk_references(pass, expr->u.member.left); return;
  case MS_E_UNARY: walk_references(pass, expr->u.bin.left); return;
  case MS_E_BINARY: walk_references(pass, expr->u.bin.left); walk_references(pass, expr->u.bin.right); return;
  case MS_E_LIST: for (uint32_t i = 0; i < expr->u.list.len; i++) walk_references(pass, expr->u.list.ptr[i]); return;
  case MS_E_MAP: for (uint32_t i = 0; i < expr->u.map.len; i++) { walk_references(pass, expr->u.map.ptr[i].key); walk_references(pass, expr->u.map.ptr[i].value); } return;
  case MS_E_TEXT: for (uint32_t i = 0; i < expr->u.text.len; i++) if (expr->u.text.ptr[i].expr != NULL) walk_references(pass, expr->u.text.ptr[i].expr); return;
  case MS_E_NUMBER: case MS_E_BOOL: case MS_E_VOID: case MS_E_APPLY: case MS_E_INDEX: case MS_E_PROBE: case MS_E_LAMBDA: case MS_E_CALL: case MS_E_MATCH: return;
  }
}

static void visit_const(Constants *pass, MsSymbolId id) {
  if (pass->state[id] == 1) {
    if (!pass->reported[id]) {
      pass->reported[id] = true;
      const MsSymbol *sym = &pass->program->symbols.ptr[id];
      ms_check_reportf(pass->program, pass->module, sym->decl->pos, MS_CHECK_TYPE,
                       "constant %N depends on itself; break the cycle or compute the value in a function", sym->name);
    }
    return;
  }
  if (pass->state[id] == 2) return;
  pass->state[id] = 1; walk_references(pass, pass->program->symbols.ptr[id].decl->u.konst.value); pass->state[id] = 2;
}

void ms_check_constants(MsCheckProgram *program, uint32_t module) {
  Constants pass = {.program = program, .module = module};
  const MsModuleInfo *info = &program->modules.ptr[module];
  bool has_const = false;
  for (uint32_t i = 0; i < info->tree->ndecls; i++)
    if (info->tree->decls[i]->kind == MS_D_CONST) { has_const = true; (void)acceptable(&pass, info->tree->decls[i]->u.konst.value); }
  if (!has_const) return;
  pass.state = MS_ARENA_NEW_ARRAY(&program->arena, uint8_t, program->symbols.len);
  pass.reported = MS_ARENA_NEW_ARRAY(&program->arena, bool, program->symbols.len);
  for (MsSymbolId id = info->symbols_from; id < info->symbols_to; id++) if (symbol_is_constant(&program->symbols.ptr[id])) visit_const(&pass, id);
}
