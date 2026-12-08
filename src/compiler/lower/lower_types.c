/* compiler/lower/lower_types.c: checked types to MIR types. A type with variables is first rewritten by the
 * substitution of the instance being lowered, so MIR never sees a variable. */
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_c_abi.h"
#include "compiler/own/own.h"
#include "compiler/check/methods.h"
#include "compiler/natives/native_sigs.h"

static MsTy apply_subst(Lower *cx, const LowerSubst *subst, MsTy ty) {
  if (subst == NULL || subst->count == 0 || !ms_ty_has_variable(&cx->program->types, ty)) {
    return ty;
  }
  return ms_ty_subst(&cx->program->types, ty, subst->vars, subst->args, subst->count);
}

void lower_type_text(Lower *cx, const LowerSubst *subst, MsTy ty, MsStrBuild *out) {
  ms_ty_show_canonical(out, cx->program->names, &cx->program->types, apply_subst(cx, subst, ty));
}

/* The name MIR gives a nominal type: its display text with the type arguments (`Box[Int]`). */
static MsName mir_type_name(Lower *cx, MsTy ty) {
  MsStrBuild text = ms_strbuild_new();
  ms_ty_show_canonical(&text, cx->program->names, &cx->program->types, ty);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return name;
}

static MirTy primitive(MsBuiltin builtin) {
  switch (builtin) {
  case MS_BUILTIN_Int:
  case MS_BUILTIN_Int64:
    return MIR_INT;
  case MS_BUILTIN_Int8: return MIR_INT8;
  case MS_BUILTIN_Int16: return MIR_INT16;
  case MS_BUILTIN_Int32: return MIR_INT32;
  case MS_BUILTIN_UInt8: return MIR_UINT8;
  case MS_BUILTIN_UInt16: return MIR_UINT16;
  case MS_BUILTIN_UInt32: return MIR_UINT32;
  case MS_BUILTIN_UInt64: return MIR_UINT64;
  case MS_BUILTIN_Float:
  case MS_BUILTIN_Float64:
    return MIR_FLOAT;
  case MS_BUILTIN_Float32: return MIR_FLOAT32;
  case MS_BUILTIN_Bool: return MIR_BOOL;
  case MS_BUILTIN_String: return MIR_STR;
  case MS_BUILTIN_Bytes: return MIR_BYTES;
  default:
    return MIR_VOID;
  }
}

static MirTy lower_args_type(Lower *cx, MsTy ty, MirTy elem_of(MirModule *, MirTy)) {
  const MsTy *args = ms_ty_args(&cx->program->types, ty);
  return elem_of(cx->module, lower_type(cx, NULL, args[0]));
}

static MirTy lower_function(Lower *cx, MsTy ty) {
  const MsTyTable *table = &cx->program->types;
  const size_t count = ms_ty_param_count(table, ty);
  const MsTyParam *params = ms_ty_params(table, ty);
  MirTy *tys = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirTy, count + 1);
  uint64_t owned = 0;
  for (size_t index = 0; index < count; index++) {
    const bool by_address = (params[index].flags & MS_PARAM_VAR) != 0 && index < 32;
    /* A parameter a function value may leave out crosses it as an optional. */
    const MirTy held = by_address ? MIR_PTR : lower_type(cx, NULL, params[index].ty);
    tys[index] = (params[index].flags & MS_PARAM_LIFTED) != 0 && !by_address ? mir_ty_opt(cx->module, held) : held;
    owned |= (params[index].flags & MS_PARAM_MOVE) != 0 && index < 32 ? UINT64_C(1) << index : 0;
    owned |= by_address ? UINT64_C(1) << (MIR_FN_VAR_SHIFT + index) : 0;
  }
  const MirTy ret = lower_type(cx, NULL, ms_ty_result(table, ty));
  const MirTyData *ret_kind = mir_ty_data(cx->module, ret);
  const bool iface_view = ret_kind->kind == MK_IFACE ||
                          (ret_kind->kind == MK_OPT && mir_ty_data(cx->module, ret_kind->elem)->kind == MK_IFACE);
  const bool ret_borrowed = ms_ty_result_ref(table, ty) && mir_needs_drop(cx->module, ret) && !iface_view;
  return mir_ty_fn(cx->module, tys, (uint32_t)count, ret, owned, ret_borrowed);
}

/* The MIR fields for the checker's fields of a nominal type whose variables the arguments of `ty` replace. */
static MirField *lower_fields(Lower *cx, MsTy ty, const MsDef *def, const MsTyParam *fields, size_t count) {
  MirField *out = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirField, count + 1);
  const MsTy *args = ms_ty_args(&cx->program->types, ty);
  const LowerSubst subst = {def->variables.ptr, args, def->variables.len < ms_ty_arg_count(&cx->program->types, ty)
                                                         ? def->variables.len
                                                         : ms_ty_arg_count(&cx->program->types, ty)};
  for (size_t index = 0; index < count; index++) {
    out[index] = (MirField){mir_name(cx->module, ms_names_span(cx->program->names, fields[index].name)),
                            lower_type(cx, &subst, fields[index].ty), 0, false};
  }
  return out;
}

