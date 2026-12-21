/* compiler/mirdata/mir_cgu.c: see mir_cgu.h. */
#include "compiler/mir/mir_cgu.h"
#include "compiler/mir/mir_internal.h"
#include <stdio.h>
#include "base/alloc.h"
#include "base/hash.h"
#include "base/parallel.h"
#include "base/sort.h"

enum { GLUE_SHARDS = 8, TABLE_ID_HEX = 16, SORT_FUNC = 0, SORT_EXTERN = 1, SORT_DATA = 2 };

static uint32_t *sort_ids_by_name(MsArena *arena, const MirModule *module, const MirData *data, int kind, const uint32_t *ids, uint32_t count) {
  uint32_t *out = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)count + 1);
  if (count == 0) return out;
  MirIdSpan *pairs = ms_alloc((size_t)count * sizeof *pairs);
  for (uint32_t i = 0; i < count; i++) {
    const MsSpan key = kind == SORT_FUNC   ? ms_names_span(&module->names, module->funcs.ptr[ids[i]].name)
                     : kind == SORT_EXTERN ? ms_names_span(&module->names, module->externs.ptr[ids[i]].name) : data->syms.ptr[ids[i]].name;
    pairs[i] = (MirIdSpan){.id = ids[i], .name = key};
  }
  ms_sort((uint8_t *)pairs, count, sizeof *pairs, mir_cmp_id_span, NULL);
  for (uint32_t i = 0; i < count; i++) out[i] = pairs[i].id;
  ms_free(pairs); return out;
}

MsSpan mir_cgu_table_symbol(MsArena *arena, MsSpan tag) {
  uint8_t full[MS_SHA256_HEX_LEN]; ms_sha256_hex(tag, full);
  MsStrBuild buf = ms_strbuild_new(); ms_strbuild_append_text(&buf, "ms_tables_"); ms_strbuild_append(&buf, ms_span_of(full, TABLE_ID_HEX));
  const MsSpan out = ms_arena_copy(arena, ms_strbuild_span(&buf)); ms_strbuild_free(&buf); return out;
}

typedef struct SparseSet { uint32_t *stamp, *list, count, limit; } SparseSet;
static void sparse_init(SparseSet *s, uint32_t limit) { s->limit = limit; s->count = 0; s->stamp = ms_alloc_zeroed(((size_t)limit + 1) * sizeof *s->stamp); s->list = ms_alloc(((size_t)limit + 1) * sizeof *s->list); }
static void sparse_free(SparseSet *s) { ms_free(s->stamp); ms_free(s->list); *s = (SparseSet){0}; }
static inline void sparse_mark(SparseSet *s, uint32_t id, uint32_t gen) { if (id < s->limit && s->stamp[id] != gen) { s->stamp[id] = gen; s->list[s->count++] = id; } }
static void mark_id_entry(SparseSet *set, const MirIdList *ids, int64_t idx, uint32_t gen) { if (idx >= 0 && (size_t)idx < ids->len && ids->ptr[idx] != MIR_NONE) sparse_mark(set, ids->ptr[idx], gen); }

typedef struct CguScratch {
  MsArena arena; uint32_t gen, *owned_stamp, *avail_stamp, *ext_fn_buf, *avail_buf;
  SparseSet ref_fn, ref_ext, ref_dat, ref_file; bool ready;
} CguScratch;

static void cgu_scratch_ensure(CguScratch *sc, const MirModule *module, const MirData *data) {
  if (sc->ready) return;
  const uint32_t nf = (uint32_t)module->funcs.len, ne = (uint32_t)module->externs.len, nd = (uint32_t)data->syms.len, nfl = (uint32_t)module->files.len;
  sc->arena = ms_arena_new(); sc->owned_stamp = ms_alloc_zeroed(((size_t)nf + 1) * sizeof *sc->owned_stamp); sc->avail_stamp = ms_alloc_zeroed(((size_t)nf + 1) * sizeof *sc->avail_stamp);
  sparse_init(&sc->ref_fn, nf); sparse_init(&sc->ref_ext, ne); sparse_init(&sc->ref_dat, nd); sparse_init(&sc->ref_file, nfl);
  sc->ext_fn_buf = ms_alloc(((size_t)nf + 1) * sizeof *sc->ext_fn_buf); sc->avail_buf = ms_alloc(((size_t)nf + 1) * sizeof *sc->avail_buf); sc->ready = true;
}

static void cgu_scratch_free(CguScratch *sc) {
  if (!sc->ready) return;
  ms_free(sc->owned_stamp); ms_free(sc->avail_stamp); sparse_free(&sc->ref_fn); sparse_free(&sc->ref_ext); sparse_free(&sc->ref_dat); sparse_free(&sc->ref_file);
  ms_free(sc->ext_fn_buf); ms_free(sc->avail_buf); sc->ready = false;
}

static void build_table_info(MsArena *arena, const MirModule *module, const uint32_t *funcs, uint32_t nfuncs, const uint32_t *avail_funcs, uint32_t navail_funcs,
                             const uint32_t *file_map, const MirTableInfo *full_tables, MirTableInfo *out) {
  const uint32_t nfiles = (uint32_t)module->files.len, nbodies = nfuncs + navail_funcs;
  uint32_t *bodies = ms_alloc(((size_t)nbodies + 1) * sizeof *bodies), inlined = 0, base = 0;
  for (uint32_t i = 0; i < nbodies; i++) { bodies[i] = i >= nfuncs ? avail_funcs[i - nfuncs] : funcs != NULL ? funcs[i] : i; inlined += (uint32_t)module->funcs.ptr[bodies[i]].scopes.len; }
  out->nscopes = inlined + nbodies; out->first_body = inlined + 1;
  out->display = MS_ARENA_NEW_ARRAY(arena, MsSpan, (size_t)nfuncs + 1); out->scopes = MS_ARENA_NEW_ARRAY(arena, MirScope, (size_t)out->nscopes + 1);
  for (uint32_t i = 0; i < nbodies; i++) {
    const MirFunc *fn = &module->funcs.ptr[bodies[i]]; const MsName shown = fn->display != MS_NAME_EMPTY ? fn->display : fn->name;
    if (i < nfuncs) out->display[i] = full_tables != NULL ? full_tables->display[bodies[i]] : ms_arena_copy(arena, ms_names_span(&module->names, shown));
    for (uint32_t s = 0; s < fn->scopes.len; s++) {
      MirScope entry = fn->scopes.ptr[s];
      if (file_map != NULL) entry.file = entry.file < nfiles ? file_map[entry.file] : MIR_NONE;
      entry.parent = entry.parent == 0 ? 0 : base + entry.parent; out->scopes[base + s] = entry;
    }
    base += (uint32_t)fn->scopes.len;
    out->scopes[inlined + i] = (MirScope){.name = shown, .file = file_map != NULL ? (fn->loc.file < nfiles ? file_map[fn->loc.file] : MIR_NONE) : fn->loc.file};
  }
  ms_free(bodies);
}

enum { AVAIL_MAX_INSTS = 60, AVAIL_CLOSURE_MAX_INSTS = 500, AVAIL_BUDGET = 2000 };
static bool fn_takes_closure(const MirModule *m, const MirFunc *fn) { for (uint32_t i = 0; i < fn->nparams; i++) if (mir_ty_data(m, fn->params[i].ty)->kind == MK_FN) return true; return false; }
static uint32_t func_inst_count(const MirFunc *fn) { uint32_t n = 0; for (size_t bi = 0; bi < fn->blocks.len; bi++) n += (uint32_t)fn->blocks.ptr[bi].insts.len; return n; }

static uint32_t import_limit(const MirModule *module, const MirFunc *fn) {
  return fn_takes_closure(module, fn) ? AVAIL_CLOSURE_MAX_INSTS : AVAIL_MAX_INSTS;
}

