/* compiler/check/bodies.c: walking declarations and statements, and the locals in scope. */
#include "base/alloc.h"
#include "compiler/check/check_internal.h"
#include "compiler/syntax/walk.h"

static MsName intern_s(const Body *body, const char *text) {
  return ms_names_intern(body->program->names, ms_span_of_text(text));
}

static void resolver_leave(Body *body, size_t mark) {
  ms_name_list_truncate(&body->resolver.names, mark);
  ms_ty_list_truncate(&body->resolver.types, mark);
}

void body_set_type(Body *body, MsNode node, MsTy ty) {
  if (node < body->facts->node_count) {
    body->facts->types[node] = ty;
    ms_node_journal_push(&body->typed, node);
  }
}

void body_set_ref(Body *body, MsNode node, MsRef ref) {
  if (node < body->facts->node_count) body->facts->refs[node] = ref;
}

MsTy body_primitive(Body *body, MsBuiltin builtin) { return resolver_primitive(body->program, builtin); }
size_t body_scope_mark(const Body *body) { return body->locals.len; }

void body_scope_reset(Body *body, size_t mark) {
  while (body->locals.len > mark) {
    const MsLocal *top = &body->locals.ptr[--body->locals.len];
    body->local_latest.at[top->name] = top->shadowed;
  }
}

void body_push_local(Body *body, MsLocal local) {
  uint32_t *latest = ms_name_index_slot(&body->local_latest, local.name);
  local.shadowed = *latest;
  ms_local_list_push(&body->locals, local);
  *latest = (uint32_t)body->locals.len;
}

static void body_free(Body *body) {
  resolver_free(&body->resolver);
  body_scope_reset(body, 0);
  ms_name_index_give(body->program, &body->local_latest);
  ms_local_list_free(&body->locals);
  body_narrow_list_free(&body->narrowed);
  ms_node_journal_free(&body->typed);
  ms_pending_try_list_free(&body->pending_tries);
}

MsRef body_local_ref(const Body *body, const MsLocal *local) {
  return (MsRef){.kind = local->kind, .local = local->id, .decl = {body->module, local->site}};
}

MsLocal *body_declare(Body *body, MsName name, MsTy ty, MsRefKind kind, bool is_var, MsNode site, MsPos pos) {
  ty = ms_ty_unref(&body->program->types, ty); /* a name bound to a stored borrow reads the value behind it */
  ms_local_record_list_push(&body->program->bindings,
                            (MsLocalRecord){.module = body->module, .name = name, .ty = ty, .pos = pos});
  MsLocal local = {.name = name, .ty = ty, .kind = kind, .is_var = is_var, .site = site, .decl = pos, .depth = body->depth};
  local.id = kind == MS_REF_LOCAL ? body->next_local++ : 0;
  body_push_local(body, local);
  MsLocal *placed = ms_local_list_last(&body->locals);
  if (!body->quiet && body->const_depth == 0 && ms_check_is_user_module(body->program, body->module)) {
    const MsSpan text = ms_names_span(body->program->names, name);
    if (!ms_span_is_text(text, "_") && !ms_span_is_text(text, "self")) {
      for (uint32_t at = placed->shadowed; at != 0; at = body->locals.ptr[at - 1].shadowed) {
        if (!body->locals.ptr[at - 1].rejected && body->locals.ptr[at - 1].depth < body->depth) {
          ms_check_reportf(body->program, body->module, pos, MS_CODE(3000, 4),
                           "binding %S shadows an outer binding of the same name; rename one of them, or assign to the outer 'var'",
                           text);
          break;
        }
      }
    }
  }
  return placed;
}

const MsLocal *body_find_any_local(const Body *body, MsName name) {
  return (name >= body->local_latest.len || body->local_latest.at[name] == 0)
             ? NULL
             : &body->locals.ptr[body->local_latest.at[name] - 1];
}

const MsLocal *body_find_local(const Body *body, MsName name) {
  const MsLocal *local = body_find_any_local(body, name);
  return local != NULL && local->rejected ? NULL : local;
}

bool body_is_none_name(const Body *body, const MsExpr *expr) {
  return expr->kind == MS_E_NAME && body_find_local(body, expr->u.sym) == NULL &&
         ms_span_is_text(ms_names_span(body->program->names, expr->u.sym), "null");
}

static bool rejected_value(const Body *body, const MsExpr *value) {
  const uint32_t start = ms_expr_start(value).offset;
  for (size_t i = 0; i < body->program->diagnostics.len; i++) {
    const MsCheckDiag *d = &body->program->diagnostics.ptr[i];
    if (d->module == body->module && d->pos.offset >= start && d->pos.offset < value->end.offset) return true;
  }
  return false;
}

static MsTy element_type(Body *body, MsTy iterable, MsTy *stream_result) {
  *stream_result = MS_TY_NONE;
  const MsTyTable *types = &body->program->types;
  if ((ms_ty_is(types, iterable, MS_BUILTIN_List) || ms_ty_is(types, iterable, MS_BUILTIN_Set)) &&
      ms_ty_arg_count(types, iterable) == 1) {
    return ms_ty_args(types, iterable)[0];
  }
  MsTy array_elem = MS_TY_NONE;
  if (body_c_array_info(body, iterable, NULL, &array_elem)) return array_elem;
  if (ms_ty_is(types, iterable, MS_BUILTIN_Map) && ms_ty_arg_count(types, iterable) == 2) {
    return body_std_type(body, "MapEntry", ms_ty_args(types, iterable), 2);
  }
  MsMethodMatchList found = {0};
  ms_check_find_method(body->program, iterable, intern_s(body, "next"), &found);
  MsTy element = MS_TY_NONE;
  if (found.len != 0) {
    MsTy res = ms_ty_result(types, found.ptr[0].ty), raw = MS_TY_NONE;
    const MsTy ok = ms_ty_unwrap_result(types, res);
    if (ok != MS_TY_NONE) { raw = res; res = ok; }
    element = ms_ty_unwrap_nullable(types, res);
    if (element != MS_TY_NONE) *stream_result = raw;
  }
  ms_method_match_list_free(&found);
  if (element == MS_TY_NONE) {
    MsMethodMatchList iters = {0};
    ms_check_find_method(body->program, iterable, intern_s(body, "iterate"), &iters);
    if (iters.len != 0 && ms_ty_kind(types, iters.ptr[0].ty) == MS_TY_FUNCTION &&
        ms_ty_param_count(types, iters.ptr[0].ty) == 0) {
      const MsTy iter_ty = ms_ty_unref(types, ms_ty_result(types, iters.ptr[0].ty));
      MsMethodMatchList nexts = {0};
      ms_check_find_method(body->program, iter_ty, intern_s(body, "next"), &nexts);
      if (nexts.len != 0) {
        MsTy res = ms_ty_result(types, nexts.ptr[0].ty), raw = MS_TY_NONE;
        const MsTy ok = ms_ty_unwrap_result(types, res);
        if (ok != MS_TY_NONE) { raw = res; res = ok; }
        element = ms_ty_unwrap_nullable(types, res);
        if (element != MS_TY_NONE) *stream_result = raw;
      }
      ms_method_match_list_free(&nexts);
    }
    ms_method_match_list_free(&iters);
  }
  return element;
}

