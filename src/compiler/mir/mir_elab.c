/* compiler/mir/mir_elab.c: drop elaboration: places the scope-exit cleanup of every Raw function (see
 * mir_elab.h). This file reads the scope markers, runs the move-state dataflow and drives the emitter. */
#include "compiler/mir/mir_elab.h"
#include "compiler/mir/mir_print.h"
#include <stdio.h>

#include "base/env.h"
#include "base/fatal.h"
#include "base/parallel.h"
#include "base/sort.h"

static bool is_raw(const MirFunc *func) {
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      const MirOp op = (MirOp)insts->ptr[i].op;
      if (op == MOP_ScopeBegin || op == MOP_ScopeOwn || op == MOP_ScopeEnd || op == MOP_ScopeDisown ||
          op == MOP_ScopeUnpin || op == MOP_ScopeMark) {
        return true;
      }
    }
  }
  return false;
}

/* ---- flags ---- */

/* The owners some block entry holds in a state that needs a flag. */
static MirHash flagged_owners(ElCx *cx, const ElState *entry, const bool *has) {
  MirHash maybe = {0};
  for (size_t b = 0; b < cx->f->blocks.len; b++) {
    uint32_t count = 0;
    const ElOwner *odd = has[b] ? el_odd(cx, &entry[b], &count) : NULL;
    for (uint32_t i = 0; odd != NULL && i < count; i++) {
      if (odd[i].st == EL_MAYBE || odd[i].st == EL_CLOSED_OR_MOVED) {
        (void)mh_put(cx->ma, &maybe, odd[i].v, 0);
      }
    }
  }
  return maybe;
}

/* The key of the closed-by-hand flag of each owner a join leaves possibly closed. */
static MirHash closed_keys(ElCx *cx, MirFunc *func, const ElState *entry, const bool *has) {
  MirHash keys = {0};
  for (size_t b = 0; b < func->blocks.len; b++) {
    uint32_t count = 0;
    const ElOwner *odd = has[b] ? el_odd(cx, &entry[b], &count) : NULL;
    for (uint32_t i = 0; odd != NULL && i < count; i++) {
      if ((odd[i].st == EL_MAYBE_CLOSED || odd[i].st == EL_CLOSED_OR_MOVED) && !mh_has(&keys, odd[i].v)) {
        (void)mh_put(cx->ma, &keys, odd[i].v, mir_new_value(func, MIR_BOOL));
      }
    }
  }
  return keys;
}

static void add_flag_param(ElCx *cx, MirFunc *func, uint32_t block, ElFparams *out, MirValue key, MirTy ty) {
  (void)cx;
  const MirValue param = mir_new_value(func, ty);
  mir_block_param_list_push(&func->blocks.ptr[block].params, (MirBlockParam){param, MM_BORROW});
  mir_idlist_push(&out->key, key);
  mir_idlist_push(&out->param, param);
}

/* The owners of `candidates` live on entry to `block`, in definition order. */
static uint32_t live_candidates(ElCx *cx, const ElState *entry, const uint64_t *candidates, uint32_t count,
                                ElOwner *live) {
  uint32_t found = 0;
  for (uint32_t i = 0; i < count; i++) {
    ElOwner owner = {0, (MirValue)candidates[i], 0};
    if (el_position_of(entry, owner.v, &owner.pos) && el_get(entry, owner.v, &owner.st)) {
      live[found++] = owner;
    }
  }
  (void)cx;
  if (found > 1) {
    ms_sort((uint8_t *)live, found, sizeof *live, el_owner_by_position, NULL);
  }
  return found;
}

/* The flag parameters of every block: one per flagged owner that is live on entry. Only an owner with a
 * flag, a closed flag or a handle key has a parameter, so a block looks at those instead of every owner live
 * on entry. */
static void flag_params(ElCx *cx, MirFunc *func, const ElEm *em, const MirBlock *order, uint32_t norder,
                        const ElState *entry, const bool *has, ElFparams *out) {
  MirHash all = {0};
  const MirHash *sets[2] = {&em->flagged, &em->ckeys};
  for (uint32_t s = 0; s < 2; s++) {
    const uint64_t *keys = mh_keys(cx->ma, sets[s]);
    for (uint32_t i = 0; i < sets[s]->n; i++) {
      (void)mh_put(cx->ma, &all, keys[i], 0);
    }
  }
  const uint64_t *candidates = mh_keys(cx->ma, &all);
  ElOwner *live = MS_ARENA_NEW_ARRAY(cx->ma, ElOwner, (size_t)all.n + 1);
  for (uint32_t k = 0; k < norder; k++) {
    const MirBlock block = order[k];
    if (!has[block]) {
      continue;
    }
    const uint32_t count = live_candidates(cx, &entry[block], candidates, all.n, live);
    for (uint32_t i = 0; i < count; i++) {
      uint64_t key = 0;
      if (mh_has(&em->flagged, live[i].v)) {
        add_flag_param(cx, func, block, &out[block], live[i].v, MIR_BOOL);
      }
      if ((live[i].st == EL_MAYBE_CLOSED || live[i].st == EL_CLOSED_OR_MOVED) && mh_get(&em->ckeys, live[i].v, &key)) {
        add_flag_param(cx, func, block, &out[block], (MirValue)key, MIR_BOOL);
      }
    }
  }
}