static void scan_func_refs(const MirData *data, const MirFunc *fn, uint32_t gen, CguScratch *sc) {
  sparse_mark(&sc->ref_file, fn->loc.file, gen);
  for (size_t s = 0; s < fn->scopes.len; s++) sparse_mark(&sc->ref_file, fn->scopes.ptr[s].file, gen);
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const MirBlockData *blk = &fn->blocks.ptr[bi]; sparse_mark(&sc->ref_file, blk->term_loc.file, gen);
    for (size_t ii = 0; ii < blk->insts.len; ii++) {
      const MirInst *inst = &blk->insts.ptr[ii]; sparse_mark(&sc->ref_file, inst->loc.file, gen);
      switch ((MirOp)inst->op) {
      case MOP_Call: if (mir_call_fn(inst)) sparse_mark(&sc->ref_fn, inst->imm.a, gen); else if (mir_call_ext(inst)) sparse_mark(&sc->ref_ext, inst->imm.a, gen); break;
      case MOP_Const:
        if (mir_lit_str(inst)) mark_id_entry(&sc->ref_dat, &data->strings, inst->imm.a, gen);
        else if (mir_lit_view(inst)) mark_id_entry(&sc->ref_dat, &data->list_consts, inst->imm.i, gen);
        else if (mir_lit_bytes(inst)) mark_id_entry(&sc->ref_dat, &data->blobs, inst->imm.i, gen);
        break;
      case MOP_AltNew: { const uint32_t u = mir_data_unit(data, inst->imm.a, inst->imm.b); if (u != MIR_NONE) sparse_mark(&sc->ref_dat, u, gen); break; }
      case MOP_IfaceNew: if (inst->imm.tag == MI_VTABLE) mark_id_entry(&sc->ref_dat, &data->vtables, inst->imm.a, gen); break;
      case MOP_IfaceIs: mark_id_entry(&sc->ref_dat, &data->vtables, inst->imm.a, gen); break;
      case MOP_StaticAddr: {
        const MirRef r = mir_static_ref(data, inst);
        if (r.kind != MREF_RUNTIME) sparse_mark(r.kind == MREF_FUNC ? &sc->ref_fn : &sc->ref_dat, r.index, gen);
        break;
      }
      default: break;
      }
    }
  }
}

static void mark_data_funcs(const MirData *data, SparseSet *set, uint32_t gen) {
  for (size_t i = 0; i < data->syms.len; i++) {
    const MirDataSym *sym = &data->syms.ptr[i];
    for (uint32_t r = 0; r < sym->nrelocs; r++)
      if (sym->relocs[r].to.kind == MREF_FUNC) sparse_mark(set, sym->relocs[r].to.index, gen);
  }
}

/* After lowering, only calls, function addresses and static relocations can reach a private body.
 * Earlier MIR passes also need hooks and field defaults that may never reach the executable. */
static void mark_live_funcs(const MirModule *module, const MirData *data, SparseSet *live) {
  sparse_init(live, (uint32_t)module->funcs.len);
  sparse_mark(live, module->entry, 1);
  for (uint32_t fi = 0; fi < module->funcs.len; fi++)
    if (module->funcs.ptr[fi].linkage == ML_EXPORT) sparse_mark(live, fi, 1);
  mark_data_funcs(data, live, 1);
  for (uint32_t i = 0; i < live->count; i++) {
    const MirFunc *fn = &module->funcs.ptr[live->list[i]];
    for (size_t b = 0; b < fn->blocks.len; b++) {
      const MirInstList insts = fn->blocks.ptr[b].insts;
      for (size_t k = 0; k < insts.len; k++)
        if (insts.ptr[k].imm.tag == MI_FUNC) sparse_mark(live, insts.ptr[k].imm.a, 1);
    }
  }
}

static void finalize_cgu(MsArena *arena, const MirModule *module, const MirData *data, const MirTableInfo *full_tables, MirCgu *cgu, bool multi, bool with_avail, CguScratch *sc) {
  const uint32_t nfuncs = (uint32_t)module->funcs.len, nfiles = (uint32_t)module->files.len;
  cgu->table_symbol = multi ? mir_cgu_table_symbol(arena, cgu->tag) : ms_arena_copy(arena, ms_span_of_text("ms_tables"));
  cgu->avail_funcs = NULL; cgu->navail_funcs = 0;
  if (!multi) {
    cgu->files = MS_ARENA_NEW_ARRAY(arena, MsSpan, (size_t)nfiles + 1); cgu->nfiles = nfiles;
    cgu->file_map = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)nfiles + 1);
    for (uint32_t f = 0; f < nfiles; f++) { cgu->files[f] = module->files.ptr[f]; cgu->file_map[f] = f; }
    /* Body and inlined scope numbers follow the emitted list, even in a single unit. */
    if (cgu->nfuncs == nfuncs) cgu->tables = *full_tables;
    else build_table_info(arena, module, cgu->funcs, cgu->nfuncs, NULL, 0, NULL, full_tables, &cgu->tables);
    return;
  }
  cgu->funcs = sort_ids_by_name(arena, module, data, SORT_FUNC, cgu->funcs, cgu->nfuncs);
  const uint32_t gen = ++sc->gen; sc->ref_fn.count = sc->ref_ext.count = sc->ref_dat.count = sc->ref_file.count = 0;
  for (uint32_t i = 0; i < cgu->nfuncs; i++) sc->owned_stamp[cgu->funcs[i]] = gen;
  if (cgu->defines_main && module->entry < nfuncs) sparse_mark(&sc->ref_fn, module->entry, gen);
  if (cgu->defines_data) mark_data_funcs(data, &sc->ref_fn, gen);
  for (uint32_t li = 0; li < cgu->nfuncs; li++) scan_func_refs(data, &module->funcs.ptr[cgu->funcs[li]], gen, sc);
  uint32_t avail_count = 0;
  if (with_avail) {
    uint32_t budget = 0, dat_cursor = cgu->defines_data ? UINT32_MAX : 0, fn_cursor = 0;
    while (dat_cursor < sc->ref_dat.count || fn_cursor < sc->ref_fn.count) {
      while (dat_cursor < sc->ref_dat.count) {
        const MirDataSym *sym = &data->syms.ptr[sc->ref_dat.list[dat_cursor++]];
        bool only_funcs = !sym->writable && sym->nrelocs > 0;
        for (uint32_t r = 0; only_funcs && r < sym->nrelocs; r++) only_funcs = sym->relocs[r].to.kind == MREF_FUNC;
        for (uint32_t r = 0; only_funcs && r < sym->nrelocs; r++) sparse_mark(&sc->ref_fn, sym->relocs[r].to.index, gen);
      }
      while (fn_cursor < sc->ref_fn.count) {
        const uint32_t fi = sc->ref_fn.list[fn_cursor++]; if (sc->owned_stamp[fi] == gen || sc->avail_stamp[fi] == gen) continue;
        const MirFunc *fn = &module->funcs.ptr[fi]; if (fn->blocks.len == 0 || fn->inline_hint == MINL_NEVER) continue;
        if (fn->inline_hint != MINL_ALWAYS) {
          const uint32_t insts = func_inst_count(fn), limit = import_limit(module, fn);
          if (insts > limit || budget + insts > AVAIL_BUDGET) continue;
          budget += insts;
        }
        sc->avail_stamp[fi] = gen; sc->avail_buf[avail_count++] = fi; scan_func_refs(data, fn, gen, sc);
      }
    }
  }
  cgu->avail_funcs = sort_ids_by_name(arena, module, data, SORT_FUNC, sc->avail_buf, avail_count); cgu->navail_funcs = avail_count;
  uint32_t ext_fn_count = 0;
  for (uint32_t i = 0; i < sc->ref_fn.count; i++) { const uint32_t fi = sc->ref_fn.list[i]; if (sc->owned_stamp[fi] != gen && sc->avail_stamp[fi] != gen) sc->ext_fn_buf[ext_fn_count++] = fi; }
  cgu->ref_funcs = sort_ids_by_name(arena, module, data, SORT_FUNC, sc->ext_fn_buf, ext_fn_count); cgu->nref_funcs = ext_fn_count;
  cgu->ref_externs = sort_ids_by_name(arena, module, data, SORT_EXTERN, sc->ref_ext.list, sc->ref_ext.count); cgu->nref_externs = sc->ref_ext.count;
  cgu->ref_data = !cgu->defines_data ? sort_ids_by_name(arena, module, data, SORT_DATA, sc->ref_dat.list, sc->ref_dat.count) : MS_ARENA_NEW_ARRAY(arena, uint32_t, 1);
  cgu->nref_data = !cgu->defines_data ? sc->ref_dat.count : 0;
  const uint32_t lf_count = sc->ref_file.count; MirIdSpan *fpairs = ms_alloc(((size_t)lf_count + 1) * sizeof *fpairs);
  for (uint32_t i = 0; i < lf_count; i++) { const uint32_t f = sc->ref_file.list[i]; fpairs[i] = (MirIdSpan){.id = f, .name = module->files.ptr[f]}; }
  if (lf_count > 1) ms_sort((uint8_t *)fpairs, lf_count, sizeof *fpairs, mir_cmp_id_span, NULL);
  cgu->files = MS_ARENA_NEW_ARRAY(arena, MsSpan, (size_t)lf_count + 1); cgu->nfiles = lf_count; cgu->file_map = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)nfiles + 1);
  for (uint32_t f = 0; f < nfiles; f++) cgu->file_map[f] = MIR_NONE;
  for (uint32_t lf = 0; lf < lf_count; lf++) { cgu->files[lf] = fpairs[lf].name; cgu->file_map[fpairs[lf].id] = lf; }
  ms_free(fpairs);
  build_table_info(arena, module, cgu->funcs, cgu->nfuncs, cgu->avail_funcs, cgu->navail_funcs, cgu->file_map, full_tables, &cgu->tables);
}

