/* compiler/mir/mir_cgu.c: see mir_cgu.h. */
#include "compiler/mir/mir_cgu.h"

#include <stdio.h>

#include "base/alloc.h"
#include "base/hash.h"
#include "base/parallel.h"
#include "base/sha256.h"
#include "base/sort.h"
#include "base/strbuild.h"

enum { GLUE_SHARDS = 8, TABLE_ID_HEX = 16 };

static int64_t cmp_span(MsSpan a, MsSpan b) {
  const size_t min = a.len < b.len ? a.len : b.len;
  for (size_t i = 0; i < min; i++) {
    if (a.ptr[i] != b.ptr[i]) {
      return a.ptr[i] < b.ptr[i] ? -1 : 1;
    }
  }
  return a.len < b.len ? -1 : (a.len > b.len ? 1 : 0);
}

typedef struct IdSpan {
  uint32_t id;
  MsSpan key;
} IdSpan;

static int64_t cmp_id_span(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  IdSpan left, right;
  __builtin_memcpy(&left, a, sizeof left);
  __builtin_memcpy(&right, b, sizeof right);
  const int64_t c = cmp_span(left.key, right.key);
  if (c != 0) return c;
  return left.id < right.id ? -1 : (left.id > right.id ? 1 : 0);
}

static uint32_t *sort_ids_by_func_name(MsArena *arena, const MirModule *module, const uint32_t *ids, uint32_t count) {
  uint32_t *out = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)count + 1);
  if (count == 0) return out;
  IdSpan *pairs = ms_alloc((size_t)count * sizeof *pairs);
  for (uint32_t i = 0; i < count; i++) {
    pairs[i] = (IdSpan){.id = ids[i], .key = ms_names_span(&module->names, module->funcs.ptr[ids[i]].name)};
  }
  ms_sort((uint8_t *)pairs, count, sizeof *pairs, cmp_id_span, NULL);
  for (uint32_t i = 0; i < count; i++) out[i] = pairs[i].id;
  ms_free(pairs);
  return out;
}

static uint32_t *sort_ids_by_extern_name(MsArena *arena, const MirModule *module, const uint32_t *ids, uint32_t count) {
  uint32_t *out = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)count + 1);
  if (count == 0) return out;
  IdSpan *pairs = ms_alloc((size_t)count * sizeof *pairs);
  for (uint32_t i = 0; i < count; i++) {
    pairs[i] = (IdSpan){.id = ids[i], .key = ms_names_span(&module->names, module->externs.ptr[ids[i]].name)};
  }
  ms_sort((uint8_t *)pairs, count, sizeof *pairs, cmp_id_span, NULL);
  for (uint32_t i = 0; i < count; i++) out[i] = pairs[i].id;
  ms_free(pairs);
  return out;
}

static uint32_t *sort_ids_by_data_name(MsArena *arena, const MirData *data, const uint32_t *ids, uint32_t count) {
  uint32_t *out = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)count + 1);
  if (count == 0) return out;
  IdSpan *pairs = ms_alloc((size_t)count * sizeof *pairs);
  for (uint32_t i = 0; i < count; i++) {
    pairs[i] = (IdSpan){.id = ids[i], .key = data->syms.ptr[ids[i]].name};
  }
  ms_sort((uint8_t *)pairs, count, sizeof *pairs, cmp_id_span, NULL);
  for (uint32_t i = 0; i < count; i++) out[i] = pairs[i].id;
  ms_free(pairs);
  return out;
}

static MsSpan make_table_symbol(MsArena *arena, MsSpan tag, bool multi) {
  if (!multi) {
    return ms_arena_copy(arena, ms_span_of_text("ms_tables"));
  }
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
  uint32_t *stamp;
  uint32_t *list;
  uint32_t count;
  uint32_t limit;
} SparseSet;

static void sparse_init(SparseSet *s, uint32_t limit) {
  s->limit = limit;
  s->count = 0;
  s->stamp = ms_alloc_zeroed(((size_t)limit + 1) * sizeof *s->stamp);
  s->list = ms_alloc(((size_t)limit + 1) * sizeof *s->list);
}

