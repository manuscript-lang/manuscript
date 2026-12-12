/* opt_closurespec.c: specializes higher-order functions on known closure arguments so LLVM inlines callbacks directly. */
#include "compiler/opt/opt_internal.h"

#include <stdio.h>

enum { CS_MAX_SPECS = 256, CS_MAX_INSTS = 2000, CS_MAX_ROUNDS = 6, CS_MAX_PARAMS = 4 };

typedef struct CsSpecInfo {
  uint32_t count;
  uint32_t param[CS_MAX_PARAMS];
  uint32_t closure[CS_MAX_PARAMS];
} CsSpecInfo;

static uint32_t cs_inst_count(const MirFunc *f) {
  uint32_t n = 0;
  for (uint32_t b = 0; b < f->blocks.len; b++) n += (uint32_t)f->blocks.ptr[b].insts.len;
  return n;
}

/* True if `closure_id` is small and makes no indirect/method/self/callee calls that could recurse if forced inline. */
static bool cs_safe_always_inline(const MirModule *m, uint32_t closure_id, uint32_t callee_id) {
  const MirFunc *f = &m->funcs.ptr[closure_id];
  if (f->inline_hint != MINL_AUTO || cs_inst_count(f) > 120) return false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (mir_call_ind(in) || mir_call_method(in)) return false;
      if (mir_call_fn(in) && (in->imm.a == closure_id || in->imm.a == callee_id)) return false;
    }
  }
  return true;
}

/* True if `f` invokes parameter `param_idx` via an indirect closure call or forwards it to another direct call. */
static bool cs_param_used_as_call(const MirFunc *f, uint32_t param_idx) {
  if (f->blocks.len == 0 || param_idx >= f->blocks.ptr[0].params.len) return false;
  const MirValue pv = f->blocks.ptr[0].params.ptr[param_idx].value;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (mir_call_ind(in) && in->nargs > 0 && in->args[0] == pv) return true;
      if (mir_call_fn(in)) {
        for (uint32_t a = 0; a < in->nargs; a++) {
          if (in->args[a] == pv) return true;
        }
      }
    }
  }
  return false;
}

static bool cs_already_specialized(const CsSpecInfo *entry, uint32_t param_idx, uint32_t closure_id) {
  for (uint32_t k = 0; k < entry->count; k++) {
    if (entry->param[k] == param_idx && entry->closure[k] == closure_id) return true;
  }
  return false;
}

static uint32_t cs_specialize(MirModule *m, uint32_t callee_id, uint32_t param_idx, uint32_t closure_id) {
  MirFunc spec;
  opt_func_deep_clone(m, &m->funcs.ptr[callee_id], &spec);
  spec.linkage = ML_INTERNAL;
  if (cs_safe_always_inline(m, closure_id, callee_id)) {
    m->funcs.ptr[closure_id].inline_hint = MINL_ALWAYS;
  }
  const MsSpan base = ms_names_span(&m->names, m->funcs.ptr[callee_id].name);
  const MsSpan cname = ms_names_span(&m->names, m->funcs.ptr[closure_id].name);
  MsStrBuild full = ms_strbuild_new();
  ms_strbuild_append(&full, base);
  ms_strbuild_printf(&full, ".cs%u.", param_idx);
  ms_strbuild_append(&full, cname);
  spec.name = mir_name(m, ms_strbuild_span(&full));
  ms_strbuild_free(&full);

  const MirValue pv = spec.blocks.ptr[0].params.ptr[param_idx].value;
  for (uint32_t b = 0; b < spec.blocks.len; b++) {
    MirBlockData *blk = &spec.blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      MirInst *in = &blk->insts.ptr[i];
      if (mir_call_ind(in) && in->nargs > 0 && in->args[0] == pv) {
        in->imm = (MirImm){.tag = MI_FUNC, .a = closure_id};
      }
    }
  }
  return mir_add_func(m, &spec);
}