typedef struct CguFinalizePool {
  const MirModule *module; const MirData *data; const MirTableInfo *full_tables; MirCgu *cgus; bool with_avail; CguScratch scratch[MS_PARALLEL_MAX_WORKERS];
} CguFinalizePool;

static void finalize_cgu_worker(void *ctx, size_t worker, size_t u) {
  CguFinalizePool *p = ctx; CguScratch *sc = &p->scratch[worker];
  cgu_scratch_ensure(sc, p->module, p->data); finalize_cgu(&sc->arena, p->module, p->data, p->full_tables, &p->cgus[u], true, p->with_avail, sc);
}

/* A synthetic entry can wrap a source function. Leave ambiguous wrappers intact. */
static uint32_t source_entry(const MirModule *module) {
  if (module->entry >= module->funcs.len) return MIR_NONE;
  const MirFunc *entry = &module->funcs.ptr[module->entry];
  if (entry->loc.file < module->files.len) return module->entry;
  uint32_t root = MIR_NONE;
  for (size_t b = 0; b < entry->blocks.len; b++) {
    const MirInstList list = entry->blocks.ptr[b].insts;
    for (size_t i = 0; i < list.len; i++) {
      const MirInst *inst = &list.ptr[i];
      if (!mir_call_fn(inst) || inst->imm.a >= module->funcs.len) continue;
      if (module->funcs.ptr[inst->imm.a].loc.file >= module->files.len) continue;
      if (root != MIR_NONE && root != inst->imm.a) return MIR_NONE;
      root = inst->imm.a;
    }
  }
  return root;
}

/* Cut only direct calls from the entry to bodies outside the import policy.
 * Follow every local reference from retained helpers and callbacks. Cutting
 * deeper can separate a callback from code LLVM would inline into it. */
static void collect_entry_group(const MirModule *module, uint32_t root, SparseSet *group) {
  const uint32_t file = module->funcs.ptr[root].loc.file;
  sparse_init(group, (uint32_t)module->funcs.len);
  sparse_mark(group, root, 1);
  /* Count a large callee only once, even if called at many sites. An address
   * or a transitive reference can still pull it back into the group. */
  bool *deferred = ms_alloc_zeroed(module->funcs.len * sizeof *deferred);
  for (uint32_t j = 0; j < group->count; j++) {
    const MirFunc *fn = &module->funcs.ptr[group->list[j]];
    for (size_t b = 0; b < fn->blocks.len; b++) {
      const MirInstList list = fn->blocks.ptr[b].insts;
      for (size_t i = 0; i < list.len; i++) {
        const MirInst *inst = &list.ptr[i];
        if (inst->imm.tag != MI_FUNC) continue;
        const uint32_t id = inst->imm.a;
        if (id >= group->limit || group->stamp[id]) continue;
        const MirFunc *target = &module->funcs.ptr[id];
        if (target->loc.file != file) continue;
        if (group->list[j] == root && mir_call_fn(inst) && target->inline_hint != MINL_ALWAYS) {
          if (deferred[id]) continue;
          if (target->inline_hint == MINL_NEVER || func_inst_count(target) > import_limit(module, target)) {
            deferred[id] = true;
            continue;
          }
        }
        sparse_mark(group, id, 1);
      }
    }
  }
  ms_free(deferred);
}

/* A reverse reference can make the remainder depend on the entry again.
 * Also require more local work than one extra unit's import budget.
 * As in finalize_cgu, always-inline bodies do not count against it. */
static bool can_split_entry(const MirModule *module, const MirCgu *unit, const SparseSet *group) {
  uint64_t avoided = 0;
  for (uint32_t j = 0; j < unit->nfuncs; j++) {
    if (group->stamp[unit->funcs[j]]) continue;
    const MirFunc *fn = &module->funcs.ptr[unit->funcs[j]];
    if (fn->inline_hint != MINL_ALWAYS) avoided += func_inst_count(fn);
    for (size_t b = 0; b < fn->blocks.len; b++) {
      const MirInstList list = fn->blocks.ptr[b].insts;
      for (size_t i = 0; i < list.len; i++) {
        const MirInst *inst = &list.ptr[i];
        if (inst->imm.tag == MI_FUNC && inst->imm.a < group->limit && group->stamp[inst->imm.a]) return false;
      }
    }
  }
  return avoided > AVAIL_BUDGET;
}

static void partition_entry(const MirModule *module, const uint32_t *file_slot, MirCguPlan *out) {
  const uint32_t root = source_entry(module);
  if (root == MIR_NONE) return;
  MirCgu *unit = &out->cgus[file_slot[module->funcs.ptr[root].loc.file]];
  if (unit->nfuncs < 2) return;
  SparseSet group;
  collect_entry_group(module, root, &group);
  if (group.count < unit->nfuncs && can_split_entry(module, unit, &group)) {
    MirCgu *part = &out->cgus[out->ncgus++];
    part->tag = ms_arena_copy(&out->arena, ms_span_of_text("__ms_entry_group"));
    part->funcs = MS_ARENA_NEW_ARRAY(&out->arena, uint32_t, group.count);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < unit->nfuncs; i++) {
      const uint32_t id = unit->funcs[i];
      if (group.stamp[id]) part->funcs[part->nfuncs++] = id;
      else unit->funcs[kept++] = id;
    }
    unit->nfuncs = kept;
  }
  sparse_free(&group);
}

