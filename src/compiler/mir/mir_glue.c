/* compiler/mir/mir_glue.c: the glue pass, demand analysis, type queries, and table/helper utilities. */
#include "compiler/mir/mir_glue_internal.h"

#include "base/strbuild.h"
#include "compiler/mir/mir_data_internal.h"
#include "compiler/mir/mir_desc.h"
#include "compiler/mir/mir_expand.h"

/* ---- the table of what was made ---- */

void mir_glue_free(MirGlue *glue) {
  mir_glue_entry_list_free(&glue->entries);
  mir_idlist_free(&glue->bodies);
}

uint32_t mir_glue_find(const MirGlue *glue, MirGlueKind kind, MirTy ty, uint32_t a, uint32_t b) {
  for (size_t index = 0; index < glue->entries.len; index++) {
    const MirGlueEntry *entry = &glue->entries.ptr[index];
    if (entry->kind == kind && entry->ty == ty && entry->a == a && entry->b == b) {
      return entry->func;
    }
  }
  return MIR_NONE;
}

void mirgl_record(MirGlue *glue, MirGlueKind kind, MirTy ty, uint32_t a, uint32_t b, uint32_t func) {
  mir_glue_entry_list_push(&glue->entries,
                           (MirGlueEntry){.kind = (uint8_t)kind, .a = a, .b = b, .ty = ty, .func = func});
}

uint32_t mirgl_count(const MirGlue *glue, MirGlueKind kind) {
  uint32_t count = 0;
  for (size_t index = 0; index < glue->entries.len; index++) {
    count += glue->entries.ptr[index].kind == kind;
  }
  return count;
}

/* ---- emit helpers ---- */

MirValue mirgl_ptr_at(MirBuilder *b, MirValue base, int64_t offset) {
  if (offset == 0) {
    return base;
  }
  return mir_b_emit2(b, MOP_PtrAdd, base, mir_b_iconst(b, offset), mir_imm_none(), MIR_PTR);
}

uint32_t mirgl_finish(MirBuilder *b) {
  b->func.glue = true;
  uint32_t id = MIR_NONE;
  return mir_b_finish(b, &id) ? id : MIR_NONE;
}

MsName mirgl_name(MirModule *module, size_t n, const char *suffix) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "ms.glue.mir.%zu.%s", n, suffix);
  const MsName name = mir_name(module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return name;
}

uint32_t mirgl_extern(MirModule *module, const char *name, const MirTy *params, uint32_t nparams, MirTy ret,
                      bool fresh) {
  const uint32_t id = mir_extern_get(module, ms_span_of_text(name), params, nparams, ret, false, MR_NONE);
  if (fresh) {
    module->externs.ptr[id].fresh = true;
  }
  return id;
}

/* ---- type queries ---- */

bool mirgl_is_opt(const MirModule *module, MirTy ty, MirTy *inner) {
  const MirTyData *data = mir_ty_data(module, ty);
  if (data->kind != MK_OPT) {
    return false;
  }
  *inner = data->elem;
  return true;
}

MirTy mirgl_elem(const MirModule *module, MirTy ty, bool seq) {
  const MirTyData *data = mir_ty_data(module, ty);
  if (data->kind == MK_LIST) {
    return data->elem;
  }
  return seq && data->kind == MK_BYTES ? MIR_UINT8 : MIR_NONE;
}

static void children_of(const MirModule *module, MirTy ty, MirTyList *out) {
  const MirTyData *data = mir_ty_data(module, ty);
  switch ((MirTyKind)data->kind) {
  case MK_OPT:
  case MK_LIST:
    mir_tylist_push(out, data->elem);
    return;
  case MK_OBJ:
    for (uint32_t index = 0; index < data->nargs && mir_ty_is_map_or_set(module, ty); index++) {
      mir_tylist_push(out, data->args[index]);
    }
    return;
  case MK_TYPE: {
    const MirTypeDef *def = &module->type_defs.ptr[data->id];
    for (uint32_t index = 0; index < def->nfields; index++) {
      mir_tylist_push(out, def->fields[index].ty);
    }
    return;
  }
  case MK_ALT: {
    const MirAltDef *def = &module->alts.ptr[data->id];
    for (uint32_t index = 0; index < def->ncases; index++) {
      if (mir_owns(def->borrowed, index)) {
        continue;
      }
      for (uint32_t field = 0; field < def->cases[index].nfields; field++) {
        mir_tylist_push(out, def->cases[index].fields[field].ty);
      }
    }
    return;
  }
  default:
    return;
  }
}