/* ---- one function ---- */

/* The owning results a `scope.unpin` names. A pin only tags such a value for a close failure: unpinned, it is the
 * live value it was before, on this path as on one that never pinned it. */
static void collect_unpin_live(ElCx *cx) {
  MirHash unpinned = {0};
  for (size_t b = 0; b < cx->f->blocks.len; b++) {
    const MirInstList *insts = &cx->f->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      if (insts->ptr[i].op == MOP_ScopeUnpin) {
        (void)mh_put(cx->ma, &unpinned, insts->ptr[i].args[0], 0);
      }
    }
  }
  for (size_t b = 0; unpinned.n > 0 && b < cx->f->blocks.len; b++) {
    const MirInstList *insts = &cx->f->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      MirMode mode = MM_BORROW;
      if (insts->ptr[i].res != MIR_NONE && mh_has(&unpinned, insts->ptr[i].res) &&
          mir_result_mode(cx->m, cx->f, &insts->ptr[i], &mode) && mode == MM_MOVE) {
        (void)mh_put(cx->ma, &cx->unpin_live, insts->ptr[i].res, 0);
      }
    }
  }
}

/* The move state on entry to every block. A flagged owner stays tracked as moved after the op consuming it, so an
 * exit on that path releases it through its flag (false there) instead of leaving the verifier an unreleased owner. */
static bool block_states(ElCx *cx, const MirBlock *order, uint32_t norder, ElState *entry, bool *has,
                         MirHash *flagged) {
  MirHash seen = {0};
  for (size_t b = 0; b < cx->f->blocks.len; b++) {
    uint32_t nparams = 0;
    const MirValue *params = el_own_params(cx, (uint32_t)b, &nparams);
    for (uint32_t i = 0; i < nparams; i++) {
      (void)mh_put(cx->ma, &cx->param_owned, params[i], 0);
    }
    const MirInstList *insts = &cx->f->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      if (insts->ptr[i].op == MOP_ScopeOwn && !mh_put(cx->ma, &seen, insts->ptr[i].args[0], 0)) {
        (void)mh_put(cx->ma, &cx->reowned, insts->ptr[i].args[0], 0);
      }
    }
  }
  collect_unpin_live(cx);
  if (!el_analyze(cx, order, norder, entry, has)) {
    return false;
  }
  MirHash maybe = flagged_owners(cx, entry, has);
  const uint64_t *keys = mh_keys(cx->ma, &maybe);
  for (uint32_t i = 0; i < maybe.n; i++) {
    (void)mh_put(cx->ma, &cx->disown_moves, keys[i], 0);
  }
  if (cx->disown_moves.n > 0) {
    if (!el_analyze(cx, order, norder, entry, has)) {
      return false;
    }
    maybe = flagged_owners(cx, entry, has);
  }
  *flagged = maybe;
  return true;
}

static void free_fparams(ElFparams *fparams, size_t count) {
  for (size_t i = 0; i < count; i++) {
    mir_idlist_free(&fparams[i].key);
    mir_idlist_free(&fparams[i].param);
  }
}

static bool function_blocks(ElCx *cx, MirFunc *func, ElEm *em) {
  MirBlock *order = NULL;
  const uint32_t norder = mir_rpo(cx->ma, func, &order);
  const size_t nblocks = func->blocks.len;
  ElState *entry = MS_ARENA_NEW_ARRAY(cx->ma, ElState, nblocks + 1);
  bool *has = MS_ARENA_NEW_ARRAY(cx->ma, bool, nblocks + 1);
  if (!block_states(cx, order, norder, entry, has, &em->flagged)) {
    return false;
  }
  em->ckeys = closed_keys(cx, func, entry, has);
  ElFparams *fparams = MS_ARENA_NEW_ARRAY(cx->ma, ElFparams, nblocks + 1);
  flag_params(cx, func, em, order, norder, entry, has, fparams);
  bool ok = true;
  for (uint32_t k = 0; k < norder && ok; k++) {
    ok = !has[order[k]] || el_emit_block(em, order[k], &entry[order[k]], fparams);
  }
  free_fparams(fparams, nblocks + 1);
  return ok;
}