static void report_pattern(Body *body, MsPos pos, const char *text) {
  if (!body->quiet) {
    ms_check_report(body->program, body->module, pos, MS_CHECK_TYPE, ms_string_from_span(ms_span_of_text(text)));
  }
}

static void reject_pattern(Body *body, const MsPattern *pattern) {
  switch ((MsPatternKind)pattern->kind) {
  case MS_P_NAME:
    (void)body_declare(body, pattern->u.name, MS_TY_NONE, MS_REF_LOCAL, false, pattern->id, pattern->pos);
    ms_local_list_last(&body->locals)->rejected = true;
    break;
  case MS_P_LIST:
    for (uint32_t i = 0; i < pattern->u.list.len; i++) reject_pattern(body, pattern->u.list.ptr[i]);
    break;
  case MS_P_TYPE:
    for (uint32_t i = 0; i < pattern->u.fields.len; i++) reject_pattern(body, pattern->u.fields.ptr[i].pattern);
    break;
  }
}

static void bind_pattern_from(Body *body, const MsPattern *pattern, MsTy ty, bool is_var, const MsExpr *source);

static void bind_fields(Body *body, const MsPattern *pattern, MsTy ty, bool is_var) {
  if (ty != MS_TY_NONE) (void)body_opaque_deniedf(body, pattern->pos, ty, MS_CHECK_TYPE, "its fields cannot be destructured here");
  const MsDef *def = ty == MS_TY_NONE ? NULL : body_def(body, ty);
  for (uint32_t i = 0; i < pattern->u.fields.len; i++) {
    const MsPatternField *f = &pattern->u.fields.ptr[i];
    for (uint32_t before = 0; before < i; before++) {
      if (pattern->u.fields.ptr[before].name == f->name) {
        if (!body->quiet) {
          ms_check_reportf(body->program, body->module, f->pos, MS_CHECK_TYPE,
                           "duplicate type field %N; bind each field once", f->name);
        }
        break;
      }
    }
    MsTy field_ty = MS_TY_NONE;
    uint32_t at = 0;
    const bool found = ty != MS_TY_NONE && body_field(body, ty, f->name, &field_ty, &at);
    if (!found && def != NULL && !ms_ty_has_invalid(&body->program->types, ty) && !body->quiet) {
      MsSpanList names = {0};
      for (size_t e = 0; e < def->fields.len; e++) {
        ms_span_list_push(&names, ms_names_span(body->program->names, def->fields.ptr[e].name));
      }
      MsStrBuild text = ms_strbuild_new();
      ms_check_appendf(body->program, &text, "unknown type field %N; fields: ", f->name);
      ms_suggest_list(&text, &names, 12);
      ms_span_list_free(&names);
      ms_check_report(body->program, body->module, f->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
    }
    bind_pattern_from(body, f->pattern, found ? field_ty : MS_TY_NONE, is_var, NULL);
  }
}

static void bind_pattern_from(Body *body, const MsPattern *pattern, MsTy ty, bool is_var, const MsExpr *source) {
  const MsTyTable *types = &body->program->types;
  body_set_type(body, pattern->id, ty);
  if (pattern->kind == MS_P_NAME) {
    const MsLocal *local = body_declare(body, pattern->u.name, ty, MS_REF_LOCAL, is_var, pattern->id, pattern->pos);
    body_set_ref(body, pattern->id, body_local_ref(body, local));
    return;
  }
  const bool known = !ms_ty_has_invalid(types, ty);
  if (pattern->kind == MS_P_LIST) {
    const bool list = ms_ty_is(types, ty, MS_BUILTIN_List) && ms_ty_arg_count(types, ty) == 1;
    if (!list) {
      report_pattern(body, pattern->pos, "positional binding requires a list; use [a, b] patterns only with List values");
      reject_pattern(body, pattern);
      return;
    }
    if (source != NULL && source->kind == MS_E_LIST && source->u.list.len != pattern->u.list.len) {
      report_pattern(body, pattern->pos,
                     "statically known list length does not match binding; bind exactly as many names as the list has elements");
    }
    const MsTy elem = ms_ty_args(types, ty)[0];
    for (uint32_t i = 0; i < pattern->u.list.len; i++) {
      bind_pattern_from(body, pattern->u.list.ptr[i], elem, is_var, NULL);
    }
    return;
  }
  if (known && (ms_ty_kind(types, ty) != MS_TY_TYPE || ms_ty_builtin(types, ty) != MS_BUILTIN_NONE)) {
    report_pattern(body, pattern->pos, "type binding requires a type; destructure only type values, or bind the whole value to one name");
    reject_pattern(body, pattern);
    return;
  }
  bind_fields(body, pattern, ty, is_var);
}

static void stmt_bind(Body *body, const MsStmt *stmt) {
  const MsTy declared = stmt->u.bind.ty != NULL ? resolver_type(&body->resolver, stmt->u.bind.ty) : MS_TY_NONE;
  const Context ctx = {.name = stmt->u.bind.pattern->kind == MS_P_NAME ? stmt->u.bind.pattern->u.name : MS_NAME_EMPTY};
  const MsTy value = body_expect(body, stmt->u.bind.value, declared, ctx);
  if (stmt->u.bind.ty == NULL && body_is_none_type(body, value)) {
    body_report_uninferred_none(body, stmt->u.bind.value->pos);
  } else if (stmt->u.bind.ty == NULL && value != MS_TY_NONE && !body->quiet && stmt->u.bind.value->kind != MS_E_MEMBER &&
             body_has_foreign_variable(body, value)) {
    ms_check_reportf(body->program, body->module, stmt->u.bind.value->pos, MS_CODE(3080, 1),
                     "cannot infer the type of this value: %T leaves a type parameter open; annotate the binding with the full type", value);
  }
  const MsExpr *named = stmt->u.bind.value;
  const MsExpr *callee = named->kind == MS_E_CALL ? named->u.call.callee : NULL;
  if (stmt->u.bind.is_mutable && callee != NULL && callee->kind == MS_E_MEMBER &&
      ms_span_is_text(ms_names_span(body->program->names, callee->u.member.name), "read")) {
    MsTy pointer = ms_facts_type(body->facts, callee->u.member.left->id);
    if (ms_ty_is(&body->program->types, pointer, MS_BUILTIN_Nullable)) pointer = ms_ty_args(&body->program->types, pointer)[0];
    if (ms_ty_is(&body->program->types, pointer, MS_BUILTIN_ConstPtr) && ms_ty_kind(&body->program->types, value) == MS_TY_TYPE) {
      ms_check_reportf(body->program, body->module, named->pos, MS_CHECK_TYPE,
                       "`var` borrows what a ConstPtr points at to change it, but a ConstPtr is read-only; bind it with "
                       "`:=`, or take a Ptr[T] to change C memory");
    }
  }
  if (declared == MS_TY_NONE && named->kind == MS_E_MEMBER && !body->quiet) {
    MsMethodMatchList found = {0};
    const MsTy receiver = ms_facts_type(body->facts, named->u.member.left->id);
    ms_check_find_method(body->program, receiver, named->u.member.name, &found);
    const MsMethodEntry *entry = found.len != 0 ? found.ptr[0].entry : NULL;
    if (entry != NULL && entry->variables.len > entry->shared) {
      ms_check_reportf(body->program, body->module, named->pos, MS_CHECK_TYPE,
                       "a generic method value requires explicit specialization; write it with its type arguments, such as `result.map[Type]`, or call it with arguments");
    }
    const MsTy result = value != MS_TY_NONE && ms_ty_kind(&body->program->types, value) == MS_TY_FUNCTION
                            ? ms_ty_result(&body->program->types, value) : MS_TY_NONE;
    const bool hands_out =
        entry != NULL && entry->source != NULL && result != MS_TY_NONE &&
        ((entry->source->consuming && ms_check_holds_resource(body->program, receiver) &&
          !ms_check_property(body->program, receiver, MS_PROPERTY_CLONABLE)) ||
         (entry->source->holding && ms_check_holds_resource(body->program, result) &&
          !ms_check_property(body->program, result, MS_PROPERTY_CLONABLE)));
    if (hands_out) {
      ms_check_reportf(body->program, body->module, named->pos, MS_CHECK_TYPE,
                       "a method that consumes a resource or answers a view of it cannot be used as a value, since the value could be called twice; call the method directly");
    }
    ms_method_match_list_free(&found);
  }
  const MsTy kept = stmt->u.bind.is_mutable ? value : body_lifted_function(body, stmt->u.bind.value, value);
  bind_pattern_from(body, stmt->u.bind.pattern, declared != MS_TY_NONE ? declared : kept, stmt->u.bind.is_mutable,
                    stmt->u.bind.value);
  if (stmt->u.bind.pattern->kind == MS_P_NAME && stmt->u.bind.ty != NULL && stmt->u.bind.ty->kind == MS_TYPE_FN) {
    ms_local_list_last(&body->locals)->written_fn = true;
  }
  const MsExprKind written = stmt->u.bind.value->kind;
  if (stmt->u.bind.pattern->kind == MS_P_NAME && stmt->u.bind.ty == NULL && !stmt->u.bind.is_mutable &&
      (written == MS_E_LAMBDA || written == MS_E_MEMBER || written == MS_E_APPLY)) {
    MsLocal *bound = ms_local_list_last(&body->locals);
    bound->fn_params = body_function_params(body, stmt->u.bind.value, value, &bound->fn_module);
    bound->fn_names = bound->fn_params == NULL && value != MS_TY_NONE &&
                              ms_ty_kind(&body->program->types, value) == MS_TY_FUNCTION
                          ? body_function_names(body, stmt->u.bind.value, written == MS_E_APPLY ? MS_TY_NONE : value)
                          : NULL;
  }
}

static void stmt_assign(Body *body, const MsStmt *stmt) {
  MsTy target = MS_TY_NONE;
  if (stmt->u.assign.target != NULL) {
    target = body_expr(body, stmt->u.assign.target, MS_TY_NONE);
    const MsRef *ref = ms_facts_ref(body->facts, stmt->u.assign.target->id);
    if (stmt->u.assign.target->kind == MS_E_MEMBER && (ref == NULL || ref->kind != MS_REF_FIELD) && !body->quiet) {
      ms_check_reportf(body->program, body->module, stmt->u.assign.target->pos, MS_CODE(3000, 12),
                       "assignment requires a type field; only fields of a type value can be assigned with 'x.field = ...'");
    }
    MsExpr *ctr = NULL, *key = NULL;
    if (ms_expr_index(stmt->u.assign.target, &ctr, &key)) {
      const MsTyTable *types = &body->program->types;
      const MsTy ctr_ty = ms_facts_type(body->facts, ctr->id);
      const bool builtin_idx = ms_ty_is(types, ctr_ty, MS_BUILTIN_List) || ms_ty_is(types, ctr_ty, MS_BUILTIN_Map) ||
                               ms_ty_is(types, ctr_ty, MS_BUILTIN_Bytes) || body_c_array_info(body, ctr_ty, NULL, NULL) ||
                               body_is_c_memory(body, ctr_ty);
      if (ctr_ty != MS_TY_NONE && !ms_ty_is_invalid(types, ctr_ty) && !builtin_idx) {
        MsMethodMatchList found = {0};
        ms_check_find_method(body->program, ctr_ty, intern_s(body, "set"), &found);
        bool ok = false;
        if (found.len == 1 && ms_ty_kind(types, found.ptr[0].ty) == MS_TY_FUNCTION &&
            ms_ty_param_count(types, found.ptr[0].ty) == 2) {
          const MsMethod *src = found.ptr[0].entry != NULL
                                    ? found.ptr[0].entry->source
                                    : (found.ptr[0].operation != NULL
                                           ? ms_check_operation_declaration(body->program, ctr_ty, found.ptr[0].operation)
                                           : NULL);
          ok = src != NULL && src->mutating;
          if (ok && target == MS_TY_NONE) target = ms_ty_params(types, found.ptr[0].ty)[1].ty;
        }
        ms_method_match_list_free(&found);
        if (!ok && !body->quiet) {
          ms_check_reportf(body->program, body->module, stmt->u.assign.target->pos, MS_CHECK_TYPE,
                           "cannot assign by index on %T; implement IndexedSet with 'var fn set(key K, value V) Void'",
                           ctr_ty);
        }
      }
    }
  } else {
    const MsName name = stmt->u.assign.name;
    const MsLocal *local = body_find_any_local(body, name);
    if (local != NULL) {
      if (!local->is_var && !body->quiet) {
        MsVarFix fix = {0};
        const bool has_fix = ms_var_fix(body->source, local->decl, &fix);
        ms_check_reportf(body->program, body->module, stmt->pos, MS_CODE(3060, 0),
                         "cannot assign immutable binding %N; declare it with 'var %N = ...' instead of '%N := ...'",
                         name, name, name);
        if (has_fix) ms_check_attach_fix(body->program, fix.pos, fix.end, fix.replacement);
      }
      if (!local->rejected) {
        target = local->ty;
        body_set_ref(body, stmt->id, body_local_ref(body, local));
      }
    } else if (!body->quiet) {
      const MsSymbolId *id = ms_scope_get(&body->program->modules.ptr[body->module].scope, name);
      if (id == NULL) id = ms_scope_get(&body->program->modules.ptr[body->module].imports, name);
      if (id != NULL && *id != 0) {
        ms_check_reportf(body->program, body->module, stmt->pos, MS_CHECK_TYPE,
                         "cannot assign to %s %N; assignment targets are 'var' bindings and type fields",
                         ms_symbol_description(body->module, &body->program->symbols.ptr[*id]), name);
      } else {
        body_report_unknown_binding(body, stmt->pos, name, false);
      }
    }
  }
  body_set_type(body, stmt->id, target);
  (void)body_expect(body, stmt->u.assign.value, target, (Context){0});
}

static void stmt_if(Body *body, const MsStmt *stmt) {
  body->borrowing_probe = stmt->u.branch.binding != NULL && stmt->u.branch.is_mutable ? stmt->u.branch.cond : NULL;
  const MsTy cond = stmt->u.branch.binding != NULL
                        ? body_expr(body, stmt->u.branch.cond, MS_TY_NONE)
                        : body_expect(body, stmt->u.branch.cond, body_primitive(body, MS_BUILTIN_Bool),
                                      CONTEXT_TEXT("an if condition"));
  const size_t mark = body_scope_mark(body);
  if (stmt->u.branch.binding != NULL) {
    const MsTyTable *types = &body->program->types;
    const MsTy opt = ms_ty_unwrap_nullable(types, cond);
    const MsTy payload = opt != MS_TY_NONE ? opt : ms_ty_unwrap_result(types, cond);
    if (!ms_ty_has_invalid(types, cond) && payload == MS_TY_NONE && !body->quiet) {
      ms_check_reportf(body->program, body->module, stmt->u.branch.cond->pos, MS_CHECK_TYPE,
                       "an if binding requires a nullable or Result, found %T; use 'if' for a Bool condition or 'match' for other alternatives",
                       cond);
    }
    if (opt != MS_TY_NONE) body_report_if_unwrap(body, stmt);
    body->depth++;
    bind_pattern_from(body, stmt->u.branch.binding, payload, stmt->u.branch.is_mutable, NULL);
    body->depth--;
  }
  const size_t narrow = body_narrow_mark(body);
  const bool plain = stmt->u.branch.binding == NULL;
  if (plain) body_narrow(body, stmt->u.branch.cond, true);
  body_block(body, stmt->u.branch.body);
  body_scope_reset(body, mark);
  body_narrow_reset(body, narrow);
  if (plain) body_narrow(body, stmt->u.branch.cond, false);
  body_block(body, stmt->u.branch.else_body);
  body_narrow_reset(body, narrow);
  if (plain && stmt->u.branch.else_body.len == 0 && body_block_exits(body, stmt->u.branch.body)) {
    body_narrow(body, stmt->u.branch.cond, false);
  } else if (plain && stmt->u.branch.else_body.len != 0 && body_block_exits(body, stmt->u.branch.else_body) &&
             !body_block_exits(body, stmt->u.branch.body)) {
    body_narrow(body, stmt->u.branch.cond, true);
  }
}

static void stmt_for(Body *body, const MsStmt *stmt) {
  const MsTy iterable = body_expr(body, stmt->u.each.iter, MS_TY_NONE);
  MsTy stream_result = MS_TY_NONE;
  const MsTy element = element_type(body, iterable, &stream_result);
  if (element == MS_TY_NONE && !ms_ty_has_invalid(&body->program->types, iterable) &&
      ms_ty_kind(&body->program->types, iterable) != MS_TY_VARIABLE && !body->quiet) {
    ms_check_reportf(body->program, body->module, stmt->pos, MS_CHECK_TYPE,
                     "for requires List, Set, Map, a ReadStream, or an Iterator, found %T; iterate a collection, e.g. a list literal [1, 2, 3], or implement ReadStream with "
                     "'var fn next() T?!' and 'var fn close() Void!', or Iterator with 'var fn next() T?'",
                     iterable);
  } else if (element != MS_TY_NONE && stream_result != MS_TY_NONE) {
    body_check_for_stream(body, stmt->pos, stream_result);
  }
  const size_t mark = body_scope_mark(body);
  body->depth++;
  const MsLocal *local = body_declare(body, stmt->u.each.name, element, MS_REF_LOCAL, false, stmt->id, stmt->pos);
  body->depth--;
  body_set_ref(body, stmt->id, body_local_ref(body, local));
  body_set_type(body, stmt->id, element);
  body_block(body, stmt->u.each.body);
  body_scope_reset(body, mark);
}

static bool uninferred_call(const Body *body, const MsExpr *expr) {
  const MsCall *call = NULL;
  for (size_t at = body->facts->calls.len; expr != NULL && expr->kind == MS_E_CALL && call == NULL && at > 0; at--) {
    call = body->facts->calls.ptr[at - 1].node == expr->id ? &body->facts->calls.ptr[at - 1] : NULL;
  }
  for (uint32_t i = 0; call != NULL && i < call->type_arg_count; i++) {
    if (ms_ty_has_invalid(&body->program->types, call->type_args[i])) return true;
  }
  return false;
}

static bool result_is_unit(const MsTyTable *types, MsTy ty) {
  if (ms_ty_is(types, ty, MS_BUILTIN_Void)) return true;
  const MsTy ok = ms_ty_unwrap_result(types, ty);
  return ok != MS_TY_NONE && ms_ty_is(types, ok, MS_BUILTIN_Void);
}

static void statement(Body *body, const MsStmt *stmt) {
  switch ((MsStmtKind)stmt->kind) {
  case MS_S_BIND: stmt_bind(body, stmt); break;
  case MS_S_ASSIGN: stmt_assign(body, stmt); break;
  case MS_S_CALL:
    body->statement_match = stmt->u.expr;
    body_check_call_statement(body, stmt, body_expr(body, stmt->u.expr, MS_TY_NONE));
    break;
  case MS_S_RETURN:
    if (stmt->u.expr != NULL) {
      body->saw_return = true;
      const MsTy returned = body->result == MS_TY_NONE && body->hint != MS_TY_NONE
                                ? body_expr(body, stmt->u.expr, body->hint)
                                : body_expect(body, stmt->u.expr, body->result, CONTEXT_TEXT("the return value"));
      const MsTyTable *types = &body->program->types;
      const bool open_before = body->returned_expr != NULL &&
                               (ms_ty_has_invalid(types, body->returned) || body_has_foreign_variable(body, body->returned));
      const bool known_now = !ms_ty_has_invalid(types, returned) && !body_has_foreign_variable(body, returned);
      const bool settles = open_before && known_now;
      if (settles && uninferred_call(body, body->returned_expr)) (void)body_expr(body, body->returned_expr, returned);
      body->returned_expr = body->returned == MS_TY_NONE || settles ? stmt->u.expr : body->returned_expr;
      body->returned = body->returned == MS_TY_NONE || settles ? returned : body->returned;
    } else if (!body->quiet && body->result != MS_TY_NONE && !ms_ty_has_invalid(&body->program->types, body->result) &&
               !result_is_unit(&body->program->types, body->result)) {
      const bool is_res = ms_ty_unwrap_result(&body->program->types, body->result) != MS_TY_NONE;
      ms_check_reportf(body->program, body->module, stmt->pos, MS_CHECK_TYPE,
                       "bare return requires Void or Void!; this function returns %T, so write %s", body->result,
                       is_res ? "'return ok(value)' for success or 'return error(e)' for failure" : "'return <value>'");
    }
    break;
  case MS_S_IF: stmt_if(body, stmt); break;
  case MS_S_WHILE: {
    (void)body_expect(body, stmt->u.loop.cond, body_primitive(body, MS_BUILTIN_Bool), CONTEXT_TEXT("a while condition"));
    const size_t narrow = body_narrow_mark(body);
    body_narrow(body, stmt->u.loop.cond, true);
    body_block(body, stmt->u.loop.body);
    body_narrow_reset(body, narrow);
    break;
  }
  case MS_S_FOR: stmt_for(body, stmt); break;
  case MS_S_BREAK: case MS_S_CONTINUE: break;
  }
}

void body_statements(Body *body, MsStmts stmts) {
  for (uint32_t i = 0; i < stmts.len; i++) statement(body, stmts.ptr[i]);
}

void body_block(Body *body, MsStmts stmts) {
  const size_t mark = body_scope_mark(body), narrow = body_narrow_mark(body);
  body->depth++;
  body_statements(body, stmts);
  body->depth--;
  body_scope_reset(body, mark);
  body_narrow_reset(body, narrow);
}

/* ---- declarations ---- */

static MsTy body_default(Body *body, const MsExpr *value, MsTy declared) {
  return declared == MS_TY_NONE ? body_expr(body, value, declared) : body_expect(body, value, declared, (Context){0});
}

static bool written_default(const MsParam *p, bool fields) {
  return p->def != NULL && (fields || !p->implied_default);
}

static void report_optionals_last(Body *body, MsParams params, bool by_type) {
  uint32_t first = 0;
  while (first < params.len && !written_default(params.ptr[first], by_type)) first++;
  if (first == params.len || body->quiet) return;
  const MsParam *opt = params.ptr[first];
  for (uint32_t i = first + 1; i < params.len; i++) {
    if (params.ptr[i]->def != NULL) continue;
    ms_check_reportf(body->program, body->module, params.ptr[i]->pos, MS_CHECK_TYPE,
                     "required %N follows optional %N%s; put optional parameters and fields last",
                     params.ptr[i]->name, opt->name,
                     opt->implied_default ? " (a `T?` field defaults to null, so it counts as optional)" : "");
  }
}

static void declare_params(Body *body, MsParams params, MsTy fn_ty, uint32_t first) {
  report_optionals_last(body, params, false);
  const MsTyTable *types = &body->program->types;
  const size_t count = ms_ty_param_count(types, fn_ty);
  for (uint32_t i = 0; i < params.len; i++) {
    const MsParam *p = params.ptr[i];
    if (p->def != NULL) (void)body_default(body, p->def, p->ty != NULL ? resolver_type(&body->resolver, p->ty) : MS_TY_NONE);
    const MsTy ty = i < count ? ms_ty_params(types, fn_ty)[i].ty : MS_TY_NONE;
    MsLocal *local = body_declare(body, p->name, ty, MS_REF_PARAM, p->is_mutable, p->id, p->pos);
    local->id = first + i;
    local->written_fn = p->ty != NULL && p->ty->kind == MS_TYPE_FN;
    body_set_type(body, p->id, ty);
    body_set_ref(body, p->id, body_local_ref(body, local));
  }
}

static const MsSymbol *symbol_of(Body *body, const MsDecl *decl) {
  const MsSymbolId id = ms_check_decl_symbol(body->program, body->module, decl->id);
  return id != 0 ? &body->program->symbols.ptr[id] : NULL;
}

static void function_decl(Body *body, const MsSymbol *symbol) {
  const MsFunc *func = &symbol->decl->u.fn;
  const size_t mark = body->resolver.names.len, scope = body_scope_mark(body), narrow = body_narrow_mark(body);
  resolver_enter_symbol(&body->resolver, symbol);
  body->result = ms_ty_result(&body->program->types, symbol->ty);
  declare_params(body, func->params, symbol->ty, 0);
  body_statements(body, func->body);
  body_scope_reset(body, scope);
  body_narrow_reset(body, narrow);
  body->facts->local_counts[symbol->decl->id] = body->next_local;
  if (!body->quiet) ms_check_fallthrough_body(body->program, body->module, func, symbol->decl->pos, body->result);
  resolver_leave(body, mark);
}

static void method_decl(Body *body, const MsMethod *method) {
  const MsMethodEntry *entry = ms_check_method_at(body->program, body->module, method->id);
  if (entry == NULL) return;
  const size_t mark = body->resolver.names.len, scope = body_scope_mark(body), narrow = body_narrow_mark(body);
  for (size_t i = 0; i < entry->variables.len; i++) {
    ms_name_list_push(&body->resolver.names, ms_ty_row(&body->program->types, entry->variables.ptr[i])->name);
    ms_ty_list_push(&body->resolver.types, entry->variables.ptr[i]);
  }
  body->resolver.self = entry->receiver;
  body->self_ty = entry->receiver;
  body->result = ms_ty_result(&body->program->types, entry->ty);
  (void)body_declare(body, intern_s(body, "self"), entry->receiver, MS_REF_PARAM, method->mutating, method->id, method->pos);
  declare_params(body, method->func.params, entry->ty, 1);
  body_statements(body, method->func.body);
  body_scope_reset(body, scope);
  body_narrow_reset(body, narrow);
  body->facts->local_counts[method->id] = body->next_local;
  if (!body->quiet) ms_check_fallthrough_body(body->program, body->module, &method->func, method->pos, body->result);
  body->resolver.self = MS_TY_NONE;
  body->self_ty = MS_TY_NONE;
  resolver_leave(body, mark);
}

static void field_defaults(Body *body, MsParams fields, const MsSymbol *owner) {
  const MsDef *def = owner != NULL && owner->ty != MS_TY_NONE ? body_def(body, owner->ty) : NULL;
  const size_t mark = body->resolver.names.len, scope = body_scope_mark(body);
  if (owner != NULL) resolver_enter_symbol(&body->resolver, owner);
  for (uint32_t i = 0; i < fields.len; i++) {
    const MsParam *f = fields.ptr[i];
    const bool report = body->resolver.report;
    body->resolver.report = report && f->def != NULL;
    const MsTy ty = def != NULL && i < def->fields.len ? def->fields.ptr[i].ty
                                                       : (f->ty != NULL ? resolver_type(&body->resolver, f->ty) : MS_TY_NONE);
    body->resolver.report = report;
    if (f->def != NULL) {
      const size_t unknown = body_scope_mark(body);
      for (uint32_t later = i; later < fields.len; later++) {
        (void)body_declare(body, fields.ptr[later]->name, MS_TY_NONE, MS_REF_LOCAL, false, fields.ptr[later]->id, fields.ptr[later]->pos);
        ms_local_list_last(&body->locals)->rejected = true;
      }
      (void)body_default(body, f->def, ty);
      body_scope_reset(body, unknown);
    }
    body_declare(body, f->name, ty, MS_REF_PARAM, false, f->id, f->pos)->id = i;
  }
  body_scope_reset(body, scope);
  resolver_leave(body, mark);
}

static void declaration(Body *body, const MsDecl *decl) {
  body->next_local = 0;
  body->result = MS_TY_NONE;
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN: {
    const MsSymbol *sym = symbol_of(body, decl);
    if (sym != NULL && sym->ty != MS_TY_NONE) {
      if (decl->u.fn.external) body_check_extern(body, decl, sym->ty);
      else function_decl(body, sym);
    }
    break;
  }
  case MS_D_IMPL:
    for (uint32_t i = 0; i < decl->u.impl.methods.len; i++) {
      body->next_local = 0;
      method_decl(body, decl->u.impl.methods.ptr[i]);
    }
    break;
  case MS_D_TEST: {
    const MsTy args[1] = {body_primitive(body, MS_BUILTIN_Void)};
    body->result = body_std_type(body, "Result", args, 1);
    const size_t mark = body_scope_mark(body);
    if (body->fixture_ty != MS_TY_NONE) {
      (void)body_declare(body, intern_s(body, "fixture"), body->fixture_ty, MS_REF_PARAM, true, decl->id, decl->pos);
    }
    body->bench_last = decl->u.test.bench && decl->u.test.body.len > 0 ? decl->u.test.body.ptr[decl->u.test.body.len - 1] : NULL;
    body_block(body, decl->u.test.body);
    body->bench_last = NULL;
    body_scope_reset(body, mark);
    body->result = MS_TY_NONE;
    body->facts->local_counts[decl->id] = body->next_local;
    break;
  }
  case MS_D_CONST: {
    body->resolver.report = body->resolver.report && !rejected_value(body, decl->u.konst.value);
    const MsTy declared = decl->u.konst.ty != NULL ? resolver_type(&body->resolver, decl->u.konst.ty) : MS_TY_NONE;
    body->resolver.report = true;
    const bool rejected = rejected_value(body, decl->u.konst.value);
    body->quiet = rejected;
    const MsTy value = body_expr(body, decl->u.konst.value, declared);
    body->quiet = false;
    if (declared != MS_TY_NONE && value != MS_TY_NONE && !rejected) {
      body_check_assignable(body, decl->u.konst.value, value, declared, (Context){0});
    }
    const MsSymbol *sym = symbol_of(body, decl);
    if (sym != NULL && sym->ty == MS_TY_NONE) {
      const MsTy inferred = declared != MS_TY_NONE ? declared : value;
      if (inferred != MS_TY_NONE) body->program->symbols.ptr[sym - body->program->symbols.ptr].ty = inferred;
    }
    body_report_decimal_literals(body, decl->u.konst.value);
    break;
  }
  case MS_D_TYPE:
    if (!ms_check_decl_is_c_struct(decl)) report_optionals_last(body, decl->u.type.fields, true);
    field_defaults(body, decl->u.type.fields, symbol_of(body, decl));
    if (ms_check_decl_is_c_struct(decl)) body_check_c_struct(body, decl, symbol_of(body, decl));
    break;
  case MS_D_ENUM:
    for (uint32_t i = 0; i < decl->u.enumeration.cases.len; i++) {
      field_defaults(body, decl->u.enumeration.cases.ptr[i]->fields, NULL);
    }
    break;
  case MS_D_INTERFACE:
    if (decl->u.iface.methods.len == 0 && ms_check_is_user_module(body->program, body->module) && !body->quiet) {
      ms_check_reportf(body->program, body->module, decl->pos, MS_CHECK_TYPE,
                       "an interface declares at least one operation; only the standard "
                       "library declares a property without operations, like `Data`");
    }
    for (uint32_t i = 0; i < decl->u.iface.methods.len; i++) {
      const MsMethod *m = decl->u.iface.methods.ptr[i];
      if (ms_func_has_body(&m->func)) {
        body->next_local = 0;
        method_decl(body, m);
      } else {
        const MsParams params = m->func.params;
        for (uint32_t at = 0; at < params.len; at++) {
          if (params.ptr[at]->def != NULL) {
            (void)body_default(body, params.ptr[at]->def,
                               params.ptr[at]->ty != NULL ? resolver_type(&body->resolver, params.ptr[at]->ty) : MS_TY_NONE);
          }
        }
      }
    }
    break;
  case MS_D_ALIAS: break;
  }
}