void lower_set_uniform_fields(MirModule *m, uint32_t def_id, const char *fname, MirTy fty, uint32_t count) {
  MirField *fields = MS_ARENA_NEW_ARRAY(&m->arena, MirField, (size_t)count + 1);
  const MsName name = mir_name(m, ms_span_of_text(fname));
  for (uint32_t i = 0; i < count; i++) {
    fields[i] = (MirField){name, fty, 0, false};
  }
  m->type_defs.ptr[def_id].fields = fields;
  m->type_defs.ptr[def_id].nfields = count;
}

static MirTy lower_record(Lower *cx, MsTy ty) {
  const MsDef *def = ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, ty)->def);
  const uint32_t id = mir_add_type(cx->module, mir_type_name(cx, ty));
  const MirTy result = mir_ty_type(cx->module, id);
  lower_ty_map_put(&cx->types, ty, result); /* a recursive field finds the type under construction */
  lower_source_list_push(&cx->sources, (LowerSource){result, ty});
  if (def->c_array_len > 0) {
    cx->module->type_defs.ptr[id].c_struct = true;
    lower_set_uniform_fields(cx->module, id, "e", lower_type(cx, NULL, def->c_array_elem), def->c_array_len);
    return result;
  }
  MirField *fields = lower_fields(cx, ty, def, def->fields.ptr, def->fields.len);
  const MsDecl *decl = def->symbol != 0 ? cx->program->symbols.ptr[def->symbol].decl : NULL;
  if (decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.is_union) {
    MirLayouts layouts;
    mir_layouts_init(&layouts, cx->module);
    uint32_t max_size = 1, max_align = 1;
    for (size_t index = 0; index < def->fields.len; index++) {
      const MirMemLayout fl = mir_c_layout(&layouts, fields[index].ty, NULL);
      if (fl.size > max_size) max_size = fl.size;
      if (fl.align > max_align) max_align = fl.align;
    }
    mir_layouts_free(&layouts);
    const uint32_t word_size = max_align >= 8 ? 8 : max_align >= 4 ? 4 : max_align >= 2 ? 2 : 1;
    const MirTy word_ty = word_size == 8 ? MIR_UINT64 : word_size == 4 ? MIR_UINT32 : word_size == 2 ? MIR_UINT16 : MIR_UINT8;
    const uint32_t total = (max_size + word_size - 1) / word_size * word_size;
    cx->module->type_defs.ptr[id].c_struct = true;
    cx->module->type_defs.ptr[id].c_union = true;
    lower_set_uniform_fields(cx->module, id, "w", word_ty, total / word_size);
    return result;
  }
  if (decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.fields.len == def->fields.len) {
    const size_t nargs = ms_ty_arg_count(&cx->program->types, ty);
    const LowerSubst subst = {def->variables.ptr, ms_ty_args(&cx->program->types, ty),
                              def->variables.len < nargs ? def->variables.len : nargs};
    for (size_t index = 0; index < def->fields.len; index++) {
      const MsExpr *value = decl->u.type.fields.ptr[index]->def;
      fields[index].borrowed = decl->u.type.fields.ptr[index]->ty != NULL && decl->u.type.fields.ptr[index]->ty->is_ref;
      if (value != NULL) {
        fields[index].default_fn1 =
            1 + lower_field_default(cx, cx->program->symbols.ptr[def->symbol].module, value, fields[index].ty, result, &subst);
      }
    }
  }
  cx->module->type_defs.ptr[id].opaque = ms_check_def_opaque(cx->program, def);
  cx->module->type_defs.ptr[id].c_struct = ms_check_decl_is_c_struct(decl);
  cx->module->type_defs.ptr[id].c_packed = decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.packed;
  cx->module->type_defs.ptr[id].fields = fields;
  cx->module->type_defs.ptr[id].nfields = (uint32_t)def->fields.len;
  return result;
}

static MirTy lower_alt(Lower *cx, MsTy ty) {
  const MsDef *def = ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, ty)->def);
  const uint32_t id = mir_add_alt(cx->module, mir_type_name(cx, ty));
  const MirTy result = mir_ty_alt(cx->module, id);
  lower_ty_map_put(&cx->types, ty, result);
  lower_source_list_push(&cx->sources, (LowerSource){result, ty});
  MirCaseDef *cases = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirCaseDef, def->cases.len + 1);
  for (size_t index = 0; index < def->cases.len; index++) {
    const MsTyCase *source = &def->cases.ptr[index];
    cases[index].name = mir_name(cx->module, ms_names_span(cx->program->names, source->name));
    cases[index].fields = lower_fields(cx, ty, def, source->fields.ptr, source->fields.len);
    cases[index].nfields = (uint32_t)source->fields.len;
  }
  MirAltDef *alt = &cx->module->alts.ptr[id];
  alt->opaque = ms_check_def_opaque(cx->program, def);
  alt->cases = cases;
  alt->ncases = (uint32_t)def->cases.len;
  const MsBuiltin builtin = ms_ty_builtin(&cx->program->types, ty);
  alt->std = builtin == MS_BUILTIN_Result ? MSTD_RESULT : builtin == MS_BUILTIN_JsonValue ? MSTD_JSON_VALUE : MSTD_NONE;
  return result;
}

