/* compiler/lower/lower_types.c: checked types to MIR types, conversions, vtables, glue, and shape/default hooks. */
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_c_abi.h"
#include "compiler/own/own.h"
#include "compiler/check/methods.h"

static MsTy apply_subst(Lower *cx, const LowerSubst *subst, MsTy ty) {
  if (subst == NULL || subst->count == 0 || !ms_ty_has_variable(&cx->program->types, ty)) return ty;
  return ms_ty_subst(&cx->program->types, ty, subst->vars, subst->args, subst->count);
}

void lower_type_text(Lower *cx, const LowerSubst *subst, MsTy ty, MsStrBuild *out) {
  ms_ty_show_canonical(out, cx->program->names, &cx->program->types, apply_subst(cx, subst, ty));
}

static MsName mir_type_name(Lower *cx, MsTy ty) {
  MsStrBuild text = ms_strbuild_new();
  ms_ty_show_canonical(&text, cx->program->names, &cx->program->types, ty);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return name;
}

static LowerSubst def_subst(const Lower *cx, const MsDef *def, MsTy ty) {
  const size_t nargs = ms_ty_arg_count(&cx->program->types, ty);
  return (LowerSubst){def->variables.ptr, ms_ty_args(&cx->program->types, ty),
                      def->variables.len < nargs ? def->variables.len : nargs};
}

static MirTy primitive(MsBuiltin builtin) {
  static const MirTy PRIM_TY[MS_BUILTIN_COUNT] = {
      [MS_BUILTIN_Int] = MIR_INT,       [MS_BUILTIN_Int64] = MIR_INT,     [MS_BUILTIN_Int8] = MIR_INT8,
      [MS_BUILTIN_Int16] = MIR_INT16,   [MS_BUILTIN_Int32] = MIR_INT32,   [MS_BUILTIN_UInt8] = MIR_UINT8,
      [MS_BUILTIN_UInt16] = MIR_UINT16, [MS_BUILTIN_UInt32] = MIR_UINT32, [MS_BUILTIN_UInt64] = MIR_UINT64,
      [MS_BUILTIN_Float] = MIR_FLOAT,   [MS_BUILTIN_Float64] = MIR_FLOAT, [MS_BUILTIN_Float32] = MIR_FLOAT32,
      [MS_BUILTIN_Bool] = MIR_BOOL,     [MS_BUILTIN_String] = MIR_STR,    [MS_BUILTIN_Bytes] = MIR_BYTES,
  };
  return (size_t)builtin < MS_BUILTIN_COUNT ? PRIM_TY[builtin] : MIR_VOID;
}

static MirTy lower_function(Lower *cx, MsTy ty) {
  const MsTyTable *table = &cx->program->types;
  const size_t count = ms_ty_param_count(table, ty);
  const MsTyParam *params = ms_ty_params(table, ty);
  MirTy *tys = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirTy, count + 1);
  uint64_t owned = 0;
  for (size_t i = 0; i < count; i++) {
    const bool by_addr = (params[i].flags & MS_PARAM_VAR) != 0 && i < 32;
    const MirTy held = by_addr ? MIR_PTR : lower_type(cx, NULL, params[i].ty);
    tys[i] = (params[i].flags & MS_PARAM_LIFTED) != 0 && !by_addr ? mir_ty_opt(cx->module, held) : held;
    if ((params[i].flags & MS_PARAM_MOVE) != 0 && i < 32) owned |= UINT64_C(1) << i;
    if (by_addr) owned |= UINT64_C(1) << (MIR_FN_VAR_SHIFT + i);
  }
  const MirTy ret = lower_type(cx, NULL, ms_ty_result(table, ty));
  const MirTyData *rk = mir_ty_data(cx->module, ret);
  const bool iface_view = rk->kind == MK_IFACE || (rk->is_opt && mir_ty_data(cx->module, rk->elem)->kind == MK_IFACE);
  const bool ret_borrowed = ms_ty_result_ref(table, ty) && mir_needs_drop(cx->module, ret) && !iface_view;
  return mir_ty_fn(cx->module, tys, (uint32_t)count, ret, owned, ret_borrowed);
}

static MirField *lower_fields(Lower *cx, MsTy ty, const MsDef *def, const MsTyParam *fields, size_t count) {
  MirField *out = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirField, count + 1);
  const LowerSubst subst = def_subst(cx, def, ty);
  for (size_t i = 0; i < count; i++) {
    out[i] = (MirField){mir_name(cx->module, ms_names_span(cx->program->names, fields[i].name)),
                        lower_type(cx, &subst, fields[i].ty), 0, false};
  }
  return out;
}

void lower_set_uniform_fields(MirModule *m, uint32_t def_id, const char *fname, MirTy fty, uint32_t count) {
  MirField *fields = MS_ARENA_NEW_ARRAY(&m->arena, MirField, (size_t)count + 1);
  const MsName name = mir_name(m, ms_span_of_text(fname));
  for (uint32_t i = 0; i < count; i++) fields[i] = (MirField){name, fty, 0, false};
  m->type_defs.ptr[def_id].fields = fields;
  m->type_defs.ptr[def_id].nfields = count;
}

static uint32_t lower_field_default(Lower *cx, uint32_t module, const MsExpr *expr, MirTy ty, MirTy record,
                                    const LowerSubst *subst) {
  const uint32_t id = lower_ptr_reserve(cx, "default", 2, MIR_VOID);
  const LowerSubst copy = lower_subst_copy(&cx->program->arena, subst != NULL ? *subst : (LowerSubst){0});
  lower_default_list_push(&cx->defaults, (LowerDefault){expr, module, id, ty, record, copy, false});
  return id;
}

/* An array of anything C cannot lay out (a String, a record) is inline storage the front end allocates, not a C value. */
static bool lower_array_owned(const MirModule *module, MirTy elem) {
  return !mir_is_scalar(module, elem) && !mir_is_c_struct(module, elem);
}