void mir_cgu_plan_build(const MirModule *module, const MirData *data, const MirTableInfo *full_tables,
                        bool single_unit, bool with_avail, MirCguPlan *out) {
  out->arena = ms_arena_new();
  const uint32_t function_count = (uint32_t)module->funcs.len;
  const uint32_t file_count = (uint32_t)module->files.len;
  uint32_t *file_counts = ms_alloc_zeroed(((size_t)file_count + 1) * sizeof *file_counts);
  uint32_t distinct_files = 0;
  for (uint32_t function = 0; function < function_count; function++) {
    const uint32_t file = module->funcs.ptr[function].loc.file;
    if (file >= file_count) continue;
    if (file_counts[file] == 0) distinct_files++;
    file_counts[file]++;
  }
  SparseSet live;
  mark_live_funcs(module, data, &live);
  if (single_unit || distinct_files <= 1) {
    ms_free(file_counts);
    out->multi = false;
    out->ncgus = 1;
    out->cgus = MS_ARENA_NEW_ARRAY(&out->arena, MirCgu, 1);
    MirCgu *cgu = &out->cgus[0];
    cgu->tag = ms_arena_copy(&out->arena, ms_span_of_text("__ms_single"));
    cgu->defines_data = true;
    cgu->defines_main = module->entry != MIR_NONE;
    cgu->funcs = MS_ARENA_NEW_ARRAY(&out->arena, uint32_t, (size_t)live.count + 1);
    for (uint32_t function = 0; function < function_count; function++) {
      if (live.stamp[function]) cgu->funcs[cgu->nfuncs++] = function;
    }
    sparse_free(&live);
    finalize_cgu(&out->arena, module, data, full_tables, cgu, false, false, NULL);
    return;
  }
  uint32_t common_count = 0;
  uint32_t glue_counts[GLUE_SHARDS] = {0};
  uint32_t glue_slots[GLUE_SHARDS];
  uint32_t next_cgu = 1;
  for (uint32_t function = 0; function < function_count; function++) {
    const MirFunc *definition = &module->funcs.ptr[function];
    if (!live.stamp[function]) {
      const uint32_t file = definition->loc.file;
      if (file < file_count && --file_counts[file] == 0) distinct_files--;
      continue;
    }
    if (definition->loc.file < file_count) {
      continue;
    }
    if (!definition->glue) {
      common_count++;
      continue;
    }
    const MsSpan name = ms_names_span(&module->names, definition->name);
    const uint32_t shard = ms_hash_span(name) % GLUE_SHARDS;
    glue_counts[shard]++;
  }
  for (uint32_t shard = 0; shard < GLUE_SHARDS; shard++) {
    glue_slots[shard] = glue_counts[shard] > 0 ? next_cgu++ : UINT32_MAX;
  }
  MirIdSpan *active_files = ms_alloc(((size_t)distinct_files + 1) * sizeof *active_files);
  uint32_t active_file_count = 0;
  for (uint32_t file = 0; file < file_count; file++) {
    if (file_counts[file] == 0) continue;
    active_files[active_file_count++] = (MirIdSpan){.id = file, .name = module->files.ptr[file]};
  }
  ms_sort((uint8_t *)active_files, active_file_count, sizeof *active_files, mir_cmp_id_span, NULL);
  uint32_t *file_slots = ms_alloc(((size_t)file_count + 1) * sizeof *file_slots);
  for (uint32_t file = 0; file < file_count; file++) file_slots[file] = UINT32_MAX;
  for (uint32_t i = 0; i < active_file_count; i++) file_slots[active_files[i].id] = next_cgu++;
  out->multi = true;
  out->ncgus = next_cgu;
  out->cgus = MS_ARENA_NEW_ARRAY(&out->arena, MirCgu, (size_t)out->ncgus + 1);
  out->cgus[0].tag = ms_arena_copy(&out->arena, ms_span_of_text("__ms_common"));
  out->cgus[0].defines_data = true;
  out->cgus[0].defines_main = module->entry != MIR_NONE;
  out->cgus[0].funcs = MS_ARENA_NEW_ARRAY(&out->arena, uint32_t, (size_t)common_count + 1);
  for (uint32_t shard = 0; shard < GLUE_SHARDS; shard++) {
    if (glue_slots[shard] == UINT32_MAX) continue;
    char tag_buf[32];
    const int n = snprintf(tag_buf, sizeof tag_buf, "__ms_glue_%u", shard);
    MirCgu *cgu = &out->cgus[glue_slots[shard]];
    cgu->tag = ms_arena_copy(&out->arena, ms_span_of((const uint8_t *)tag_buf, (size_t)n));
    cgu->funcs = MS_ARENA_NEW_ARRAY(&out->arena, uint32_t, (size_t)glue_counts[shard] + 1);
  }
  for (uint32_t i = 0; i < active_file_count; i++) {
    const uint32_t file = active_files[i].id;
    MirCgu *cgu = &out->cgus[file_slots[file]];
    cgu->tag = ms_arena_copy(&out->arena, module->files.ptr[file]);
    cgu->funcs = MS_ARENA_NEW_ARRAY(&out->arena, uint32_t, (size_t)file_counts[file] + 1);
  }
  for (uint32_t function = 0; function < function_count; function++) {
    if (!live.stamp[function]) continue;
    const MirFunc *definition = &module->funcs.ptr[function];
    uint32_t slot = 0;
    if (definition->loc.file < file_count) {
      slot = file_slots[definition->loc.file];
    } else if (definition->glue) {
      const MsSpan name = ms_names_span(&module->names, definition->name);
      const uint32_t shard = ms_hash_span(name) % GLUE_SHARDS;
      slot = glue_slots[shard];
    }
    MirCgu *unit = &out->cgus[slot];
    unit->funcs[unit->nfuncs++] = function;
  }
  if (with_avail) partition_entry(module, file_slots, out);
  sparse_free(&live);
  CguFinalizePool *pool = ms_alloc_zeroed(sizeof *pool);
  pool->module = module;
  pool->data = data;
  pool->full_tables = full_tables;
  pool->cgus = out->cgus;
  pool->with_avail = with_avail;
  (void)ms_parallel_for(out->ncgus, 4, finalize_cgu_worker, pool);
  for (size_t worker = 0; worker < MS_PARALLEL_MAX_WORKERS; worker++) {
    CguScratch *scratch = &pool->scratch[worker];
    if (!scratch->ready) continue;
    ms_arena_absorb(&out->arena, &scratch->arena);
    cgu_scratch_free(scratch);
  }
  ms_free(pool);
  ms_free(file_slots);
  ms_free(active_files);
  ms_free(file_counts);
}

void mir_cgu_plan_free(MirCguPlan *plan) { ms_arena_free(&plan->arena); plan->cgus = NULL; plan->ncgus = 0; plan->multi = false; }

/* ---- fault tables blob and scalar debug info ---- */

enum { TABLE_HEADER = 80, TABLE_SCOPE = 16, TABLE_FUNC = 24, TABLE_LINE = 16, TABLE_ABI_VERSION = 3 };
static uint32_t intern_table_str(MsStrBuild *s, MsSpan t) { const uint32_t at = (uint32_t)ms_strbuild_length(s); ms_strbuild_append(s, t); ms_strbuild_append_byte(s, 0); return at; }
static uint32_t file_offset(const uint32_t *files, size_t nfiles, uint32_t file) { return file < nfiles ? files[file] : UINT32_MAX; }

void mir_fault_tables_files(MsArena *arena, const MirModule *module, const MsSpan *file_list, size_t nfiles, const MirFuncTable *funcs, uint32_t nfuncs, const MirScope *scopes, uint32_t nscopes, MirTables *out) {
  MsStrBuild strings = ms_strbuild_new();
  uint32_t *files = MS_ARENA_NEW_ARRAY(arena, uint32_t, nfiles + 1), *names = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)nfuncs + 1), *scope_names = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)nscopes + 1);
  for (size_t i = 0; i < nfiles; i++) files[i] = intern_table_str(&strings, file_list[i]);
  for (uint32_t i = 0; i < nfuncs; i++) names[i] = intern_table_str(&strings, funcs[i].name);
  for (uint32_t i = 0; i < nscopes; i++) scope_names[i] = intern_table_str(&strings, ms_names_span(&module->names, scopes[i].name));
  size_t nlines = 0; for (uint32_t i = 0; i < nfuncs; i++) nlines += funcs[i].nranges;
  const size_t funcs_at = TABLE_HEADER, lines_at = funcs_at + (size_t)nfuncs * TABLE_FUNC, line_scopes_at = lines_at + nlines * TABLE_LINE;
  const size_t scopes_at = (line_scopes_at + nlines * 4 + 7) / 8 * 8, strings_at = scopes_at + (size_t)nscopes * TABLE_SCOPE, text = ms_strbuild_length(&strings);
  out->size = strings_at + text; out->blob = MS_ARENA_NEW_ARRAY(arena, uint8_t, out->size);
  mir_put_le32(out->blob, TABLE_ABI_VERSION); mir_put_le64(out->blob + 16, nfuncs); mir_put_le64(out->blob + 32, nlines); mir_put_le64(out->blob + 48, text); mir_put_le64(out->blob + 72, nscopes);
  for (uint32_t i = 0; i < nscopes; i++) {
    const size_t at = scopes_at + (size_t)i * TABLE_SCOPE;
    mir_put_le32(out->blob + at, scope_names[i]); mir_put_le32(out->blob + at + 4, file_offset(files, nfiles, scopes[i].file));
    mir_put_le32(out->blob + at + 8, scopes[i].parent); mir_put_le32(out->blob + at + 12, scopes[i].call_line);
  }
  if (text > 0) __builtin_memcpy(out->blob + strings_at, ms_strbuild_span(&strings).ptr, text);
  out->npcs = nfuncs + nlines; out->pcs = MS_ARENA_NEW_ARRAY(arena, MirTablePc, out->npcs);
  size_t npc = 0, line_at = lines_at;
  for (uint32_t i = 0; i < nfuncs; i++) {
    const MirFuncTable *fn = &funcs[i]; const size_t at = funcs_at + (size_t)i * TABLE_FUNC;
    out->pcs[npc++] = (MirTablePc){at, i, 0};
    mir_put_le32(out->blob + at + 8, fn->size); mir_put_le32(out->blob + at + 12, names[i]);
    mir_put_le32(out->blob + at + 16, file_offset(files, nfiles, fn->file)); mir_put_le32(out->blob + at + 20, fn->line);
    for (uint32_t r = 0; r < fn->nranges; r++) {
      const MirCodeRange *e = &fn->ranges[r]; out->pcs[npc++] = (MirTablePc){line_at, i, e->off};
      mir_put_le32(out->blob + line_at + 8, e->line); mir_put_le32(out->blob + line_at + 12, file_offset(files, nfiles, e->file));
      mir_put_le32(out->blob + line_scopes_at + (line_at - lines_at) / TABLE_LINE * 4, e->scope); line_at += TABLE_LINE;
    }
  }
  const MirTablePointer pointers[MIR_TABLE_POINTERS] = {{8, funcs_at}, {24, lines_at}, {40, strings_at}, {56, line_scopes_at}, {64, scopes_at}};
  __builtin_memcpy(out->pointers, pointers, sizeof pointers); ms_strbuild_free(&strings);
}

void mir_table_info(MsArena *arena, const MirModule *module, MirTableInfo *out) { build_table_info(arena, module, NULL, (uint32_t)module->funcs.len, NULL, 0, NULL, NULL, out); }

