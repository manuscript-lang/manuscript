/* compiler/mir/mir_cgu.c: see mir_cgu.h. */
#include "compiler/mir/mir_cgu.h"
#include "compiler/mir/mir_internal.h"

#include <stdio.h>

#include "base/alloc.h"
#include "base/hash.h"
#include "base/parallel.h"
#include "base/sha256.h"
#include "base/sort.h"

enum { GLUE_SHARDS = 8, TABLE_ID_HEX = 16, SORT_FUNC = 0, SORT_EXTERN = 1, SORT_DATA = 2 };

static uint32_t *sort_ids_by_name(MsArena *arena, const MirModule *module, const MirData *data, int kind,
                                  const uint32_t *ids, uint32_t count) {
  uint32_t *out = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)count + 1);
  if (count == 0) return out;
  MirIdSpan *pairs = ms_alloc((size_t)count * sizeof *pairs);
  for (uint32_t i = 0; i < count; i++) {
    const MsSpan key = kind == SORT_FUNC   ? ms_names_span(&module->names, module->funcs.ptr[ids[i]].name)
                     : kind == SORT_EXTERN ? ms_names_span(&module->names, module->externs.ptr[ids[i]].name)
                                           : data->syms.ptr[ids[i]].name;
    pairs[i] = (MirIdSpan){.id = ids[i], .name = key};
  }
  ms_sort((uint8_t *)pairs, count, sizeof *pairs, mir_cmp_id_span, NULL);
  for (uint32_t i = 0; i < count; i++) out[i] = pairs[i].id;
  ms_free(pairs);
  return out;
}

static MsSpan make_table_symbol(MsArena *arena, MsSpan tag, bool multi) {
  if (!multi) return ms_arena_copy(arena, ms_span_of_text("ms_tables"));
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_hex(tag, full);
  MsStrBuild buf = ms_strbuild_new();
  ms_strbuild_append_text(&buf, "ms_tables_");
  ms_strbuild_append(&buf, ms_span_of(full, TABLE_ID_HEX));
  const MsSpan out = ms_arena_copy(arena, ms_strbuild_span(&buf));
  ms_strbuild_free(&buf);
  return out;
}

typedef struct SparseSet {
  uint32_t *stamp, *list;
  uint32_t count, limit;
} SparseSet;

static void sparse_init(SparseSet *s, uint32_t limit) {
  s->limit = limit; s->count = 0;
  s->stamp = ms_alloc_zeroed(((size_t)limit + 1) * sizeof *s->stamp);
  s->list = ms_alloc(((size_t)limit + 1) * sizeof *s->list);
}
static void sparse_free(SparseSet *s) { ms_free(s->stamp); ms_free(s->list); *s = (SparseSet){0}; }
static inline void sparse_mark(SparseSet *s, uint32_t id, uint32_t gen) {
  if (id < s->limit && s->stamp[id] != gen) { s->stamp[id] = gen; s->list[s->count++] = id; }
}
static void mark_id_entry(SparseSet *set, const MirIdList *ids, int64_t idx, uint32_t gen) {
  if (idx >= 0 && (size_t)idx < ids->len && ids->ptr[idx] != MIR_NONE) sparse_mark(set, ids->ptr[idx], gen);
}

typedef struct CguScratch {
  MsArena arena;
  uint32_t gen, *owned_stamp, *avail_stamp, *ext_fn_buf, *avail_buf;
  SparseSet ref_fn, ref_ext, ref_dat, ref_file;
  bool ready;
} CguScratch;

static void cgu_scratch_ensure(CguScratch *sc, uint32_t nfuncs, uint32_t nexterns, uint32_t ndata, uint32_t nfiles) {
  if (sc->ready) return;
  sc->arena = ms_arena_new();
  sc->owned_stamp = ms_alloc_zeroed(((size_t)nfuncs + 1) * sizeof *sc->owned_stamp);
  sc->avail_stamp = ms_alloc_zeroed(((size_t)nfuncs + 1) * sizeof *sc->avail_stamp);
  sparse_init(&sc->ref_fn, nfuncs); sparse_init(&sc->ref_ext, nexterns);
  sparse_init(&sc->ref_dat, ndata); sparse_init(&sc->ref_file, nfiles);
  sc->ext_fn_buf = ms_alloc(((size_t)nfuncs + 1) * sizeof *sc->ext_fn_buf);
  sc->avail_buf = ms_alloc(((size_t)nfuncs + 1) * sizeof *sc->avail_buf);
  sc->ready = true;
}