static MirTy lower_record(Lower *cx, MsTy ty) {
  uint32_t len = 0;
  MsTy elem = MS_TY_NONE;
  const bool array = ms_ty_array(&cx->program->types, ty, &len, &elem);
  if (array) {
    const MirTy elem_ty = lower_type(cx, NULL, elem);
    if (lower_array_owned(cx->module, elem_ty)) {
      const MirTy storage = mir_ty_array(cx->module, elem_ty, len);
      lower_ty_map_put(&cx->types, ty, storage);
      return storage;
    }
  }
  const MsDef *def = array ? NULL : ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, ty)->def);
  const uint32_t id = mir_add_type(cx->module, mir_type_name(cx, ty));
  const MirTy result = mir_ty_type(cx->module, id);
  lower_ty_map_put(&cx->types, ty, result);
  lower_source_list_push(&cx->sources, (LowerSource){result, ty});
  if (array) {
    cx->module->type_defs.ptr[id].c_struct = true;
    lower_set_uniform_fields(cx->module, id, "e", lower_type(cx, NULL, elem), len);
    return result;
  }
  MirField *fields = lower_fields(cx, ty, def, def->fields.ptr, def->fields.len);
  const MsDecl *decl = def->symbol != 0 ? cx->program->symbols.ptr[def->symbol].decl : NULL;
  if (decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.is_union) {
    MirLayouts layouts;
    mir_layouts_init(&layouts, cx->module);
    uint32_t max_size = 1, max_align = 1;
    for (size_t i = 0; i < def->fields.len; i++) {
      const MirMemLayout fl = mir_c_layout(&layouts, fields[i].ty, NULL);
      if (fl.size > max_size) max_size = fl.size;
      if (fl.align > max_align) max_align = fl.align;
    }
    mir_layouts_free(&layouts);
    const uint32_t word_size = max_align >= 8 ? 8 : max_align >= 4 ? 4 : max_align >= 2 ? 2 : 1;
    const MirTy word_ty = word_size == 8   ? MIR_UINT64
                          : word_size == 4 ? MIR_UINT32
                          : word_size == 2 ? MIR_UINT16
                                           : MIR_UINT8;
    const uint32_t total = (max_size + word_size - 1) / word_size * word_size;
    cx->module->type_defs.ptr[id].c_struct = true;
    cx->module->type_defs.ptr[id].c_union = true;
    lower_set_uniform_fields(cx->module, id, "w", word_ty, total / word_size);
    return result;
  }
  if (decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.fields.len == def->fields.len) {
    const LowerSubst subst = def_subst(cx, def, ty);
    for (size_t i = 0; i < def->fields.len; i++) {
      const MsExpr *value = decl->u.type.fields.ptr[i]->def;
      /* A `&` field that is a pointer owns nothing by its type; one that is a view is marked so here. */
      fields[i].borrowed = decl->u.type.fields.ptr[i]->ty != NULL && decl->u.type.fields.ptr[i]->ty->is_ref && mir_ty_data(cx->module, fields[i].ty)->kind != MK_REF;
      if (value != NULL) {
        fields[i].default_fn1 = 1 + lower_field_default(cx, cx->program->symbols.ptr[def->symbol].module, value,
                                                        fields[i].ty, result, &subst);
      }
    }
  }
  MirTypeDef *td = &cx->module->type_defs.ptr[id];
  td->opaque = ms_check_def_opaque(cx->program, def);
  td->c_struct = ms_check_decl_is_c_struct(decl);
  td->c_packed = decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.packed;
  td->fields = fields;
  td->nfields = (uint32_t)def->fields.len;
  if (ms_check_drops(cx->program, ty)) {
    /* A field that needs a release could be moved out of the record, and `drop` would then run on half a value. */
    for (uint32_t i = 0; i < (uint32_t)def->fields.len; i++)
      if (mir_needs_drop(cx->module, fields[i].ty))
        return (void)lower_fail(cx, "a standard type with its own `drop` holds only fields that need no release"),
               result;
    const uint32_t drop = lower_named_method(cx, ty, MS_HOOK_DROP);
    if (drop != MIR_NONE && cx->module->funcs.ptr[drop].params[0].mode != MM_MOVE)
      return (void)lower_fail(cx, "a standard type's `drop` takes its receiver: write `fn move T.drop() Void`"), result;
    const uint32_t clone =
        ms_check_property(cx->program, ty, MS_PROPERTY_CLONABLE) ? lower_named_method(cx, ty, MS_HOOK_CLONE) : MIR_NONE;
    td = &cx->module->type_defs.ptr[id];
    td->drop_fn1 = drop != MIR_NONE ? drop + 1 : 0;
    td->clone_fn1 = clone != MIR_NONE ? clone + 1 : 0;
  }
  return result;
}

static MirTy lower_alt(Lower *cx, MsTy ty) {
  const MsDef *def = ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, ty)->def);
  const uint32_t id = mir_add_alt(cx->module, mir_type_name(cx, ty));
  const MirTy result = mir_ty_alt(cx->module, id);
  lower_ty_map_put(&cx->types, ty, result);
  lower_source_list_push(&cx->sources, (LowerSource){result, ty});
  MirCaseDef *cases = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirCaseDef, def->cases.len + 1);
  for (size_t i = 0; i < def->cases.len; i++) {
    const MsTyCase *src = &def->cases.ptr[i];
    cases[i].name = mir_name(cx->module, ms_names_span(cx->program->names, src->name));
    cases[i].fields = lower_fields(cx, ty, def, src->fields.ptr, src->fields.len);
    cases[i].nfields = (uint32_t)src->fields.len;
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
  const LowerSubst subst = def_subst(cx, def, ty);
  MirMethodSig *methods = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirMethodSig, def->operations.len + 2);
  for (size_t i = 0; i < def->operations.len; i++) {
    const MsOperation *op = &def->operations.ptr[i];
    const MsTy fn = op->ty;
    const size_t count = ms_ty_param_count(&cx->program->types, fn);
    const MsTyParam *params = ms_ty_params(&cx->program->types, fn);
    methods[i].name = mir_name(cx->module, ms_names_span(cx->program->names, op->name));
    methods[i].params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirTy, count + 1);
    methods[i].nparams = (uint32_t)count;
    for (size_t p = 0; p < count; p++) {
      methods[i].params[p] =
          (params[p].flags & MS_PARAM_VAR) != 0 && p < 32 ? MIR_PTR : lower_type(cx, &subst, params[p].ty);
      if ((params[p].flags & MS_PARAM_MOVE) != 0 && p < 64) methods[i].owned |= UINT64_C(1) << p;
    }
    const MsMethod *declared = ms_check_operation_declaration(cx->program, ty, op);
    methods[i].consumes = declared != NULL && declared->consuming;
    methods[i].ret = lower_type(cx, &subst, ms_ty_result(&cx->program->types, fn));
    methods[i].ret_borrowed = declared != NULL && declared->func.result != NULL && declared->func.result->is_ref &&
                              mir_needs_drop(cx->module, methods[i].ret);
    const MsTypeRef *written = declared != NULL ? declared->func.result : NULL;
    if (!lower_ty_is_view(cx->module, methods[i].ret) && ms_own_written_place(cx->program, fn, written) != MS_PLACE_NONE) {
      /* The operation returns the address of a part: like the function behind it, it takes every parameter it does
       * not consume by address. */
      methods[i].ret = MIR_PTR;
      methods[i].ret_borrowed = false;
      /* An interface value already holds the address of what is behind it. */
      for (size_t p = 0; p < count; p++) {
        if ((params[p].flags & MS_PARAM_MOVE) == 0 && mir_ty_data(cx->module, methods[i].params[p])->kind != MK_IFACE) methods[i].params[p] = MIR_PTR;
      }
      continue;
    }
    if (ms_own_written_ok_is_ref(cx->program, written)) {
      const MirTy variant = lower_result_view(cx, &subst, ms_ty_result(&cx->program->types, fn));
      if (variant != methods[i].ret) {
        methods[i].ret = variant;
        methods[i].ret_borrowed = false;
      }
    }
  }
  const size_t text = def->operations.len;
  methods[text].name = mir_name(cx->module, ms_span_of_text("to_string"));
  methods[text].params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirTy, 1);
  methods[text].ret = MIR_STR;
  cx->module->ifaces.ptr[id].methods = methods;
  cx->module->ifaces.ptr[id].nmethods = (uint32_t)text + 1;
  return result;
}

static uint32_t inline_repr_size(MsSpan repr) {
  if (!ms_span_starts_with_text(repr, "inline") || repr.len == 6) return 0;
  uint32_t size = 0;
  for (size_t at = 6; at < repr.len; at++) {
    if (repr.ptr[at] < '0' || repr.ptr[at] > '9' || size > 99) return 0;
    size = size * 10 + (uint32_t)(repr.ptr[at] - '0');
  }
  return size != 0 && size % 8 == 0 && size <= 64 ? size : 0;
}

static bool c_pointer_type(const Lower *cx, MsTy ty) {
  const MsTyTable *t = &cx->program->types;
  if (fn_is_c_ptr_builtin(t, ty) || ms_ty_is(t, ty, MS_BUILTIN_CFn)) return true;
  const MsTyRow *row = ms_ty_row(t, ty);
  const MsDef *def = row->def != 0 ? ms_defs_get(&cx->program->defs, row->def) : NULL;
  return def != NULL && ms_check_is_user_module(cx->program, cx->program->symbols.ptr[def->symbol].module);
}