static MirTy lower_iface(Lower *cx, MsTy ty) {
  const MsDef *def = ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, ty)->def);
  const uint32_t id = mir_add_iface(cx->module, mir_type_name(cx, ty));
  const MirTy result = mir_ty_iface(cx->module, id);
  lower_ty_map_put(&cx->types, ty, result);
  const size_t nargs = ms_ty_arg_count(&cx->program->types, ty);
  const LowerSubst subst = {def->variables.ptr, ms_ty_args(&cx->program->types, ty),
                            def->variables.len < nargs ? def->variables.len : nargs};
  MirMethodSig *methods = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirMethodSig, def->operations.len + 2);
  for (size_t index = 0; index < def->operations.len; index++) {
    const MsOperation *operation = &def->operations.ptr[index];
    const MsTy fn = operation->ty;
    const size_t count = ms_ty_param_count(&cx->program->types, fn);
    const MsTyParam *params = ms_ty_params(&cx->program->types, fn);
    methods[index].name = mir_name(cx->module, ms_names_span(cx->program->names, operation->name));
    methods[index].params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirTy, count + 1);
    methods[index].nparams = (uint32_t)count;
    for (size_t p = 0; p < count; p++) {
      /* A `var` parameter crosses as the address of the caller's slot, as in a function type and a body. */
      methods[index].params[p] = (params[p].flags & MS_PARAM_VAR) != 0 && p < 32 ? MIR_PTR : lower_type(cx, &subst, params[p].ty);
      methods[index].owned |= (params[p].flags & MS_PARAM_MOVE) != 0 && p < 64 ? UINT64_C(1) << p : 0;
    }
    const MsMethod *declared = ms_check_operation_declaration(cx->program, ty, operation);
    methods[index].consumes = declared != NULL && declared->consuming;
    methods[index].ret = lower_type(cx, &subst, ms_ty_result(&cx->program->types, fn));
    methods[index].ret_borrowed = declared != NULL && declared->func.result != NULL && declared->func.result->is_ref &&
                                  mir_needs_drop(cx->module, methods[index].ret);
    /* `&T!` is the borrowing variant of its Result, as in a function: the signature alone decides. */
    const MsTypeRef *written = declared != NULL ? declared->func.result : NULL;
    if (ms_own_written_ok_is_ref(cx->program, written)) {
      const MirTy variant = lower_result_view(cx, &subst, ms_ty_result(&cx->program->types, fn));
      if (variant != methods[index].ret) {
        methods[index].ret = variant;
        methods[index].ret_borrowed = false;
      }
    }
  }
  /* The last slot is the text of the payload (`to_string`, `f"{value}"`), which every interface has. */
  const size_t text = def->operations.len;
  methods[text].name = mir_name(cx->module, ms_span_of_text("to_string"));
  methods[text].params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirTy, 1);
  methods[text].ret = MIR_STR;
  cx->module->ifaces.ptr[id].methods = methods;
  cx->module->ifaces.ptr[id].nmethods = (uint32_t)text + 1;
  return result;
}

/* The size in bytes of `inline<N>`, a multiple of 8 up to 64; 0 for any other representation. */
static uint32_t inline_repr_size(MsSpan repr) {
  const MsSpan prefix = ms_span_of_text("inline");
  if (!ms_span_starts_with(repr, prefix) || repr.len == prefix.len) {
    return 0;
  }
  uint32_t size = 0;
  for (size_t at = prefix.len; at < repr.len; at++) {
    if (repr.ptr[at] < '0' || repr.ptr[at] > '9' || size > 99) {
      return 0;
    }
    size = size * 10 + (uint32_t)(repr.ptr[at] - '0');
  }
  return size != 0 && size % 8 == 0 && size <= 64 ? size : 0;
}

/* A native type the runtime represents as `inline<N>`: a plain record of N/8 words, which it reads and writes by the
 * address of a copy. */
static MirTy lower_inline(Lower *cx, MsTy ty, uint32_t size) {
  const MsTyTable *table = &cx->program->types;
  const uint32_t id = mir_add_type(cx->module, mir_name(cx->module, ms_names_span(cx->program->names, ms_ty_row(table, ty)->name)));
  lower_set_uniform_fields(cx->module, id, "word", MIR_INT, size / 8);
  cx->module->type_defs.ptr[id].native = true;
  cx->module->type_defs.ptr[id].decimal = ms_ty_is(table, ty, MS_BUILTIN_Decimal);
  lower_source_list_push(&cx->sources, (LowerSource){mir_ty_type(cx->module, id), ty}); /* its own `to_string` is found from it */
  return mir_ty_type(cx->module, id);
}