static void cgu_scratch_free(CguScratch *sc) {
  if (!sc->ready) return;
  ms_free(sc->owned_stamp);
  ms_free(sc->avail_stamp);
  sparse_free(&sc->ref_fn); sparse_free(&sc->ref_ext); sparse_free(&sc->ref_dat); sparse_free(&sc->ref_file);
  ms_free(sc->ext_fn_buf);
  ms_free(sc->avail_buf);
  sc->ready = false;
}

static void build_table_info(MsArena *arena, const MirModule *module, const uint32_t *funcs, uint32_t nfuncs,
                             const uint32_t *avail_funcs, uint32_t navail_funcs, const uint32_t *file_map,
                             const MirTableInfo *full_tables, MirTableInfo *out) {
  const uint32_t nfiles = (uint32_t)module->files.len;
  uint32_t inlined = 0;
  for (uint32_t i = 0; i < nfuncs; i++) inlined += (uint32_t)module->funcs.ptr[funcs != NULL ? funcs[i] : i].scopes.len;
  for (uint32_t i = 0; i < navail_funcs; i++) inlined += (uint32_t)module->funcs.ptr[avail_funcs[i]].scopes.len;
  out->nscopes = inlined + nfuncs + navail_funcs;
  out->first_body = inlined + 1;
  out->display = MS_ARENA_NEW_ARRAY(arena, MsSpan, (size_t)nfuncs + 1);
  out->scopes = MS_ARENA_NEW_ARRAY(arena, MirScope, (size_t)out->nscopes + 1);
  uint32_t base = 0;
  for (uint32_t i = 0; i < nfuncs; i++) {
    const uint32_t gfi = funcs != NULL ? funcs[i] : i;
    const MirFunc *fn = &module->funcs.ptr[gfi];
    const MsName shown = fn->display != MS_NAME_EMPTY ? fn->display : fn->name;
    out->display[i] = full_tables != NULL ? full_tables->display[gfi]
                                          : ms_arena_copy(arena, ms_names_span(&module->names, shown));
    for (uint32_t s = 0; s < fn->scopes.len; s++) {
      MirScope entry = fn->scopes.ptr[s];
      if (file_map != NULL) entry.file = entry.file < nfiles ? file_map[entry.file] : MIR_NONE;
      entry.parent = entry.parent == 0 ? 0 : base + entry.parent;
      out->scopes[base + s] = entry;
    }
    base += (uint32_t)fn->scopes.len;
    const uint32_t file = file_map != NULL ? (fn->loc.file < nfiles ? file_map[fn->loc.file] : MIR_NONE) : fn->loc.file;
    out->scopes[inlined + i] = (MirScope){.name = shown, .file = file};
  }
  for (uint32_t i = 0; i < navail_funcs; i++) {
    const MirFunc *fn = &module->funcs.ptr[avail_funcs[i]];
    const MsName shown = fn->display != MS_NAME_EMPTY ? fn->display : fn->name;
    for (uint32_t s = 0; s < fn->scopes.len; s++) {
      MirScope entry = fn->scopes.ptr[s];
      if (file_map != NULL) entry.file = entry.file < nfiles ? file_map[entry.file] : MIR_NONE;
      entry.parent = entry.parent == 0 ? 0 : base + entry.parent;
      out->scopes[base + s] = entry;
    }
    base += (uint32_t)fn->scopes.len;
    const uint32_t file = file_map != NULL ? (fn->loc.file < nfiles ? file_map[fn->loc.file] : MIR_NONE) : fn->loc.file;
    out->scopes[inlined + nfuncs + i] = (MirScope){.name = shown, .file = file};
  }
}