bool mirgl_recurses(const MirModule *module, MirTy ty) {
  MsArena scratch = ms_arena_new();
  MirTyList todo = {0};
  MirBits seen = mir_bits_new(&scratch, (uint32_t)module->types.kinds.len);
  children_of(module, ty, &todo);
  bool found = false;
  while (todo.len > 0 && !found) {
    const MirTy next = todo.ptr[--todo.len];
    found = next == ty;
    if (!found && !mir_bits_test(&seen, mir_ty_unscoped(next))) {
      mir_bits_set(&seen, mir_ty_unscoped(next));
      children_of(module, next, &todo);
    }
  }
  mir_tylist_free(&todo);
  ms_arena_free(&scratch);
  return found;
}

static bool eligible(const MirModule *module, MirLayouts *layouts, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  bool kind = false;
  switch ((MirTyKind)data->kind) {
  case MK_TYPE:
  case MK_ALT:
  case MK_LIST:
  case MK_BYTES:
  case MK_IFACE:
    kind = true;
    break;
  case MK_OPT:
    /* A present flag and the payload's leaves, or a box; the other layouts are one pointer. */
    kind = (mir_layouts_opt_boxed(layouts, data->elem) || !mir_opt_is_nullable(layouts, data->elem)) &&
           !mir_is_str_like(layouts, ty);
    break;
  case MK_OBJ:
    kind = mir_ty_is_map_or_set(module, ty);
    break;
  default:
    break;
  }
  return kind && mir_needs_drop(module, ty);
}

/* ---- demand analysis ---- */

typedef struct GlDemand {
  MirBits drops, clones, slots, blocks;
  bool block_clone_deny;
  MirBits heap_drops, framed_drops, closure_clones;
} GlDemand;

static void want(MirBits *set, MirTy ty) {
  if (ty != MIR_NONE) {
    mir_bits_set(set, mir_ty_unscoped(ty));
  }
}

static MirTy arg_type(const MirFunc *func, const MirInst *inst, uint32_t index) {
  return index < inst->nargs ? mir_value_ty(func, inst->args[index]) : MIR_NONE;
}

static void close_into(const MirModule *module, const MirBits *seed, MirBits *out) {
  MirTyList todo = {0};
  for (uint32_t ty = 0; ty < seed->nbits; ty++) {
    if (mir_bits_test(seed, ty)) {
      mir_tylist_push(&todo, ty);
    }
  }
  while (todo.len > 0) {
    const MirTy ty = mir_ty_unscoped(todo.ptr[--todo.len]);
    if (ty < out->nbits && !mir_bits_test(out, ty)) {
      mir_bits_set(out, ty);
      children_of(module, ty, &todo);
    }
  }
  mir_tylist_free(&todo);
}

static void merge_bits(MirBits *into, const MirBits *from) {
  for (uint32_t index = 0; index < (into->nbits + 63) / 64; index++) {
    into->words[index] |= from->words[index];
  }
}