/* Whether `ty` is a C pointer that C owns: a `Ptr[T]` of @std/c.ms, or an `extern type` the program declares (not
 * the standard library's). */
static bool c_pointer_type(const Lower *cx, MsTy ty) {
  const MsTyRow *row = ms_ty_row(&cx->program->types, ty);
  if (ms_ty_is(&cx->program->types, ty, MS_BUILTIN_Ptr) || ms_ty_is(&cx->program->types, ty, MS_BUILTIN_ConstPtr) ||
      ms_ty_is(&cx->program->types, ty, MS_BUILTIN_CFn)) {
    return true;
  }
  if (row->def == 0) {
    return false;
  }
  const MsDef *def = ms_defs_get(&cx->program->defs, row->def);
  return def != NULL && ms_check_is_user_module(cx->program, cx->program->symbols.ptr[def->symbol].module);
}

static MirTy lower_native(Lower *cx, MsTy ty) {
  const MsTyTable *table = &cx->program->types;
  if (c_pointer_type(cx, ty)) {
    return MIR_PTR; /* a C pointer: passed as is, never dropped, since Manuscript did not allocate it */
  }
  const char *declared = ms_native_repr_find(ms_names_span(cx->program->names, ms_ty_row(table, ty)->name));
  const MsSpan repr = declared != NULL ? ms_span_of_text(declared) : (MsSpan){0};
  if (ms_span_is_text(repr, "bytes_buffer")) {
    return MIR_BYTES;
  }
  const uint32_t size = inline_repr_size(repr);
  if (size != 0) {
    return lower_inline(cx, ty, size);
  }
  const size_t count = ms_ty_arg_count(table, ty);
  MirTy *args = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirTy, count + 1);
  for (size_t index = 0; index < count; index++) {
    args[index] = lower_type(cx, NULL, ms_ty_args(table, ty)[index]);
  }
  const MirObjClass obj_class = ms_span_is_text(repr, "collection") ? MIR_OBJ_COLLECTION
                                : ms_span_is_text(repr, "value")    ? MIR_OBJ_VALUE
                                                                    : MIR_OBJ_HANDLE;
  const MirTy object = mir_ty_obj(cx->module, obj_class,
                                  mir_name(cx->module, ms_names_span(cx->program->names, ms_ty_row(table, ty)->name)),
                                  args, (uint32_t)count);
  lower_source_list_push(&cx->sources, (LowerSource){object, ty}); /* its own `to_string` and `to_json` are found from it */
  return object;
}

static MirTy lower_standard(Lower *cx, MsTy ty, MsBuiltin builtin) {
  switch (builtin) {
  case MS_BUILTIN_Nullable:
    return lower_args_type(cx, ty, mir_ty_opt);
  case MS_BUILTIN_List:
    return lower_args_type(cx, ty, mir_ty_list);
  case MS_BUILTIN_Bytes:
    return MIR_BYTES;
  default:
    return lower_native(cx, ty);
  }
}

static MirTy lower_by_kind(Lower *cx, MsTy ty) {
  const MsTyTable *table = &cx->program->types;
  const MsBuiltin builtin = ms_ty_builtin(table, ty);
  switch (ms_ty_kind(table, ty)) {
  case MS_TY_PRIMITIVE:
    return primitive(builtin);
  case MS_TY_TYPE:
    return builtin == MS_BUILTIN_List ? lower_standard(cx, ty, builtin) : lower_record(cx, ty);
  case MS_TY_ALTERNATIVE:
    return builtin == MS_BUILTIN_Nullable ? lower_standard(cx, ty, builtin) : lower_alt(cx, ty);
  case MS_TY_CONTRACT:
    return lower_iface(cx, ty);
  case MS_TY_FUNCTION:
    return lower_function(cx, ty);
  case MS_TY_NATIVE:
    return lower_standard(cx, ty, builtin);
  case MS_TY_VARIABLE:
  case MS_TY_INVALID:
    break;
  }
  MsStrBuild shown = ms_strbuild_new();
  ms_ty_show_canonical(&shown, cx->program->names, &cx->program->types, ty);
  const MsSpan text = ms_strbuild_span(&shown);
  (void)lower_fail(cx, "a type with no MIR form reached lowering: %.*s (kind %s)", (int)text.len,
                   (const char *)text.ptr, ms_ty_kind_name(ms_ty_kind(&cx->program->types, ty)));
  ms_strbuild_free(&shown);
  cx->failed = true;
  return MIR_VOID;
}

/* The borrowing variant of a Result type: the cases of the Result and a borrowed `error`, under the same name, with
 * `ok` borrowed. Releasing one frees only an owned error, and `alt.plain` reads it as the ordinary Result. */