enum { AVAIL_MAX_INSTS = 60, AVAIL_BUDGET = 2000 };

static uint32_t func_inst_count(const MirFunc *fn) {
  uint32_t total = 0;
  for (size_t bi = 0; bi < fn->blocks.len; bi++) total += (uint32_t)fn->blocks.ptr[bi].insts.len;
  return total;
}

/* Marks the functions, externs, data and files one function body refers to. */
static void scan_func_refs(const MirData *data, const MirFunc *fn, uint32_t gen, CguScratch *sc) {
  sparse_mark(&sc->ref_file, fn->loc.file, gen);
  for (size_t s = 0; s < fn->scopes.len; s++) sparse_mark(&sc->ref_file, fn->scopes.ptr[s].file, gen);
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const MirBlockData *blk = &fn->blocks.ptr[bi];
    sparse_mark(&sc->ref_file, blk->term_loc.file, gen);
    for (size_t ii = 0; ii < blk->insts.len; ii++) {
      const MirInst *inst = &blk->insts.ptr[ii];
      sparse_mark(&sc->ref_file, inst->loc.file, gen);
      switch ((MirOp)inst->op) {
      case MOP_Call: case MOP_FuncAddr: sparse_mark(&sc->ref_fn, inst->imm.a, gen); break;
      case MOP_CallRt: sparse_mark(&sc->ref_ext, inst->imm.a, gen); break;
      case MOP_StrLit: if (data != NULL) mark_id_entry(&sc->ref_dat, &data->strings, inst->imm.a, gen); break;
      case MOP_BytesLit: if (data != NULL) mark_id_entry(&sc->ref_dat, &data->blobs, inst->imm.i, gen); break;
      case MOP_ListConstView: if (data != NULL) mark_id_entry(&sc->ref_dat, &data->list_consts, inst->imm.i, gen); break;
      case MOP_AltNew: case MOP_AltView:
        if (data != NULL) {
          const uint32_t u = mir_data_unit(data, inst->imm.a, inst->imm.b);
          if (u != MIR_NONE) sparse_mark(&sc->ref_dat, u, gen);
        }
        break;
      case MOP_IfaceNew: case MOP_IfaceBorrow: case MOP_IfaceIs:
        if (data != NULL) mark_id_entry(&sc->ref_dat, &data->vtables, inst->imm.a, gen);
        break;
      case MOP_TypeDesc: case MOP_Shape:
        if (data != NULL) {
          const MirRef ref = inst->op == MOP_TypeDesc ? mir_data_desc(data, (MirTy)inst->imm.a)
                                                      : mir_data_shape(data, (MirTy)inst->imm.a);
          if (ref.kind == MREF_DATA) sparse_mark(&sc->ref_dat, ref.index, gen);
        }
        break;
      default: break;
      }
    }
  }
}