static bool elaborate_function(ElCx *cx, MirModule *module, MirFunc *func) {
  if (!el_own_implicit(module, func, cx->ma)) {
    return false;
  }
  cx->f = func;
  el_tags(cx);
  ElEm em = {.cx = cx, .m = module, .f = func, .pending = MIR_NONE, .root = MIR_NONE};
  const bool ok = function_blocks(cx, func, &em);
  if (ok) {
    el_prune_undominated_drops(cx);
  }
  el_tags_free(cx);
  return ok;
}

/* ---- the pass ---- */

/* `scratch` holds what the rewrite of one function needs and is reset on return. */
static bool run_one(MirModule *module, uint32_t index, const ElCx *shared, MsArena *scratch, MsStrBuild *error) {
  MsStrBuild message = ms_strbuild_new();
  ElCx cx = *shared;
  cx.ma = scratch;
  cx.m = module;
  cx.error = &message;
  /* The function is out of the module while it is rewritten; a stand-in with its signature stays, so a
   * recursive call still reads which arguments the callee consumes. */
  MirFunc func = module->funcs.ptr[index];
  MirFunc stand_in = mir_func_stand_in(module, &func);
  module->funcs.ptr[index] = stand_in;
  const bool ok = elaborate_function(&cx, module, &func);
  module->funcs.ptr[index] = func;
  mir_func_release(&stand_in);
  if (!ok) {
    MsString dump = ms_string_empty();
    if (ms_env_get("MS_ELAB_DUMP", &dump) && ms_string_span(&dump).len != 0) { /* the function elaboration rejected */
      MsStrBuild text = ms_strbuild_new();
      for (size_t b = 0; b < func.blocks.len; b++) {
        for (size_t k = 0; k < func.blocks.ptr[b].params.len; k++) {
          ms_strbuild_printf(&text, "param %u of b%u\n", (unsigned)func.blocks.ptr[b].params.ptr[k].value, (unsigned)b);
        }
        for (size_t i = 0; i < func.blocks.ptr[b].insts.len; i++) {
          const MirInst *in = &func.blocks.ptr[b].insts.ptr[i];
          if (in->res != MIR_NONE) {
            ms_strbuild_printf(&text, "id %u = op %u in b%u\n", (unsigned)in->res, (unsigned)in->op, (unsigned)b);
          }
        }
      }
      mir_print_func(module, &func, &text);
      (void)fwrite(ms_strbuild_span(&text).ptr, 1, ms_strbuild_span(&text).len, stderr);
      ms_strbuild_free(&text);
    }
    ms_string_release(&dump);
    ms_strbuild_append(error, ms_names_span(&module->names, func.name));
    ms_strbuild_append_text(error, ": ");
    ms_strbuild_append(error, ms_strbuild_span(&message));
  }
  ms_strbuild_free(&message);
  ms_arena_reset(scratch);
  return ok;
}

/* Declares the runtime entries scope closing calls. */
static void declare_runtime(MirModule *module, ElCx *shared) {
  shared->shield_enter = mir_extern_get(module, ms_span_of_text("msrt_shield_enter"), NULL, 0, MIR_VOID, true,
                                        MR_SHIELD_ENTER);
  shared->shield_exit = mir_extern_get(module, ms_span_of_text("msrt_shield_exit"), NULL, 0, MIR_VOID, true,
                                       MR_SHIELD_EXIT);
}

/* Collects the indices of Raw functions and whether any Raw function closes by hand or by a closing owner. */
static uint32_t scan_raw(const MirModule *module, uint32_t *raw_ids, bool *closes) {
  uint32_t nraw = 0;
  for (size_t index = 0; index < module->funcs.len; index++) {
    const MirFunc *func = &module->funcs.ptr[index];
    if (!is_raw(func)) {
      continue;
    }
    raw_ids[nraw++] = (uint32_t)index;
    for (size_t b = 0; !*closes && b < func->blocks.len; b++) {
      const MirInstList *insts = &func->blocks.ptr[b].insts;
      for (size_t i = 0; i < insts->len; i++) {
        if (insts->ptr[i].op == MOP_ScopeOwn && insts->ptr[i].imm.b >= 1) {
          *closes = true;
          break;
        }
      }
    }
  }
  return nraw;
}

