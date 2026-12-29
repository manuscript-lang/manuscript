/* compiler/lower/lower_types.c: checked types to MIR types, glue, and shape/default hooks. */
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_c_abi.h"
#include "compiler/check/methods.h"

MsTy lower_apply_subst(Lower *cx, const LowerSubst *subst, MsTy ty) {
  if (subst == NULL || subst->count == 0 || !ms_ty_has_variable(&cx->program->types, ty)) return ty;
  return ms_ty_subst(&cx->program->types, ty, subst->vars, subst->args, subst->count);
}

void lower_type_text(Lower *cx, const LowerSubst *subst, MsTy ty, MsStrBuild *out) {
  ms_ty_show_canonical(out, cx->program->names, &cx->program->types, lower_apply_subst(cx, subst, ty));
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
  const size_t count = def->variables.len < nargs ? def->variables.len : nargs;
  if (count == 0) return (LowerSubst){def->variables.ptr, NULL, 0};
  MsTy *args = MS_ARENA_NEW_ARRAY(&cx->module->arena, MsTy, count);
  __builtin_memcpy(args, ms_ty_args(&cx->program->types, ty), count * sizeof *args);
  return (LowerSubst){def->variables.ptr, args, count};
}

static MirTy primitive(MsBuiltin builtin) {
  static const MirTy PRIM_TY[MS_BUILTIN_COUNT] = {
      [MS_BUILTIN_Int] = MIR_INT,       [MS_BUILTIN_Int64] = MIR_INT,     [MS_BUILTIN_Int8] = MIR_INT8,
      [MS_BUILTIN_Int16] = MIR_INT16,   [MS_BUILTIN_Int32] = MIR_INT32,   [MS_BUILTIN_UInt8] = MIR_UINT8,
      [MS_BUILTIN_UInt16] = MIR_UINT16, [MS_BUILTIN_UInt32] = MIR_UINT32, [MS_BUILTIN_UInt64] = MIR_UINT64,
      [MS_BUILTIN_Float] = MIR_FLOAT,   [MS_BUILTIN_Float64] = MIR_FLOAT, [MS_BUILTIN_Float32] = MIR_FLOAT32,
      [MS_BUILTIN_Bool] = MIR_BOOL,     [MS_BUILTIN_String] = MIR_STR,
  };
  return (size_t)builtin < MS_BUILTIN_COUNT ? PRIM_TY[builtin] : MIR_VOID;
}

static MirTy lower_function(Lower *cx, MsTy ty) {
  const MsTyTable *table = &cx->program->types;
  const size_t count = ms_ty_param_count(table, ty);
  MirTy *tys = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirTy, count + 1);
  uint64_t owned = 0;
  bool lifted_hold = false;
  for (size_t i = 0; i < count; i++) {
    const MsTyParam p = ms_ty_params(table, ty)[i];
    const bool by_addr = (p.flags & MS_PARAM_VAR) != 0 && i < 32;
    const MirTy held = by_addr ? MIR_PTR : lower_type(cx, NULL, p.ty);
    tys[i] = (p.flags & MS_PARAM_LIFTED) != 0 && !by_addr ? mir_ty_opt(cx->module, held) : held;
    if ((p.flags & MS_PARAM_MOVE) != 0 && i < 32) owned |= UINT64_C(1) << i;
    if ((p.flags & (MS_PARAM_LIFTED | MS_PARAM_HOLD)) == (MS_PARAM_LIFTED | MS_PARAM_HOLD)) lifted_hold = true;
    if (by_addr) owned |= UINT64_C(1) << (MIR_FN_VAR_SHIFT + i);
  }
  const MsTy ret_ms = ms_ty_result(table, ty);
  const MirTy ret = lower_type(cx, NULL, ret_ms);
  const MirTyData *rk = mir_ty_data(cx->module, ret);
  const bool iface_view = rk->kind == MK_IFACE || (rk->is_opt && mir_ty_data(cx->module, rk->elem)->kind == MK_IFACE);
  const bool ret_borrowed =
      ms_ty_result_ref(table, ty) && !lifted_hold &&
      (mir_needs_clone(cx->module, ret) || (ret_ms != MS_TY_NONE && ms_check_holds_resource(cx->program, ret_ms))) &&
      !iface_view;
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
  const MirTyData *d = elem != MIR_NONE ? mir_ty_data(module, elem) : NULL;
  if (elem == MIR_PTR || (d != NULL && d->is_opt && d->elem == MIR_PTR)) return false;
  return !mir_is_scalar(module, elem) && !mir_is_c_struct(module, elem);
}

/* `Simd[T, N]` is one register: `N` lanes of the MIR type of `T`. */
static MirTy lower_simd(Lower *cx, MsTy ty) {
  const MsTyTable *types = &cx->program->types;
  const MsTy *args = ms_ty_args(types, ty);
  const MirTy elem = lower_type(cx, NULL, args[0]);
  const MirTy vec = mir_ty_vec(cx->module, elem, ms_ty_row(types, args[1])->def);
  lower_ty_map_put(&cx->types, ty, vec);
  return vec;
}