enum { DW_BOOLEAN = 2, DW_FLOAT = 4, DW_SIGNED = 5, DW_UNSIGNED = 7 };
bool mir_debug_scalar(const MirModule *module, MirTy ty, const char **name, uint32_t *bits, uint32_t *encoding) {
  static const struct { uint32_t kind; const char *name; uint32_t bits, enc; } tbl[] = {
    {MK_BOOL, "Bool", 8, DW_BOOLEAN}, {MK_INT, "Int", 64, DW_SIGNED}, {MK_FLOAT, "Float", 64, DW_FLOAT},
    {MK_INT8, "Int8", 8, DW_SIGNED}, {MK_INT16, "Int16", 16, DW_SIGNED}, {MK_INT32, "Int32", 32, DW_SIGNED},
    {MK_FLOAT32, "Float32", 32, DW_FLOAT}, {MK_UINT8, "UInt8", 8, DW_UNSIGNED}, {MK_UINT16, "UInt16", 16, DW_UNSIGNED},
    {MK_UINT32, "UInt32", 32, DW_UNSIGNED}, {MK_UINT64, "UInt64", 64, DW_UNSIGNED},
  };
  const uint32_t kind = mir_ty_data(module, ty)->kind;
  for (size_t i = 0; i < MS_COUNT_OF(tbl); i++) if (tbl[i].kind == kind) { *name = tbl[i].name; *bits = tbl[i].bits; *encoding = tbl[i].enc; return true; }
  return false;
}

/* ---- canonical linker symbol names ---- */

enum { FUNC_HASH_HEX = 12, DATA_HASH_HEX = 16, DATA_CONVERGE_ROUNDS = 4 };
typedef struct TyNameCache { MsArena arena; MsSpan *names; size_t len; } TyNameCache;

static void sym_h8(MsSha256 *ctx, uint8_t v) { ms_sha256_update(ctx, ms_span_of(&v, 1)); }
static void sym_h32(MsSha256 *ctx, uint32_t v) { uint8_t b[4]; mir_put_le32(b, v); ms_sha256_update(ctx, ms_span_of(b, 4)); }
static void sym_h64(MsSha256 *ctx, uint64_t v) { uint8_t b[8]; mir_put_le64(b, v); ms_sha256_update(ctx, ms_span_of(b, 8)); }
static void sym_hspan(MsSha256 *ctx, MsSpan s) { sym_h64(ctx, (uint64_t)s.len); ms_sha256_update(ctx, s); }
static void sym_hty(MsSha256 *ctx, const TyNameCache *tc, MirTy ty) { sym_h32(ctx, mir_ty_scope(ty)); const MirTy base = mir_ty_unscoped(ty); sym_hspan(ctx, base < tc->len ? tc->names[base] : ms_span_of(NULL, 0)); }
static bool sym_is_digits(const uint8_t *ptr, size_t len) { if (len == 0) return false; for (size_t i = 0; i < len; i++) if (ptr[i] < '0' || ptr[i] > '9') return false; return true; }

static void canonical_stem(MsSpan raw, bool synthesized, MsStrBuild *out, bool *generated) {
  ms_strbuild_clear(out); *generated = false; const MsSpan glue_pref = ms_span_of_text("ms.glue.mir.");
  if (ms_span_starts_with(raw, glue_pref) && raw.len > glue_pref.len && raw.ptr[glue_pref.len] >= '0' && raw.ptr[glue_pref.len] <= '9') {
    size_t at = glue_pref.len; while (at < raw.len && raw.ptr[at] >= '0' && raw.ptr[at] <= '9') at++;
    ms_strbuild_append_text(out, "ms.glue"); if (at < raw.len) ms_strbuild_append(out, ms_span_of(raw.ptr + at, raw.len - at));
    *generated = true; return;
  }
  /* These thunks have more than one module-local ordinal. Their signature and body identify them. */
  static const char *const numbered_prefixes[] = {
      "close.exit.pending.", "close.exit.", "close.drop.", "vtable.close.", "close.slot.", "close.result.", "default."};
  for (size_t p = 0; p < MS_COUNT_OF(numbered_prefixes); p++) {
    const MsSpan pref = ms_span_of_text(numbered_prefixes[p]);
    if (ms_span_starts_with(raw, pref) && raw.len > pref.len && raw.ptr[pref.len] >= '0' && raw.ptr[pref.len] <= '9') {
      ms_strbuild_append(out, ms_span_of(pref.ptr, pref.len - 1)); *generated = true; return;
    }
  }
  for (size_t pos = 0; pos < raw.len;) {
    size_t seg_end = pos; while (seg_end < raw.len && raw.ptr[seg_end] != '.') seg_end++;
    const MsSpan seg = ms_span_of(raw.ptr + pos, seg_end - pos);
    const bool drop_num = (ms_span_is_text(seg, "closure") || ms_span_is_text(seg, "default") || ms_span_is_text(seg, "direct")) && seg_end < raw.len;
    if (pos > 0) ms_strbuild_append_byte(out, '.');
    ms_strbuild_append(out, seg); pos = seg_end < raw.len ? seg_end + 1 : raw.len;
    if (drop_num && pos < raw.len) {
      size_t num_end = pos; while (num_end < raw.len && raw.ptr[num_end] != '.') num_end++;
      if (sym_is_digits(raw.ptr + pos, num_end - pos)) { *generated = true; pos = num_end < raw.len ? num_end + 1 : raw.len; }
    }
  }
  if (synthesized && !*generated) {
    const MsSpan cur = ms_strbuild_span(out); size_t last_dot = cur.len;
    while (last_dot > 0 && cur.ptr[last_dot - 1] != '.') last_dot--;
    if (last_dot > 1 && sym_is_digits(cur.ptr + last_dot, cur.len - last_dot)) { out->bytes.len = last_dot - 1; *generated = true; }
  }
}

static void hash_func_sig(MsSha256 *ctx, const MirFunc *fn, const TyNameCache *tc) {
  sym_h8(ctx, fn->kind); sym_h8(ctx, fn->glue ? 1 : 0); sym_h8(ctx, fn->ret_borrowed ? 1 : 0); sym_h8(ctx, fn->ret_view ? 1 : 0);
  sym_hty(ctx, tc, fn->ret); sym_h32(ctx, fn->nparams);
  for (uint32_t i = 0; i < fn->nparams; i++) { sym_hty(ctx, tc, fn->params[i].ty); sym_h8(ctx, fn->params[i].mode); }
  sym_h32(ctx, fn->ncaptures); for (uint32_t i = 0; i < fn->ncaptures; i++) sym_hty(ctx, tc, fn->captures[i]);
}
static void hash_target_shape(MsSha256 *ctx, const MirTarget *t) { sym_h32(ctx, t->block); sym_h32(ctx, t->nargs); for (uint32_t i = 0; i < t->nargs; i++) sym_h32(ctx, t->args[i]); }

void mir_hash_const_view(MsSha256 *ctx, const MirListConst *view) {
  sym_h32(ctx, view->words);
  for (uint32_t k = 0; k < view->words; k++) sym_h64(ctx, (uint64_t)view->recipe[k]);
}

