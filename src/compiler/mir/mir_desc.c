/* compiler/mir/mir_desc.c: the plan of a type's descriptor and aggregate equality/hash thunks. */
#include "compiler/mir/mir_desc.h"

#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_builder.h"

static MsSpan runtime_descriptor(MirTyKind kind) {
  switch (kind) {
  case MK_INT: return ms_span_of_text("msrt_desc_int");
  case MK_FLOAT: return ms_span_of_text("msrt_desc_float");
  case MK_FLOAT32: return ms_span_of_text("msrt_desc_float32");
  case MK_BOOL: return ms_span_of_text("msrt_desc_bool");
  case MK_STR: return ms_span_of_text("msrt_desc_string");
  case MK_BYTES: return ms_span_of_text("msrt_desc_bytes");
  default: return (MsSpan){0};
  }
}

static MirTy arg_or_none(const MirTyData *data, uint32_t index) {
  return index < data->nargs ? data->args[index] : MIR_NONE;
}

/* Fills the kind and inner types of a type that has no descriptor of the runtime's. */
static void plan_shape(const MirModule *module, MirLayouts *layouts, MirTy ty, MirDescPlan *plan) {
  const MirTyData *data = mir_ty_data(module, ty);
  const bool collection = data->kind == MK_OBJ && data->obj_class == MIR_OBJ_COLLECTION;
  if (data->kind == MK_LIST) {
    plan->kind = MIR_DESC_LIST;
    plan->inner[0] = data->elem;
  } else if (collection && data->nargs > 1) {
    plan->kind = MIR_DESC_MAP;
    plan->inner[0] = arg_or_none(data, 0);
    plan->inner[1] = arg_or_none(data, 1);
  } else if (collection) {
    plan->kind = MIR_DESC_SET;
    plan->inner[0] = arg_or_none(data, 0);
  } else if (data->kind == MK_OBJ || data->kind == MK_FN ||
             (data->kind == MK_OPT && mir_opt_is_nullable(layouts, data->elem))) {
    plan->kind = MIR_DESC_SHARED; /* an object, a closure or a nullable optional is one shared word */
  } else if (!mir_needs_drop(module, ty)) {
    plan->kind = MIR_DESC_POD;
  } else {
    plan->kind = MIR_DESC_CUSTOM;
    plan->slot_glue = ty;
  }
}

/* The equality and hash glue of the key's own scope, else of the unscoped type. */
static void plan_eq_hash(const MirModule *module, MirTy key, MirDescPlan *plan) {
  const MirTy wanted[2] = {key, mir_ty_unscoped(key)};
  for (uint32_t pass = 0; pass < 2 && !plan->has_eq_hash; pass++) {
    for (size_t index = 0; index < module->desc_glue.len; index++) {
      const MirDescGlue *glue = &module->desc_glue.ptr[index];
      if (glue->ty == wanted[pass]) {
        plan->has_eq_hash = true;
        plan->eq = glue->eq;
        plan->hash = glue->hash;
        break;
      }
    }
  }
}

MirDescPlan mir_desc_plan(const MirModule *module, MirLayouts *layouts, MirTy key) {
  const uint32_t scope = mir_ty_scope(key);
  const MirTy ty = mir_ty_unscoped(key);
  MirDescPlan plan = {.inner = {MIR_NONE, MIR_NONE}, .slot_glue = MIR_NONE};
  plan.runtime = runtime_descriptor((MirTyKind)mir_ty_data(module, ty)->kind);
  if (plan.runtime.len != 0) {
    return plan;
  }
  const MirMemLayout mem = mir_type_mem(layouts, ty);
  plan.size = mem.size;
  plan.align = mem.align;
  plan.kind = MIR_DESC_POD;
  if (scope == MIR_FORGOTTEN_SCOPE) {
    return plan; /* plain bits whatever it holds */
  }
  plan_shape(module, layouts, ty, &plan);
  plan_eq_hash(module, key, &plan);
  for (uint32_t index = 0; index < 2; index++) {
    if (plan.inner[index] != MIR_NONE) {
      plan.inner[index] = mir_ty_unscoped(plan.inner[index]) | scope << MIR_SCOPE_SHIFT;
    }
  }
  return plan;
}

/* ---- equality and hash glue for aggregate descriptors ---- */

typedef struct GlueCx {
  MirModule *module;
  MirLayouts layouts;
  MirTyList seen;
  uint32_t equals_extern, hash_extern;
} GlueCx;

static bool contains_ty(const MirTyList *list, MirTy ty) {
  for (size_t index = 0; index < list->len; index++) {
    if (list->ptr[index] == ty) {
      return true;
    }
  }
  return false;
}