static MirTy lower_record(Lower *cx, MsTy ty) {
  if (ms_ty_is(&cx->program->types, ty, MS_BUILTIN_Simd)) return lower_simd(cx, ty);
  uint32_t len = 0;
  MsTy elem = MS_TY_NONE;
  const bool array = ms_ty_array(&cx->program->types, ty, &len, &elem);
  if (array) {
    const MirTy elem_ty = lower_type(cx, NULL, elem);
    if (lower_array_owned(cx->module, elem_ty)) {
      const MirTy storage = mir_ty_array(cx->module, elem_ty, len);
      lower_ty_map_put(&cx->types, ty, storage);
      lower_source_list_push(&cx->sources, (LowerSource){storage, ty});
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
    cx->module->type_defs.ptr[id].c_array = true;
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
    cx->module->type_defs.ptr[id].union_members = fields;
    cx->module->type_defs.ptr[id].nunion_members = (uint32_t)def->fields.len;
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
  MirTy seq_elem = MIR_NONE, map_key = MIR_NONE, map_val = MIR_NONE, map_slot = MIR_NONE, shared_elem = MIR_NONE;
  const bool is_list = ms_ty_is(&cx->program->types, ty, MS_BUILTIN_List) && ms_ty_arg_count(&cx->program->types, ty) == 1;
  const bool is_map = ms_ty_is(&cx->program->types, ty, MS_BUILTIN_Map) && ms_ty_arg_count(&cx->program->types, ty) == 2;
  const bool is_set = ms_ty_is(&cx->program->types, ty, MS_BUILTIN_Set) && ms_ty_arg_count(&cx->program->types, ty) == 1;
  const bool is_shared = ms_ty_is(&cx->program->types, ty, MS_BUILTIN_Shared) && ms_ty_arg_count(&cx->program->types, ty) == 1;
  if (is_list) seq_elem = lower_type(cx, NULL, ms_ty_args(&cx->program->types, ty)[0]);
  if (is_shared) shared_elem = lower_type(cx, NULL, ms_ty_args(&cx->program->types, ty)[0]);
  if (is_map || is_set) {
    map_key = lower_type(cx, NULL, ms_ty_args(&cx->program->types, ty)[0]);
    if (is_map) map_val = lower_type(cx, NULL, ms_ty_args(&cx->program->types, ty)[1]);
    if (def->fields.len > 0) {
      const LowerSubst subst = def_subst(cx, def, ty);
      const MsTy table_ty = ms_ty_subst(&cx->program->types, def->fields.ptr[0].ty, subst.vars, subst.args, subst.count);
      if (ms_ty_arg_count(&cx->program->types, table_ty) >= 1)
        map_slot = lower_type(cx, NULL, ms_ty_args(&cx->program->types, table_ty)[0]);
    }
  }
  MirTypeDef *td = &cx->module->type_defs.ptr[id];
  td->opaque = ms_check_def_opaque(cx->program, def);
  td->bytes = ms_ty_is(&cx->program->types, ty, MS_BUILTIN_Bytes);
  td->ip = ms_ty_is(&cx->program->types, ty, MS_BUILTIN_IpAddress);
  td->cidr = ms_ty_is(&cx->program->types, ty, MS_BUILTIN_Cidr);
  td->seq_elem1 = is_list ? 1 + seq_elem : 0;
  td->map_key1 = (is_map || is_set) ? 1 + map_key : 0;
  td->map_val1 = is_map ? 1 + map_val : 0;
  td->map_slot1 = (is_map || is_set) && map_slot != MIR_NONE ? 1 + map_slot : 0;
  td->shared_elem1 = is_shared ? 1 + shared_elem : 0;
  td->c_struct = ms_check_decl_is_c_struct(decl);
  td->c_packed = decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.packed;
  td->fields = fields;
  td->nfields = (uint32_t)def->fields.len;
  if (ms_check_drops(cx->program, ty)) {
    if (ms_check_closeable(cx->program, ty))
      return (void)lower_fail(cx, "a standard type cannot define both `drop` and `close`; use `drop` for infallible value cleanup or `close` for a Closeable resource"),
             result;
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
  } else if ((td->bytes || td->seq_elem1 != 0 || td->map_key1 != 0 ||
              ms_check_decided_by_method(cx->program, ty, MS_PROPERTY_CLONABLE)) &&
             ms_check_property(cx->program, ty, MS_PROPERTY_CLONABLE)) {
    const uint32_t clone = lower_named_method(cx, ty, MS_HOOK_CLONE);
    if (clone != MIR_NONE) {
      const MirFunc *cf = &cx->module->funcs.ptr[clone];
      if (cf->nparams == 1 && cf->params[0].mode != MM_MOVE && cf->ret == result) {
        cx->module->type_defs.ptr[id].clone_fn1 = clone + 1;
      }
    }
  }
  return result;
}

static MirTy lower_alt(Lower *cx, MsTy ty) {
  const MsDef *def = ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, ty)->def);
  const uint32_t id = mir_add_alt(cx->module, mir_type_name(cx, ty));
  const MirTy result = mir_ty_alt(cx->module, id);
  lower_ty_map_put(&cx->types, ty, result);
  lower_source_list_push(&cx->sources, (LowerSource){result, ty});
  const MsDecl *decl = def->symbol != 0 ? cx->program->symbols.ptr[def->symbol].decl : NULL;
  MirCaseDef *cases = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirCaseDef, def->cases.len + 1);
  for (size_t i = 0; i < def->cases.len; i++) {
    const MsTyCase *src = &def->cases.ptr[i];
    cases[i].name = mir_name(cx->module, ms_names_span(cx->program->names, src->name));
    cases[i].fields = lower_fields(cx, ty, def, src->fields.ptr, src->fields.len);
    cases[i].nfields = (uint32_t)src->fields.len;
    if (decl != NULL && decl->kind == MS_D_ENUM && i < decl->u.enumeration.cases.len &&
        decl->u.enumeration.cases.ptr[i]->fields.len == src->fields.len) {
      for (size_t f = 0; f < src->fields.len; f++) {
        const MsTypeRef *w = decl->u.enumeration.cases.ptr[i]->fields.ptr[f]->ty;
        cases[i].fields[f].borrowed = w != NULL && w->is_ref && mir_ty_data(cx->module, cases[i].fields[f].ty)->kind != MK_REF;
      }
    }
  }
  MirAltDef *alt = &cx->module->alts.ptr[id];
  alt->opaque = ms_check_def_opaque(cx->program, def);
  alt->cases = cases;
  alt->ncases = (uint32_t)def->cases.len;
  const MsBuiltin builtin = ms_ty_builtin(&cx->program->types, ty);
  alt->std = builtin == MS_BUILTIN_Result ? MSTD_RESULT : builtin == MS_BUILTIN_JsonValue ? MSTD_JSON_VALUE : MSTD_NONE;
  if (ms_check_decided_by_method(cx->program, ty, MS_PROPERTY_CLONABLE) &&
      ms_check_property(cx->program, ty, MS_PROPERTY_CLONABLE)) {
    const uint32_t clone = lower_named_method(cx, ty, MS_HOOK_CLONE);
    if (clone != MIR_NONE) {
      const MirFunc *cf = &cx->module->funcs.ptr[clone];
      if (cf->nparams == 1 && cf->params[0].mode != MM_MOVE && cf->ret == result) {
        cx->module->alts.ptr[id].clone_fn1 = clone + 1;
      }
    }
  }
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
    /* The modes of the instance: `write(value T)` takes nothing of an Int, as the Int method behind it says. */
    const MsTy instance = ms_ty_subst(&cx->program->types, fn, subst.vars, subst.args, subst.count);
    methods[i].name = mir_name(cx->module, ms_names_span(cx->program->names, op->name));
    methods[i].params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirTy, count + 1);
    methods[i].nparams = (uint32_t)count;
    for (size_t p = 0; p < count; p++) {
      const MsTyParam param = ms_ty_params(&cx->program->types, instance)[p];
      methods[i].params[p] =
          (param.flags & MS_PARAM_VAR) != 0 && p < 32 ? MIR_PTR : lower_type(cx, &subst, param.ty);
      if ((param.flags & MS_PARAM_MOVE) != 0 && p < 64) methods[i].owned |= UINT64_C(1) << p;
    }
    const MsMethod *declared = ms_check_operation_declaration(cx->program, ty, op);
    methods[i].consumes = declared != NULL && declared->consuming;
    const MsTy ret_ms = ms_ty_subst(&cx->program->types, ms_ty_result(&cx->program->types, fn), subst.vars, subst.args, subst.count);
    methods[i].ret = lower_type(cx, &subst, ms_ty_result(&cx->program->types, fn));
    const bool iface_ret = lower_is_iface_or_opt(cx->module, methods[i].ret);
    const bool decl_ref_ret =
        declared != NULL && declared->func.result != NULL && declared->func.result->is_ref &&
        (mir_needs_clone(cx->module, methods[i].ret) || (ret_ms != MS_TY_NONE && ms_check_holds_resource(cx->program, ret_ms)));
    methods[i].ret_borrowed = decl_ref_ret && !iface_ret;
    methods[i].ret_view = decl_ref_ret && iface_ret;
    const MsTypeRef *written = declared != NULL ? declared->func.result : NULL;
    if (!lower_ty_is_view(cx->module, methods[i].ret) && hir_written_place(cx->program, fn, written) != HIR_PLACE_NONE) {
      /* The operation returns the address of a part: like the function behind it, it takes every parameter it does
       * not consume by address. */
      methods[i].ret = MIR_PTR;
      methods[i].ret_borrowed = false;
      methods[i].ret_view = false;
      /* An interface value already holds the address of what is behind it. */
      const MsTyParam *iparams = ms_ty_params(&cx->program->types, instance);
      for (size_t p = 0; p < count; p++) {
        if ((iparams[p].flags & MS_PARAM_MOVE) == 0 && mir_ty_data(cx->module, methods[i].params[p])->kind != MK_IFACE) methods[i].params[p] = MIR_PTR;
      }
      continue;
    }
    if (hir_written_ok_is_ref(cx->program, written)) {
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

MirTy lower_meta_partial_type(Lower *cx, MsTy rec_ms) {
  const MsTyTable *table = &cx->program->types;
  if (rec_ms == MS_TY_NONE || ms_ty_kind(table, rec_ms) != MS_TY_TYPE || ms_ty_builtin(table, rec_ms) != MS_BUILTIN_NONE) {
    return MIR_NONE;
  }
  const MirTy rec_mty = lower_type(cx, NULL, rec_ms);
  if (rec_mty == MIR_NONE || mir_ty_data(cx->module, rec_mty)->kind != MK_TYPE) return MIR_NONE;
  MsStrBuild name_sb = ms_strbuild_new();
  ms_strbuild_append_text(&name_sb, "Partial[");
  ms_ty_show_canonical(&name_sb, cx->program->names, table, rec_ms);
  ms_strbuild_append_byte(&name_sb, ']');
  const MsName pname = mir_name(cx->module, ms_strbuild_span(&name_sb));
  ms_strbuild_free(&name_sb);
  for (size_t i = 0; i < cx->module->type_defs.len; i++) {
    if (cx->module->type_defs.ptr[i].name == pname) return mir_ty_type(cx->module, (uint32_t)i);
  }
  const uint32_t rid = mir_ty_data(cx->module, rec_mty)->id;
  const uint32_t nf = cx->module->type_defs.ptr[rid].nfields;
  const uint32_t pid = mir_add_type(cx->module, pname);
  MirField *fields = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirField, (size_t)nf + 1);
  for (uint32_t i = 0; i < nf; i++) {
    const MirField rf = cx->module->type_defs.ptr[rid].fields[i];
    fields[i] = (MirField){rf.name, mir_ty_opt(cx->module, rf.ty), 0, false};
  }
  cx->module->type_defs.ptr[pid].fields = fields;
  cx->module->type_defs.ptr[pid].nfields = nf;
  return mir_ty_type(cx->module, pid);
}