static void scan_inst(const MirModule *module, MirLayouts *layouts, const MirFunc *func, const MirInst *inst,
                      MirBits *drops, MirBits *clones, MirIdList *keys, GlDemand *demand) {
  const MirTy first = arg_type(func, inst, 0);
  switch ((MirOp)inst->op) {
  case MOP_Drop:
  case MOP_AltRelease:
  case MOP_AltUnbox:
  case MOP_AltTake:
  case MOP_TypeRelease:
  case MOP_OptUnbox:
    want(drops, first);
    return;
  case MOP_DropIf:
    want(drops, arg_type(func, inst, 1));
    return;
  case MOP_Clone:
    want(clones, first);
    return;
  case MOP_ListSetU:
  case MOP_ListDropLast:
  case MOP_ListRelease:
    want(drops, first == MIR_NONE ? MIR_NONE : mirgl_elem(module, first, true));
    return;
  case MOP_TypeDesc:
    if (inst->imm.tag == MI_TY) {
      want(drops, inst->imm.a);
      want(clones, inst->imm.a);
      mir_idlist_push(keys, inst->imm.a);
    }
    return;
  case MOP_Shape:
    if (inst->imm.tag == MI_TY) {
      mir_shape_desc_types(module, layouts, inst->imm.a, keys);
    }
    return;
  case MOP_ClosureNew:
    if (inst->imm.tag == MI_FUNC && inst->res != MIR_NONE) {
      mir_bits_set(&demand->heap_drops, inst->imm.a);
      mir_bits_set(&demand->framed_drops, inst->imm.a);
      mir_bits_set(&demand->closure_clones, inst->imm.a);
    }
    return;
  default:
    return;
  }
}

static void collect_demand(MsArena *arena, const MirModule *module, MirLayouts *layouts, GlDemand *demand) {
  const uint32_t ntypes = (uint32_t)module->types.kinds.len;
  const uint32_t nfuncs = (uint32_t)module->funcs.len;
  MirBits drops = mir_bits_new(arena, ntypes), clones = mir_bits_new(arena, ntypes);
  demand->slots = mir_bits_new(arena, ntypes);
  demand->blocks = mir_bits_new(arena, ntypes);
  demand->block_clone_deny = false;
  demand->heap_drops = mir_bits_new(arena, nfuncs);
  demand->framed_drops = mir_bits_new(arena, nfuncs);
  demand->closure_clones = mir_bits_new(arena, nfuncs);
  MirIdList keys = {0}, seen = {0};
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    const MirFunc *func = &module->funcs.ptr[fi];
    for (size_t bi = 0; bi < func->blocks.len; bi++) {
      const MirBlockData *block = &func->blocks.ptr[bi];
      for (size_t ii = 0; ii < block->insts.len; ii++) {
        scan_inst(module, layouts, func, &block->insts.ptr[ii], &drops, &clones, &keys, demand);
      }
    }
  }
  while (keys.len > 0) {
    const MirTy key = keys.ptr[--keys.len];
    bool known = false;
    for (size_t index = 0; index < seen.len && !known; index++) {
      known = seen.ptr[index] == key;
    }
    if (known) {
      continue;
    }
    mir_idlist_push(&seen, key);
    const MirDescPlan plan = mir_desc_plan(module, layouts, key);
    for (uint32_t index = 0; index < 2; index++) {
      if (plan.inner[index] != MIR_NONE) {
        mir_idlist_push(&keys, plan.inner[index]);
      }
    }
    want(&demand->slots, plan.slot_glue);
  }
  mir_idlist_free(&keys);
  mir_idlist_free(&seen);
  for (size_t index = 0; index < module->vtables.len; index++) {
    const MirVtable *vtable = &module->vtables.ptr[index];
    if (vtable->close_drop != 0) {
      demand->block_clone_deny = true;
    } else {
      want(&demand->blocks, vtable->data_ty);
    }
  }
  MirBits addressed = mir_bits_new(arena, ntypes), closed = mir_bits_new(arena, ntypes);
  merge_bits(&addressed, &demand->slots);
  merge_bits(&addressed, &demand->blocks);
  close_into(module, &addressed, &closed);
  demand->drops = mir_bits_new(arena, ntypes);
  demand->clones = mir_bits_new(arena, ntypes);
  close_into(module, &drops, &demand->drops);
  close_into(module, &clones, &demand->clones);
  merge_bits(&demand->drops, &closed);
  merge_bits(&demand->clones, &closed);
}