static void hash_normalized_body(MsSha256 *ctx, const MirModule *module, const MirFunc *fn, const TyNameCache *tc, MsStrBuild *callee_stem) {
  sym_h32(ctx, fn->loc.line); sym_h32(ctx, fn->loc.col); sym_h64(ctx, (uint64_t)fn->blocks.len);
  for (size_t b = 0; b < fn->blocks.len; b++) {
    const MirBlockData *blk = &fn->blocks.ptr[b]; sym_h64(ctx, (uint64_t)blk->params.len);
    for (size_t i = 0; i < blk->params.len; i++) { sym_h32(ctx, blk->params.ptr[i].value); sym_h8(ctx, blk->params.ptr[i].mode); sym_hty(ctx, tc, mir_value_ty(fn, blk->params.ptr[i].value)); }
    sym_h64(ctx, (uint64_t)blk->insts.len);
    for (size_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i]; sym_h8(ctx, inst->op); sym_h32(ctx, inst->res); sym_h32(ctx, inst->nargs);
      for (uint32_t a = 0; a < inst->nargs; a++) sym_h32(ctx, inst->args[a]);
      if (inst->res != MIR_NONE) sym_hty(ctx, tc, mir_value_ty(fn, inst->res));
      sym_h8(ctx, inst->imm.tag);
      if (mir_lit_bytes(inst)) { const uint32_t id = (uint32_t)inst->imm.i; if (id < module->blobs.len) sym_hspan(ctx, module->blobs.ptr[id]); continue; }
      if (mir_lit_view(inst)) {
        const uint32_t id = (uint32_t)inst->imm.i;
        if (id < module->list_consts.len) mir_hash_const_view(ctx, &module->list_consts.ptr[id]);
        continue;
      }
      switch ((MirImmTag)inst->imm.tag) {
      case MI_INT: sym_h32(ctx, inst->imm.a); sym_h32(ctx, inst->imm.c); sym_h64(ctx, (uint64_t)inst->imm.i); break;
      case MI_FLOAT: sym_h64(ctx, (uint64_t)inst->imm.i); break;
      case MI_BOOL: case MI_CC: case MI_IDX: sym_h32(ctx, inst->imm.a); break;
      case MI_KIND: sym_h32(ctx, inst->imm.a); sym_h64(ctx, (uint64_t)inst->imm.i); break;
      case MI_STR: sym_hspan(ctx, ms_names_span(&module->strings, inst->imm.a)); break;
      case MI_FUNC:
        if (inst->imm.a < module->funcs.len) {
          const MirFunc *t = &module->funcs.ptr[inst->imm.a]; bool gen = false;
          canonical_stem(ms_names_span(&module->names, t->display != MS_NAME_EMPTY ? t->display : t->name), t->glue || t->loc.file >= module->files.len, callee_stem, &gen);
          sym_hspan(ctx, ms_strbuild_span(callee_stem)); if (t->loc.file < module->files.len) sym_hspan(ctx, module->files.ptr[t->loc.file]); hash_func_sig(ctx, t, tc);
        }
        break;
      case MI_EXT: if (inst->imm.a < module->externs.len) sym_hspan(ctx, ms_names_span(&module->names, module->externs.ptr[inst->imm.a].name)); break;
      case MI_TY: sym_hty(ctx, tc, (MirTy)inst->imm.a); sym_h32(ctx, inst->imm.b); sym_h32(ctx, inst->imm.c); break;
      case MI_TYPE: case MI_FIELD: if (inst->imm.a < module->type_defs.len) sym_hspan(ctx, ms_names_span(&module->names, module->type_defs.ptr[inst->imm.a].name)); sym_h32(ctx, inst->imm.b); sym_h32(ctx, inst->imm.c); break;
      case MI_TYPEMASK:
        if (inst->imm.a < module->type_defs.len) sym_hspan(ctx, ms_names_span(&module->names, module->type_defs.ptr[inst->imm.a].name));
        if (inst->imm.c == 0) { sym_h32(ctx, inst->imm.b); sym_h32(ctx, 0); }
        else { sym_h32(ctx, inst->imm.c); for (uint32_t w = 0; w < inst->imm.c && (size_t)inst->imm.b + w < module->field_masks.len; w++) sym_h32(ctx, module->field_masks.ptr[inst->imm.b + w]); }
        break;
      case MI_CASE: case MI_ALTFIELD: case MI_ALTMASK: if (inst->imm.a < module->alts.len) sym_hspan(ctx, ms_names_span(&module->names, module->alts.ptr[inst->imm.a].name)); sym_h32(ctx, inst->imm.b); sym_h32(ctx, inst->imm.c); sym_h64(ctx, (uint64_t)inst->imm.i); break;
      case MI_VTABLE: if (inst->imm.a < module->vtables.len) sym_hspan(ctx, ms_names_span(&module->names, module->vtables.ptr[inst->imm.a].name)); sym_h32(ctx, inst->imm.b); break;
      case MI_METHOD: if (inst->imm.a < module->ifaces.len) sym_hspan(ctx, ms_names_span(&module->names, module->ifaces.ptr[inst->imm.a].name)); sym_h32(ctx, inst->imm.b); break;
      case MI_NONE: sym_h32(ctx, inst->imm.a); sym_h32(ctx, inst->imm.c); break;
      default: break;
      }
    }
    sym_h8(ctx, blk->term.kind); sym_h32(ctx, blk->term.value); sym_h8(ctx, blk->term.fault);
    hash_target_shape(ctx, &blk->term.a); hash_target_shape(ctx, &blk->term.b); sym_h32(ctx, blk->term.ncases);
    for (uint32_t c = 0; c < blk->term.ncases; c++) { sym_h64(ctx, (uint64_t)blk->term.cases[c].value); hash_target_shape(ctx, &blk->term.cases[c].target); }
  }
}

typedef struct FuncCand { uint32_t index; uint8_t digest[FUNC_HASH_HEX]; bool hashed_body; } FuncCand;
static int64_t cmp_func_cand(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env; FuncCand l, r; __builtin_memcpy(&l, a, sizeof l); __builtin_memcpy(&r, b, sizeof r);
  for (size_t i = 0; i < FUNC_HASH_HEX; i++) if (l.digest[i] != r.digest[i]) return l.digest[i] < r.digest[i] ? -1 : 1;
  return (int64_t)l.index - (int64_t)r.index;
}

static void compute_func_digest(const MirModule *module, const MirFunc *func, MsSpan stem, bool include_body, const TyNameCache *tc, MsStrBuild *callee_stem, uint8_t out[FUNC_HASH_HEX]) {
  MsSha256 ctx; ms_sha256_init(&ctx); sym_hspan(&ctx, ms_span_of_text(include_body ? "ms-fn-sym-b-v1" : "ms-fn-sym-v1"));
  sym_hspan(&ctx, func->loc.file < module->files.len ? module->files.ptr[func->loc.file] : ms_span_of(NULL, 0));
  sym_hspan(&ctx, stem); hash_func_sig(&ctx, func, tc);
  if (include_body) hash_normalized_body(&ctx, module, func, tc, callee_stem);
  uint8_t full[MS_SHA256_HEX_LEN]; ms_sha256_finish_hex(&ctx, full); __builtin_memcpy(out, full, FUNC_HASH_HEX);
}

static MsSpan intern_unique_sym(MsNames *used, MsStrBuild *candidate, MsSpan prefix, char sep, MsSpan digest) {
  for (uint32_t disambig = 0;; disambig++) {
    ms_strbuild_clear(candidate); ms_strbuild_append(candidate, prefix);
    if (sep != 0) ms_strbuild_append_byte(candidate, (uint8_t)sep);
    ms_strbuild_append(candidate, digest); if (disambig > 0) ms_strbuild_printf(candidate, ".%u", disambig);
    MsName existing = 0;
    if (!ms_names_find(used, ms_strbuild_span(candidate), &existing)) { (void)ms_names_intern(used, ms_strbuild_span(candidate)); return ms_strbuild_span(candidate); }
  }
}

typedef struct NameSymPool { const MirModule *module; const TyNameCache *tc; const uint32_t *internal_ids; MsStrBuild *stems, scratch[MS_PARALLEL_MAX_WORKERS]; FuncCand *cands; } NameSymPool;

static void name_sym_worker(void *ctx, size_t worker, size_t pos) {
  NameSymPool *p = ctx; const uint32_t index = p->internal_ids[pos]; const MirFunc *func = &p->module->funcs.ptr[index]; bool generated = false;
  canonical_stem(ms_names_span(&p->module->names, func->name), func->glue || func->loc.file >= p->module->files.len, &p->stems[index], &generated);
  const bool include_body = generated || func->glue || func->kind != MFK_NORMAL || func->loc.file >= p->module->files.len;
  FuncCand c = {.index = index, .hashed_body = include_body};
  compute_func_digest(p->module, func, ms_strbuild_span(&p->stems[index]), include_body, p->tc, &p->scratch[worker], c.digest);
  p->cands[pos] = c;
}

/* Equal generated bodies still need distinct addresses. Allocation order changes between
 * clients of the same library, so give cross-file ties a source discriminator before
 * intern_unique_sym assigns numeric suffixes. This never makes two symbols aliases. */
typedef struct FuncOrigin {
  uint8_t digest[FUNC_HASH_HEX];
  uint32_t file, depth;
  bool repeated;
} FuncOrigin;