MsTy body_constant_type(const Body *body, const MsSymbol *symbol) {
  MsCheckProgram *program = body->program;
  MsSymbol *own = &program->symbols.ptr[symbol - program->symbols.ptr];
  if (own->ty != MS_TY_NONE || body->const_depth >= 8 || symbol->decl == NULL || symbol->decl->kind != MS_D_CONST) {
    return own->ty;
  }
  MsModuleInfo *info = &program->modules.ptr[symbol->module];
  if (info->constant_scratch.types == NULL) {
    ms_facts_init(&info->constant_scratch, &program->arena, symbol->module, info->tree->node_count);
  }
  Body inner = {.program = program, .module = symbol->module, .facts = &info->constant_scratch,
                .quiet = true, .const_depth = (uint8_t)(body->const_depth + 1), .local_latest = ms_name_index_take(program)};
  resolver_init(&inner.resolver, program, symbol->module);
  inner.resolver.report = false;
  const MsDecl *decl = symbol->decl;
  const MsTy ty = decl->u.konst.ty != NULL ? resolver_type(&inner.resolver, decl->u.konst.ty) : MS_TY_NONE;
  const MsTy resolved = ty != MS_TY_NONE ? ty : body_expr(&inner, decl->u.konst.value, MS_TY_NONE);
  body_free(&inner);
  own->ty = resolved;
  return resolved;
}