MirTy lower_result_view(Lower *cx, const LowerSubst *subst, MsTy ty) {
  const MsTy concrete = apply_subst(cx, subst, ty);
  const uint32_t *known = lower_ty_map_get(&cx->views, concrete);
  if (known != NULL) {
    return *known;
  }
  const MirTy plain = lower_type(cx, NULL, concrete);
  const MirTyData *data = mir_ty_data(cx->module, plain);
  if (data->kind != MK_ALT || cx->module->alts.ptr[data->id].std != MSTD_RESULT) {
    return plain;
  }
  const MirAltDef base = cx->module->alts.ptr[data->id];
  if (base.cases[0].nfields == 0) {
    return plain;
  }
  const uint32_t id = mir_add_alt(cx->module, base.name);
  MirAltDef *alt = &cx->module->alts.ptr[id];
  *alt = base;
  /* Case 2 is `error` again, borrowed: a Result an argument holds is handed on whole by `alt.borrow`, error included,
   * and releasing the variant frees only an error built fresh (case 1). */
  MirCaseDef *cases = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirCaseDef, (size_t)base.ncases + 1);
  for (uint32_t at = 0; at < base.ncases; at++) {
    cases[at] = base.cases[at];
  }
  cases[base.ncases] = base.cases[1];
  alt->cases = cases;
  alt->ncases = base.ncases + 1;
  alt->borrowed = 0x5; /* cases 0 (`ok`) and 2 borrow their payload */
  const MirTy result = mir_ty_alt(cx->module, id);
  lower_ty_map_put(&cx->views, concrete, result);
  return result;
}

MirTy lower_type(Lower *cx, const LowerSubst *subst, MsTy ty) {
  const MsTy concrete = apply_subst(cx, subst, ty);
  const uint32_t *known = lower_ty_map_get(&cx->types, concrete);
  if (known != NULL) {
    return *known;
  }
  const MirTy result = lower_by_kind(cx, concrete);
  lower_ty_map_put(&cx->types, concrete, result);
  return result;
}

MsTy lower_source_type(const Lower *cx, MirTy ty) {
  for (size_t index = 0; index < cx->sources.len; index++) {
    if (cx->sources.ptr[index].mir == ty) {
      return cx->sources.ptr[index].checked;
    }
  }
  return MS_TY_NONE;
}

/* ---- descriptor glue and shape hooks ---- */

static bool has_glue(const Lower *cx, MirTy ty) {
  for (size_t index = 0; index < cx->glues.len; index++) {
    if (cx->glues.ptr[index].ty == ty) {
      return true;
    }
  }
  return false;
}

/* Gives `ty` its glue if it is a record or an alternative, and does the same for types a descriptor reaches. */
static bool ensure(Lower *cx, MirTy ty) {
  const MirTyData *data = mir_ty_data(cx->module, ty);
  bool added = false;
  if (data->kind == MK_LIST) {
    return ensure(cx, data->elem);
  }
  if (data->kind == MK_OPT) {
    added = ensure(cx, data->elem);
    data = mir_ty_data(cx->module, ty);
  }
  if (data->kind == MK_OBJ) {
    for (uint32_t at = 0; at < data->nargs; at++) {
      added = ensure(cx, mir_ty_data(cx->module, ty)->args[at]) || added;
    }
    return added;
  }
  if ((data->kind != MK_TYPE && data->kind != MK_ALT && data->kind != MK_OPT) || has_glue(cx, ty)) {
    return added;
  }
  const uint32_t eq = lower_ptr_reserve(cx, "eq", 2, MIR_BOOL);
  const uint32_t hash = lower_ptr_reserve(cx, "hash", 1, MIR_INT);
  lower_glue_list_push(&cx->glues, (LowerGlue){ty, eq, hash, false});
  mir_add_desc_glue(cx->module, ty, eq, hash);
  return true;
}

static bool synth_finish(LowerFn *fn, uint32_t slot, MirValue result, const char *err) {
  fn_scope_unwind(fn, 0);
  mir_b_ret(&fn->b, result);
  return lower_fn_finish(fn, slot, fn->ret == MIR_VOID || result != MIR_NONE, MFK_NORMAL, ML_INTERNAL, err);
}

/* The hash of one value: the runtime hashes it by its descriptor from a slot that holds it. */
static MirValue hash_value(LowerFn *fn, MirValue value) {
  const MirTy ty = mir_b_ty(&fn->b, value);
  const MirValue desc = mir_b_type_desc(&fn->b, ty);
  const MirValue slot = mir_b_slot_with(&fn->b, ty, value, false);
  return fn_rt_cstr2(fn, "msrt_slot_hash", desc, slot, MIR_INT);
}

static MirValue combine(LowerFn *fn, MirValue seed, MirValue next) {
  return fn_rt_cstr2(fn, "msrt_hash_combine", seed, next, MIR_INT);
}

static MirValue hash_record(LowerFn *fn, MirValue value, MirTy ty) {
  const uint32_t id = mir_ty_data(fn->cx->module, ty)->id;
  const MirTypeDef *def = &fn->cx->module->type_defs.ptr[id];
  MirValue hash = mir_b_iconst(&fn->b, 0);
  for (uint32_t field = 0; field < def->nfields; field++) {
    hash = combine(fn, hash, hash_value(fn, mir_b_type_get(&fn->b, value, id, field, def->fields[field].ty)));
  }
  return hash;
}