static MirTy lower_native(Lower *cx, MsTy ty) {
  const MsTyTable *table = &cx->program->types;
  if (c_pointer_type(cx, ty)) return MIR_PTR;
  const char *declared = fn_native_repr(ms_names_span(cx->program->names, ms_ty_row(table, ty)->name));
  const MsSpan repr = declared != NULL ? ms_span_of_text(declared) : (MsSpan){0};
  if (ms_span_is_text(repr, "bytes_buffer")) return MIR_BYTES;
  const uint32_t size = inline_repr_size(repr);
  if (size != 0) {
    const uint32_t id =
        mir_add_type(cx->module, mir_name(cx->module, ms_names_span(cx->program->names, ms_ty_row(table, ty)->name)));
    lower_set_uniform_fields(cx->module, id, "word", MIR_INT, size / 8);
    cx->module->type_defs.ptr[id].native = true;
    cx->module->type_defs.ptr[id].decimal = ms_ty_is(table, ty, MS_BUILTIN_Decimal);
    const MirTy inline_ty = mir_ty_type(cx->module, id);
    lower_source_list_push(&cx->sources, (LowerSource){inline_ty, ty});
    return inline_ty;
  }
  const size_t count = ms_ty_arg_count(table, ty);
  MirTy *args = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirTy, count + 1);
  for (size_t i = 0; i < count; i++) args[i] = lower_type(cx, NULL, ms_ty_args(table, ty)[i]);
  const MirObjClass cls = ms_span_is_text(repr, "collection") ? MIR_OBJ_COLLECTION
                          : ms_span_is_text(repr, "value")    ? MIR_OBJ_VALUE
                                                              : MIR_OBJ_HANDLE;
  const MirTy object =
      mir_ty_obj(cx->module, cls, mir_name(cx->module, ms_names_span(cx->program->names, ms_ty_row(table, ty)->name)),
                 args, (uint32_t)count);
  lower_source_list_push(&cx->sources, (LowerSource){object, ty});
  return object;
}

static MirTy lower_by_kind(Lower *cx, MsTy ty) {
  const MsTyTable *table = &cx->program->types;
  const MsBuiltin builtin = ms_ty_builtin(table, ty);
  const MsTyKind kind = ms_ty_kind(table, ty);
  if (builtin == MS_BUILTIN_Nullable && kind == MS_TY_ALTERNATIVE)
    return mir_ty_opt(cx->module, lower_type(cx, NULL, ms_ty_args(table, ty)[0]));
  if (builtin == MS_BUILTIN_List && kind == MS_TY_TYPE)
    return mir_ty_list(cx->module, lower_type(cx, NULL, ms_ty_args(table, ty)[0]));
  if (builtin == MS_BUILTIN_Bytes && kind == MS_TY_NATIVE) return MIR_BYTES;
  if (builtin == MS_BUILTIN_Ref) return mir_ty_ref(cx->module, lower_type(cx, NULL, ms_ty_args(table, ty)[0]));
  switch (kind) {
    case MS_TY_PRIMITIVE: return primitive(builtin);
    case MS_TY_TYPE: return lower_record(cx, ty);
    case MS_TY_ALTERNATIVE: return lower_alt(cx, ty);
    case MS_TY_CONTRACT: return lower_iface(cx, ty);
    case MS_TY_FUNCTION: return lower_function(cx, ty);
    case MS_TY_NATIVE: return lower_native(cx, ty);
    case MS_TY_VARIABLE:
    case MS_TY_INVALID: break;
  }
  MsStrBuild shown = ms_strbuild_new();
  ms_ty_show_canonical(&shown, cx->program->names, &cx->program->types, ty);
  const MsSpan text = ms_strbuild_span(&shown);
  (void)lower_fail(cx, "a type with no MIR form reached lowering: %.*s (kind %s)", (int)text.len,
                   (const char *)text.ptr, ms_ty_kind_name(kind));
  ms_strbuild_free(&shown);
  cx->failed = true;
  return MIR_VOID;
}

MirTy lower_result_view(Lower *cx, const LowerSubst *subst, MsTy ty) {
  const MsTy concrete = apply_subst(cx, subst, ty);
  const uint32_t *known = lower_ty_map_get(&cx->views, concrete);
  if (known != NULL) return *known;
  const MirTy plain = lower_type(cx, NULL, concrete);
  uint32_t alt_id = 0;
  if (!lower_result_def(cx->module, plain, &alt_id)) return plain;
  const MirAltDef base = cx->module->alts.ptr[alt_id];
  if (base.cases[0].nfields == 0) return plain;
  const uint32_t id = mir_add_alt(cx->module, base.name);
  MirAltDef *alt = &cx->module->alts.ptr[id];
  *alt = base;
  MirCaseDef *cases = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirCaseDef, (size_t)base.ncases + 1);
  __builtin_memcpy(cases, base.cases, base.ncases * sizeof *cases);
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
  if (known != NULL) return *known;
  const MirTy result = lower_by_kind(cx, concrete);
  lower_ty_map_put(&cx->types, concrete, result);
  return result;
}

MsTy lower_source_type(const Lower *cx, MirTy ty) {
  for (size_t i = 0; i < cx->sources.len; i++)
    if (cx->sources.ptr[i].mir == ty) return cx->sources.ptr[i].checked;
  return MS_TY_NONE;
}

/* ---- descriptor glue, shape hooks, and field defaults ---- */

static bool has_glue(const Lower *cx, MirTy ty) {
  for (size_t i = 0; i < cx->glues.len; i++)
    if (cx->glues.ptr[i].ty == ty) return true;
  return false;
}

static bool ensure(Lower *cx, MirTy ty) {
  const MirTyData *data = mir_ty_data(cx->module, ty);
  bool added = false;
  if (data->kind == MK_LIST) return ensure(cx, data->elem);
  if (data->is_opt) {
    added = ensure(cx, data->elem);
    data = mir_ty_data(cx->module, ty);
  }
  if (data->kind == MK_OBJ) {
    for (uint32_t at = 0; at < data->nargs; at++) added = ensure(cx, mir_ty_data(cx->module, ty)->args[at]) || added;
    if (mir_ty_data(cx->module, ty)->obj_class != MIR_OBJ_VALUE) return added;
  } else if (data->kind == MK_REF) {
    added = ensure(cx, data->elem); /* a stored borrow compares and hashes as the value behind it */
  } else if (data->kind != MK_TYPE && data->kind != MK_ALT) {
    return added;
  }
  if (has_glue(cx, ty)) return added;
  const uint32_t eq = lower_ptr_reserve(cx, "eq", 2, MIR_BOOL);
  const uint32_t hash = lower_ptr_reserve(cx, "hash", 1, MIR_INT);
  lower_glue_list_push(&cx->glues, (LowerGlue){ty, eq, hash, false});
  mir_add_desc_glue(cx->module, ty, eq, hash);
  return true;
}

static LowerFn synth_begin(Lower *cx, uint32_t slot, MirValue *args, uint32_t nargs) {
  const MirFunc reserved = cx->module->funcs.ptr[slot];
  LowerFn fn = fn_begin_reserved(cx, &reserved);
  mir_b_params(&fn.b, args, nargs);
  return fn;
}

static bool synth_finish(LowerFn *fn, uint32_t slot, MirValue result, const char *err) {
  fn_scope_unwind(fn, 0);
  mir_b_ret(&fn->b, result);
  return lower_fn_finish(fn, slot, fn->ret == MIR_VOID || result != MIR_NONE, MFK_NORMAL, ML_INTERNAL, err);
}