static void finalize_cgu(MsArena *arena, const MirModule *module, const MirData *data,
                         const MirTableInfo *full_tables, MirCgu *cgu, bool multi, bool with_avail, CguScratch *sc) {
  const uint32_t nfuncs = (uint32_t)module->funcs.len, nexterns = (uint32_t)module->externs.len;
  const uint32_t ndata = data != NULL ? (uint32_t)data->syms.len : 0, nfiles = (uint32_t)module->files.len;
  cgu->table_symbol = make_table_symbol(arena, cgu->tag, multi);
  cgu->avail_funcs = NULL;
  cgu->navail_funcs = 0;
  if (!multi) {
    cgu->files = MS_ARENA_NEW_ARRAY(arena, MsSpan, (size_t)nfiles + 1);
    cgu->nfiles = nfiles;
    cgu->file_map = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)nfiles + 1);
    for (uint32_t f = 0; f < nfiles; f++) { cgu->files[f] = module->files.ptr[f]; cgu->file_map[f] = f; }
    if (full_tables != NULL) cgu->tables = *full_tables;
    return;
  }
  cgu->funcs = sort_ids_by_name(arena, module, data, SORT_FUNC, cgu->funcs, cgu->nfuncs);
  cgu_scratch_ensure(sc, nfuncs, nexterns, ndata, nfiles);
  const uint32_t gen = ++sc->gen;
  sc->ref_fn.count = sc->ref_ext.count = sc->ref_dat.count = sc->ref_file.count = 0;
  for (uint32_t i = 0; i < cgu->nfuncs; i++) sc->owned_stamp[cgu->funcs[i]] = gen;
  if (cgu->defines_main && module->entry < nfuncs) sparse_mark(&sc->ref_fn, module->entry, gen);
  if (cgu->defines_data && data != NULL) {
    for (uint32_t si = 0; si < ndata; si++) {
      const MirDataSym *sym = &data->syms.ptr[si];
      for (uint32_t r = 0; r < sym->nrelocs; r++) {
        if (sym->relocs[r].to.kind == MREF_FUNC) sparse_mark(&sc->ref_fn, sym->relocs[r].to.index, gen);
      }
    }
  }
  for (uint32_t li = 0; li < cgu->nfuncs; li++) scan_func_refs(data, &module->funcs.ptr[cgu->funcs[li]], gen, sc);
  /* In multi-CGU Release builds, emit small/alwaysinline external callees as `available_externally` so LLVM can
   * inline across file boundaries; bounded by a visited set and per-CGU instruction budget. Also pull in the
   * function refs of referenced read-only function-pointer tables (vtables) emitted `available_externally` so
   * LLVM can devirtualize and inline interface calls across CGUs. */
  uint32_t avail_count = 0;
  if (with_avail) {
    uint32_t budget = 0;
    uint32_t dat_cursor = (data != NULL && !cgu->defines_data) ? 0 : UINT32_MAX;
    uint32_t fn_cursor = 0;
    while (dat_cursor < sc->ref_dat.count || fn_cursor < sc->ref_fn.count) {
      while (dat_cursor < sc->ref_dat.count) {
        const MirDataSym *sym = &data->syms.ptr[sc->ref_dat.list[dat_cursor++]];
        bool only_funcs = !sym->writable && sym->nrelocs > 0;
        for (uint32_t r = 0; only_funcs && r < sym->nrelocs; r++) only_funcs = sym->relocs[r].to.kind == MREF_FUNC;
        for (uint32_t r = 0; only_funcs && r < sym->nrelocs; r++) sparse_mark(&sc->ref_fn, sym->relocs[r].to.index, gen);
      }
      while (fn_cursor < sc->ref_fn.count) {
        const uint32_t fi = sc->ref_fn.list[fn_cursor++];
        if (sc->owned_stamp[fi] == gen || sc->avail_stamp[fi] == gen) continue;
        const MirFunc *fn = &module->funcs.ptr[fi];
        if (fn->blocks.len == 0 || fn->inline_hint == MINL_NEVER) continue;
        if (fn->inline_hint != MINL_ALWAYS) {
          const uint32_t insts = func_inst_count(fn);
          if (insts > AVAIL_MAX_INSTS || budget + insts > AVAIL_BUDGET) continue;
          budget += insts;
        }
        sc->avail_stamp[fi] = gen;
        sc->avail_buf[avail_count++] = fi;
        scan_func_refs(data, fn, gen, sc);
      }
    }
  }
  cgu->avail_funcs = sort_ids_by_name(arena, module, data, SORT_FUNC, sc->avail_buf, avail_count);
  cgu->navail_funcs = avail_count;
  uint32_t ext_fn_count = 0;
  for (uint32_t i = 0; i < sc->ref_fn.count; i++) {
    const uint32_t fi = sc->ref_fn.list[i];
    if (sc->owned_stamp[fi] != gen && sc->avail_stamp[fi] != gen) sc->ext_fn_buf[ext_fn_count++] = fi;
  }
  cgu->ref_funcs = sort_ids_by_name(arena, module, data, SORT_FUNC, sc->ext_fn_buf, ext_fn_count);
  cgu->nref_funcs = ext_fn_count;
  cgu->ref_externs = sort_ids_by_name(arena, module, data, SORT_EXTERN, sc->ref_ext.list, sc->ref_ext.count);
  cgu->nref_externs = sc->ref_ext.count;
  if (!cgu->defines_data) {
    cgu->ref_data = sort_ids_by_name(arena, module, data, SORT_DATA, sc->ref_dat.list, sc->ref_dat.count);
    cgu->nref_data = sc->ref_dat.count;
  } else {
    cgu->ref_data = MS_ARENA_NEW_ARRAY(arena, uint32_t, 1);
    cgu->nref_data = 0;
  }
  const uint32_t lf_count = sc->ref_file.count;
  MirIdSpan *fpairs = ms_alloc(((size_t)lf_count + 1) * sizeof *fpairs);
  for (uint32_t i = 0; i < lf_count; i++) {
    const uint32_t f = sc->ref_file.list[i];
    fpairs[i] = (MirIdSpan){.id = f, .name = module->files.ptr[f]};
  }
  if (lf_count > 1) ms_sort((uint8_t *)fpairs, lf_count, sizeof *fpairs, mir_cmp_id_span, NULL);
  cgu->files = MS_ARENA_NEW_ARRAY(arena, MsSpan, (size_t)lf_count + 1);
  cgu->nfiles = lf_count;
  cgu->file_map = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)nfiles + 1);
  for (uint32_t f = 0; f < nfiles; f++) cgu->file_map[f] = MIR_NONE;
  for (uint32_t lf = 0; lf < lf_count; lf++) { cgu->files[lf] = fpairs[lf].name; cgu->file_map[fpairs[lf].id] = lf; }
  ms_free(fpairs);
  if (full_tables != NULL) build_table_info(arena, module, cgu->funcs, cgu->nfuncs, cgu->avail_funcs, cgu->navail_funcs, cgu->file_map, full_tables,
                     &cgu->tables);
}