/* Whether it holds a value, then that value. */
static MirValue hash_opt(LowerFn *fn, MirValue value, MirTy ty) {
  const MirTy payload = mir_ty_data(fn->cx->module, ty)->elem;
  LowerPick pick = lower_pick_begin(&fn->b, mir_b_opt_is_some(&fn->b, value), MIR_INT, MM_BORROW);
  const MirValue item = mir_b_opt_get(&fn->b, value, payload);
  lower_pick_else(&fn->b, &pick, combine(fn, mir_b_iconst(&fn->b, 1), hash_value(fn, item)));
  return lower_pick_end(&fn->b, &pick, mir_b_iconst(&fn->b, 0));
}

/* The case index, then the fields of that case. */
static MirValue hash_alt(LowerFn *fn, MirValue value, MirTy ty) {
  const uint32_t id = mir_ty_data(fn->cx->module, ty)->id;
  const MirAltDef *alt = &fn->cx->module->alts.ptr[id];
  const MirValue tag = mir_b_alt_tag(&fn->b, value);
  const MirBlock join = mir_b_new_block(&fn->b);
  const MirValue result = mir_b_add_block_param(&fn->b, join, MIR_INT, MM_BORROW);
  const MirValue start = hash_value(fn, tag);
  for (uint32_t kase = 0; kase < alt->ncases; kase++) {
    const MirBlock here = mir_b_new_block(&fn->b);
    const MirBlock next = mir_b_new_block(&fn->b);
    mir_b_cond_enter(&fn->b, mir_b_icmp(&fn->b, MCC_EQ, tag, mir_b_iconst(&fn->b, kase)), here, next);
    MirValue hash = start;
    for (uint32_t at = 0; at < alt->cases[kase].nfields; at++) {
      const MirTy field_ty = alt->cases[kase].fields[at].ty;
      if (field_ty == MIR_VOID) {
        continue;
      }
      hash = combine(fn, hash, hash_value(fn, mir_b_alt_get(&fn->b, value, id, kase, at, field_ty)));
    }
    mir_b_br(&fn->b, join, &hash, 1);
    mir_b_switch_to(&fn->b, next);
  }
  mir_b_br(&fn->b, join, &start, 1);
  mir_b_enter(&fn->b, join);
  return result;
}

static bool lower_glue(Lower *cx, uint32_t index) {
  static const char *const err = "a comparison or hash function could not be built";
  const LowerGlue glue = cx->glues.ptr[index];
  const MirFunc eq_reserved = cx->module->funcs.ptr[glue.eq];
  LowerFn eq = fn_begin_reserved(cx, &eq_reserved);
  MirValue args[2];
  mir_b_params(&eq.b, args, 2);
  const MsTy checked = lower_source_type(cx, glue.ty);
  const uint32_t own_equals = checked == MS_TY_NONE ? MIR_NONE : lower_own_method(cx, checked, MS_PROPERTY_EQUAL);
  const MirValue left = mir_b_load(&eq.b, args[0], glue.ty);
  const MirValue right = mir_b_load(&eq.b, args[1], glue.ty);
  const MirValue same = own_equals != MIR_NONE ? mir_b_call2(&eq.b, own_equals, left, right)
                                               : fn_compare_values(&eq, MS_B_EQ, left, right);
  if (!synth_finish(&eq, glue.eq, same, err)) {
    return false;
  }
  const MirFunc hash_reserved = cx->module->funcs.ptr[glue.hash];
  LowerFn hash = fn_begin_reserved(cx, &hash_reserved);
  MirValue slot[1];
  mir_b_params(&hash.b, slot, 1);
  const MirValue value = mir_b_load(&hash.b, slot[0], glue.ty);
  const uint8_t kind = mir_ty_data(cx->module, glue.ty)->kind;
  const uint32_t own_hash = checked == MS_TY_NONE ? MIR_NONE : lower_own_method(cx, checked, MS_PROPERTY_HASHABLE);
  const MirValue result = own_hash != MIR_NONE ? mir_b_call1(&hash.b, own_hash, value)
                          : kind == MK_ALT   ? hash_alt(&hash, value, glue.ty)
                          : kind == MK_OPT ? hash_opt(&hash, value, glue.ty)
                                           : hash_record(&hash, value, glue.ty);
  cx->glues.ptr[index].lowered = true;
  return synth_finish(&hash, glue.hash, result, err);
}

bool lower_glue_bodies(Lower *cx, bool *progressed) {
  for (size_t fi = 0; fi < cx->module->funcs.len; fi++) {
    const MirBlockData *blocks = cx->module->funcs.ptr[fi].blocks.ptr;
    const size_t nblocks = cx->module->funcs.ptr[fi].blocks.len;
    for (size_t bi = 0; bi < nblocks; bi++) {
      const MirBlockData *block = &blocks[bi];
      for (size_t ii = 0; ii < block->insts.len; ii++) {
        const MirInst *inst = &block->insts.ptr[ii];
        if (inst->op == MOP_TypeDesc && inst->imm.tag == MI_TY && ensure(cx, inst->imm.a)) {
          *progressed = true;
        }
      }
    }
  }
  for (size_t index = 0; index < cx->glues.len; index++) {
    if (!cx->glues.ptr[index].lowered) {
      *progressed = true;
      if (!lower_glue(cx, (uint32_t)index)) {
        return lower_user_fail(cx, "  while building the comparison of a type used through its descriptor");
      }
    }
  }
  return true;
}