static MirValue combine_hash(LowerFn *fn, MirValue seed, MirValue next);

static MirValue hash_value(LowerFn *fn, MirValue value) {
  const MirTy ty = fn_val_ty(fn, value);
  if (fn_ty_data(fn, ty)->kind == MK_ARRAY) return fn_array_hash(fn, value, ty, hash_value, combine_hash);
  return fn_rt_cstr2(fn, "msrt_slot_hash", mir_b_type_desc(&fn->b, ty), mir_b_slot_with(&fn->b, ty, value, false),
                     MIR_INT);
}

static MirValue combine_hash(LowerFn *fn, MirValue seed, MirValue next) {
  return fn_rt_cstr2(fn, "msrt_hash_combine", seed, next, MIR_INT);
}

static MirValue hash_composite(LowerFn *fn, MirValue value, MirTy ty) {
  const MirTyData *d = fn_ty_data(fn, ty);
  if (d->kind == MK_REF) return hash_value(fn, mir_b_load(&fn->b, value, d->elem));
  if (d->kind == MK_OBJ) return fn_rt_cstr1(fn, "msstd_bigint_hash", value, MIR_INT);
  if (d->is_opt) {
    LowerPick pick = lower_pick_begin(&fn->b, mir_b_opt_is_some(&fn->b, value), MIR_INT, MM_BORROW);
    lower_pick_else(&fn->b, &pick,
                    combine_hash(fn, mir_b_iconst(&fn->b, 1), hash_value(fn, mir_b_opt_get(&fn->b, value, d->elem))));
    return lower_pick_end(&fn->b, &pick, mir_b_iconst(&fn->b, 0));
  }
  if (d->kind != MK_ALT) {
    const MirTypeDef *def = &fn->cx->module->type_defs.ptr[d->id];
    MirValue h = mir_b_iconst(&fn->b, 0);
    for (uint32_t f = 0; f < def->nfields; f++)
      h = combine_hash(fn, h, hash_value(fn, mir_b_type_get(&fn->b, value, d->id, f, def->fields[f].ty)));
    return h;
  }
  const MirAltDef *alt = &fn->cx->module->alts.ptr[d->id];
  const MirValue tag = mir_b_alt_tag(&fn->b, value), start = hash_value(fn, tag);
  const MirBlock join = mir_b_new_block(&fn->b);
  const MirValue result = mir_b_add_block_param(&fn->b, join, MIR_INT, MM_BORROW);
  for (uint32_t k = 0; k < alt->ncases; k++) {
    const MirBlock here = mir_b_new_block(&fn->b), next = mir_b_new_block(&fn->b);
    mir_b_cond_enter(&fn->b, mir_b_icmp(&fn->b, MCC_EQ, tag, mir_b_iconst(&fn->b, k)), here, next);
    MirValue h = start;
    for (uint32_t at = 0; at < alt->cases[k].nfields; at++) {
      const MirTy fty = alt->cases[k].fields[at].ty;
      if (fty != MIR_VOID) h = combine_hash(fn, h, hash_value(fn, mir_b_alt_get(&fn->b, value, d->id, k, at, fty)));
    }
    mir_b_br(&fn->b, join, &h, 1);
    mir_b_switch_to(&fn->b, next);
  }
  mir_b_br(&fn->b, join, &start, 1);
  mir_b_enter(&fn->b, join);
  return result;
}

bool lower_glue_bodies(Lower *cx, bool *progressed) {
  static const char *const ERR = "a comparison or hash function could not be built";
  for (size_t fi = 0; fi < cx->module->funcs.len; fi++) {
    /* ensure() adds functions, which can move the function and block arrays: read them again after every call. */
    for (size_t bi = 0; bi < cx->module->funcs.ptr[fi].blocks.len; bi++) {
      for (size_t ii = 0; ii < cx->module->funcs.ptr[fi].blocks.ptr[bi].insts.len; ii++) {
        const MirInst inst = cx->module->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        if (inst.op == MOP_TypeDesc && inst.imm.tag == MI_TY && ensure(cx, inst.imm.a)) *progressed = true;
      }
    }
  }
  for (size_t i = 0; i < cx->glues.len; i++) {
    if (cx->glues.ptr[i].lowered) continue;
    *progressed = true;
    const LowerGlue glue = cx->glues.ptr[i];
    const MsTy checked = lower_source_type(cx, glue.ty);
    MirValue args[2];
    LowerFn eq = synth_begin(cx, glue.eq, args, 2);
    const uint32_t own_eq = checked == MS_TY_NONE ? MIR_NONE : lower_own_method(cx, checked, MS_PROPERTY_EQUAL);
    const MirValue l = mir_b_load(&eq.b, args[0], glue.ty), r = mir_b_load(&eq.b, args[1], glue.ty);
    const MirValue same = own_eq != MIR_NONE ? mir_b_call2(&eq.b, own_eq, l, r) : fn_compare_values(&eq, MS_B_EQ, l, r);
    if (!synth_finish(&eq, glue.eq, same, ERR))
      return lower_user_fail(cx, "  while building the comparison of a type used through its descriptor");
    LowerFn hash = synth_begin(cx, glue.hash, args, 1);
    const uint32_t own_hash = checked == MS_TY_NONE ? MIR_NONE : lower_own_method(cx, checked, MS_PROPERTY_HASHABLE);
    const MirValue v = mir_b_load(&hash.b, args[0], glue.ty);
    const MirValue h = own_hash != MIR_NONE ? mir_b_call1(&hash.b, own_hash, v) : hash_composite(&hash, v, glue.ty);
    cx->glues.ptr[i].lowered = true;
    if (!synth_finish(&hash, glue.hash, h, ERR))
      return lower_user_fail(cx, "  while building the comparison of a type used through its descriptor");
  }
  return true;
}

bool lower_default_bodies(Lower *cx, bool *progressed) {
  for (size_t i = 0; i < cx->defaults.len; i++) {
    if (cx->defaults.ptr[i].lowered) continue;
    *progressed = true;
    const LowerDefault item = cx->defaults.ptr[i];
    const MirFunc reserved = cx->module->funcs.ptr[item.func];
    LowerFn fn = lower_fn_begin(cx, item.module, &reserved, MFK_NORMAL, 16, false);
    fn.subst = item.subst;
    fn.hint = item.ty;
    fn.default_record_ty = item.record;
    MirValue params[2];
    mir_b_params(&fn.b, params, 2);
    fn.default_base = params[1];
    mir_b_set_loc(&fn.b, fn_loc(&fn, item.expr->pos));
    const MirValue value = fn_expr(&fn, item.expr, LW_MOVE);
    const bool ok = value != MIR_NONE && !fn.failed;
    if (ok) {
      const bool owns = fn_val_drops(&fn, value);
      if (owns) mir_b_disown(&fn.b, value);
      mir_b_store_or_put(&fn.b, params[0], value, owns);
      fn_scope_unwind(&fn, 0);
      mir_b_ret(&fn.b, MIR_NONE);
    }
    if (!lower_fn_finish(&fn, item.func, ok, MFK_NORMAL, ML_INTERNAL, "a field default could not be built")) {
      return lower_user_fail(cx, "  while lowering a field default at %u:%u", item.expr->pos.line,
                             item.expr->pos.column);
    }
    cx->defaults.ptr[i].lowered = true;
  }
  return true;
}

