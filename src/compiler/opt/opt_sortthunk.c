/* opt_sortthunk.c: points a sort's thunk at its comparator directly, so LLVM inlines the comparison. */
#include "compiler/opt/opt_internal.h"

/* ---- sort-thunk specialization (direct comparator call, LLVM inlines) ---- */

typedef struct SgSortEdit {
  uint32_t block, inst, arg;
  uint32_t thunk, code;
} SgSortEdit;

static bool sg_specialized_thunk(MirModule *m, uint32_t thunk, uint32_t g, MirFunc *t) {
  const MirFunc *code = &m->funcs.ptr[g];
  if (code->kind != MFK_CLOSURE || code->inline_hint == MINL_NEVER) {
    return false;
  }
  opt_func_deep_clone(m, &m->funcs.ptr[thunk], t);
  t->linkage = ML_INTERNAL;
  const MsSpan name = ms_names_span(&m->names, code->name);
  MsStrBuild full = ms_strbuild_new();
  ms_strbuild_append_text(&full, "sort.cmp.");
  ms_strbuild_append(&full, name);
  t->name = mir_name(m, ms_strbuild_span(&full));
  ms_strbuild_free(&full);
  t->sort = MSORT_SPECIALIZED;
  MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, (size_t)t->nparams + 1);
  __builtin_memcpy(params, t->params, sizeof(MirParam) * t->nparams);
  params[0].ty = MIR_PTR;
  t->params = params;
  const MirValue env = t->blocks.ptr[0].params.ptr[0].value;
  t->values.ptr[env] = MIR_PTR;
  for (uint32_t bi = 0; bi < t->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < t->blocks.ptr[bi].insts.len; ii++) {
      MirInst *call = &t->blocks.ptr[bi].insts.ptr[ii];
      if (call->op != MOP_CallInd || call->args[0] != env) {
        continue;
      }
      call->op = MOP_Call;
      call->imm = (MirImm){.tag = MI_FUNC, .a = g};
      return true;
    }
  }
  mir_func_release(t);
  return false;
}

static bool sg_sort_scan(MsArena *arena, const MirModule *m, const MirFunc *f, uint32_t **thunks,
                         uint32_t **codes) {
  *thunks = MS_ARENA_NEW_ARRAY(arena, uint32_t, f->values.len);
  *codes = MS_ARENA_NEW_ARRAY(arena, uint32_t, f->values.len);
  __builtin_memset(*thunks, 0xff, sizeof(uint32_t) * f->values.len);
  __builtin_memset(*codes, 0xff, sizeof(uint32_t) * f->values.len);
  bool any_thunk = false, any_code = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (in->res == MIR_NONE || in->imm.tag != MI_FUNC) {
        continue;
      }
      if (in->op == MOP_ClosureNew) {
        (*codes)[in->res] = in->imm.a;
        any_code = true;
      } else if (in->op == MOP_FuncAddr && m->funcs.ptr[in->imm.a].sort == MSORT_GENERIC) {
        (*thunks)[in->res] = in->imm.a;
        any_thunk = true;
      }
    }
  }
  return any_thunk && any_code;
}

static uint32_t sg_sort_edits(MsArena *arena, const MirFunc *f, const uint32_t *thunks,
                              const uint32_t *codes, SgSortEdit **out) {
  uint32_t n = 0, bound = 0;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      bound += f->blocks.ptr[b].insts.ptr[i].nargs;
    }
  }
  *out = MS_ARENA_NEW_ARRAY(arena, SgSortEdit, (size_t)bound + 1);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      for (uint32_t w = 0; in->op == MOP_CallRt && w + 1 < in->nargs; w++) {
        if (thunks[in->args[w]] != MIR_NONE && codes[in->args[w + 1]] != MIR_NONE) {
          (*out)[n++] = (SgSortEdit){b, i, w, thunks[in->args[w]], codes[in->args[w + 1]]};
        }
      }
    }
  }
  return n;
}

static void sg_sort_retarget(MirFunc *f, const SgSortEdit *e, uint32_t spec) {
  MirBlockData *blk = &f->blocks.ptr[e->block];
  const MirLoc loc = blk->insts.ptr[e->inst].loc;
  const MirValue fresh = (MirValue)f->values.len;
  mir_tylist_push(&f->values, MIR_PTR);
  blk->insts.ptr[e->inst].args[e->arg] = fresh;
  MirInst addr = {.op = MOP_FuncAddr, .res = fresh, .imm = {.tag = MI_FUNC, .a = spec}, .loc = loc};
  mir_inst_list_push(&blk->insts, (MirInst){0});
  for (size_t k = blk->insts.len - 1; k > e->inst; k--) {
    blk->insts.ptr[k] = blk->insts.ptr[k - 1];
  }
  blk->insts.ptr[e->inst] = addr;
}

bool opt_sortgen_thunks(MirModule *m) {
  MsArena arena = ms_arena_new();
  OptCache made = {0};
  bool changed = false;
  const uint32_t nfuncs = (uint32_t)m->funcs.len;
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    uint32_t *thunks = NULL, *codes = NULL;
    if (!sg_sort_scan(&arena, m, &m->funcs.ptr[fi], &thunks, &codes)) {
      continue;
    }
    SgSortEdit *edits = NULL;
    const uint32_t n = sg_sort_edits(&arena, &m->funcs.ptr[fi], thunks, codes, &edits);
    /* Apply in reverse order so inserting a MOP_FuncAddr before an edit does not shift earlier indices. */
    for (uint32_t e = n; e-- > 0;) {
      const uint64_t key[2] = {edits[e].thunk, edits[e].code};
      uint32_t spec = opt_cache_get(&made, key, 2);
      MirFunc thunk;
      if (spec == MIR_NONE && !sg_specialized_thunk(m, edits[e].thunk, edits[e].code, &thunk)) {
        continue;
      }
      if (spec == MIR_NONE) {
        spec = mir_add_func(m, &thunk);
        opt_cache_put(&arena, &made, key, 2, spec);
      }
      sg_sort_retarget(&m->funcs.ptr[fi], &edits[e], spec);
      changed = true;
    }
  }
  ms_arena_free(&arena);
  return changed;
}