static void check_test_fixture(Body *body) {
  const MsSymbolId *found = ms_scope_get(&body->program->modules.ptr[body->module].scope, intern_s(body, "make_fixture"));
  const MsSymbol *factory = found != NULL ? &body->program->symbols.ptr[*found] : NULL;
  if (factory == NULL || factory->kind != MS_SYMBOL_FN || factory->decl == NULL || factory->ty == MS_TY_NONE) return;
  MsTyTable *types = &body->program->types;
  if (factory->decl->kind != MS_D_FN || factory->var_count != 0 || ms_ty_param_count(types, factory->ty) != 0) {
    ms_check_reportf(body->program, body->module, factory->decl->pos, MS_CHECK_TYPE,
                     "make_fixture must be a nongeneric zero-argument function; declare fn make_fixture() ConcreteFixture");
    return;
  }
  const MsCheckProgram *program = body->program;
  const MsName home = intern_s(body, "@std/test/test.ms"), hooks_nm = intern_s(body, "TestHooks");
  MsTy hooks = MS_TY_NONE;
  for (uint32_t i = 0; i < program->modules.len && hooks == MS_TY_NONE; i++) {
    const MsSymbolId *h = program->modules.ptr[i].id == home ? ms_scope_get(&program->modules.ptr[i].scope, hooks_nm) : NULL;
    if (h != NULL) hooks = program->symbols.ptr[*h].ty;
  }
  const MsTy result = ms_ty_result(types, factory->ty);
  if (result == MS_TY_NONE || hooks == MS_TY_NONE || !ms_check_shape_optional(body->program, result, hooks)) {
    ms_check_reportf(body->program, body->module, factory->decl->pos, MS_CHECK_TYPE,
                     "make_fixture must return a concrete type implementing @std/test/test.ms TestHooks; return your fixture type and declare any of fn var Fixture.before_all(), before_each(), after_each() and after_all() with no arguments returning Void!");
    return;
  }
  body->fixture_ty = result;
}