static void record_origin(FuncOrigin *origins, uint32_t *queue, uint32_t *tail, uint32_t id, uint32_t file,
                          uint32_t depth, MsSha256 *ctx) {
  FuncOrigin *origin = &origins[id];
  uint8_t hash[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(ctx, hash);
  if (origin->depth == 0) queue[(*tail)++] = id;
  else if (__builtin_memcmp(hash, origin->digest, FUNC_HASH_HEX) >= 0) return;
  origin->file = file;
  origin->depth = depth;
  __builtin_memcpy(origin->digest, hash, FUNC_HASH_HEX);
}

static void find_origins(const MirModule *module, FuncOrigin *origins, uint32_t *queue) {
  const size_t n = module->funcs.len;
  uint32_t tail = 0;
  for (size_t fi = 0; fi < n; fi++) {
    const MirFunc *fn = &module->funcs.ptr[fi];
    for (size_t b = 0; b < fn->blocks.len; b++) {
      const MirInstList insts = fn->blocks.ptr[b].insts;
      for (size_t i = 0; i < insts.len; i++) {
        const MirInst *inst = &insts.ptr[i];
        if (inst->imm.tag != MI_FUNC || inst->imm.a >= n || !origins[inst->imm.a].repeated) continue;
        const MirLoc loc = inst->loc;
        if (loc.file >= module->files.len) continue;
        MsSha256 ctx;
        ms_sha256_init(&ctx);
        sym_hspan(&ctx, module->files.ptr[loc.file]);
        sym_h32(&ctx, loc.line);
        sym_h32(&ctx, loc.col);
        record_origin(origins, queue, &tail, inst->imm.a, loc.file, 1, &ctx);
      }
    }
  }
  /* Some generated bodies refer to other helpers with no source location. Visit
   * each candidate once, resolving equal-length paths before expanding a level. */
  for (uint32_t head = 0; head < tail; head++) {
    const FuncOrigin *parent = &origins[queue[head]];
    const MirFunc *fn = &module->funcs.ptr[queue[head]];
    for (size_t b = 0; b < fn->blocks.len; b++) {
      const MirInstList insts = fn->blocks.ptr[b].insts;
      for (size_t i = 0; i < insts.len; i++) {
        const MirInst *inst = &insts.ptr[i];
        if (inst->imm.tag != MI_FUNC || inst->imm.a >= n) continue;
        const FuncOrigin *child = &origins[inst->imm.a];
        if (!child->repeated || (child->depth && child->depth <= parent->depth)) continue;
        MsSha256 ctx;
        ms_sha256_init(&ctx);
        sym_hspan(&ctx, ms_span_of(parent->digest, FUNC_HASH_HEX));
        sym_h64(&ctx, b);
        sym_h64(&ctx, i);
        record_origin(origins, queue, &tail, inst->imm.a, parent->file, parent->depth + 1, &ctx);
      }
    }
  }
}

static bool distinguish_cross_file_bodies(const MirModule *module, FuncCand *cands, uint32_t count) {
  FuncOrigin *origins = NULL;
  for (uint32_t i = 1; i < count; i++) {
    if (__builtin_memcmp(cands[i - 1].digest, cands[i].digest, FUNC_HASH_HEX) != 0) continue;
    if (origins == NULL) origins = ms_alloc_zeroed(module->funcs.len * sizeof *origins);
    origins[cands[i - 1].index].repeated = origins[cands[i].index].repeated = true;
  }
  if (origins == NULL) return false;
  uint32_t *queue = ms_alloc((size_t)count * sizeof *queue);
  find_origins(module, origins, queue);
  ms_free(queue);
  bool changed = false;
  for (uint32_t i = 0; i < count;) {
    uint32_t end = i, file = MIR_NONE;
    bool cross = false;
    while (end < count && __builtin_memcmp(cands[i].digest, cands[end].digest, FUNC_HASH_HEX) == 0) {
      const FuncOrigin *o = &origins[cands[end++].index];
      if (!o->depth) continue;
      if (file != MIR_NONE && file != o->file) cross = true;
      file = o->file;
    }
    /* Preserve local order and glue placement for collisions confined to one file. */
    for (uint32_t k = i; cross && k < end; k++) {
      const FuncOrigin *o = &origins[cands[k].index];
      if (!o->depth) continue;
      MsSha256 ctx;
      ms_sha256_init(&ctx);
      sym_hspan(&ctx, ms_span_of(cands[k].digest, FUNC_HASH_HEX));
      sym_hspan(&ctx, ms_span_of(o->digest, FUNC_HASH_HEX));
      uint8_t hash[MS_SHA256_HEX_LEN];
      ms_sha256_finish_hex(&ctx, hash);
      __builtin_memcpy(cands[k].digest, hash, FUNC_HASH_HEX);
      changed = true;
    }
    i = end;
  }
  ms_free(origins);
  return changed;
}

void mir_name_symbols(MirModule *module) {
  const uint32_t nfuncs = (uint32_t)module->funcs.len;
  TyNameCache tc = {.arena = ms_arena_new(), .len = module->types.kinds.len}; tc.names = ms_alloc((tc.len + 1) * sizeof *tc.names);
  MsStrBuild scratch = ms_strbuild_new();
  for (size_t i = 0; i < tc.len; i++) { ms_strbuild_clear(&scratch); mir_print_ty(module, (MirTy)i, &scratch); tc.names[i] = ms_arena_copy(&tc.arena, ms_strbuild_span(&scratch)); }
  ms_strbuild_free(&scratch);
  MsStrBuild *stems = ms_alloc((size_t)(nfuncs + 1) * sizeof *stems), candidate = ms_strbuild_new(), rehash_scratch = ms_strbuild_new();
  uint32_t *internal_ids = ms_alloc((size_t)(nfuncs + 1) * sizeof *internal_ids), ninternal = 0;
  FuncCand *cands = ms_alloc((size_t)(nfuncs + 1) * sizeof *cands);
  MsNames used; ms_names_init(&used); if (module->entry < nfuncs) (void)ms_names_intern(&used, ms_span_of_text(MIR_ENTRY_SYMBOL));
  for (uint32_t index = 0; index < nfuncs; index++) {
    stems[index] = ms_strbuild_new(); MirFunc *func = &module->funcs.ptr[index];
    if (func->display == MS_NAME_EMPTY) func->display = func->name;
    if (index == module->entry) func->name = mir_name(module, ms_span_of_text(MIR_ENTRY_SYMBOL));
    else if (func->linkage == ML_EXPORT || func->linkage == ML_IMPORT) (void)ms_names_intern(&used, ms_names_span(&module->names, func->name));
    else internal_ids[ninternal++] = index;
  }
  NameSymPool pool = {.module = module, .tc = &tc, .internal_ids = internal_ids, .stems = stems, .cands = cands};
  for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) pool.scratch[w] = ms_strbuild_new();
  if (module->single_thread) { for (uint32_t i = 0; i < ninternal; i++) name_sym_worker(&pool, 0, i); }
  else (void)ms_parallel_for(ninternal, 32, name_sym_worker, &pool);
  for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) ms_strbuild_free(&pool.scratch[w]);
  if (ninternal > 1) {
    ms_sort((uint8_t *)cands, ninternal, sizeof *cands, cmp_func_cand, NULL); bool rehashed = false;
    for (uint32_t i = 0; i < ninternal;) {
      uint32_t j = i + 1; while (j < ninternal && __builtin_memcmp(cands[i].digest, cands[j].digest, FUNC_HASH_HEX) == 0) j++;
      for (uint32_t k = i; j - i > 1 && k < j; k++)
        if (!cands[k].hashed_body) { const uint32_t fi = cands[k].index; compute_func_digest(module, &module->funcs.ptr[fi], ms_strbuild_span(&stems[fi]), true, &tc, &rehash_scratch, cands[k].digest); cands[k].hashed_body = rehashed = true; }
      i = j;
    }
    if (rehashed) ms_sort((uint8_t *)cands, ninternal, sizeof *cands, cmp_func_cand, NULL);
    if (distinguish_cross_file_bodies(module, cands, ninternal))
      ms_sort((uint8_t *)cands, ninternal, sizeof *cands, cmp_func_cand, NULL);
  }
  for (uint32_t k = 0; k < ninternal; k++) {
    const uint32_t fi = cands[k].index;
    MirFunc *fn = &module->funcs.ptr[fi];
    const MsSpan stem = ms_strbuild_span(&stems[fi]);
    /* A generated fallback display is also stored in fault tables and imported scopes.
     * Keep explicit source displays, but never put the lowering order in a reusable object. */
    if (fn->display == fn->name && !ms_span_equal(stem, ms_names_span(&module->names, fn->name)))
      fn->display = mir_name(module, stem);
    fn->name = mir_name(module, intern_unique_sym(&used, &candidate, stem, '.', ms_span_of(cands[k].digest, FUNC_HASH_HEX)));
  }
  for (uint32_t i = 0; i < nfuncs; i++) ms_strbuild_free(&stems[i]);
  ms_free(stems); ms_free(internal_ids); ms_free(cands); ms_names_free(&used); ms_strbuild_free(&candidate); ms_strbuild_free(&rehash_scratch); ms_free(tc.names); ms_arena_free(&tc.arena);
}