MirTy lower_meta_case_partial_type(Lower *cx, MsTy enum_ms, uint32_t case_idx) {
  const MsTyTable *table = &cx->program->types;
  if (enum_ms == MS_TY_NONE || ms_ty_kind(table, enum_ms) != MS_TY_ALTERNATIVE) return MIR_NONE;
  const MirTy emty = lower_type(cx, NULL, enum_ms);
  if (emty == MIR_NONE || mir_ty_data(cx->module, emty)->kind != MK_ALTERNATIVE) return MIR_NONE;
  const uint32_t aid = mir_ty_data(cx->module, emty)->id;
  if (case_idx >= cx->module->alts.ptr[aid].ncases) return MIR_NONE;
  MsStrBuild name_sb = ms_strbuild_new();
  ms_strbuild_append_text(&name_sb, "CasePartial[");
  ms_ty_show_canonical(&name_sb, cx->program->names, table, enum_ms);
  ms_strbuild_printf(&name_sb, "#%u]", case_idx);
  const MsName pname = mir_name(cx->module, ms_strbuild_span(&name_sb));
  ms_strbuild_free(&name_sb);
  for (size_t i = 0; i < cx->module->type_defs.len; i++) {
    if (cx->module->type_defs.ptr[i].name == pname) return mir_ty_type(cx->module, (uint32_t)i);
  }
  const uint32_t nf = cx->module->alts.ptr[aid].cases[case_idx].nfields;
  const uint32_t pid = mir_add_type(cx->module, pname);
  MirField *fields = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirField, (size_t)nf + 1);
  for (uint32_t i = 0; i < nf; i++) {
    const MirField cf = cx->module->alts.ptr[aid].cases[case_idx].fields[i];
    fields[i] = (MirField){cf.name, mir_ty_opt(cx->module, cf.ty), 0, false};
  }
  cx->module->type_defs.ptr[pid].fields = fields;
  cx->module->type_defs.ptr[pid].nfields = nf;
  return mir_ty_type(cx->module, pid);
}

