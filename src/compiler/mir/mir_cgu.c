/* compiler/mir/mir_cgu.c: see mir_cgu.h. */
#include "compiler/mir/mir_cgu.h"

#include <stdio.h>

#include "base/alloc.h"
#include "base/hash.h"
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

static void mark_bit(uint8_t *bits, uint32_t id, uint32_t limit) {
  if (id < limit) {
    bits[id] = 1;
  }
}

/* Scans one CGU's owned functions (and MirData relocs if `defines_data`) to populate its exact referenced
 * external functions, externs, static-data symbols, unit-local file list, and unit-local MirTableInfo. */
static void finalize_cgu(MsArena *arena, const MirModule *module, const MirData *data, const MirGlue *glue,
                         const MirTableInfo *full_tables, MirCgu *cgu, bool multi) {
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

  uint8_t *owned_fn = ms_alloc_zeroed((size_t)nfuncs + 1);
  uint8_t *ref_fn = ms_alloc_zeroed((size_t)nfuncs + 1);
  uint8_t *ref_ext = ms_alloc_zeroed((size_t)nexterns + 1);
  uint8_t *ref_dat = ms_alloc_zeroed((size_t)ndata + 1);
  uint8_t *ref_file = ms_alloc_zeroed((size_t)nfiles + 1);

  for (uint32_t i = 0; i < cgu->nfuncs; i++) {
    owned_fn[cgu->funcs[i]] = 1;
  }

  if (cgu->defines_main && module->entry < nfuncs) {
    mark_bit(ref_fn, module->entry, nfuncs);
  }
  if (cgu->defines_data && data != NULL) {
    for (uint32_t si = 0; si < ndata; si++) {
      const MirDataSym *sym = &data->syms.ptr[si];
      for (uint32_t r = 0; r < sym->nrelocs; r++) {
        if (sym->relocs[r].to.kind == MREF_FUNC) {
          mark_bit(ref_fn, sym->relocs[r].to.index, nfuncs);
        }
      }
    }
  }

  for (uint32_t li = 0; li < cgu->nfuncs; li++) {
    const MirFunc *fn = &module->funcs.ptr[cgu->funcs[li]];
    mark_bit(ref_file, fn->loc.file, nfiles);
    for (size_t s = 0; s < fn->scopes.len; s++) {
      mark_bit(ref_file, fn->scopes.ptr[s].file, nfiles);
    }
    for (size_t bi = 0; bi < fn->blocks.len; bi++) {
      const MirBlockData *blk = &fn->blocks.ptr[bi];
      mark_bit(ref_file, blk->term_loc.file, nfiles);
      for (size_t ii = 0; ii < blk->insts.len; ii++) {
        const MirInst *inst = &blk->insts.ptr[ii];
        mark_bit(ref_file, inst->loc.file, nfiles);
        switch ((MirOp)inst->op) {
        case MOP_Call:
        case MOP_FuncAddr:
          mark_bit(ref_fn, inst->imm.a, nfuncs);
          break;
        case MOP_ClosureNew: {
          const uint32_t code = inst->imm.a;
          mark_bit(ref_fn, code, nfuncs);
          if (glue != NULL && code < nfuncs) {
            const uint32_t clone = mir_glue_find(glue, MG_CLOSURE_CLONE, MIR_VOID, code, 0);
            const uint32_t drop = mir_glue_find(glue, MG_CLOSURE_DROP, MIR_VOID, code, 0);
            const uint32_t drop_f = mir_glue_find(glue, MG_CLOSURE_DROP_FRAMED, MIR_VOID, code, 0);
            mark_bit(ref_fn, clone, nfuncs);
            mark_bit(ref_fn, drop, nfuncs);
            mark_bit(ref_fn, drop_f, nfuncs);
          }
          break;
        }
        case MOP_CallRt:
          mark_bit(ref_ext, inst->imm.a, nexterns);
          break;
        case MOP_StrLit:
          if (data != NULL && inst->imm.a < data->strings.len && data->strings.ptr[inst->imm.a] != MIR_NONE) {
            mark_bit(ref_dat, data->strings.ptr[inst->imm.a], ndata);
          }
          break;
        case MOP_BytesLit:
          if (data != NULL && inst->imm.i >= 0 && (size_t)inst->imm.i < data->blobs.len &&
              data->blobs.ptr[inst->imm.i] != MIR_NONE) {
            mark_bit(ref_dat, data->blobs.ptr[inst->imm.i], ndata);
          }
          break;
        case MOP_ListConstView:
          if (data != NULL && inst->imm.i >= 0 && (size_t)inst->imm.i < data->list_consts.len &&
              data->list_consts.ptr[inst->imm.i] != MIR_NONE) {
            mark_bit(ref_dat, data->list_consts.ptr[inst->imm.i], ndata);
          }
          break;
        case MOP_AltNew:
        case MOP_AltView:
          if (data != NULL) {
            const uint32_t unit_sym = mir_data_unit(data, inst->imm.a, inst->imm.b);
            if (unit_sym != MIR_NONE) mark_bit(ref_dat, unit_sym, ndata);
          }
          break;
        case MOP_IfaceNew:
        case MOP_IfaceBorrow:
        case MOP_IfaceIs:
          if (data != NULL && inst->imm.a < data->vtables.len) {
            mark_bit(ref_dat, data->vtables.ptr[inst->imm.a], ndata);
          }
          break;
        case MOP_TypeDesc:
          if (data != NULL) {
            const MirRef ref = mir_data_desc(data, (MirTy)inst->imm.a);
            if (ref.kind == MREF_DATA) mark_bit(ref_dat, ref.index, ndata);
          }
          break;
        case MOP_Shape:
          if (data != NULL) {
            const MirRef ref = mir_data_shape(data, (MirTy)inst->imm.a);
            if (ref.kind == MREF_DATA) mark_bit(ref_dat, ref.index, ndata);
          }
          break;
        default:
          break;
        }
      }
    }
  }

  /* Collect & canonically sort external function refs (excluding owned functions). */
  uint32_t *tmp = ms_alloc(((size_t)nfuncs + (size_t)nexterns + (size_t)ndata + 1) * sizeof *tmp);
  uint32_t count = 0;
  for (uint32_t i = 0; i < nfuncs; i++) {
    if (ref_fn[i] && !owned_fn[i]) tmp[count++] = i;
  }
  cgu->ref_funcs = sort_ids_by_func_name(arena, module, tmp, count);
  cgu->nref_funcs = count;

  /* Collect & sort extern refs. */
  count = 0;
  for (uint32_t i = 0; i < nexterns; i++) {
    if (ref_ext[i]) tmp[count++] = i;
  }
  cgu->ref_externs = sort_ids_by_extern_name(arena, module, tmp, count);
  cgu->nref_externs = count;

  /* Collect & sort external data refs (empty when defines_data is true). */
  count = 0;
  if (!cgu->defines_data) {
    for (uint32_t i = 0; i < ndata; i++) {
      if (ref_dat[i]) tmp[count++] = i;
    }
  }
  cgu->ref_data = sort_ids_by_data_name(arena, data, tmp, count);
  cgu->nref_data = count;
  ms_free(tmp);

  /* Build unit-local sorted file list + global->local file map. */
  uint32_t lf_count = 0;
  for (uint32_t f = 0; f < nfiles; f++) {
    if (ref_file[f]) lf_count++;
  }
  IdSpan *fpairs = ms_alloc(((size_t)lf_count + 1) * sizeof *fpairs);
  uint32_t fi_at = 0;
  for (uint32_t f = 0; f < nfiles; f++) {
    if (ref_file[f]) {
      fpairs[fi_at++] = (IdSpan){.id = f, .key = module->files.ptr[f]};
    }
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

  ms_free(owned_fn);
  ms_free(ref_fn);
  ms_free(ref_ext);
  ms_free(ref_dat);
  ms_free(ref_file);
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
    finalize_cgu(&out->arena, module, data, glue, full_tables, cgu, false);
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

  for (uint32_t u = 0; u < out->ncgus; u++) {
    finalize_cgu(&out->arena, module, data, glue, full_tables, &out->cgus[u], true);
  }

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