/* A record that declares the operator's operation or its own `compare` is calculated or ordered by it. */
bool fn_record_operator(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right, MirCc cc, MirValue *answer) {
  const bool arithmetic = op == MS_B_ADD || op == MS_B_SUB || op == MS_B_MUL || op == MS_B_DIV || op == MS_B_REM;
  const MsHook operation = op == MS_B_ADD ? MS_HOOK_ADD : op == MS_B_SUB ? MS_HOOK_SUBTRACT : op == MS_B_MUL ? MS_HOOK_MULTIPLY
                           : op == MS_B_DIV ? MS_HOOK_DIVIDE : MS_HOOK_REMAINDER;
  const MirTy operand = mir_b_ty(&fn->b, left);
  if (mir_ty_data(fn->cx->module, operand)->kind != MK_TYPE) {
    return false;
  }
  const MsTy checked = lower_source_type(fn->cx, operand);
  if (checked == MS_TY_NONE) {
    return false;
  }
  if (arithmetic) {
    const uint32_t method = lower_named_method(fn->cx, checked, operation);
    const MirFunc *funcs = fn->cx->module->funcs.ptr; /* after the lookup: it can declare a function and move the list */
    if (method == MIR_NONE || funcs[method].nparams != 2 || funcs[method].params[1].ty != mir_b_ty(&fn->b, right)) {
      return false;
    }
    *answer = mir_b_call2(&fn->b, method, left, right);
    fn_own_result(fn, *answer);
    return true;
  }
  if ((op != MS_B_LT && op != MS_B_GT && op != MS_B_LE && op != MS_B_GE) || operand != mir_b_ty(&fn->b, right)) {
    return false;
  }
  const uint32_t method = lower_named_method(fn->cx, checked, MS_HOOK_COMPARE);
  const MirFunc *funcs = fn->cx->module->funcs.ptr;
  if (method == MIR_NONE || funcs[method].nparams != 2 || funcs[method].ret != MIR_INT) {
    return false;
  }
  const MirValue order = mir_b_call2(&fn->b, method, left, right);
  *answer = order == MIR_NONE ? order : mir_b_icmp(&fn->b, cc, order, mir_b_iconst(&fn->b, 0));
  return true;
}

/* ---- shape hooks for `to_string` and `to_json` ---- */

/* `fn(slot, out)`: the type's own text, moved into the string `out` addresses. */
static uint32_t text_hook(Lower *cx, MirTy ty, uint32_t method) {
  const uint32_t slot = lower_ptr_reserve(cx, "shape.text", 2, MIR_VOID);
  const MirFunc reserved = cx->module->funcs.ptr[slot];
  LowerFn fn = fn_begin_reserved(cx, &reserved);
  MirValue args[2];
  mir_b_params(&fn.b, args, 2);
  mir_b_put(&fn.b, args[1], mir_b_call1(&fn.b, method, mir_b_load(&fn.b, args[0], ty)));
  return synth_finish(&fn, slot, MIR_NONE, "a shape hook could not be built") ? slot : MIR_NONE;
}

/* `fn(slot, writer) -> u8`: the `JsonValue` returned by `to_json`, written through its shape; 0 on success. */
static uint32_t json_hook(Lower *cx, MirTy ty, MirTy tree_ty, uint32_t method) {
  const uint32_t slot = lower_ptr_reserve(cx, "shape.json", 2, MIR_UINT8);
  const MirFunc reserved = cx->module->funcs.ptr[slot];
  LowerFn fn = fn_begin_reserved(cx, &reserved);
  MirValue args[2];
  mir_b_params(&fn.b, args, 2);
  const MirValue tree = mir_b_call1(&fn.b, method, mir_b_load(&fn.b, args[0], ty));
  const MirValue holder = mir_b_slot_with(&fn.b, tree_ty, tree, true);
  const MirValue table = mir_b_emit0(&fn.b, MOP_Shape, mir_imm_ty(tree_ty), MIR_PTR);
  const MirValue status = fn_rt_cstr3(&fn, "msstd_json_w_value", args[1], table, holder, MIR_UINT8);
  mir_b_drop(&fn.b, mir_b_take(&fn.b, holder, tree_ty));
  return synth_finish(&fn, slot, status, "a shape hook could not be built") ? slot : MIR_NONE;
}