static MirTy lower_by_kind(Lower *cx, MsTy ty) {
  const MsTyTable *table = &cx->program->types;
  const MsBuiltin builtin = ms_ty_builtin(table, ty);
  const MsTyKind kind = ms_ty_kind(table, ty);
  if (ms_builtin_is_meta_comptime(builtin)) return MIR_VOID;
  if (builtin == MS_BUILTIN_CasePayload) return MIR_PTR;
  if (builtin == MS_BUILTIN_Partial && ms_ty_arg_count(table, ty) == 1) {
    return lower_meta_partial_type(cx, ms_ty_args(table, ty)[0]);
  }
  if (builtin == MS_BUILTIN_CasePartial) return MIR_NONE;
  if (builtin == MS_BUILTIN_Nullable && kind == MS_TY_ALTERNATIVE) {
    const MirTy opt = mir_ty_opt(cx->module, lower_type(cx, NULL, ms_ty_args(table, ty)[0]));
    lower_source_list_push(&cx->sources, (LowerSource){opt, ty});
    return opt;
  }
  if (builtin == MS_BUILTIN_Ref) {
    const MsTy inner = ms_ty_args(table, ty)[0];
    if (ms_ty_is(table, inner, MS_BUILTIN_CasePayload)) return MIR_PTR;
    return mir_ty_ref(cx->module, lower_type(cx, NULL, inner));
  }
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
  const MsTy concrete = lower_apply_subst(cx, subst, ty);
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
  const MsTy concrete = lower_apply_subst(cx, subst, ty);
  const uint32_t *known = lower_ty_map_get(&cx->types, concrete);
  if (known != NULL) return *known;
  const MirTy result = lower_by_kind(cx, concrete);
  if (result != MIR_NONE) lower_ty_map_put(&cx->types, concrete, result);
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
  MirTy seq_elem = MIR_NONE;
  if (mir_ty_is_list(cx->module, ty, &seq_elem)) added = ensure(cx, seq_elem);
  if (data->is_opt) {
    added = ensure(cx, data->elem);
    data = mir_ty_data(cx->module, ty);
  }
  if (data->kind == MK_OBJ) {
    for (uint32_t at = 0; at < data->nargs; at++) added = ensure(cx, mir_ty_data(cx->module, ty)->args[at]) || added;
    if (mir_ty_data(cx->module, ty)->obj_class != MIR_OBJ_VALUE) return added;
  } else if (data->kind == MK_REF) {
    added = ensure(cx, data->elem); /* a stored borrow compares and hashes as the value behind it */
  } else if (data->kind != MK_TYPE && data->kind != MK_ALTERNATIVE) {
    return added;
  }
  if (has_glue(cx, ty)) return added;
  const uint32_t eq = lower_ptr_reserve(cx, "eq", 2, MIR_BOOL);
  const uint32_t hash = lower_ptr_reserve(cx, "hash", 1, MIR_INT);
  lower_glue_list_push(&cx->glues, (LowerGlue){ty, eq, hash, false});
  mir_add_desc_glue(cx->module, ty, eq, hash);
  return true;
}