/* ---- planning and building ---- */

typedef struct GlPlan {
  MirTyList drops, clones, slots, blocks;
  bool block_clone_deny;
  MirIdList heap_drops, framed_drops, closure_clones;
} GlPlan;

static void plan_free(GlPlan *plan) {
  mir_tylist_free(&plan->drops);
  mir_tylist_free(&plan->clones);
  mir_tylist_free(&plan->slots);
  mir_tylist_free(&plan->blocks);
  mir_idlist_free(&plan->heap_drops);
  mir_idlist_free(&plan->framed_drops);
  mir_idlist_free(&plan->closure_clones);
}

/* A list of plain elements is copied by the back ends in one block copy; bytes and interfaces likewise. */
static bool back_end_copies(const MirModule *module, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  return (data->kind == MK_LIST && !mir_needs_drop(module, data->elem)) || data->kind == MK_BYTES ||
         data->kind == MK_IFACE;
}

static bool missing(const MirGlue *glue, MirGlueKind kind, MirTy ty, uint32_t a) {
  return mir_glue_find(glue, kind, ty, a, 0) == MIR_NONE;
}

static void plan_missing(const MirModule *module, const MirGlue *glue, MirLayouts *layouts, const GlDemand *demand,
                         GlPlan *plan) {
  for (uint32_t ty = 0; ty < demand->drops.nbits; ty++) {
    if (mir_bits_test(&demand->drops, ty) && eligible(module, layouts, ty) && missing(glue, MG_DROP, ty, 0)) {
      mir_tylist_push(&plan->drops, ty);
    }
    if (mir_bits_test(&demand->clones, ty) && eligible(module, layouts, ty) && missing(glue, MG_CLONE, ty, 0) &&
        !back_end_copies(module, ty)) {
      mir_tylist_push(&plan->clones, ty);
    }
    if (mir_bits_test(&demand->slots, ty) && missing(glue, MG_SLOT_COPY, ty, 0)) {
      mir_tylist_push(&plan->slots, ty);
    }
    if (mir_bits_test(&demand->blocks, ty) && missing(glue, MG_BLOCK_DROP, ty, 0)) {
      mir_tylist_push(&plan->blocks, ty);
    }
  }
  plan->block_clone_deny = demand->block_clone_deny && missing(glue, MG_BLOCK_CLONE_DENY, MIR_VOID, 0);
  for (uint32_t func = 0; func < demand->heap_drops.nbits; func++) {
    if (mir_bits_test(&demand->heap_drops, func) && missing(glue, MG_CLOSURE_DROP, MIR_VOID, func)) {
      mir_idlist_push(&plan->heap_drops, func);
    }
    if (mir_bits_test(&demand->framed_drops, func) && missing(glue, MG_CLOSURE_DROP_FRAMED, MIR_VOID, func)) {
      mir_idlist_push(&plan->framed_drops, func);
    }
    if (mir_bits_test(&demand->closure_clones, func) && missing(glue, MG_CLOSURE_CLONE, MIR_VOID, func)) {
      mir_idlist_push(&plan->closure_clones, func);
    }
  }
}

static void build_types(MirModule *module, MirGlue *glue, MirLayouts *layouts, const GlPlan *plan) {
  for (size_t index = 0; index < plan->drops.len; index++) {
    const MirTy ty = plan->drops.ptr[index];
    uint32_t id = mirgl_make_drop(module, glue, layouts, ty);
    if (mirgl_recurses(module, ty)) {
      id = mirgl_wrap_deep_drop(module, glue, layouts, ty, id);
    }
    mirgl_record(glue, MG_DROP, ty, 0, 0, id);
  }
  for (size_t index = 0; index < plan->clones.len; index++) {
    const MirTy ty = plan->clones.ptr[index];
    uint32_t id = mirgl_make_clone(module, glue, layouts, ty);
    if (mirgl_recurses(module, ty)) {
      id = mirgl_wrap_deep_clone(module, glue, layouts, ty, id);
    }
    mirgl_record(glue, MG_CLONE, ty, 0, 0, id);
  }
}