static void sparse_free(SparseSet *s) {
  ms_free(s->stamp);
  ms_free(s->list);
  *s = (SparseSet){0};
}

static inline void sparse_mark(SparseSet *s, uint32_t id, uint32_t gen) {
  if (id < s->limit && s->stamp[id] != gen) {
    s->stamp[id] = gen;
    s->list[s->count++] = id;
  }
}

typedef struct CguScratch {
  MsArena arena;
  uint32_t gen;
  uint32_t *owned_stamp;
  SparseSet ref_fn;
  SparseSet ref_ext;
  SparseSet ref_dat;
  SparseSet ref_file;
  uint32_t *ext_fn_buf;
  bool ready;
} CguScratch;

static void cgu_scratch_ensure(CguScratch *sc, uint32_t nfuncs, uint32_t nexterns, uint32_t ndata, uint32_t nfiles) {
  if (sc->ready) return;
  sc->arena = ms_arena_new();
  sc->owned_stamp = ms_alloc_zeroed(((size_t)nfuncs + 1) * sizeof *sc->owned_stamp);
  sparse_init(&sc->ref_fn, nfuncs);
  sparse_init(&sc->ref_ext, nexterns);
  sparse_init(&sc->ref_dat, ndata);
  sparse_init(&sc->ref_file, nfiles);
  sc->ext_fn_buf = ms_alloc(((size_t)nfuncs + 1) * sizeof *sc->ext_fn_buf);
  sc->ready = true;
}

static void cgu_scratch_free(CguScratch *sc) {
  if (!sc->ready) return;
  ms_free(sc->owned_stamp);
  sparse_free(&sc->ref_fn);
  sparse_free(&sc->ref_ext);
  sparse_free(&sc->ref_dat);
  sparse_free(&sc->ref_file);
  ms_free(sc->ext_fn_buf);
  sc->ready = false;
}

/* Scans one CGU's owned functions (and MirData relocs if `defines_data`) to populate its exact referenced
 * external functions, externs, static-data symbols, unit-local file list, and unit-local MirTableInfo. */