static void synth_begin(Lower *cx, uint32_t slot, MirBuilder *b, MirValue *args, uint32_t nargs) {
  const MirFunc reserved = cx->module->funcs.ptr[slot];
  mir_b_init(b, cx->module, reserved.name, reserved.params, reserved.nparams, reserved.ret);
  b->func.display = reserved.display;
  b->func.ret_borrowed = reserved.ret_borrowed;
  mir_b_params(b, args, nargs);
}

static bool synth_finish(Lower *cx, MirBuilder *b, uint32_t slot, MirValue result, const char *err) {
  const bool ok = b->func.ret == MIR_VOID || result != MIR_NONE;
  if (ok) mir_b_ret(b, result);
  return lower_install_built(cx, slot, b, ok, MFK_NORMAL, ML_INTERNAL) || lower_fail(cx, "%s", err);
}

static MirValue combine_hash(Lower *cx, MirBuilder *b, MirValue seed, MirValue next);

static MirValue hash_value(Lower *cx, MirBuilder *b, MirValue value) {
  const MirTy ty = mir_b_ty(b, value);
  if (mir_ty_data(cx->module, ty)->kind == MK_ARRAY) return lower_array_hash(cx, b, value, ty, hash_value, combine_hash);
  return lower_slot_hash(cx, b, value, ty);
}

static MirValue combine_hash(Lower *cx, MirBuilder *b, MirValue seed, MirValue next) {
  return lower_b_rt2(cx, b, "msrt_hash_combine", seed, next, MIR_INT);
}

static MirValue hash_composite(Lower *cx, MirBuilder *b, MirValue value, MirTy ty) {
  const MirTyData *d = mir_ty_data(cx->module, ty);
  if (d->kind == MK_REF) return hash_value(cx, b, mir_b_load(b, value, d->elem));
  if (d->kind == MK_OBJ) return lower_b_rt1(cx, b, "msstd_bigint_hash", value, MIR_INT);
  if (d->is_opt) {
    LowerPick pick = lower_pick_begin(b, mir_b_opt_is_some(b, value), MIR_INT, MM_BORROW);
    lower_pick_else(b, &pick,
                    combine_hash(cx, b, mir_b_iconst(b, 1), hash_value(cx, b, mir_b_opt_get(b, value, d->elem))));
    return lower_pick_end(b, &pick, mir_b_iconst(b, 0));
  }
  if (d->kind != MK_ALTERNATIVE) {
    const MirTypeDef def = cx->module->type_defs.ptr[d->id];
    MirValue h = mir_b_iconst(b, 0);
    for (uint32_t f = 0; f < def.nfields; f++) {
      h = combine_hash(cx, b, h, hash_value(cx, b, mir_b_type_get(b, value, d->id, f, def.fields[f].ty)));
    }
    return h;
  }
  const MirAltDef alt = cx->module->alts.ptr[d->id];
  const MirValue tag = mir_b_alt_tag(b, value), start = hash_value(cx, b, tag);
  const MirBlock join = mir_b_new_block(b);
  const MirValue result = mir_b_add_block_param(b, join, MIR_INT, MM_BORROW);
  for (uint32_t k = 0; k < alt.ncases; k++) {
    const MirBlock here = mir_b_new_block(b), next = mir_b_new_block(b);
    mir_b_cond_enter(b, mir_b_icmp(b, MCC_EQ, tag, mir_b_iconst(b, k)), here, next);
    MirValue h = start;
    for (uint32_t at = 0; at < alt.cases[k].nfields; at++) {
      const MirTy fty = alt.cases[k].fields[at].ty;
      if (fty != MIR_VOID) h = combine_hash(cx, b, h, hash_value(cx, b, mir_b_alt_get(b, value, d->id, k, at, fty)));
    }
    mir_b_br(b, join, &h, 1);
    mir_b_switch_to(b, next);
  }
  mir_b_br(b, join, &start, 1);
  mir_b_enter(b, join);
  return result;
}