static uint32_t declare_desc_fn(GlueCx *cx, const char *name, uint32_t nparams, MirTy ret) {
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, nparams);
  for (uint32_t index = 0; index < nparams; index++) {
    params[index] = (MirParam){MIR_PTR, MM_BORROW};
  }
  const MirExtern external = {.name = mir_name(cx->module, ms_span_of_text(name)), .params = params,
                              .nparams = nparams, .ret = ret, .leaf = true, .pure = true, .reads = true};
  return mir_extern_intern(cx->module, &external);
}

/* `fn(a, b) -> bool` or `fn(a) -> int` over the shape of `ty`. */
static uint32_t make_desc_fn(GlueCx *cx, MirTy ty, bool equality) {
  MirParam params[2] = {{MIR_PTR, MM_BORROW}, {MIR_PTR, MM_BORROW}};
  MirBuilder b;
  mir_b_init(&b, cx->module, mir_name(cx->module, ms_span_of_text(equality ? "desc.eq" : "desc.hash")), params,
             equality ? 2 : 1, equality ? MIR_BOOL : MIR_INT);
  MirValue args[2];
  mir_b_params(&b, args, equality ? 2 : 1);
  const MirValue table = mir_b_emit0(&b, MOP_Shape, mir_imm_ty(ty), MIR_PTR);
  const MirValue call_args[3] = {table, args[0], equality ? args[1] : MIR_NONE};
  mir_b_ret(&b, mir_b_call_rt(&b, equality ? cx->equals_extern : cx->hash_extern, call_args, equality ? 3 : 2));
  MirFunc built;
  if (!mir_b_into_func(&b, &built)) {
    return MIR_NONE;
  }
  built.linkage = ML_INTERNAL;
  return mir_add_func(cx->module, &built);
}

/* Whether the descriptor of `ty` is the opaque kind: it needs functions to compare and hash. */
static bool is_custom_desc(GlueCx *cx, MirTy ty) {
  const MirTyData *data = mir_ty_data(cx->module, ty);
  if (data->kind == MK_LIST || data->kind == MK_OBJ || data->kind == MK_FN ||
      (data->kind == MK_OPT && mir_opt_is_nullable(&cx->layouts, data->elem))) {
    return false;
  }
  return mir_needs_drop(cx->module, ty);
}

static bool has_desc_glue(const GlueCx *cx, MirTy ty) {
  for (size_t index = 0; index < cx->module->desc_glue.len; index++) {
    if (cx->module->desc_glue.ptr[index].ty == ty) {
      return true;
    }
  }
  return false;
}

static void visit_desc_type(GlueCx *cx, MirTy key) {
  const MirTy ty = mir_ty_unscoped(key);
  if (ty == MIR_NONE || contains_ty(&cx->seen, ty)) {
    return;
  }
  mir_tylist_push(&cx->seen, ty);
  const MirTyData *data = mir_ty_data(cx->module, ty);
  if (data->kind == MK_LIST) {
    visit_desc_type(cx, data->elem);
  } else if (data->kind == MK_OBJ && data->obj_class == MIR_OBJ_COLLECTION) {
    for (uint32_t index = 0; index < data->nargs && index < 2; index++) {
      visit_desc_type(cx, data->args[index]);
    }
  } else if ((is_custom_desc(cx, ty) || (data->kind == MK_OBJ && data->obj_class == MIR_OBJ_VALUE)) &&
             !has_desc_glue(cx, ty)) {
    /* A BigInt is one shared word that compares by value: its shape's equality and hash read the number. */
    const uint32_t eq = make_desc_fn(cx, ty, true);
    const uint32_t hash = make_desc_fn(cx, ty, false);
    if (eq != MIR_NONE && hash != MIR_NONE) {
      mir_add_desc_glue(cx->module, ty, eq, hash);
    }
  }
}

void mir_desc_glue(MirModule *module) {
  GlueCx cx = {.module = module};
  mir_layouts_init(&cx.layouts, module);
  cx.equals_extern = declare_desc_fn(&cx, "msstd_value_equals", 3, MIR_BOOL);
  cx.hash_extern = declare_desc_fn(&cx, "msstd_value_hash", 2, MIR_INT);
  const size_t count = module->funcs.len; /* the functions made here have no typedesc */
  for (size_t f = 0; f < count; f++) {
    const MirBlockList blocks = module->funcs.ptr[f].blocks;
    for (uint32_t b = 0; b < blocks.len; b++) {
      const MirBlockData *block = &blocks.ptr[b];
      for (uint32_t i = 0; i < block->insts.len; i++) {
        const MirInst *inst = &block->insts.ptr[i];
        if (inst->op == MOP_TypeDesc && inst->imm.tag == MI_TY) {
          visit_desc_type(&cx, inst->imm.a);
        }
      }
    }
  }
  mir_tylist_free(&cx.seen);
  mir_layouts_free(&cx.layouts);
}