static void append_map_provenance(const MirModule *m, const MirDescMap *map, size_t nsyms, const char *prefix, MsStrBuild *prov, MsStrBuild *scratch) {
  size_t cursor = 0; MirTy key = 0; MirRef *val = NULL;
  while (mir_desc_map_next(map, &cursor, &key, &val)) {
    if (val->kind != MREF_DATA || val->index >= nsyms) continue;
    ms_strbuild_clear(scratch); mir_print_ty(m, mir_ty_unscoped(key), scratch);
    ms_strbuild_append_text(&prov[val->index], prefix); ms_strbuild_append(&prov[val->index], ms_strbuild_span(scratch)); ms_strbuild_append_byte(&prov[val->index], ';');
  }
}

typedef struct DataHashPool { const MirModule *module; const MirData *data; const MsStrBuild *prov; uint8_t (*cur)[DATA_HASH_HEX], (*next)[DATA_HASH_HEX]; size_t count; bool any_reloc[MS_PARALLEL_MAX_WORKERS]; } DataHashPool;

static void data_round0_worker(void *ctx, size_t worker, size_t i) {
  (void)worker; DataHashPool *p = ctx; const MirDataSym *sym = &p->data->syms.ptr[i];
  MsSha256 h; ms_sha256_init(&h); sym_hspan(&h, ms_span_of_text("ms-data-r0-v1")); sym_hspan(&h, ms_strbuild_span(&p->prov[i]));
  sym_h32(&h, sym->size); sym_h32(&h, sym->align); sym_h8(&h, sym->writable ? 1 : 0); sym_hspan(&h, sym->bytes); sym_h32(&h, sym->nrelocs);
  for (uint32_t r = 0; r < sym->nrelocs; r++) {
    const MirReloc *rel = &sym->relocs[r]; sym_h32(&h, rel->offset); sym_h8(&h, (uint8_t)rel->to.kind);
    if (rel->to.kind == MREF_FUNC && rel->to.index < p->module->funcs.len) sym_hspan(&h, ms_names_span(&p->module->names, p->module->funcs.ptr[rel->to.index].name));
    else if (rel->to.kind == MREF_RUNTIME) sym_hspan(&h, rel->to.runtime);
  }
  uint8_t full[MS_SHA256_HEX_LEN]; ms_sha256_finish_hex(&h, full); __builtin_memcpy(p->cur[i], full, DATA_HASH_HEX);
}

static void data_prop_worker(void *ctx, size_t worker, size_t i) {
  DataHashPool *p = ctx; const MirDataSym *sym = &p->data->syms.ptr[i];
  MsSha256 h; ms_sha256_init(&h); sym_hspan(&h, ms_span_of_text("ms-data-prop-v1")); sym_hspan(&h, ms_span_of(p->cur[i], DATA_HASH_HEX));
  for (uint32_t r = 0; r < sym->nrelocs; r++)
    if (sym->relocs[r].to.kind == MREF_DATA && sym->relocs[r].to.index < p->count) { p->any_reloc[worker] = true; sym_h32(&h, sym->relocs[r].offset); sym_hspan(&h, ms_span_of(p->cur[sym->relocs[r].to.index], DATA_HASH_HEX)); }
  uint8_t full[MS_SHA256_HEX_LEN]; ms_sha256_finish_hex(&h, full); __builtin_memcpy(p->next[i], full, DATA_HASH_HEX);
}

static void remap_id_list(MirIdList *list, const uint32_t *map, size_t count) { for (size_t i = 0; i < list->len; i++) if (list->ptr[i] < count) list->ptr[i] = map[list->ptr[i]]; }
static void remap_desc_map(MirDescMap *map, const uint32_t *m, size_t count) {
  size_t c = 0; MirTy k = 0; MirRef *v = NULL; while (mir_desc_map_next(map, &c, &k, &v)) if (v->kind == MREF_DATA && v->index < count) v->index = m[v->index];
}

void mir_data_name_symbols(MirModule *module, MirData *data) {
  if (data == NULL || data->syms.len == 0) return;
  const size_t count = data->syms.len; MsStrBuild *prov = ms_alloc(count * sizeof *prov), scratch = ms_strbuild_new();
  for (size_t i = 0; i < count; i++) prov[i] = ms_strbuild_new();
  for (size_t i = 0; i < data->vtables.len; i++) {
    const uint32_t sym = data->vtables.ptr[i];
    if (sym < count && i < module->vtables.len) { ms_strbuild_append_text(&prov[sym], "vt:"); ms_strbuild_append(&prov[sym], ms_names_span(&module->names, module->vtables.ptr[i].name)); ms_strbuild_append_byte(&prov[sym], ';'); }
  }
  for (size_t i = 0; i < data->units.len; i++) {
    const uint32_t sym = data->units.ptr[i].sym, alt = data->units.ptr[i].alt, ci = data->units.ptr[i].case_index;
    if (sym < count && alt < module->alts.len && ci < module->alts.ptr[alt].ncases) {
      ms_strbuild_append_text(&prov[sym], "unit:"); ms_strbuild_append(&prov[sym], ms_names_span(&module->names, module->alts.ptr[alt].name));
      ms_strbuild_append_byte(&prov[sym], ':'); ms_strbuild_append(&prov[sym], ms_names_span(&module->names, module->alts.ptr[alt].cases[ci].name)); ms_strbuild_append_byte(&prov[sym], ';');
    }
  }
  append_map_provenance(module, &data->descs, count, "desc:", prov, &scratch); append_map_provenance(module, &data->shapes, count, "shape:", prov, &scratch); ms_strbuild_free(&scratch);
  uint8_t (*cur)[DATA_HASH_HEX] = ms_alloc(count * sizeof *cur), (*next)[DATA_HASH_HEX] = ms_alloc(count * sizeof *next);
  DataHashPool pool = {.module = module, .data = data, .prov = prov, .cur = cur, .next = next, .count = count};
  (void)ms_parallel_for(count, 64, data_round0_worker, &pool);
  for (unsigned round = 0; round < DATA_CONVERGE_ROUNDS; round++) {
    __builtin_memset(pool.any_reloc, 0, sizeof pool.any_reloc); (void)ms_parallel_for(count, 64, data_prop_worker, &pool);
    uint8_t (*tmp)[DATA_HASH_HEX] = pool.cur; pool.cur = pool.next; pool.next = tmp;
    bool any = false; for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) any = any || pool.any_reloc[w];
    if (!any) break;
  }
  cur = pool.cur; next = pool.next; MsNames used; ms_names_init(&used); MsStrBuild candidate = ms_strbuild_new(); const MsSpan prefix = ms_span_of_text("ms.d.");
  for (size_t i = 0; i < count; i++) data->syms.ptr[i].name = ms_arena_copy(&module->arena, intern_unique_sym(&used, &candidate, prefix, 0, ms_span_of(cur[i], DATA_HASH_HEX)));
  if (count > 1) {
    MirIdSpan *order = ms_alloc(count * sizeof *order);
    for (size_t i = 0; i < count; i++) order[i] = (MirIdSpan){.id = (uint32_t)i, .name = data->syms.ptr[i].name};
    ms_sort((uint8_t *)order, count, sizeof *order, mir_cmp_id_span, NULL);
    uint32_t *old_to_new = ms_alloc(count * sizeof *old_to_new); MirDataSym *sorted = ms_alloc(count * sizeof *sorted);
    for (size_t i = 0; i < count; i++) { old_to_new[order[i].id] = (uint32_t)i; sorted[i] = data->syms.ptr[order[i].id]; }
    __builtin_memcpy(data->syms.ptr, sorted, count * sizeof *sorted); ms_free(sorted); ms_free(order);
    for (size_t i = 0; i < count; i++) for (uint32_t r = 0; r < data->syms.ptr[i].nrelocs; r++) if (data->syms.ptr[i].relocs[r].to.kind == MREF_DATA && data->syms.ptr[i].relocs[r].to.index < count) data->syms.ptr[i].relocs[r].to.index = old_to_new[data->syms.ptr[i].relocs[r].to.index];
    remap_id_list(&data->vtables, old_to_new, count); remap_id_list(&data->blobs, old_to_new, count); remap_id_list(&data->list_consts, old_to_new, count); remap_id_list(&data->strings, old_to_new, count);
    for (size_t i = 0; i < data->units.len; i++) if (data->units.ptr[i].sym < count) data->units.ptr[i].sym = old_to_new[data->units.ptr[i].sym];
    remap_desc_map(&data->descs, old_to_new, count); remap_desc_map(&data->shapes, old_to_new, count); ms_free(old_to_new);
  }
  for (size_t i = 0; i < count; i++) ms_strbuild_free(&prov[i]);
  ms_free(prov); ms_strbuild_free(&candidate); ms_names_free(&used); ms_free(cur); ms_free(next);
}