static void finalize_cgu(MsArena *arena, const MirModule *module, const MirData *data, const MirGlue *glue,
                         const MirTableInfo *full_tables, MirCgu *cgu, bool multi, CguScratch *sc) {
  const uint32_t nfuncs = (uint32_t)module->funcs.len;
  const uint32_t nexterns = (uint32_t)module->externs.len;
  const uint32_t ndata = data != NULL ? (uint32_t)data->syms.len : 0;
  const uint32_t nfiles = (uint32_t)module->files.len;

  cgu->table_symbol = make_table_symbol(arena, cgu->tag, multi);
  if (!multi) {
    cgu->files = MS_ARENA_NEW_ARRAY(arena, MsSpan, (size_t)nfiles + 1);
    cgu->nfiles = nfiles;
    cgu->file_map = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)nfiles + 1);
    for (uint32_t f = 0; f < nfiles; f++) {
      cgu->files[f] = module->files.ptr[f];
      cgu->file_map[f] = f;
    }
    if (full_tables != NULL) {
      cgu->tables = *full_tables;
    }
    return;
  }

  cgu->funcs = sort_ids_by_func_name(arena, module, cgu->funcs, cgu->nfuncs);

  cgu_scratch_ensure(sc, nfuncs, nexterns, ndata, nfiles);
  const uint32_t gen = ++sc->gen;
  sc->ref_fn.count = 0;
  sc->ref_ext.count = 0;
  sc->ref_dat.count = 0;
  sc->ref_file.count = 0;

  for (uint32_t i = 0; i < cgu->nfuncs; i++) {
    sc->owned_stamp[cgu->funcs[i]] = gen;
  }

  if (cgu->defines_main && module->entry < nfuncs) {
    sparse_mark(&sc->ref_fn, module->entry, gen);
  }
  if (cgu->defines_data && data != NULL) {
    for (uint32_t si = 0; si < ndata; si++) {
      const MirDataSym *sym = &data->syms.ptr[si];
      for (uint32_t r = 0; r < sym->nrelocs; r++) {
        if (sym->relocs[r].to.kind == MREF_FUNC) {
          sparse_mark(&sc->ref_fn, sym->relocs[r].to.index, gen);
        }
      }
    }
  }

  for (uint32_t li = 0; li < cgu->nfuncs; li++) {
    const MirFunc *fn = &module->funcs.ptr[cgu->funcs[li]];
    sparse_mark(&sc->ref_file, fn->loc.file, gen);
    for (size_t s = 0; s < fn->scopes.len; s++) {
      sparse_mark(&sc->ref_file, fn->scopes.ptr[s].file, gen);
    }
    for (size_t bi = 0; bi < fn->blocks.len; bi++) {
      const MirBlockData *blk = &fn->blocks.ptr[bi];
      sparse_mark(&sc->ref_file, blk->term_loc.file, gen);
      for (size_t ii = 0; ii < blk->insts.len; ii++) {
        const MirInst *inst = &blk->insts.ptr[ii];
        sparse_mark(&sc->ref_file, inst->loc.file, gen);
        switch ((MirOp)inst->op) {
        case MOP_Call:
        case MOP_FuncAddr:
          sparse_mark(&sc->ref_fn, inst->imm.a, gen);
          break;
        case MOP_ClosureNew: {
          const uint32_t code = inst->imm.a;
          sparse_mark(&sc->ref_fn, code, gen);
          if (glue != NULL && code < nfuncs) {
            sparse_mark(&sc->ref_fn, mir_glue_find(glue, MG_CLOSURE_CLONE, MIR_VOID, code, 0), gen);
            sparse_mark(&sc->ref_fn, mir_glue_find(glue, MG_CLOSURE_DROP, MIR_VOID, code, 0), gen);
            sparse_mark(&sc->ref_fn, mir_glue_find(glue, MG_CLOSURE_DROP_FRAMED, MIR_VOID, code, 0), gen);
          }
          break;
        }
        case MOP_CallRt:
          sparse_mark(&sc->ref_ext, inst->imm.a, gen);
          break;
        case MOP_StrLit:
          if (data != NULL && inst->imm.a < data->strings.len && data->strings.ptr[inst->imm.a] != MIR_NONE) {
            sparse_mark(&sc->ref_dat, data->strings.ptr[inst->imm.a], gen);
          }
          break;
        case MOP_BytesLit:
          if (data != NULL && inst->imm.i >= 0 && (size_t)inst->imm.i < data->blobs.len &&
              data->blobs.ptr[inst->imm.i] != MIR_NONE) {
            sparse_mark(&sc->ref_dat, data->blobs.ptr[inst->imm.i], gen);
          }
          break;
        case MOP_ListConstView:
          if (data != NULL && inst->imm.i >= 0 && (size_t)inst->imm.i < data->list_consts.len &&
              data->list_consts.ptr[inst->imm.i] != MIR_NONE) {
            sparse_mark(&sc->ref_dat, data->list_consts.ptr[inst->imm.i], gen);
          }
          break;
        case MOP_AltNew:
        case MOP_AltView:
          if (data != NULL) {
            const uint32_t unit_sym = mir_data_unit(data, inst->imm.a, inst->imm.b);
            if (unit_sym != MIR_NONE) sparse_mark(&sc->ref_dat, unit_sym, gen);
          }
          break;
        case MOP_IfaceNew:
        case MOP_IfaceBorrow:
        case MOP_IfaceIs:
          if (data != NULL && inst->imm.a < data->vtables.len) {
            sparse_mark(&sc->ref_dat, data->vtables.ptr[inst->imm.a], gen);
          }
          break;
        case MOP_TypeDesc:
          if (data != NULL) {
            const MirRef ref = mir_data_desc(data, (MirTy)inst->imm.a);
            if (ref.kind == MREF_DATA) sparse_mark(&sc->ref_dat, ref.index, gen);
          }
          break;
        case MOP_Shape:
          if (data != NULL) {
            const MirRef ref = mir_data_shape(data, (MirTy)inst->imm.a);
            if (ref.kind == MREF_DATA) sparse_mark(&sc->ref_dat, ref.index, gen);
          }
          break;
        default:
          break;
        }
      }
    }
  }

  /* Collect & canonically sort external function refs (excluding owned functions). */
  uint32_t ext_fn_count = 0;
  for (uint32_t i = 0; i < sc->ref_fn.count; i++) {
    const uint32_t fi = sc->ref_fn.list[i];
    if (sc->owned_stamp[fi] != gen) sc->ext_fn_buf[ext_fn_count++] = fi;
  }
  cgu->ref_funcs = sort_ids_by_func_name(arena, module, sc->ext_fn_buf, ext_fn_count);
  cgu->nref_funcs = ext_fn_count;

  /* Collect & sort extern refs. */
  cgu->ref_externs = sort_ids_by_extern_name(arena, module, sc->ref_ext.list, sc->ref_ext.count);
  cgu->nref_externs = sc->ref_ext.count;

  /* Collect & sort external data refs (empty when defines_data is true). */
  if (!cgu->defines_data) {
    cgu->ref_data = sort_ids_by_data_name(arena, data, sc->ref_dat.list, sc->ref_dat.count);
    cgu->nref_data = sc->ref_dat.count;
  } else {
    cgu->ref_data = MS_ARENA_NEW_ARRAY(arena, uint32_t, 1);
    cgu->nref_data = 0;
  }

  /* Build unit-local sorted file list + global->local file map. */
  const uint32_t lf_count = sc->ref_file.count;
  IdSpan *fpairs = ms_alloc(((size_t)lf_count + 1) * sizeof *fpairs);
  for (uint32_t i = 0; i < lf_count; i++) {
    const uint32_t f = sc->ref_file.list[i];
    fpairs[i] = (IdSpan){.id = f, .key = module->files.ptr[f]};
  }
  if (lf_count > 1) {
    ms_sort((uint8_t *)fpairs, lf_count, sizeof *fpairs, cmp_id_span, NULL);
  }
  cgu->files = MS_ARENA_NEW_ARRAY(arena, MsSpan, (size_t)lf_count + 1);
  cgu->nfiles = lf_count;
  cgu->file_map = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)nfiles + 1);
  for (uint32_t f = 0; f < nfiles; f++) cgu->file_map[f] = MIR_NONE;
  for (uint32_t lf = 0; lf < lf_count; lf++) {
    cgu->files[lf] = fpairs[lf].key;
    cgu->file_map[fpairs[lf].id] = lf;
  }
  ms_free(fpairs);

  /* Build unit-local MirTableInfo with local file IDs and local scope numbering. */
  if (full_tables != NULL) {
    uint32_t inlined = 0;
    for (uint32_t li = 0; li < cgu->nfuncs; li++) {
      inlined += (uint32_t)module->funcs.ptr[cgu->funcs[li]].scopes.len;
    }
    cgu->tables.nscopes = inlined + cgu->nfuncs;
    cgu->tables.display = MS_ARENA_NEW_ARRAY(arena, MsSpan, (size_t)cgu->nfuncs + 1);
    cgu->tables.scopes = MS_ARENA_NEW_ARRAY(arena, MirScope, (size_t)cgu->tables.nscopes + 1);
    uint32_t base = 0;
    for (uint32_t li = 0; li < cgu->nfuncs; li++) {
      const uint32_t gfi = cgu->funcs[li];
      const MirFunc *fn = &module->funcs.ptr[gfi];
      cgu->tables.display[li] = full_tables->display[gfi];
      for (uint32_t s = 0; s < fn->scopes.len; s++) {
        MirScope entry = fn->scopes.ptr[s];
        entry.file = entry.file < nfiles ? cgu->file_map[entry.file] : MIR_NONE;
        entry.parent = entry.parent == 0 ? 0 : base + entry.parent;
        cgu->tables.scopes[base + s] = entry;
      }
      base += (uint32_t)fn->scopes.len;
      const MsName shown = fn->display != MS_NAME_EMPTY ? fn->display : fn->name;
      const uint32_t local_f = fn->loc.file < nfiles ? cgu->file_map[fn->loc.file] : MIR_NONE;
      cgu->tables.scopes[inlined + li] = (MirScope){.name = shown, .file = local_f, .parent = 0, .call_line = 0};
    }
  }
}