static MirValue eq_value(Lower *cx, MirBuilder *b, MirValue l, MirValue r) {
  const MirTy ty = mir_b_ty(b, l);
  return mir_ty_data(cx->module, ty)->kind == MK_ARRAY ? lower_array_eq(cx, b, l, r, ty) : lower_slot_eq(cx, b, l, r, ty);
}

static MirValue eq_composite(Lower *cx, MirBuilder *b, MirValue l, MirValue r, MirTy ty) {
  const MirTyData *d = mir_ty_data(cx->module, ty);
  if (d->kind == MK_REF) return eq_value(cx, b, mir_b_load(b, l, d->elem), mir_b_load(b, r, d->elem));
  if (d->kind == MK_OBJ) return lower_b_rt2(cx, b, "msstd_bigint_equal", l, r, MIR_BOOL);
  if (d->is_opt) {
    const MirValue ls = mir_b_opt_is_some(b, l);
    const LowerPick same = lower_pick_begin(b, mir_b_icmp(b, MCC_NE, ls, mir_b_opt_is_some(b, r)), MIR_BOOL, MM_BORROW);
    lower_pick_else(b, &same, mir_b_bconst(b, false));
    const LowerPick pres = lower_pick_begin(b, ls, MIR_BOOL, MM_BORROW);
    lower_pick_else(b, &pres, eq_value(cx, b, mir_b_opt_get(b, l, d->elem), mir_b_opt_get(b, r, d->elem)));
    return lower_pick_end(b, &same, lower_pick_end(b, &pres, mir_b_bconst(b, true)));
  }
  if (d->kind != MK_ALTERNATIVE) {
    const MirTypeDef def = cx->module->type_defs.ptr[d->id];
    MirValue all = mir_b_bconst(b, true);
    for (uint32_t f = 0; f < def.nfields; f++) {
      const MirValue feq = eq_value(cx, b, mir_b_type_get(b, l, d->id, f, def.fields[f].ty),
                                    mir_b_type_get(b, r, d->id, f, def.fields[f].ty));
      all = mir_b_emit2(b, MOP_And, all, feq, mir_imm_none(), MIR_BOOL);
    }
    return all;
  }
  const MirAltDef alt = cx->module->alts.ptr[d->id];
  const MirValue ltag = mir_b_alt_tag(b, l);
  const LowerPick same = lower_pick_begin(b, mir_b_icmp(b, MCC_NE, ltag, mir_b_alt_tag(b, r)), MIR_BOOL, MM_BORROW);
  lower_pick_else(b, &same, mir_b_bconst(b, false));
  for (uint32_t k = 0; k < alt.ncases; k++) {
    const MirBlock here = mir_b_new_block(b), next = mir_b_new_block(b);
    mir_b_cond_enter(b, mir_b_icmp(b, MCC_EQ, ltag, mir_b_iconst(b, k)), here, next);
    MirValue all = mir_b_bconst(b, true);
    for (uint32_t at = 0; at < alt.cases[k].nfields; at++) {
      const MirTy fty = alt.cases[k].fields[at].ty;
      if (fty == MIR_VOID) continue;
      const MirValue feq = eq_value(cx, b, mir_b_alt_get(b, l, d->id, k, at, fty),
                                    mir_b_alt_get(b, r, d->id, k, at, fty));
      all = mir_b_emit2(b, MOP_And, all, feq, mir_imm_none(), MIR_BOOL);
    }
    mir_b_br(b, same.join, &all, 1);
    mir_b_switch_to(b, next);
  }
  return lower_pick_end(b, &same, mir_b_bconst(b, true));
}