/* A non-consuming 1-param hook method of `ty` matching `ret` (or MSTD_JSON_VALUE when `json_tree` != NULL). */
static uint32_t own_hook_method(Lower *cx, MirTy ty, MsHook hook, MirTy ret, MirTy *json_tree) {
  const MsTy checked = lower_source_type(cx, ty);
  const uint32_t method = checked == MS_TY_NONE ? MIR_NONE : lower_named_method(cx, checked, hook);
  if (method == MIR_NONE) {
    return MIR_NONE;
  }
  const MirFunc *func = &cx->module->funcs.ptr[method];
  if (func->nparams != 1 || func->params[0].mode == MM_MOVE) {
    return MIR_NONE;
  }
  if (json_tree == NULL) {
    return func->ret == ret ? method : MIR_NONE;
  }
  const MirTyData *rd = mir_ty_data(cx->module, func->ret);
  if (rd->kind != MK_ALT || cx->module->alts.ptr[rd->id].std != MSTD_JSON_VALUE) {
    return MIR_NONE;
  }
  *json_tree = func->ret;
  return method;
}

static bool build_shape_hooks(Lower *cx, MirTy ty, uint32_t *text_slot, uint32_t *json_slot) {
  MirTy tree = MIR_NONE;
  const uint32_t text = own_hook_method(cx, ty, MS_HOOK_TO_STRING, MIR_STR, NULL);
  const uint32_t json = own_hook_method(cx, ty, MS_HOOK_TO_JSON, MIR_NONE, &tree);
  if (text == MIR_NONE && json == MIR_NONE) {
    *text_slot = 0;
    *json_slot = 0;
    return false;
  }
  const uint32_t text_fn = text != MIR_NONE ? text_hook(cx, ty, text) : MIR_NONE;
  const uint32_t json_fn = json != MIR_NONE ? json_hook(cx, ty, tree, json) : MIR_NONE;
  *text_slot = text_fn != MIR_NONE ? text_fn + 1 : 0;
  *json_slot = json_fn != MIR_NONE ? json_fn + 1 : 0;
  return true;
}

static bool visited_hook(Lower *cx, MirTy ty) {
  for (size_t index = 0; index < cx->hooked.len; index++) {
    if (cx->hooked.ptr[index] == ty) {
      return true;
    }
  }
  mir_idlist_push(&cx->hooked, ty);
  return false;
}

static void walk_hooks(Lower *cx, MirTy ty);

static void object_hooks(Lower *cx, MirTy ty) {
  uint32_t text_slot = 0, json_slot = 0;
  if (mir_ty_data(cx->module, ty)->obj_class != MIR_OBJ_HANDLE || visited_hook(cx, ty) ||
      !build_shape_hooks(cx, ty, &text_slot, &json_slot)) {
    return;
  }
  mir_obj_hook_list_push(&cx->module->obj_hooks, (MirObjHook){ty, text_slot, json_slot});
}

static void walk_hook_fields(Lower *cx, const MirField *fields, uint32_t count) {
  for (uint32_t at = 0; at < count; at++) {
    walk_hooks(cx, fields[at].ty);
  }
}

static void walk_hooks(Lower *cx, MirTy ty) {
  const MirTyData *data = mir_ty_data(cx->module, ty);
  if (data->kind == MK_LIST || data->kind == MK_OPT) {
    walk_hooks(cx, data->elem);
    return;
  }
  if (data->kind == MK_OBJ) {
    const uint32_t nargs = data->nargs;
    for (uint32_t at = 0; at < nargs; at++) {
      walk_hooks(cx, mir_ty_data(cx->module, ty)->args[at]);
    }
    object_hooks(cx, ty);
    return;
  }
  if ((data->kind != MK_TYPE && data->kind != MK_ALT) || visited_hook(cx, ty)) {
    return;
  }
  const bool record = data->kind == MK_TYPE;
  const uint32_t id = data->id;
  uint32_t text_slot = 0, json_slot = 0;
  (void)build_shape_hooks(cx, ty, &text_slot, &json_slot);
  if (record) {
    cx->module->type_defs.ptr[id].text_fn1 = text_slot;
    cx->module->type_defs.ptr[id].json_fn1 = json_slot;
    const MirTypeDef *def = &cx->module->type_defs.ptr[id];
    walk_hook_fields(cx, def->fields, def->nfields);
    return;
  }
  cx->module->alts.ptr[id].text_fn1 = text_slot;
  cx->module->alts.ptr[id].json_fn1 = json_slot;
  if (mir_json_tree_shape(cx->module, ty)) {
    const uint32_t tree_fn = mir_json_tree_ctor(cx->module, ty);
    cx->module->alts.ptr[id].tree_fn1 = tree_fn != MIR_NONE ? tree_fn + 1 : 0;
  }
  for (uint32_t kase = 0; kase < cx->module->alts.ptr[id].ncases; kase++) {
    const MirCaseDef *def = &cx->module->alts.ptr[id].cases[kase];
    walk_hook_fields(cx, def->fields, def->nfields);
  }
}

MirValue fn_shape(LowerFn *fn, MirTy ty) {
  walk_hooks(fn->cx, ty);
  return mir_b_emit0(&fn->b, MOP_Shape, mir_imm_ty(ty), MIR_PTR);
}