typedef struct CguFinalizePool {
  const MirModule *module;
  const MirData *data;
  const MirTableInfo *full_tables;
  MirCgu *cgus;
  bool with_avail;
  CguScratch scratch[MS_PARALLEL_MAX_WORKERS];
} CguFinalizePool;

static void finalize_cgu_worker(void *ctx, size_t worker, size_t u) {
  CguFinalizePool *p = ctx;
  CguScratch *sc = &p->scratch[worker];
  cgu_scratch_ensure(sc, (uint32_t)p->module->funcs.len, (uint32_t)p->module->externs.len,
                     p->data != NULL ? (uint32_t)p->data->syms.len : 0, (uint32_t)p->module->files.len);
  finalize_cgu(&sc->arena, p->module, p->data, p->full_tables, &p->cgus[u], true, p->with_avail, sc);
}

void mir_cgu_plan_build(const MirModule *module, const MirData *data, const MirTableInfo *full_tables, bool single_unit,
                        bool with_avail, MirCguPlan *out) {
  out->arena = ms_arena_new();
  const uint32_t nfuncs = (uint32_t)module->funcs.len, nfiles = (uint32_t)module->files.len;
  uint32_t *file_counts = ms_alloc_zeroed(((size_t)nfiles + 1) * sizeof *file_counts);
  uint32_t distinct_files = 0;
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    const uint32_t f = module->funcs.ptr[fi].loc.file;
    if (f < nfiles) { if (file_counts[f] == 0) distinct_files++; file_counts[f]++; }
  }
  if (single_unit || distinct_files <= 1) {
    ms_free(file_counts);
    out->multi = false; out->ncgus = 1;
    out->cgus = MS_ARENA_NEW_ARRAY(&out->arena, MirCgu, 1);
    MirCgu *cgu = &out->cgus[0];
    cgu->tag = ms_arena_copy(&out->arena, ms_span_of_text("__ms_single"));
    cgu->defines_data = true;
    cgu->defines_main = module->entry != MIR_NONE;
    cgu->funcs = MS_ARENA_NEW_ARRAY(&out->arena, uint32_t, (size_t)nfuncs + 1);
    cgu->nfuncs = nfuncs;
    for (uint32_t fi = 0; fi < nfuncs; fi++) cgu->funcs[fi] = fi;
    finalize_cgu(&out->arena, module, data, full_tables, cgu, false, false, NULL);
    return;
  }
  uint32_t common_count = 0, glue_counts[GLUE_SHARDS] = {0}, glue_slot[GLUE_SHARDS], next_cgu = 1;
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    const MirFunc *fn = &module->funcs.ptr[fi];
    if (fn->loc.file < nfiles) continue;
    if (fn->glue) glue_counts[ms_hash_span(ms_names_span(&module->names, fn->name)) % GLUE_SHARDS]++;
    else common_count++;
  }
  for (uint32_t g = 0; g < GLUE_SHARDS; g++) glue_slot[g] = glue_counts[g] > 0 ? next_cgu++ : UINT32_MAX;
  MirIdSpan *active_files = ms_alloc(((size_t)distinct_files + 1) * sizeof *active_files);
  uint32_t af = 0;
  for (uint32_t f = 0; f < nfiles; f++) if (file_counts[f] > 0) active_files[af++] = (MirIdSpan){.id = f, .name = module->files.ptr[f]};
  ms_sort((uint8_t *)active_files, af, sizeof *active_files, mir_cmp_id_span, NULL);
  uint32_t *file_slot = ms_alloc(((size_t)nfiles + 1) * sizeof *file_slot);
  for (uint32_t f = 0; f < nfiles; f++) file_slot[f] = UINT32_MAX;
  for (uint32_t i = 0; i < af; i++) file_slot[active_files[i].id] = next_cgu++;
  out->multi = true; out->ncgus = next_cgu;
  out->cgus = MS_ARENA_NEW_ARRAY(&out->arena, MirCgu, out->ncgus);
  out->cgus[0].tag = ms_arena_copy(&out->arena, ms_span_of_text("__ms_common"));
  out->cgus[0].defines_data = true;
  out->cgus[0].defines_main = module->entry != MIR_NONE;
  out->cgus[0].funcs = MS_ARENA_NEW_ARRAY(&out->arena, uint32_t, (size_t)common_count + 1);
  for (uint32_t g = 0; g < GLUE_SHARDS; g++) {
    if (glue_slot[g] == UINT32_MAX) continue;
    char tag_buf[32];
    const int n = snprintf(tag_buf, sizeof tag_buf, "__ms_glue_%u", g);
    MirCgu *cgu = &out->cgus[glue_slot[g]];
    cgu->tag = ms_arena_copy(&out->arena, ms_span_of((const uint8_t *)tag_buf, (size_t)n));
    cgu->funcs = MS_ARENA_NEW_ARRAY(&out->arena, uint32_t, (size_t)glue_counts[g] + 1);
  }
  for (uint32_t i = 0; i < af; i++) {
    const uint32_t f = active_files[i].id;
    MirCgu *cgu = &out->cgus[file_slot[f]];
    cgu->tag = ms_arena_copy(&out->arena, module->files.ptr[f]);
    cgu->funcs = MS_ARENA_NEW_ARRAY(&out->arena, uint32_t, (size_t)file_counts[f] + 1);
  }
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    const MirFunc *fn = &module->funcs.ptr[fi];
    uint32_t slot = 0;
    if (fn->loc.file < nfiles) slot = file_slot[fn->loc.file];
    else if (fn->glue) slot = glue_slot[ms_hash_span(ms_names_span(&module->names, fn->name)) % GLUE_SHARDS];
    MirCgu *cgu = &out->cgus[slot];
    cgu->funcs[cgu->nfuncs++] = fi;
  }
  CguFinalizePool *pool = ms_alloc_zeroed(sizeof *pool);
  pool->module = module; pool->data = data; pool->full_tables = full_tables; pool->cgus = out->cgus; pool->with_avail = with_avail;
  (void)ms_parallel_for(out->ncgus, 4, finalize_cgu_worker, pool);
  for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) {
    if (pool->scratch[w].ready) { ms_arena_absorb(&out->arena, &pool->scratch[w].arena); cgu_scratch_free(&pool->scratch[w]); }
  }
  ms_free(pool); ms_free(file_slot); ms_free(active_files); ms_free(file_counts);
}