typedef struct CguFinalizePool {
  const MirModule *module;
  const MirData *data;
  const MirGlue *glue;
  const MirTableInfo *full_tables;
  MirCgu *cgus;
  CguScratch scratch[MS_PARALLEL_MAX_WORKERS];
} CguFinalizePool;

static void finalize_cgu_worker(void *ctx, size_t worker, size_t u) {
  CguFinalizePool *p = ctx;
  CguScratch *sc = &p->scratch[worker];
  cgu_scratch_ensure(sc, (uint32_t)p->module->funcs.len, (uint32_t)p->module->externs.len,
                     p->data != NULL ? (uint32_t)p->data->syms.len : 0, (uint32_t)p->module->files.len);
  finalize_cgu(&sc->arena, p->module, p->data, p->glue, p->full_tables, &p->cgus[u], true, sc);
}

void mir_cgu_plan_build(const MirModule *module, const MirData *data, const MirGlue *glue,
                        const MirTableInfo *full_tables, bool single_unit, MirCguPlan *out) {
  out->arena = ms_arena_new();
  const uint32_t nfuncs = (uint32_t)module->funcs.len;
  const uint32_t nfiles = (uint32_t)module->files.len;

  /* Count distinct source files with at least one function. */
  uint32_t *file_counts = ms_alloc_zeroed(((size_t)nfiles + 1) * sizeof *file_counts);
  uint32_t distinct_files = 0;
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    const uint32_t f = module->funcs.ptr[fi].loc.file;
    if (f < nfiles) {
      if (file_counts[f] == 0) distinct_files++;
      file_counts[f]++;
    }
  }

  if (single_unit || distinct_files <= 1) {
    ms_free(file_counts);
    out->multi = false;
    out->ncgus = 1;
    out->cgus = MS_ARENA_NEW_ARRAY(&out->arena, MirCgu, 1);
    MirCgu *cgu = &out->cgus[0];
    cgu->tag = ms_arena_copy(&out->arena, ms_span_of_text("__ms_single"));
    cgu->defines_data = true;
    cgu->defines_main = module->entry != MIR_NONE;
    cgu->funcs = MS_ARENA_NEW_ARRAY(&out->arena, uint32_t, (size_t)nfuncs + 1);
    cgu->nfuncs = nfuncs;
    for (uint32_t fi = 0; fi < nfuncs; fi++) cgu->funcs[fi] = fi;
    finalize_cgu(&out->arena, module, data, glue, full_tables, cgu, false, NULL);
    return;
  }

  /* Multi-CGU per-file plan: CGU 0 = common (data + main + non-glue MIR_NONE),
   * followed by non-empty glue shards (0..GLUE_SHARDS-1), followed by file CGUs sorted by file path. */
  uint32_t common_count = 0;
  uint32_t glue_counts[GLUE_SHARDS] = {0};
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    const MirFunc *fn = &module->funcs.ptr[fi];
    if (fn->loc.file < nfiles) continue;
    if (fn->glue) {
      const uint64_t h = ms_hash_span(ms_names_span(&module->names, fn->name));
      glue_counts[h % GLUE_SHARDS]++;
    } else {
      common_count++;
    }
  }

  uint32_t glue_slot[GLUE_SHARDS];
  uint32_t next_cgu = 1; /* CGU 0 is always common/data/main */
  for (uint32_t g = 0; g < GLUE_SHARDS; g++) {
    glue_slot[g] = glue_counts[g] > 0 ? next_cgu++ : UINT32_MAX;
  }

  IdSpan *active_files = ms_alloc(((size_t)distinct_files + 1) * sizeof *active_files);
  uint32_t af = 0;
  for (uint32_t f = 0; f < nfiles; f++) {
    if (file_counts[f] > 0) {
      active_files[af++] = (IdSpan){.id = f, .key = module->files.ptr[f]};
    }
  }
  ms_sort((uint8_t *)active_files, af, sizeof *active_files, cmp_id_span, NULL);

  uint32_t *file_slot = ms_alloc(((size_t)nfiles + 1) * sizeof *file_slot);
  for (uint32_t f = 0; f < nfiles; f++) file_slot[f] = UINT32_MAX;
  for (uint32_t i = 0; i < af; i++) {
    file_slot[active_files[i].id] = next_cgu++;
  }

  out->multi = true;
  out->ncgus = next_cgu;
  out->cgus = MS_ARENA_NEW_ARRAY(&out->arena, MirCgu, out->ncgus);

  /* Initialize CGU 0 (common). */
  out->cgus[0].tag = ms_arena_copy(&out->arena, ms_span_of_text("__ms_common"));
  out->cgus[0].defines_data = true;
  out->cgus[0].defines_main = module->entry != MIR_NONE;
  out->cgus[0].funcs = MS_ARENA_NEW_ARRAY(&out->arena, uint32_t, (size_t)common_count + 1);
  out->cgus[0].nfuncs = 0;

  /* Initialize glue shard CGUs. */
  for (uint32_t g = 0; g < GLUE_SHARDS; g++) {
    if (glue_slot[g] == UINT32_MAX) continue;
    char tag_buf[32];
    const int n = snprintf(tag_buf, sizeof tag_buf, "__ms_glue_%u", g);
    MirCgu *cgu = &out->cgus[glue_slot[g]];
    cgu->tag = ms_arena_copy(&out->arena, ms_span_of((const uint8_t *)tag_buf, (size_t)n));
    cgu->funcs = MS_ARENA_NEW_ARRAY(&out->arena, uint32_t, (size_t)glue_counts[g] + 1);
    cgu->nfuncs = 0;
  }

  /* Initialize per-file CGUs. */
  for (uint32_t i = 0; i < af; i++) {
    const uint32_t f = active_files[i].id;
    MirCgu *cgu = &out->cgus[file_slot[f]];
    cgu->tag = ms_arena_copy(&out->arena, module->files.ptr[f]);
    cgu->funcs = MS_ARENA_NEW_ARRAY(&out->arena, uint32_t, (size_t)file_counts[f] + 1);
    cgu->nfuncs = 0;
  }

  /* Distribute functions to their CGUs. */
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    const MirFunc *fn = &module->funcs.ptr[fi];
    uint32_t slot = 0;
    if (fn->loc.file < nfiles) {
      slot = file_slot[fn->loc.file];
    } else if (fn->glue) {
      const uint64_t h = ms_hash_span(ms_names_span(&module->names, fn->name));
      slot = glue_slot[h % GLUE_SHARDS];
    }
    MirCgu *cgu = &out->cgus[slot];
    cgu->funcs[cgu->nfuncs++] = fi;
  }

  CguFinalizePool *pool = ms_alloc_zeroed(sizeof *pool);
  pool->module = module;
  pool->data = data;
  pool->glue = glue;
  pool->full_tables = full_tables;
  pool->cgus = out->cgus;
  (void)ms_parallel_for(out->ncgus, 4, finalize_cgu_worker, pool);
  for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) {
    if (pool->scratch[w].ready) {
      ms_arena_absorb(&out->arena, &pool->scratch[w].arena);
      cgu_scratch_free(&pool->scratch[w]);
    }
  }
  ms_free(pool);

  ms_free(file_slot);
  ms_free(active_files);
  ms_free(file_counts);
}

void mir_cgu_plan_free(MirCguPlan *plan) {
  ms_arena_free(&plan->arena);
  plan->cgus = NULL;
  plan->ncgus = 0;
  plan->multi = false;
}