typedef struct ElabPool {
  const MirModule *module;
  const ElCx *shared;
  MirFunc *work;
  bool *oks;
  MsStrBuild *errors;
  MirModule views[MS_PARALLEL_MAX_WORKERS];
  MsArena scratches[MS_PARALLEL_MAX_WORKERS];
  bool started[MS_PARALLEL_MAX_WORKERS];
} ElabPool;

static void elab_worker(void *context, size_t worker, size_t idx) {
  ElabPool *pool = context;
  if (!pool->started[worker]) {
    pool->views[worker] = *pool->module;
    pool->views[worker].arena = ms_arena_new();
    pool->scratches[worker] = ms_arena_new();
    pool->started[worker] = true;
  }
  MirModule *view = &pool->views[worker];
  MsArena *scratch = &pool->scratches[worker];
  MsStrBuild message = ms_strbuild_new();
  ElCx cx = *pool->shared;
  cx.ma = scratch;
  cx.m = view;
  cx.error = &message;
  /* `pool->module->funcs.ptr` stays untouched while `work[idx]` is rewritten, so recursive or sibling
   * calls read the original function signatures without a stand-in or data race. */
  const bool ok = elaborate_function(&cx, view, &pool->work[idx]);
  pool->oks[idx] = ok;
  if (!ok) {
    ms_strbuild_append(&pool->errors[idx], ms_names_span(&view->names, pool->work[idx].name));
    ms_strbuild_append_text(&pool->errors[idx], ": ");
    ms_strbuild_append(&pool->errors[idx], ms_strbuild_span(&message));
  }
  ms_strbuild_free(&message);
  ms_arena_reset(scratch);
}

bool mir_elaborate(MirModule *module, MsStrBuild *error) {
  ElCx shared = {.close = module->close,
                 .shield_enter = MIR_NONE,
                 .shield_exit = MIR_NONE};
  MsArena top = ms_arena_new();
  uint32_t *raw_ids = MS_ARENA_NEW_ARRAY(&top, uint32_t, module->funcs.len + 1);
  bool closes = false;
  const uint32_t nraw = scan_raw(module, raw_ids, &closes);
  if (nraw == 0) {
    ms_arena_free(&top);
    return true;
  }
  if (closes) {
    declare_runtime(module, &shared);
  }
  MsString dump = ms_string_empty();
  const bool dump_on = ms_env_get("MS_ELAB_DUMP", &dump) && ms_string_span(&dump).len != 0;
  ms_string_release(&dump);
  bool ok = true;
  if (nraw < 8 || dump_on) {
    MsArena scratch = ms_arena_new();
    for (uint32_t k = 0; k < nraw && ok; k++) {
      ok = run_one(module, raw_ids[k], &shared, &scratch, error);
    }
    ms_arena_free(&scratch);
  } else {
    ElabPool *pool = MS_ARENA_NEW(&top, ElabPool);
    pool->module = module;
    pool->shared = &shared;
    pool->work = MS_ARENA_NEW_ARRAY(&top, MirFunc, nraw);
    pool->oks = MS_ARENA_NEW_ARRAY(&top, bool, nraw);
    pool->errors = MS_ARENA_NEW_ARRAY(&top, MsStrBuild, nraw);
    for (uint32_t k = 0; k < nraw; k++) {
      pool->work[k] = module->funcs.ptr[raw_ids[k]];
      pool->errors[k] = ms_strbuild_new();
    }
    (void)ms_parallel_for(nraw, 8, elab_worker, pool);
    for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) {
      if (!pool->started[w]) {
        continue;
      }
      ms_arena_free(&pool->scratches[w]);
      ms_arena_absorb(&module->arena, &pool->views[w].arena);
      MirModule expected = *module;
      expected.arena = pool->views[w].arena;
      if (!ms_span_equal(ms_span_of((const uint8_t *)&expected, sizeof expected),
                         ms_span_of((const uint8_t *)&pool->views[w], sizeof pool->views[w]))) {
        ms_fatal(MS_FATAL_INVARIANT, "mir_elaborate changed the module");
      }
    }
    for (uint32_t k = 0; k < nraw; k++) {
      module->funcs.ptr[raw_ids[k]] = pool->work[k];
      if (!pool->oks[k] && ok) {
        ok = false;
        ms_strbuild_append(error, ms_strbuild_span(&pool->errors[k]));
      }
      ms_strbuild_free(&pool->errors[k]);
    }
  }
  ms_arena_free(&top);
  /* The helper references are consumed: later passes renumber functions. */
  for (size_t index = 0; ok && index < module->funcs.len; index++) {
    module->funcs.ptr[index].has_slot_result = false;
    module->funcs.ptr[index].has_close_exit = false;
  }
  return ok;
}