void mir_cgu_plan_build_file(const MirModule *module, const MirData *data, const MirTableInfo *full_tables, MsSpan tag,
                             bool defines_main, MirCguPlan *out) {
  out->arena = ms_arena_new();
  out->multi = true; out->ncgus = 1;
  out->cgus = MS_ARENA_NEW_ARRAY(&out->arena, MirCgu, 1);
  MirCgu *cgu = &out->cgus[0];
  cgu->tag = ms_arena_copy(&out->arena, tag);
  cgu->defines_data = true; cgu->defines_main = defines_main;
  const uint32_t nfuncs = (uint32_t)module->funcs.len;
  cgu->funcs = MS_ARENA_NEW_ARRAY(&out->arena, uint32_t, (size_t)nfuncs + 1);
  for (uint32_t fi = 0; fi < nfuncs; fi++) if (module->funcs.ptr[fi].blocks.len > 0) cgu->funcs[cgu->nfuncs++] = fi;
  CguScratch sc = {0};
  cgu_scratch_ensure(&sc, nfuncs, (uint32_t)module->externs.len,
                     data != NULL ? (uint32_t)data->syms.len : 0, (uint32_t)module->files.len);
  finalize_cgu(&out->arena, module, data, full_tables, cgu, true, false, &sc);
  cgu_scratch_free(&sc);
}