bool opt_closure_spec(MirModule *m) {
  MsArena arena = ms_arena_new();
  OptCache made = {0};
  bool changed = false;
  uint32_t spec_count = 0;
  const size_t info_cap = m->funcs.len + CS_MAX_SPECS + 16;
  CsSpecInfo *info = MS_ARENA_NEW_ARRAY(&arena, CsSpecInfo, info_cap);
  __builtin_memset(info, 0, sizeof *info * info_cap);

  for (uint32_t round = 0; round < CS_MAX_ROUNDS && spec_count < CS_MAX_SPECS; round++) {
    bool round_changed = false;
    const uint32_t nfuncs = (uint32_t)m->funcs.len;
    for (uint32_t fi = 0; fi < nfuncs && spec_count < CS_MAX_SPECS; fi++) {
      const uint32_t nblocks = (uint32_t)m->funcs.ptr[fi].blocks.len;
      const uint32_t nvals = (uint32_t)m->funcs.ptr[fi].values.len;
      if (nblocks == 0 || nvals == 0) continue;
      uint32_t *known = MS_ARENA_NEW_ARRAY(&arena, uint32_t, nvals);
      __builtin_memset(known, 0xff, sizeof(uint32_t) * nvals);
      bool any = false;
      if (fi < info_cap) {
        for (uint32_t k = 0; k < info[fi].count; k++) {
          const uint32_t p = info[fi].param[k];
          if (p < m->funcs.ptr[fi].blocks.ptr[0].params.len) {
            known[m->funcs.ptr[fi].blocks.ptr[0].params.ptr[p].value] = info[fi].closure[k];
            any = true;
          }
        }
      }
      for (uint32_t b = 0; b < nblocks; b++) {
        const MirBlockData *blk = &m->funcs.ptr[fi].blocks.ptr[b];
        for (uint32_t i = 0; i < blk->insts.len; i++) {
          const MirInst *in = &blk->insts.ptr[i];
          if (in->op == MOP_ClosureNew && in->res != MIR_NONE && in->imm.tag == MI_FUNC) {
            const MirFunc *cf = &m->funcs.ptr[in->imm.a];
            if (cf->kind == MFK_CLOSURE && cf->inline_hint != MINL_NEVER) {
              known[in->res] = in->imm.a;
              any = true;
            }
          }
        }
      }
      if (!any) continue;
      for (uint32_t b = 0; b < nblocks && spec_count < CS_MAX_SPECS; b++) {
        const uint32_t ninsts = (uint32_t)m->funcs.ptr[fi].blocks.ptr[b].insts.len;
        for (uint32_t i = 0; i < ninsts && spec_count < CS_MAX_SPECS; i++) {
          const MirInst *in = &m->funcs.ptr[fi].blocks.ptr[b].insts.ptr[i];
          if (!mir_call_fn(in) || in->imm.a >= m->funcs.len) continue;
          const uint32_t callee_id = in->imm.a;
          const MirFunc *callee = &m->funcs.ptr[callee_id];
          if (callee->blocks.len == 0 || callee->inline_hint == MINL_NEVER || callee_id == fi ||
              cs_inst_count(callee) > CS_MAX_INSTS) {
            continue;
          }
          for (uint32_t a = 0; a < in->nargs && a < callee->nparams; a++) {
            const uint32_t g = known[in->args[a]];
            if (g == MIR_NONE) continue;
            if (callee_id < info_cap && cs_already_specialized(&info[callee_id], a, g)) continue;
            if (mir_ty_data(m, callee->params[a].ty)->kind != MK_FN || callee->params[a].mode != MM_BORROW) continue;
            if (!cs_param_used_as_call(callee, a)) continue;
            const uint64_t key[3] = {callee_id, a, g};
            uint32_t spec = opt_cache_get(&made, key, 3);
            if (spec == MIR_NONE) {
              spec = cs_specialize(m, callee_id, a, g);
              if (spec < info_cap) {
                if (callee_id < info_cap) info[spec] = info[callee_id];
                if (info[spec].count < CS_MAX_PARAMS) {
                  info[spec].param[info[spec].count] = a;
                  info[spec].closure[info[spec].count] = g;
                  info[spec].count++;
                }
              }
              opt_cache_put(&arena, &made, key, 3, spec);
              spec_count++;
            }
            m->funcs.ptr[fi].blocks.ptr[b].insts.ptr[i].imm.a = spec;
            round_changed = true;
            changed = true;
            break;
          }
        }
      }
    }
    if (!round_changed) break;
  }
  ms_arena_free(&arena);
  return changed;
}