bool lower_glue_bodies(Lower *cx, bool *progressed) {
  static const char *const ERR = "a comparison or hash function could not be built";
  for (size_t fi = 0; fi < cx->module->funcs.len; fi++) {
    /* ensure() adds functions, which can move the function and block arrays: read them again after every call. */
    for (size_t bi = 0; bi < cx->module->funcs.ptr[fi].blocks.len; bi++) {
      for (size_t ii = 0; ii < cx->module->funcs.ptr[fi].blocks.ptr[bi].insts.len; ii++) {
        const MirInst inst = cx->module->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        if (inst.op == MOP_StaticAddr && inst.imm.tag == MI_TY && ensure(cx, inst.imm.a)) *progressed = true;
      }
    }
  }
  for (size_t i = 0; i < cx->glues.len; i++) {
    if (cx->glues.ptr[i].lowered) continue;
    *progressed = true;
    const LowerGlue glue = cx->glues.ptr[i];
    const MsTy checked = lower_source_type(cx, glue.ty);
    MirValue args[2];
    MirBuilder eq;
    synth_begin(cx, glue.eq, &eq, args, 2);
    const uint32_t own_eq = checked == MS_TY_NONE ? MIR_NONE : lower_own_method(cx, checked, MS_PROPERTY_EQUAL);
    const MirValue l = mir_b_load(&eq, args[0], glue.ty), r = mir_b_load(&eq, args[1], glue.ty);
    const MirValue same = own_eq != MIR_NONE ? mir_b_call2(&eq, own_eq, l, r) : eq_composite(cx, &eq, l, r, glue.ty);
    if (!synth_finish(cx, &eq, glue.eq, same, ERR)) {
      return lower_user_fail(cx, "  while building the comparison of a type used through its descriptor");
    }
    MirBuilder hash;
    synth_begin(cx, glue.hash, &hash, args, 1);
    const uint32_t own_hash = checked == MS_TY_NONE ? MIR_NONE : lower_own_method(cx, checked, MS_PROPERTY_HASHABLE);
    const MirValue v = mir_b_load(&hash, args[0], glue.ty);
    const MirValue h = own_hash != MIR_NONE ? mir_b_call1(&hash, own_hash, v) : hash_composite(cx, &hash, v, glue.ty);
    cx->glues.ptr[i].lowered = true;
    if (!synth_finish(cx, &hash, glue.hash, h, ERR)) {
      return lower_user_fail(cx, "  while building the comparison of a type used through its descriptor");
    }
  }
  return true;
}

bool lower_default_bodies(Lower *cx, bool *progressed) {
  for (size_t i = 0; i < cx->defaults.len; i++) {
    if (cx->defaults.ptr[i].lowered) continue;
    *progressed = true;
    const LowerDefault item = cx->defaults.ptr[i];
    if (!lower_hir_default_body(cx, &item)) {
      return lower_user_fail(cx, "  while lowering a field default at %u:%u", item.expr->pos.line,
                             item.expr->pos.column);
    }
    cx->defaults.ptr[i].lowered = true;
  }
  return true;
}

/* ---- shape hooks for `to_string` and `to_json` ---- */

static uint32_t text_hook(Lower *cx, MirTy ty, uint32_t method) {
  const uint32_t slot = lower_ptr_reserve(cx, "shape.text", 2, MIR_VOID);
  MirValue args[2];
  MirBuilder b;
  synth_begin(cx, slot, &b, args, 2);
  mir_b_put(&b, args[1], mir_b_call1(&b, method, mir_b_load(&b, args[0], ty)));
  return synth_finish(cx, &b, slot, MIR_NONE, "a shape hook could not be built") ? slot : MIR_NONE;
}

static uint32_t json_hook(Lower *cx, MirTy ty, MirTy tree_ty, uint32_t method) {
  const uint32_t slot = lower_ptr_reserve(cx, "shape.json", 2, MIR_UINT8);
  MirValue args[2];
  MirBuilder b;
  synth_begin(cx, slot, &b, args, 2);
  const MirValue tree = mir_b_call1(&b, method, mir_b_load(&b, args[0], ty));
  const MirValue holder = mir_b_slot_with(&b, tree_ty, tree, true);
  const MirValue status = lower_b_rt3(cx, &b, "msstd_json_w_value", args[1],
                                      mir_b_emit0(&b, MOP_StaticAddr, (MirImm){.tag = MI_TY, .a = tree_ty, .b = 1}, MIR_PTR), holder, MIR_UINT8);
  mir_b_drop(&b, mir_b_take(&b, holder, tree_ty));
  return synth_finish(cx, &b, slot, status, "a shape hook could not be built") ? slot : MIR_NONE;
}

static uint32_t own_hook_method(Lower *cx, MirTy ty, MsHook hook, MirTy *json_tree) {
  const MsTy checked = lower_source_type(cx, ty);
  const uint32_t method = checked == MS_TY_NONE ? MIR_NONE : lower_named_method(cx, checked, hook);
  if (method == MIR_NONE) return MIR_NONE;
  const MirFunc *func = &cx->module->funcs.ptr[method];
  if (func->nparams != 1 || func->params[0].mode == MM_MOVE) return MIR_NONE;
  if (json_tree == NULL) return func->ret == MIR_STR ? method : MIR_NONE;
  const MirTyData *rd = mir_ty_data(cx->module, func->ret);
  if (rd->kind != MK_ALTERNATIVE || cx->module->alts.ptr[rd->id].std != MSTD_JSON_VALUE) return MIR_NONE;
  *json_tree = func->ret;
  return method;
}