void mir_cgu_plan_free(MirCguPlan *plan) {
  ms_arena_free(&plan->arena);
  plan->cgus = NULL; plan->ncgus = 0; plan->multi = false;
}

/* ---- fault tables blob and scalar debug info ---- */

enum { TABLE_HEADER = 80, TABLE_SCOPE = 16, TABLE_FUNC = 24, TABLE_LINE = 16, TABLE_ABI_VERSION = 3 };

static uint32_t intern_table_str(MsStrBuild *strings, MsSpan text) {
  const uint32_t at = (uint32_t)ms_strbuild_length(strings);
  ms_strbuild_append(strings, text);
  ms_strbuild_append_byte(strings, 0);
  return at;
}
static uint32_t file_offset(const uint32_t *files, size_t nfiles, uint32_t file) {
  return file < nfiles ? files[file] : UINT32_MAX;
}

void mir_fault_tables_files(MsArena *arena, const MirModule *module, const MsSpan *file_list, size_t nfiles,
                            const MirFuncTable *funcs, uint32_t nfuncs, const MirScope *scopes, uint32_t nscopes,
                            MirTables *out) {
  MsStrBuild strings = ms_strbuild_new();
  uint32_t *files = MS_ARENA_NEW_ARRAY(arena, uint32_t, nfiles + 1);
  uint32_t *names = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)nfuncs + 1);
  uint32_t *scope_names = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)nscopes + 1);
  for (size_t i = 0; i < nfiles; i++) files[i] = intern_table_str(&strings, file_list[i]);
  for (uint32_t i = 0; i < nfuncs; i++) names[i] = intern_table_str(&strings, funcs[i].name);
  for (uint32_t i = 0; i < nscopes; i++) scope_names[i] = intern_table_str(&strings, ms_names_span(&module->names, scopes[i].name));
  size_t nlines = 0;
  for (uint32_t i = 0; i < nfuncs; i++) nlines += funcs[i].nranges;
  const size_t funcs_at = TABLE_HEADER, lines_at = funcs_at + (size_t)nfuncs * TABLE_FUNC;
  const size_t line_scopes_at = lines_at + nlines * TABLE_LINE;
  const size_t scopes_at = (line_scopes_at + nlines * 4 + 7) / 8 * 8;
  const size_t strings_at = scopes_at + (size_t)nscopes * TABLE_SCOPE;
  const size_t text = ms_strbuild_length(&strings);
  out->size = strings_at + text;
  out->blob = MS_ARENA_NEW_ARRAY(arena, uint8_t, out->size);
  mir_put_le32(out->blob, TABLE_ABI_VERSION);
  mir_put_le64(out->blob + 16, nfuncs); mir_put_le64(out->blob + 32, nlines);
  mir_put_le64(out->blob + 48, text); mir_put_le64(out->blob + 72, nscopes);
  for (uint32_t i = 0; i < nscopes; i++) {
    const size_t at = scopes_at + (size_t)i * TABLE_SCOPE;
    mir_put_le32(out->blob + at, scope_names[i]);
    mir_put_le32(out->blob + at + 4, file_offset(files, nfiles, scopes[i].file));
    mir_put_le32(out->blob + at + 8, scopes[i].parent);
    mir_put_le32(out->blob + at + 12, scopes[i].call_line);
  }
  if (text > 0) __builtin_memcpy(out->blob + strings_at, ms_strbuild_span(&strings).ptr, text);
  out->npcs = nfuncs + nlines;
  out->pcs = MS_ARENA_NEW_ARRAY(arena, MirTablePc, out->npcs);
  size_t npc = 0, line_at = lines_at;
  for (uint32_t i = 0; i < nfuncs; i++) {
    const MirFuncTable *fn = &funcs[i];
    const size_t at = funcs_at + (size_t)i * TABLE_FUNC;
    out->pcs[npc++] = (MirTablePc){at, i, 0};
    mir_put_le32(out->blob + at + 8, fn->size); mir_put_le32(out->blob + at + 12, names[i]);
    mir_put_le32(out->blob + at + 16, file_offset(files, nfiles, fn->file)); mir_put_le32(out->blob + at + 20, fn->line);
    for (uint32_t r = 0; r < fn->nranges; r++) {
      const MirCodeRange *entry = &fn->ranges[r];
      out->pcs[npc++] = (MirTablePc){line_at, i, entry->off};
      mir_put_le32(out->blob + line_at + 8, entry->line);
      mir_put_le32(out->blob + line_at + 12, file_offset(files, nfiles, entry->file));
      mir_put_le32(out->blob + line_scopes_at + (line_at - lines_at) / TABLE_LINE * 4, entry->scope);
      line_at += TABLE_LINE;
    }
  }
  const MirTablePointer pointers[MIR_TABLE_POINTERS] = {{8, funcs_at}, {24, lines_at}, {40, strings_at},
                                                        {56, line_scopes_at}, {64, scopes_at}};
  __builtin_memcpy(out->pointers, pointers, sizeof pointers);
  ms_strbuild_free(&strings);
}