bool fn_record_operator(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right, MirCc cc, MirValue *answer) {
  static const MsHook ARITH[] = {
      [MS_B_ADD] = MS_HOOK_ADD,    [MS_B_SUB] = MS_HOOK_SUBTRACT,  [MS_B_MUL] = MS_HOOK_MULTIPLY,
      [MS_B_DIV] = MS_HOOK_DIVIDE, [MS_B_REM] = MS_HOOK_REMAINDER,
  };
  const MirTy operand = fn_val_ty(fn, left);
  if (fn_ty_data(fn, operand)->kind != MK_TYPE) return false;
  const MsTy checked = lower_source_type(fn->cx, operand);
  if (checked == MS_TY_NONE) return false;
  if ((size_t)op < MS_COUNT_OF(ARITH) && ARITH[op] != 0) {
    const uint32_t method = lower_named_method(fn->cx, checked, ARITH[op]);
    const MirFunc *funcs = fn->cx->module->funcs.ptr;
    if (method == MIR_NONE || funcs[method].nparams != 2 || funcs[method].params[1].ty != fn_val_ty(fn, right))
      return false;
    *answer = mir_b_call2(&fn->b, method, left, right);
    fn_own_result(fn, *answer);
    return true;
  }
  if ((op != MS_B_LT && op != MS_B_GT && op != MS_B_LE && op != MS_B_GE) || operand != fn_val_ty(fn, right))
    return false;
  const uint32_t method = lower_named_method(fn->cx, checked, MS_HOOK_COMPARE);
  const MirFunc *funcs = fn->cx->module->funcs.ptr;
  if (method == MIR_NONE || funcs[method].nparams != 2 || funcs[method].ret != MIR_INT) return false;
  const MirValue order = mir_b_call2(&fn->b, method, left, right);
  *answer = order == MIR_NONE ? order : mir_b_icmp(&fn->b, cc, order, mir_b_iconst(&fn->b, 0));
  return true;
}

/* ---- shape hooks for `to_string` and `to_json` ---- */

static uint32_t text_hook(Lower *cx, MirTy ty, uint32_t method) {
  const uint32_t slot = lower_ptr_reserve(cx, "shape.text", 2, MIR_VOID);
  MirValue args[2];
  LowerFn fn = synth_begin(cx, slot, args, 2);
  mir_b_put(&fn.b, args[1], mir_b_call1(&fn.b, method, mir_b_load(&fn.b, args[0], ty)));
  return synth_finish(&fn, slot, MIR_NONE, "a shape hook could not be built") ? slot : MIR_NONE;
}

static uint32_t json_hook(Lower *cx, MirTy ty, MirTy tree_ty, uint32_t method) {
  const uint32_t slot = lower_ptr_reserve(cx, "shape.json", 2, MIR_UINT8);
  MirValue args[2];
  LowerFn fn = synth_begin(cx, slot, args, 2);
  const MirValue tree = mir_b_call1(&fn.b, method, mir_b_load(&fn.b, args[0], ty));
  const MirValue holder = mir_b_slot_with(&fn.b, tree_ty, tree, true);
  const MirValue status = fn_rt_cstr3(&fn, "msstd_json_w_value", args[1],
                                      mir_b_emit0(&fn.b, MOP_Shape, mir_imm_ty(tree_ty), MIR_PTR), holder, MIR_UINT8);
  mir_b_drop(&fn.b, mir_b_take(&fn.b, holder, tree_ty));
  return synth_finish(&fn, slot, status, "a shape hook could not be built") ? slot : MIR_NONE;
}

static uint32_t own_hook_method(Lower *cx, MirTy ty, MsHook hook, MirTy *json_tree) {
  const MsTy checked = lower_source_type(cx, ty);
  const uint32_t method = checked == MS_TY_NONE ? MIR_NONE : lower_named_method(cx, checked, hook);
  if (method == MIR_NONE) return MIR_NONE;
  const MirFunc *func = &cx->module->funcs.ptr[method];
  if (func->nparams != 1 || func->params[0].mode == MM_MOVE) return MIR_NONE;
  if (json_tree == NULL) return func->ret == MIR_STR ? method : MIR_NONE;
  const MirTyData *rd = mir_ty_data(cx->module, func->ret);
  if (rd->kind != MK_ALT || cx->module->alts.ptr[rd->id].std != MSTD_JSON_VALUE) return MIR_NONE;
  *json_tree = func->ret;
  return method;
}

static bool build_shape_hooks(Lower *cx, MirTy ty, uint32_t *text_slot, uint32_t *json_slot) {
  MirTy tree = MIR_NONE;
  const uint32_t text = own_hook_method(cx, ty, MS_HOOK_TO_STRING, NULL);
  const uint32_t json = own_hook_method(cx, ty, MS_HOOK_TO_JSON, &tree);
  if (text == MIR_NONE && json == MIR_NONE) return false;
  const uint32_t text_fn = text != MIR_NONE ? text_hook(cx, ty, text) : MIR_NONE;
  const uint32_t json_fn = json != MIR_NONE ? json_hook(cx, ty, tree, json) : MIR_NONE;
  *text_slot = text_fn != MIR_NONE ? text_fn + 1 : 0;
  *json_slot = json_fn != MIR_NONE ? json_fn + 1 : 0;
  return true;
}

static bool visited_hook(Lower *cx, MirTy ty) {
  for (size_t i = 0; i < cx->hooked.len; i++)
    if (cx->hooked.ptr[i] == ty) return true;
  mir_idlist_push(&cx->hooked, ty);
  return false;
}

static void walk_hooks(Lower *cx, MirTy ty);

static void walk_hook_fields(Lower *cx, const MirField *fields, uint32_t count) {
  for (uint32_t at = 0; at < count; at++) walk_hooks(cx, fields[at].ty);
}