void ms_check_bodies(MsCheckProgram *program, uint32_t module, MsSpan source) {
  MsModuleInfo *info = &program->modules.ptr[module];
  ms_facts_init(&info->facts, &program->arena, module, info->tree->node_count);
  Body body = {.program = program, .module = module, .facts = &info->facts, .source = source,
               .local_latest = ms_name_index_take(program)};
  resolver_init(&body.resolver, program, module);
  for (uint32_t i = 0; i < info->tree->ndecls; i++) {
    if (info->tree->decls[i]->kind == MS_D_TEST) { check_test_fixture(&body); break; }
  }
  for (uint32_t i = 0; i < info->tree->ndecls; i++) {
    body.typed.len = 0;
    declaration(&body, info->tree->decls[i]);
    body_scope_reset(&body, 0);
  }
  ms_facts_finish(&info->facts);
  body_free(&body);
}

void ms_check_deferred_body(MsCheckProgram *program, uint32_t module, const MsDecl *decl, const MsMethod *method) {
  MsModuleInfo *info = &program->modules.ptr[module];
  Body body = {.program = program, .module = module, .facts = &info->facts, .source = (MsSpan){0},
               .local_latest = ms_name_index_take(program)};
  resolver_init(&body.resolver, program, module);
  body.typed.len = 0;
  body.next_local = 0;
  if (method != NULL) method_decl(&body, method);
  else declaration(&body, decl);
  body_scope_reset(&body, 0);
  ms_facts_finish(&info->facts);
  body_free(&body);
}