void mir_table_info(MsArena *arena, const MirModule *module, MirTableInfo *out) {
  build_table_info(arena, module, NULL, (uint32_t)module->funcs.len, NULL, 0, NULL, NULL, out);
}

enum { DW_BOOLEAN = 2, DW_FLOAT = 4, DW_SIGNED = 5, DW_UNSIGNED = 7 };
bool mir_debug_scalar(const MirModule *module, MirTy ty, const char **name, uint32_t *bits, uint32_t *encoding) {
  static const struct { uint32_t kind; const char *name; uint32_t bits, enc; } tbl[] = {
    {MK_BOOL, "Bool", 8, DW_BOOLEAN}, {MK_INT, "Int", 64, DW_SIGNED}, {MK_FLOAT, "Float", 64, DW_FLOAT},
    {MK_INT8, "Int8", 8, DW_SIGNED}, {MK_INT16, "Int16", 16, DW_SIGNED}, {MK_INT32, "Int32", 32, DW_SIGNED},
    {MK_FLOAT32, "Float32", 32, DW_FLOAT}, {MK_UINT8, "UInt8", 8, DW_UNSIGNED}, {MK_UINT16, "UInt16", 16, DW_UNSIGNED},
    {MK_UINT32, "UInt32", 32, DW_UNSIGNED}, {MK_UINT64, "UInt64", 64, DW_UNSIGNED},
  };
  const uint32_t kind = mir_ty_data(module, ty)->kind;
  for (size_t i = 0; i < MS_COUNT_OF(tbl); i++) {
    if (tbl[i].kind == kind) { *name = tbl[i].name; *bits = tbl[i].bits; *encoding = tbl[i].enc; return true; }
  }
  return false;
}