static void build_addressed(MirModule *module, MirGlue *glue, MirLayouts *layouts, const GlPlan *plan) {
  for (size_t index = 0; index < plan->slots.len; index++) {
    const MirTy ty = plan->slots.ptr[index];
    if (missing(glue, MG_SLOT_DROP, ty, 0)) {
      mirgl_record(glue, MG_SLOT_DROP, ty, 0, 0, mirgl_make_slot_drop(module, ty));
    }
    mirgl_record(glue, MG_SLOT_COPY, ty, 0, 0, mirgl_make_slot_copy(module, ty));
  }
  for (size_t index = 0; index < plan->blocks.len; index++) {
    const MirTy ty = plan->blocks.ptr[index];
    mirgl_record(glue, MG_BLOCK_DROP, ty, 0, 0, mirgl_make_block_drop(module, ty));
    mirgl_record(glue, MG_BLOCK_CLONE, ty, 0, 0, mirgl_make_block_clone(module, layouts, ty));
  }
  if (plan->block_clone_deny) {
    mirgl_record(glue, MG_BLOCK_CLONE_DENY, MIR_VOID, 0, 0, mirgl_make_block_clone_deny(module));
  }
}

/* Heap and framed drops in function order, as the plan sorts them: a function's heap drop first. */
static void build_closures(MirModule *module, MirGlue *glue, MirLayouts *layouts, const GlPlan *plan) {
  size_t heap = 0, framed = 0;
  while (heap < plan->heap_drops.len || framed < plan->framed_drops.len) {
    const uint32_t next_heap = heap < plan->heap_drops.len ? plan->heap_drops.ptr[heap] : MIR_NONE;
    const uint32_t next_framed = framed < plan->framed_drops.len ? plan->framed_drops.ptr[framed] : MIR_NONE;
    const bool is_framed = next_framed < next_heap;
    const uint32_t func = is_framed ? next_framed : next_heap;
    const MirGlueKind kind = is_framed ? MG_CLOSURE_DROP_FRAMED : MG_CLOSURE_DROP;
    mirgl_record(glue, kind, MIR_VOID, func, 0, mirgl_make_closure_drop(module, layouts, func, is_framed));
    heap += !is_framed;
    framed += is_framed;
  }
  for (size_t index = 0; index < plan->closure_clones.len; index++) {
    const uint32_t func = plan->closure_clones.ptr[index];
    if (missing(glue, MG_CLOSURE_DROP, MIR_VOID, func)) {
      mirgl_record(glue, MG_CLOSURE_DROP, MIR_VOID, func, 0, mirgl_make_closure_drop(module, layouts, func, false));
    }
    mirgl_record(glue, MG_CLOSURE_CLONE, MIR_VOID, func, 0, mirgl_make_closure_clone(module, glue, layouts, func));
  }
}

bool mir_glue(MirModule *module, MirGlue *glue) {
  MsArena scratch = ms_arena_new();
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  GlDemand demand = {0};
  collect_demand(&scratch, module, &layouts, &demand);
  GlPlan plan = {0};
  plan_missing(module, glue, &layouts, &demand, &plan);
  ms_arena_free(&scratch);
  const bool made = plan.drops.len + plan.clones.len + plan.slots.len + plan.blocks.len +
                    (uint32_t)plan.block_clone_deny + plan.heap_drops.len + plan.framed_drops.len +
                    plan.closure_clones.len > 0;
  build_types(module, glue, &layouts, &plan);
  build_addressed(module, glue, &layouts, &plan);
  build_closures(module, glue, &layouts, &plan);
  plan_free(&plan);
  mir_layouts_free(&layouts);
  return made;
}

void mir_glue_run_and_expand(MirModule *module, MirGlue *glue) {
  while (mir_glue(module, glue)) {
    (void)mir_expand_owned(module);
  }
  (void)mir_expand_owned(module);
}