/* ---- statement fallthrough flow (formerly body_flow.c) ---- */

typedef struct ExprFlow { bool no_return, breaks, unsure; } ExprFlow;
typedef struct FallCtx { const MsCheckProgram *program; const MsFacts *facts; } FallCtx;

static ExprFlow expr_flow(const FallCtx *ctx, const MsExpr *expr);
static MsFlow stmt_flow(const FallCtx *ctx, const MsStmt *stmt);

static ExprFlow either_flow(ExprFlow a, ExprFlow b) {
  return (ExprFlow){.no_return = a.no_return || b.no_return, .breaks = a.breaks || b.breaks, .unsure = a.unsure};
}

static MsFlow block_flow(const FallCtx *ctx, MsStmts body) {
  MsFlow flow = {.falls = true};
  for (uint32_t i = 0; i < body.len && flow.falls; i++) {
    const MsFlow next = stmt_flow(ctx, body.ptr[i]);
    flow = (MsFlow){.falls = next.falls, .breaks = flow.breaks || next.breaks, .unsure = next.falls && (flow.unsure || next.unsure)};
  }
  return flow;
}

static MsFlow join_flow(MsFlow a, MsFlow b) {
  const bool sure = (a.falls && !a.unsure) || (b.falls && !b.unsure);
  return (MsFlow){.falls = a.falls || b.falls, .breaks = a.breaks || b.breaks, .unsure = !sure && (a.falls || b.falls)};
}