static bool build_shape_hooks(Lower *cx, MirTy ty, uint32_t *text_slot, uint32_t *json_slot) {
  MirTy tree = MIR_NONE;
  const uint32_t text = own_hook_method(cx, ty, MS_HOOK_TO_STRING, NULL);
  const uint32_t json = own_hook_method(cx, ty, MS_HOOK_TO_JSON, &tree);
  const uint32_t json_fn = json != MIR_NONE ? json_hook(cx, ty, tree, json) : MIR_NONE;
  if (text == MIR_NONE && json_fn == MIR_NONE) return false;
  const uint32_t text_fn = text != MIR_NONE ? text_hook(cx, ty, text) : MIR_NONE;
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
  MirTy seq_elem = MIR_NONE;
  if (mir_ty_is_list(cx->module, ty, &seq_elem)) {
    walk_hooks(cx, seq_elem);
    return;
  }
  if (data->is_opt) {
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
  if ((data->kind != MK_TYPE && data->kind != MK_ALTERNATIVE) || visited_hook(cx, ty)) return;
  const uint32_t id = data->id;
  uint32_t text_slot = 0, json_slot = 0;
  (void)build_shape_hooks(cx, ty, &text_slot, &json_slot);
  if (data->kind == MK_TYPE) {
    cx->module->type_defs.ptr[id].text_fn1 = text_slot;
    cx->module->type_defs.ptr[id].json_fn1 = json_slot;
    const MirTypeDef def = cx->module->type_defs.ptr[id];
    walk_hook_fields(cx, def.fields, def.nfields);
    if (def.shared_elem1 != 0) walk_hooks(cx, def.shared_elem1 - 1);
    return;
  }
  cx->module->alts.ptr[id].text_fn1 = text_slot;
  cx->module->alts.ptr[id].json_fn1 = json_slot;
  if (mir_json_tree_shape(cx->module, ty)) {
    const uint32_t tree_fn = mir_json_tree_ctor(cx->module, ty);
    cx->module->alts.ptr[id].tree_fn1 = tree_fn != MIR_NONE ? tree_fn + 1 : 0;
  }
  const MirAltDef alt = cx->module->alts.ptr[id];
  for (uint32_t k = 0; k < alt.ncases; k++) {
    walk_hook_fields(cx, alt.cases[k].fields, alt.cases[k].nfields);
  }
}

MirValue lower_shape(Lower *cx, MirBuilder *b, MirTy ty) {
  walk_hooks(cx, ty);
  return mir_b_emit0(b, MOP_StaticAddr, (MirImm){.tag = MI_TY, .a = ty, .b = 1}, MIR_PTR);
}

/* ---- interface vtables, thunks, and conversions ---- */

const MsMethodEntry *lower_resolve_operation(Lower *cx, MsTy receiver, MsName name) {
  MsMethodMatchList matches = {0};
  ms_check_find_method(cx->program, receiver, name, &matches);
  const MsMethodEntry *found = matches.len > 0 ? matches.ptr[0].entry : NULL;
  ms_method_match_list_free(&matches);
  return found;
}

uint32_t lower_method_function(Lower *cx, const MsMethodEntry *entry, MsTy receiver, const MsTy *args, uint32_t nargs,
                               MsTy instantiated, const MsTy *targs, uint32_t ntargs, bool place) {
  MsTy bound[16] = {0};
  const size_t count = entry->variables.len;
  if (count > 16 || !ms_check_unify(&cx->program->types, entry->receiver, receiver, entry->variables.ptr, count, bound))
    return (void)lower_fail(cx, "an interface method does not fit its receiver type"), MIR_NONE;
  if (entry->default_iface != 0 && entry->shared > 1) {
    (void)ms_check_infer_default_args(cx->program, entry, receiver, bound);
  }
  const size_t nparams = ms_ty_param_count(&cx->program->types, entry->ty);
  const MsTyParam *params = ms_ty_params(&cx->program->types, entry->ty);
  for (uint32_t at = 0; at < nargs && at < nparams; at++)
    (void)ms_check_unify(&cx->program->types, params[at].ty, args[at], entry->variables.ptr, count, bound);
  if (instantiated != MS_TY_NONE)
    (void)ms_check_unify(&cx->program->types, entry->ty, instantiated, entry->variables.ptr, count, bound);
  if (ntargs > 0 && ntargs <= count) {
    const size_t base = count - ntargs;
    for (uint32_t k = 0; k < ntargs; k++) {
      if (bound[base + k] == MS_TY_NONE && targs[k] != MS_TY_NONE) bound[base + k] = targs[k];
    }
  }
  LowerTarget target = lower_method_target(entry);
  target.place = place && lower_target_place(cx, &target) != HIR_PLACE_NONE;
  return lower_instance(cx, &target, bound, (uint32_t)count, NULL);
}

uint32_t lower_operation_method(Lower *cx, MsTy receiver, MsName name, const MsTy *args, uint32_t nargs,
                                MsTy instantiated, bool place) {
  const MsMethodEntry *entry = lower_resolve_operation(cx, receiver, name);
  return entry != NULL && ms_func_has_body(&entry->source->func)
             ? lower_method_function(cx, entry, receiver, args, nargs, instantiated, NULL, 0, place)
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