static void walk_hooks(Lower *cx, MirTy ty) {
  const MirTyData *data = mir_ty_data(cx->module, ty);
  if (data->kind == MK_LIST || data->is_opt) {
    walk_hooks(cx, data->elem);
    return;
  }
  if (data->kind == MK_OBJ) {
    const uint32_t nargs = data->nargs;
    for (uint32_t at = 0; at < nargs; at++) walk_hooks(cx, mir_ty_data(cx->module, ty)->args[at]);
    uint32_t text_slot = 0, json_slot = 0;
    if (mir_ty_data(cx->module, ty)->obj_class == MIR_OBJ_HANDLE && !visited_hook(cx, ty) &&
        build_shape_hooks(cx, ty, &text_slot, &json_slot)) {
      mir_obj_hook_list_push(&cx->module->obj_hooks, (MirObjHook){ty, text_slot, json_slot});
    }
    return;
  }
  if ((data->kind != MK_TYPE && data->kind != MK_ALT) || visited_hook(cx, ty)) return;
  const uint32_t id = data->id;
  uint32_t text_slot = 0, json_slot = 0;
  (void)build_shape_hooks(cx, ty, &text_slot, &json_slot);
  if (data->kind == MK_TYPE) {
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
  for (uint32_t k = 0; k < cx->module->alts.ptr[id].ncases; k++) {
    const MirCaseDef *def = &cx->module->alts.ptr[id].cases[k];
    walk_hook_fields(cx, def->fields, def->nfields);
  }
}

MirValue fn_shape(LowerFn *fn, MirTy ty) {
  walk_hooks(fn->cx, ty);
  return mir_b_emit0(&fn->b, MOP_Shape, mir_imm_ty(ty), MIR_PTR);
}

/* ---- interface vtables, thunks, and conversions ---- */

static const MsConversion *find_conversion(const MsFacts *facts, MsNode node) {
  size_t lo = 0, hi = facts->conversions.len;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (facts->conversions.ptr[mid].node < node)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo < facts->conversions.len && facts->conversions.ptr[lo].node == node ? &facts->conversions.ptr[lo] : NULL;
}

static const MsMethodEntry *resolve_operation(Lower *cx, MsTy receiver, MsName name) {
  MsMethodMatchList matches = {0};
  ms_check_find_method(cx->program, receiver, name, &matches);
  const MsMethodEntry *found = matches.len > 0 ? matches.ptr[0].entry : NULL;
  ms_method_match_list_free(&matches);
  return found;
}

static uint32_t method_function(Lower *cx, const MsMethodEntry *entry, MsTy receiver, const MsTy *args, uint32_t nargs,
                                MsTy instantiated, bool place) {
  MsTy bound[16] = {0};
  const size_t count = entry->variables.len;
  if (count > 16 || !ms_check_unify(&cx->program->types, entry->receiver, receiver, entry->variables.ptr, count, bound))
    return (void)lower_fail(cx, "an interface method does not fit its receiver type"), MIR_NONE;
  const size_t nparams = ms_ty_param_count(&cx->program->types, entry->ty);
  const MsTyParam *params = ms_ty_params(&cx->program->types, entry->ty);
  for (uint32_t at = 0; at < nargs && at < nparams; at++)
    (void)ms_check_unify(&cx->program->types, params[at].ty, args[at], entry->variables.ptr, count, bound);
  if (instantiated != MS_TY_NONE)
    (void)ms_check_unify(&cx->program->types, entry->ty, instantiated, entry->variables.ptr, count, bound);
  LowerTarget target = lower_method_target(entry);
  target.place = place && lower_target_place(cx, &target) != MS_PLACE_NONE;
  return lower_instance(cx, &target, bound, (uint32_t)count, NULL);
}

uint32_t lower_operation_method(Lower *cx, MsTy receiver, MsName name, const MsTy *args, uint32_t nargs,
                                MsTy instantiated, bool place) {
  const MsMethodEntry *entry = resolve_operation(cx, receiver, name);
  return entry != NULL && ms_func_has_body(&entry->source->func)
             ? method_function(cx, entry, receiver, args, nargs, instantiated, place)
             : MIR_NONE;
}

uint32_t lower_named_method(Lower *cx, MsTy receiver, MsHook hook) {
  MsName name = MS_NAME_EMPTY;
  if (!ms_names_find(cx->program->names, ms_span_of_text(ms_hook_name(hook)), &name)) return MIR_NONE;
  return lower_operation_method(cx, receiver, name, NULL, 0, MS_TY_NONE, false);
}

uint32_t lower_own_method(Lower *cx, MsTy receiver, MsProperty property) {
  const bool equal = property == MS_PROPERTY_EQUAL;
  if (!ms_check_decided_by_method(cx->program, receiver, property)) return MIR_NONE;
  const uint32_t method = lower_named_method(cx, receiver, equal ? MS_HOOK_EQUALS : MS_HOOK_HASH);
  if (method == MIR_NONE) return MIR_NONE;
  const MirFunc *func = &cx->module->funcs.ptr[method];
  const bool fits = equal ? func->nparams == 2 && func->ret == MIR_BOOL && func->params[0].mode != MM_MOVE &&
                                func->params[1].mode != MM_MOVE
                          : func->nparams == 1 && func->ret == MIR_INT && func->params[0].mode != MM_MOVE;
  return fits ? method : MIR_NONE;
}

enum { LOWER_THUNK_PARAMS = 33 };

static void unwrap_iface_self(MirBuilder *b, MirValue *args, uint32_t at, MirTy target_ty, uint32_t own, MirTy ret) {
  const MirValue same = mir_b_emit1(b, MOP_IfaceIs, args[at], (MirImm){.tag = MI_VTABLE, .a = own}, MIR_BOOL);
  const MirBlock yes = lower_branch_fail(b, same, false, false);
  if (ret == MIR_BOOL)
    mir_b_ret(b, mir_b_bconst(b, false));
  else
    mir_b_unreachable(b);
  mir_b_switch_to(b, yes);
  const MirValue data = mir_b_emit1(b, MOP_Leaf, args[at], mir_imm_kind(MWD_DATA), MIR_PTR);
  args[at] = target_ty == MIR_PTR ? data : mir_b_load(b, data, target_ty);
}

static uint32_t method_thunk(Lower *cx, uint32_t method, MirTy data_ty, MsName name, bool changes_receiver,
                             const MirMethodSig *sig, uint32_t own) {
  const MirFunc target = cx->module->funcs.ptr[method];
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)target.nparams + 1);
  __builtin_memcpy(params, target.params, target.nparams * sizeof *params);
  params[0] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++) {
    const MirTy declared = sig->params[i - 1];
    if (declared != params[i].ty && mir_ty_data(cx->module, declared)->kind == MK_IFACE) params[i].ty = declared;
  }
  MirBuilder b;
  mir_b_init(&b, cx->module, name, params, target.nparams, target.ret);
  b.func.kind = MFK_METHOD;
  b.func.ret_borrowed = sig->ret_borrowed && target.ret_borrowed;
  b.func.linkage = ML_INTERNAL;
  MirValue args[LOWER_THUNK_PARAMS] = {MIR_NONE};
  mir_b_params(&b, args, target.nparams);
  const MirValue block = args[0];
  /* A function that returns the address of a part takes its receiver by address, as the table hands it over. */
  const bool by_address = changes_receiver || (target.ret == MIR_PTR && sig->ret == MIR_PTR && target.params[0].ty == MIR_PTR);
  if (!by_address) args[0] = mir_b_load_or_take(&b, args[0], data_ty, target.params[0].mode == MM_MOVE);
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++)
    if (params[i].ty != target.params[i].ty) unwrap_iface_self(&b, args, i, target.params[i].ty, own, target.ret);
  const MirValue result = mir_b_call(&b, method, args, target.nparams);
  if (!by_address && target.params[0].mode == MM_MOVE)
    (void)mir_b_emit1(&b, MOP_Free, block, mir_imm_none(), MIR_NONE);
  mir_b_ret(&b, result);
  return lower_b_finish(&b);
}

static uint32_t native_thunk(Lower *cx, MsTy receiver, MsName operation, const MirMethodSig *sig, MirTy data_ty,
                             MsName name, MirTy iface_ty, uint32_t own) {
  const uint32_t nparams = sig->nparams + 1;
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)nparams + 1);
  params[0] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  for (uint32_t i = 0; i < sig->nparams; i++)
    params[i + 1] = (MirParam){sig->params[i], (uint8_t)(mir_owns(sig->owned, i) ? MM_MOVE : MM_BORROW)};
  const MirFunc stub = {.name = name, .params = params, .nparams = nparams, .ret = sig->ret};
  LowerFn fn = lower_fn_begin(cx, 0, &stub, MFK_METHOD, 16, false);
  fn.b.func.linkage = ML_INTERNAL;
  MirValue args[LOWER_THUNK_PARAMS] = {MIR_NONE};
  mir_b_params(&fn.b, args, nparams);
  args[0] = mir_b_load(&fn.b, args[0], data_ty);
  for (uint32_t i = 1; i < nparams; i++)
    if (params[i].ty == iface_ty) unwrap_iface_self(&fn.b, args, i, data_ty, own, sig->ret);
  MirValue result = MIR_NONE;
  const MsSpan op = ms_names_span(cx->program->names, operation);
  if (sig->ret == MIR_PTR) {
    /* The operation returns the address of a part: the receiver's own form has to name one. */
    if (nparams != 2 || !fn_native_address(&fn, op, args[0], args[1], &result) || fn.failed) {
      return (void)lower_fail(cx, "the interface operation `%.*s` returns the address of a part, and its receiver type's own form names none", (int)op.len, (const char *)op.ptr), MIR_NONE;
    }
    mir_b_ret(&fn.b, result);
    return lower_b_finish(&fn.b);
  }
  if (!fn_native_on(&fn, NULL, receiver, op, nparams, args, sig->ret, &result) || fn.failed) {
    return (void)lower_fail(cx, "the interface operation `%.*s` has no native form for its receiver type", (int)op.len,
                            (const char *)op.ptr),
           MIR_NONE;
  }
  if (sig->ret != MIR_VOID && result != MIR_NONE && fn_fresh_owner(&fn, result)) mir_b_disown(&fn.b, result);
  fn_scope_unwind(&fn, 0);
  mir_b_ret(&fn.b, result);
  return lower_b_finish(&fn.b);
}