static ExprFlow expr_flow(const FallCtx *ctx, const MsExpr *expr) {
  const MsTy ty = ms_facts_type(ctx->facts, expr->id);
  ExprFlow flow = {.no_return = ty != MS_TY_NONE && ms_ty_is(&ctx->program->types, ty, MS_BUILTIN_Never)};
  switch ((MsExprKind)expr->kind) {
  case MS_E_TEXT:
    for (uint32_t i = 0; i < expr->u.text.len; i++) if (expr->u.text.ptr[i].expr != NULL) flow = either_flow(flow, expr_flow(ctx, expr->u.text.ptr[i].expr));
    break;
  case MS_E_MEMBER: flow = either_flow(flow, expr_flow(ctx, expr->u.member.left)); break;
  case MS_E_APPLY: flow = either_flow(flow, expr_flow(ctx, expr->u.apply.left)); break;
  case MS_E_INDEX: flow = either_flow(flow, either_flow(expr_flow(ctx, expr->u.bin.left), expr_flow(ctx, expr->u.bin.right))); break;
  case MS_E_PROBE: case MS_E_UNARY: flow = either_flow(flow, expr_flow(ctx, expr->u.bin.left)); break;
  case MS_E_LIST:
    for (uint32_t i = 0; i < expr->u.list.len; i++) flow = either_flow(flow, expr_flow(ctx, expr->u.list.ptr[i]));
    break;
  case MS_E_MAP:
    for (uint32_t i = 0; i < expr->u.map.len; i++) flow = either_flow(flow, either_flow(expr_flow(ctx, expr->u.map.ptr[i].key), expr_flow(ctx, expr->u.map.ptr[i].value)));
    break;
  case MS_E_BINARY: {
    const bool logical = expr->op == MS_B_AND || expr->op == MS_B_OR;
    const ExprFlow left = expr_flow(ctx, expr->u.bin.left), right = expr_flow(ctx, expr->u.bin.right);
    flow.no_return = flow.no_return || left.no_return || (!logical && right.no_return);
    flow.breaks = flow.breaks || left.breaks || right.breaks;
    break;
  }
  case MS_E_CALL: {
    const MsRef *callee = ty == MS_TY_NONE ? ms_facts_ref(ctx->facts, expr->u.call.callee->id) : NULL;
    flow = either_flow(flow, expr_flow(ctx, expr->u.call.callee));
    for (uint32_t i = 0; i < expr->u.call.args.len; i++) flow = either_flow(flow, expr_flow(ctx, expr->u.call.args.ptr[i].value));
    flow.unsure = !flow.no_return && callee != NULL && callee->kind != MS_REF_NONE;
    break;
  }
  case MS_E_MATCH: {
    const ExprFlow scrut = expr_flow(ctx, expr->u.match.scrutinee);
    MsFlow arms = {0};
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      const MsArm *arm = expr->u.match.arms.ptr[i];
      MsFlow path = block_flow(ctx, arm->body);
      if (arm->value != NULL && path.falls) {
        const ExprFlow val = expr_flow(ctx, arm->value);
        path = (MsFlow){.falls = !val.no_return, .breaks = path.breaks || val.breaks, .unsure = !val.no_return && (path.unsure || val.unsure)};
      }
      arms = join_flow(arms, path);
    }
    flow = (ExprFlow){.no_return = scrut.no_return || !arms.falls, .breaks = scrut.breaks || (!scrut.no_return && arms.breaks), .unsure = !scrut.no_return && arms.unsure};
    break;
  }
  case MS_E_NUMBER: case MS_E_BOOL: case MS_E_VOID: case MS_E_NAME: case MS_E_LAMBDA: break;
  }
  return flow;
}

