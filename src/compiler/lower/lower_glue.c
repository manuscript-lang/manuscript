/* compiler/lower/lower_glue.c: equality, hash, and shape-hook functions of a type's descriptor and shape. */
#include "compiler/lower/lower_fn.h"
#include "compiler/lower/lower.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_json_tree.h"

static bool has_glue(const Lower *cx, MirTy ty) {
  for (size_t index = 0; index < cx->glues.len; index++) {
    if (cx->glues.ptr[index].ty == ty) {
      return true;
    }
  }
  return false;
}

/* Gives `ty` its glue if it is a record or an alternative, and does the same for the types a descriptor of `ty`
 * reaches (elements, keys, values). True when something was added. */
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

static bool synth_finish(Lower *cx, LowerFn *fn, uint32_t slot, MirValue result, const char *err) {
  fn_scope_unwind(fn, 0);
  mir_b_ret(&fn->b, result);
  const bool result_ok = fn->ret == MIR_VOID || result != MIR_NONE;
  (void)cx;
  return lower_fn_finish(fn, slot, result_ok, MFK_NORMAL, ML_INTERNAL, err);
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
    const MirValue item = mir_b_type_get(&fn->b, value, id, field, def->fields[field].ty);
    hash = combine(fn, hash, hash_value(fn, item));
  }
  return hash;
}

/* Whether it holds a value, then that value. */
static MirValue hash_opt(LowerFn *fn, MirValue value, MirTy ty) {
  const MirTy payload = mir_ty_data(fn->cx->module, ty)->elem;
  const MirValue some = mir_b_opt_is_some(&fn->b, value);
  const MirBlock join = mir_b_new_block(&fn->b);
  const MirValue result = mir_b_add_block_param(&fn->b, join, MIR_INT, MM_BORROW);
  const MirBlock present = mir_b_new_block(&fn->b);
  const MirBlock absent = mir_b_new_block(&fn->b);
  mir_b_cond_enter(&fn->b, some, present, absent);
  const MirValue item = mir_b_opt_get(&fn->b, value, payload);
  const MirValue full = combine(fn, mir_b_iconst(&fn->b, 1), hash_value(fn, item));
  mir_b_br(&fn->b, join, &full, 1);
  mir_b_switch_to(&fn->b, absent);
  const MirValue none = mir_b_iconst(&fn->b, 0);
  mir_b_br(&fn->b, join, &none, 1);
  mir_b_enter(&fn->b, join);
  return result;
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
      const MirValue item = mir_b_alt_get(&fn->b, value, id, kase, at, field_ty);
      hash = combine(fn, hash, hash_value(fn, item));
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
  if (!synth_finish(cx, &eq, glue.eq, same, err)) {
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
  return synth_finish(cx, &hash, glue.hash, result, err);
}

bool lower_glue_bodies(Lower *cx, bool *progressed) {
  /* Every descriptor the program makes: its record and alternative types need glue before the data is built. */
  for (size_t fi = 0; fi < cx->module->funcs.len; fi++) {
    /* Adding glue appends functions: only the block lists, which stay where they are, are held across it. */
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

/* A record that declares the operator's operation (`Duration.add`) or its own `compare` is calculated or ordered by
 * it: returns whether `op` was lowered that way, with the answer in `answer`. */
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
  const MirValue self = mir_b_load(&fn.b, args[0], ty);
  const MirValue text = mir_b_call1(&fn.b, method, self);
  mir_b_put(&fn.b, args[1], text);
  return synth_finish(cx, &fn, slot, MIR_NONE, "a shape hook could not be built") ? slot : MIR_NONE;
}

/* `fn(slot, writer) -> u8`: the `JsonValue` returned by `to_json`, written through its shape; 0 on success. */
static uint32_t json_hook(Lower *cx, MirTy ty, MirTy tree_ty, uint32_t method) {
  const uint32_t slot = lower_ptr_reserve(cx, "shape.json", 2, MIR_UINT8);
  const MirFunc reserved = cx->module->funcs.ptr[slot];
  LowerFn fn = fn_begin_reserved(cx, &reserved);
  MirValue args[2];
  mir_b_params(&fn.b, args, 2);
  const MirValue self = mir_b_load(&fn.b, args[0], ty);
  const MirValue tree = mir_b_call1(&fn.b, method, self);
  const MirValue holder = mir_b_slot_with(&fn.b, tree_ty, tree, true);
  const MirValue table = mir_b_emit0(&fn.b, MOP_Shape, mir_imm_ty(tree_ty), MIR_PTR);
  const MirValue status = fn_rt_cstr3(&fn, "msstd_json_w_value", args[1], table, holder, MIR_UINT8);
  const MirValue back = mir_b_take(&fn.b, holder, tree_ty);
  mir_b_drop(&fn.b, back);
  return synth_finish(cx, &fn, slot, status, "a shape hook could not be built") ? slot : MIR_NONE;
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
  if (mir_ty_data(cx->module, ty)->obj_class != MIR_OBJ_HANDLE || visited_hook(cx, ty)) {
    return;
  }
  MirTy tree = MIR_NONE;
  const uint32_t text = own_hook_method(cx, ty, MS_HOOK_TO_STRING, MIR_STR, NULL);
  const uint32_t json = own_hook_method(cx, ty, MS_HOOK_TO_JSON, MIR_NONE, &tree);
  if (text == MIR_NONE && json == MIR_NONE) {
    return;
  }
  const uint32_t text_fn = text != MIR_NONE ? text_hook(cx, ty, text) : MIR_NONE;
  const uint32_t json_fn = json != MIR_NONE ? json_hook(cx, ty, tree, json) : MIR_NONE;
  mir_obj_hook_list_push(&cx->module->obj_hooks,
                         (MirObjHook){ty, text_fn != MIR_NONE ? text_fn + 1 : 0, json_fn != MIR_NONE ? json_fn + 1 : 0});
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
  MirTy tree = MIR_NONE;
  const uint32_t text = own_hook_method(cx, ty, MS_HOOK_TO_STRING, MIR_STR, NULL);
  const uint32_t json = own_hook_method(cx, ty, MS_HOOK_TO_JSON, MIR_NONE, &tree);
  const uint32_t text_fn = text != MIR_NONE ? text_hook(cx, ty, text) : MIR_NONE;
  const uint32_t json_fn = json != MIR_NONE ? json_hook(cx, ty, tree, json) : MIR_NONE;
  const uint32_t text_slot = text_fn != MIR_NONE ? text_fn + 1 : 0;
  const uint32_t json_slot = json_fn != MIR_NONE ? json_fn + 1 : 0;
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