static uint32_t build_vtable(Lower *cx, const LowerSubst *subst, MsTy receiver, MsTy iface, MsName name) {
  receiver = apply_subst(cx, subst, receiver);
  const MsDef *def = ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, iface)->def);
  uint32_t *methods = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint32_t, def->operations.len + 2);
  MsName text_name = MS_NAME_EMPTY;
  if (!ms_names_find(cx->program->names, ms_span_of_text("to_string"), &text_name))
    return (void)lower_fail(cx, "the text of an interface value needs `to_string`"), MIR_NONE;
  const MirTy iface_ty = lower_type(cx, subst, iface), recv_ty = lower_type(cx, subst, receiver);
  const uint32_t iface_id = mir_ty_data(cx->module, iface_ty)->id;
  const MirVtable vtable = {name,
                            iface_id,
                            methods,
                            (uint32_t)def->operations.len + 1,
                            recv_ty,
                            0,
                            lower_vtable_type_id(cx, iface, receiver)};
  const uint32_t own = mir_add_vtable(cx->module, &vtable);
  for (size_t i = 0; i <= def->operations.len; i++) {
    const MsName operation = i < def->operations.len ? def->operations.ptr[i].name : text_name;
    const MsMethodEntry *entry = resolve_operation(cx, receiver, operation);
    const MirMethodSig *sig = &cx->module->ifaces.ptr[iface_id].methods[i];
    if (entry == NULL || !ms_func_has_body(&entry->source->func)) {
      const MsSpan base = ms_names_span(&cx->module->names, name);
      methods[i] =
          native_thunk(cx, receiver, operation, sig, recv_ty,
                       lower_fmt_name(cx, "%.*s.native.%zu", (int)base.len, (const char *)base.ptr, i), iface_ty, own);
    } else {
      methods[i] = method_function(cx, entry, receiver, NULL, 0, MS_TY_NONE, sig->ret == MIR_PTR);
      if (methods[i] != MIR_NONE) {
        const MsSpan mname = ms_names_span(&cx->module->names, cx->module->funcs.ptr[methods[i]].name);
        methods[i] = method_thunk(cx, methods[i], recv_ty,
                                  lower_fmt_name(cx, "%.*s.vt", (int)mname.len, (const char *)mname.ptr),
                                  entry->source->mutating, sig, own);
      }
    }
    if (methods[i] == MIR_NONE) return MIR_NONE;
  }
  const uint32_t closer = lower_vtable_close_drop(cx, receiver, recv_ty);
  if (closer != MIR_NONE) cx->module->vtables.ptr[own].close_drop = closer + 1;
  return own;
}

uint32_t lower_vtable(Lower *cx, const LowerSubst *subst, MsTy receiver, MsTy iface) {
  MsStrBuild key = ms_strbuild_new();
  ms_strbuild_append_text(&key, "vtable ");
  lower_type_text(cx, subst, receiver, &key);
  ms_strbuild_append_text(&key, " as ");
  lower_type_text(cx, subst, iface, &key);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&key));
  const MsName id = ms_names_intern(&cx->vtable_keys, ms_strbuild_span(&key));
  ms_strbuild_free(&key);
  if (id < cx->vtables.len) return cx->vtables.ptr[id];
  mir_idlist_push(&cx->vtables, MIR_NONE);
  const uint32_t vtable = build_vtable(cx, subst, receiver, iface, name);
  cx->vtables.ptr[id] = vtable;
  return vtable;
}

/* The reader of an interface operation that returns an address, as a function has one (lower_func.c): it takes
 * the interface value and each argument by value, calls the operation with their addresses, and loads the part as
 * a borrowed value. A call that only reads the result goes through it. */
uint32_t lower_operation_reader(Lower *cx, MirTy iface_ty, uint32_t index, bool nullable, const MirTy *params, uint32_t nparams, MirTy ret) {
  const MirTyData *data = mir_ty_data(cx->module, iface_ty);
  const MirMethodSig *sig = &cx->module->ifaces.ptr[data->id].methods[index];
  const MsSpan iface = ms_names_span(&cx->module->names, cx->module->ifaces.ptr[data->id].name);
  const MsSpan op = ms_names_span(&cx->module->names, sig->name);
  MsStrBuild key = ms_strbuild_new();
  ms_strbuild_printf(&key, "%.*s.%.*s.read", (int)iface.len, (const char *)iface.ptr, (int)op.len, (const char *)op.ptr);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&key));
  const MsName id = ms_names_intern(&cx->vtable_keys, ms_strbuild_span(&key));
  ms_strbuild_free(&key);
  if (id < cx->vtables.len) return cx->vtables.ptr[id];
  mir_idlist_push(&cx->vtables, MIR_NONE);
  if (nparams > LOWER_MAX_ARGS) return (void)lower_fail(cx, "an interface operation takes too many arguments"), MIR_NONE;
  MirParam *mp = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)nparams + 1);
  for (uint32_t i = 0; i < nparams; i++) mp[i] = (MirParam){params[i], (uint8_t)(i > 0 && mir_owns(sig->owned, i - 1) ? MM_MOVE : MM_BORROW)};
  const MirFunc stub = {.name = name, .params = mp, .nparams = nparams, .ret = ret, .ret_borrowed = mir_needs_drop(cx->module, ret)};
  LowerFn fn = lower_fn_begin(cx, 0, &stub, MFK_NORMAL, 0, false);
  fn.b.func.linkage = ML_INTERNAL;
  fn.b.func.loc.file = MIR_NONE;
  MirValue args[LOWER_MAX_ARGS];
  mir_b_params(&fn.b, args, nparams);
  for (uint32_t i = 1; i < nparams; i++) {
    if (i - 1 < sig->nparams && sig->params[i - 1] == MIR_PTR && params[i] != MIR_PTR) args[i] = mir_b_ptr_of(&fn.b, args[i]);
  }
  const MirValue addr = mir_b_emit(&fn.b, MOP_Call, args, nparams, (MirImm){.tag = MI_METHOD, .a = data->id, .b = index}, MIR_PTR);
  fn_unwind_site(&fn, addr); /* a fault inside leaves no address to read */
  const MirValue part = nullable ? lower_opt_view_at(&fn.b, addr, ret)
                        : mir_ty_data(cx->module, ret)->kind == MK_VOID ? mir_b_unit(&fn.b) : mir_b_load(&fn.b, addr, ret);
  mir_b_ret(&fn.b, part);
  const uint32_t func = lower_b_finish(&fn.b);
  cx->vtables.ptr[id] = func;
  return func;
}