static MsFlow value_flow(ExprFlow flow) { return (MsFlow){.falls = !flow.no_return, .breaks = flow.breaks}; }

static MsFlow stmt_flow(const FallCtx *ctx, const MsStmt *stmt) {
  switch ((MsStmtKind)stmt->kind) {
  case MS_S_BIND: return value_flow(expr_flow(ctx, stmt->u.bind.value));
  case MS_S_ASSIGN: {
    ExprFlow flow = expr_flow(ctx, stmt->u.assign.value);
    if (stmt->u.assign.member_target) flow = either_flow(flow, expr_flow(ctx, stmt->u.assign.target));
    return value_flow(flow);
  }
  case MS_S_CALL: { const ExprFlow flow = expr_flow(ctx, stmt->u.expr); return (MsFlow){.falls = !flow.no_return, .breaks = flow.breaks, .unsure = flow.unsure}; }
  case MS_S_RETURN: return (MsFlow){.breaks = stmt->u.expr != NULL && expr_flow(ctx, stmt->u.expr).breaks};
  case MS_S_BREAK: return (MsFlow){.breaks = true};
  case MS_S_CONTINUE: return (MsFlow){0};
  case MS_S_IF: {
    const ExprFlow cond = expr_flow(ctx, stmt->u.branch.cond);
    const MsFlow paths = join_flow(block_flow(ctx, stmt->u.branch.body),
                                   stmt->u.branch.else_body.len != 0 ? block_flow(ctx, stmt->u.branch.else_body) : (MsFlow){.falls = true});
    return (MsFlow){.falls = !cond.no_return && paths.falls, .breaks = cond.breaks || (!cond.no_return && paths.breaks), .unsure = !cond.no_return && paths.unsure};
  }
  case MS_S_WHILE: {
    const ExprFlow cond = expr_flow(ctx, stmt->u.loop.cond);
    const MsFlow body = block_flow(ctx, stmt->u.loop.body);
    const bool forever = stmt->u.loop.cond->kind == MS_E_BOOL && stmt->u.loop.cond->u.flag;
    return (MsFlow){.falls = !cond.no_return && (!forever || body.breaks), .breaks = cond.breaks};
  }
  case MS_S_FOR: return value_flow(expr_flow(ctx, stmt->u.each.iter));
  }
  return (MsFlow){.falls = true};
}

MsFlow ms_check_stmt_flow(const MsCheckProgram *program, const MsFacts *facts, const MsStmt *stmt) {
  return stmt_flow(&(FallCtx){.program = program, .facts = facts}, stmt);
}

void ms_check_fallthrough_body(MsCheckProgram *program, uint32_t module, const MsFunc *func, MsPos pos, MsTy result) {
  if (!ms_check_is_user_module(program, module) || func->external || result == MS_TY_NONE || ms_ty_has_invalid(&program->types, result)) return;
  const MsTyTable *types = &program->types;
  const MsTy ok = ms_ty_unwrap_result(types, result);
  if (ms_ty_is(types, result, MS_BUILTIN_Void) || (ok != MS_TY_NONE && ms_ty_is(types, ok, MS_BUILTIN_Void))) return;
  const MsFlow end = block_flow(&(FallCtx){.program = program, .facts = &program->modules.ptr[module].facts}, func->body);
  if (!end.falls || end.unsure) return;
  ms_check_reportf(program, module, pos, MS_CODE(3000, 6),
                   "reachable fallthrough in function returning %T; end every path with 'return <%T>' (or make the last branch return)",
                   result, result);
}