static MirValue view_as_interface(LowerFn *fn, const MsExpr *expr, const MsConversion *conv, MirValue value) {
  const uint32_t vtable = lower_vtable(fn->cx, &fn->subst, conv->from, conv->to);
  if (vtable == MIR_NONE)
    return fn_fail_val(
        fn, "a value cannot be viewed as this interface: a method of the interface has no body for its type");
  const MirImm imm = {.tag = MI_VTABLE, .a = vtable};
  const MirTy to = fn_type(fn, conv->to);
  const bool place = expr->kind == MS_E_NAME || expr->kind == MS_E_MEMBER;
  if (!place && fn->temps && fn_temp_closes(fn, conv->from) && fn_owns_result(fn, value) &&
      fn_type(fn, conv->from) == fn_val_ty(fn, value)) {
    const bool held = fn_val_drops(fn, value);
    const MirValue owned = fn_own_temporary(fn, conv->from, value);
    return held ? fn_emit1(fn, MOP_IfaceBorrow, owned, imm, to) : mir_b_emit1(&fn->b, MOP_IfaceNew, owned, imm, to);
  }
  const bool shared = place ? ms_facts_use(fn->facts, expr->id) != MS_USE_MOVE || fn_names_borrowed_place(fn, expr)
                            : !fn_fresh_owner(fn, value);
  if (!((shared && fn_val_drops(fn, value)) || (place && fn->returns_borrow))) {
    if (fn_fresh_owner(fn, value)) mir_b_disown(&fn->b, value);
    return fn_emit1(fn, MOP_IfaceNew, value, imm, to);
  }
  if (!fn->returns_borrow) return fn_emit1(fn, MOP_IfaceBorrow, value, imm, to);
  const MirValue view = mir_b_emit1(&fn->b, MOP_IfaceNew, value, (MirImm){.tag = MI_VTABLE, .a = vtable, .b = 1}, to);
  mir_b_disown(&fn->b, view);
  return view;
}

static MirValue value_cell(LowerFn *fn, MirValue value) {
  MirBlock blk = MIR_NONE;
  const MirInst *def = mir_b_def_inst(&fn->b, value, &blk);
  if (def != NULL && def->op == MOP_ListGet)
    return fn_checked_emit(fn, MOP_ListAddr, def->args, 2, mir_imm_none(), MIR_PTR);
  return mir_b_slot_with(&fn->b, fn_val_ty(fn, value), value, false);
}

static MirValue apply_conversion(LowerFn *fn, const MsExpr *expr, const MsConversion *conv, MirValue value) {
  switch (conv->kind) {
    case MS_CONV_INTERFACE_VIEW: return view_as_interface(fn, expr, conv, value);
    case MS_CONV_OPTIONAL_WRAP: {
      const MirTy to = fn_type(fn, conv->to);
      if (fn_val_ty(fn, value) == to) return value;
      const MsTy payload = ms_ty_args(&fn->cx->program->types, conv->to)[0];
      const MsTyTable *types = &fn->cx->program->types;
      if (payload != conv->from && !(fn_is_c_ptr_builtin(types, payload) && fn_is_c_ptr_builtin(types, conv->from))) {
        const MsConversion inner = {conv->node, MS_CONV_INTERFACE_VIEW, conv->from, payload};
        value = view_as_interface(fn, expr, &inner, value);
        if (value == MIR_NONE) return MIR_NONE;
        return fn_val_drops(fn, value) && !fn_fresh_owner(fn, value) ? mir_b_opt_view(&fn->b, value, to)
                                                                     : fn_opt_some(fn, value, to);
      }
      const MsRef *ref =
          expr->kind == MS_E_NAME || expr->kind == MS_E_MEMBER ? ms_facts_ref(fn->facts, expr->id) : NULL;
      /* A constant has no binding that keeps the value: a moving read already holds its own fresh copy of the static data. */
      const bool kept = ref != NULL && ref->kind != MS_REF_CASE && ref->kind != MS_REF_TYPE &&
                        ref->kind != MS_REF_CONSTANT && ms_facts_use(fn->facts, expr->id) != MS_USE_MOVE;
      if (!fn_val_drops(fn, value) || (!kept && fn_fresh_owner(fn, value))) return fn_opt_some(fn, value, to);
      return mir_ty_opt_boxed(fn->cx->module, fn_val_ty(fn, value))
                 ? mir_b_emit1(&fn->b, MOP_Conv, value_cell(fn, value), mir_imm_none(), to)
                 : mir_b_opt_view(&fn->b, value, to);
    }
    case MS_CONV_NARROW: {
      const MirTy payload = fn_type(fn, conv->to);
      const MsRef *ref = fn_name_fact(fn, expr);
      const uint32_t param_at = ref != NULL ? ref->local + (fn->lambda != NULL ? 1u : 0u) : 0;
      const bool borrowed_param = ref != NULL && ref->kind == MS_REF_PARAM && param_at < fn->b.func.nparams &&
                                  fn->b.func.params[param_at].mode != MM_MOVE;
      const bool moves =
          fn->narrow_take == expr || ((ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE ||
                                       (fn->read_moves && expr->kind == MS_E_NAME && fn_is_last(fn, expr->id))) &&
                                      fn_fresh_owner(fn, value));
      if (!borrowed_param && moves) {
        MirTy taken = payload;
        MirValue unboxed = value;
        if (fn_val_ty(fn, value) == payload)
          mir_b_disown(&fn->b, value);
        else
          unboxed = fn_take_payload(fn, value, &taken);
        MirVar owner = 0;
        if (expr->kind == MS_E_NAME && fn_owned_local(fn, expr, &owner) && fn->b.vars.ptr[owner].mode == MM_MOVE)
          mir_b_def_var(&fn->b, owner, mir_b_opt_none(&fn->b, fn_val_ty(fn, value)));
        if (fn->narrow_take == expr || fn_val_drops(fn, unboxed)) fn_own(fn, fn_scope(fn), unboxed);
        return unboxed;
      }
      return fn_val_ty(fn, value) == payload ? value : mir_b_opt_get(&fn->b, value, payload);
    }
    case MS_CONV_FUNCTION_VALUE: return fn_adapt_function(fn, value, fn_type(fn, conv->to), conv->to);
    case MS_CONV_UINT_INDEX: return mir_b_emit1(&fn->b, MOP_Conv, value, mir_imm_none(), MIR_INT);
    case MS_CONV_DEREF: return fn_val_kind(fn, value) == MK_REF ? mir_b_load(&fn->b, value, fn_type(fn, conv->to)) : value; /* a borrow of a text or interface is that value */
    default: return fn_fail_val(fn, "this conversion (kind %d) is not lowered yet", (int)conv->kind);
  }
}

const MsConversion *fn_conversion(const LowerFn *fn, const MsExpr *expr, MsConversionKind kind) {
  const MsConversion *conv = find_conversion(fn->facts, expr->id), *end = fn->facts->conversions.ptr + fn->facts->conversions.len;
  for (; conv != NULL && conv < end && conv->node == expr->id; conv++) if (conv->kind == kind) return conv;
  return NULL;
}

MirValue fn_convert_until(LowerFn *fn, const MsExpr *expr, MirValue value, const MsConversion *stop) {
  const MsConversion *conv = find_conversion(fn->facts, expr->id), *end = fn->facts->conversions.ptr + fn->facts->conversions.len;
  if (conv == NULL || value == MIR_NONE) return value;
  const bool chain = conv->kind == MS_CONV_NARROW || conv->kind == MS_CONV_DEREF; /* a read first, then what its reader needs */
  for (const MsConversion *at = conv; at < end && at->node == expr->id && at != stop && value != MIR_NONE && (at == conv || chain); at++)
    value = apply_conversion(fn, expr, at, value);
  return value;
}

MsTy fn_read_type(const LowerFn *fn, const MsExpr *expr) {
  const MsConversion *conv = find_conversion(fn->facts, expr->id);
  if (conv == NULL || conv->kind != MS_CONV_NARROW) return ms_facts_type(fn->facts, expr->id);
  const MsConversion *read = fn_conversion(fn, expr, MS_CONV_DEREF);
  return read != NULL ? read->to : conv->to;
}
