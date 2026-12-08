/* compiler/lower/lower_scope.c: ownership scopes. Lowering marks where each owned value belongs (`scope.own`)
 * and where each scope ends (`scope.end`); drop elaboration (mir_elab) turns the markers into drops, closes and
 * drop flags on the paths that still hold the value. */
#include "compiler/lower/lower_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "base/alloc.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/own/own.h"
#include "compiler/syntax/walk.h"

MsName lower_fmt_name(Lower *cx, const char *fmt, ...) {
  char stack[256];
  va_list ap, ap2;
  va_start(ap, fmt);
  va_copy(ap2, ap);
  const int need = vsnprintf(stack, sizeof stack, fmt, ap);
  va_end(ap);
  if (need < 0) {
    va_end(ap2);
    return mir_name(cx->module, ms_span_of_text(""));
  }
  if ((size_t)need < sizeof stack) {
    va_end(ap2);
    return mir_name(cx->module, ms_span_of((const uint8_t *)stack, (size_t)need));
  }
  char *heap = ms_alloc((size_t)need + 1);
  (void)vsnprintf(heap, (size_t)need + 1, fmt, ap2);
  va_end(ap2);
  const MsName name = mir_name(cx->module, ms_span_of((const uint8_t *)heap, (size_t)need));
  ms_free(heap);
  return name;
}

MsName lower_rt_type_op_name(Lower *cx, const char *prefix, MsSpan type_span, MsSpan op) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, prefix);
  for (size_t i = 0; i < type_span.len; i++) {
    const uint8_t ch = type_span.ptr[i];
    ms_strbuild_append_byte(&text, (uint8_t)(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch));
  }
  ms_strbuild_append_byte(&text, '_');
  ms_strbuild_append(&text, op);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return name;
}

/* Doubles `*items` (arena memory, so the old block is simply left) until it holds one more element than `used`. */
void *fn_grow(LowerFn *fn, void *items, uint32_t *cap, uint32_t used, size_t size) {
  const uint32_t need = used + 1;
  if (need <= *cap) {
    return items;
  }
  uint32_t next = *cap == 0 ? 16 : *cap * 2;
  while (next < need) {
    next *= 2;
  }
  void *fresh = ms_arena_alloc_zeroed(&fn->cx->module->arena, size * next, 16);
  if (used > 0) {
    __builtin_memcpy(fresh, items, size * used);
  }
  *cap = next;
  return fresh;
}

void fn_loop_push(LowerFn *fn, MirBlock break_to, MirBlock continue_to) {
  FN_PUSH(fn, fn->loops, fn->nloops, fn->loops_cap, ((LowerLoop){break_to, continue_to, fn->nopen}));
}

uint32_t fn_scope(const LowerFn *fn) {
  return fn->open[fn->nopen - 1];
}

uint32_t fn_scope_begin(LowerFn *fn) {
  const uint32_t id = fn->next_scope++;
  /* The parent is stored plus one so that zero means none. */
  const uint32_t parent_plus_one = fn->nopen > 0 ? fn->open[fn->nopen - 1] + 1 : 0;
  (void)mir_b_emit0(&fn->b, MOP_ScopeBegin, (MirImm){.tag = MI_SCOPE, .a = id, .b = parent_plus_one}, MIR_NONE);
  uint32_t closes_cap = fn->open_cap; /* both arrays grow together, from the same capacity */
  fn->open = fn_grow(fn, fn->open, &closes_cap, fn->nopen, sizeof(uint32_t));
  fn->open_closes = fn_grow(fn, fn->open_closes, &fn->open_cap, fn->nopen, sizeof(uint32_t));
  fn->open_closes[fn->nopen] = 0;
  fn->open[fn->nopen++] = id;
  return id;
}

/* The scope owns what its `var` locals hold now, which only the end of the scope can know; a record that handed a field
 * on is settled by `settle_moved_vars` once the scope's other owners are done. */
static void own_vars(LowerFn *fn, uint32_t scope) {
  for (uint32_t at = fn->nowned_vars; at > 0; at--) {
    if (fn->owned_vars[at - 1].scope != scope) {
      continue;
    }
    if (fn->owned_vars[at - 1].released || fn->owned_vars[at - 1].pinned != MIR_NONE) {
      continue; /* handed on, or already owned by the end of an inner scope */
    }
    const MirValue value = mir_b_use_var(&fn->b, fn->owned_vars[at - 1].var);
    if (fn->owned_vars[at - 1].moved == 0 && !fn->owned_vars[at - 1].leaves) {
      fn_own(fn, scope, value);
    } else {
      mir_b_disown(&fn->b, value); /* an exit before the move owned it: the settle after the scope ends takes over */
    }
  }
}

/* A record that handed a field on closes the resources it still holds, last field first, and releases the rest. It does
 * so after the scope's other owners ended: the record is declared before what it handed its field to. */
static void settle_moved_vars(LowerFn *fn, uint32_t scope, uint32_t closes_seq, bool before) {
  for (uint32_t at = fn->nowned_vars; at > 0; at--) {
    const LowerOwnedVar *entry = &fn->owned_vars[at - 1];
    if ((closes_seq != 0 && entry->seq > closes_seq) != before) {
      continue; /* settled by the other call */
    }
    if (entry->scope != scope || entry->released || entry->pinned != MIR_NONE || (entry->moved == 0 && !entry->leaves)) {
      continue;
    }
    MirValue value = mir_b_use_var(&fn->b, entry->var);
    MsTy checked = entry->checked;
    MirBlock join = 0;
    if (mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, value))->kind == MK_OPT) { /* a nullable record settles its record, if any */
      const MirValue some = mir_b_opt_is_some(&fn->b, value);
      const MirBlock present = mir_b_new_block(&fn->b), absent = mir_b_new_block(&fn->b);
      join = mir_b_new_block(&fn->b);
      mir_b_cond(&fn->b, some, present, absent);
      mir_b_enter(&fn->b, absent);
      if (mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, value))) {
        mir_b_drop(&fn->b, value); /* nothing is in it, but the value is released */
      }
      mir_b_jmp(&fn->b, join);
      mir_b_enter(&fn->b, present);
      value = mir_b_opt_unbox(&fn->b, value, fn_record_ty(fn, mir_b_ty(&fn->b, value)));
      MsTyTable *types = &fn->cx->program->types;
      checked = checked != MS_TY_NONE && ms_ty_is(types, checked, MS_BUILTIN_Nullable) ? ms_ty_args(types, checked)[0] : checked;
    }
    uint32_t handled = entry->moved;
    if (entry->has_mask && checked != MS_TY_NONE) {
      const LowerPartMoves parts = {.partial = entry->partial, .bits = entry->nbits,
                                    .flag = entry->has_nmask ? mir_b_use_var(&fn->b, entry->nmask) : MIR_NONE, .inner = entry->inner};
      handled |= fn_close_left_fields(fn, value, checked, 0, NULL, entry->moved, mir_b_use_var(&fn->b, entry->mask),
                                      entry->partial != 0 ? &parts : NULL);
    }
    mir_b_type_release(&fn->b, value, mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, value))->id, handled);
    if (join != 0) {
      mir_b_jmp_enter(&fn->b, join);
    }
  }
}

bool fn_scope_own_var(LowerFn *fn, MirVar var, MsTy leaves) {
  return fn_scope_own_var_in(fn, fn_scope(fn), var, leaves);
}

bool fn_scope_own_var_in(LowerFn *fn, uint32_t scope, MirVar var, MsTy leaves) {
  const LowerOwnedVar init = {.scope = scope, .seq = ++fn->own_seq, .var = var, .checked = leaves, .leaves = leaves != MS_TY_NONE, .pinned = MIR_NONE};
  FN_PUSH(fn, fn->owned_vars, fn->nowned_vars, fn->owned_vars_cap, init);
  LowerOwnedVar *entry = &fn->owned_vars[fn->nowned_vars - 1];
  const MirTy record = fn_record_ty(fn, fn->b.vars.ptr[var].ty);
  if (record != MIR_VOID) {
    entry->mask = mir_b_declare_var(&fn->b, MIR_INT, MM_MOVE);
    entry->has_mask = true;
    mir_b_def_var(&fn->b, entry->mask, mir_b_iconst(&fn->b, 0));
    const MirTypeDef *def = &fn->cx->module->type_defs.ptr[mir_ty_data(fn->cx->module, record)->id];
    for (uint32_t at = 0; at < def->nfields && at < 8; at++) { /* a record field may hand a part of its own on */
      if (mir_ty_data(fn->cx->module, def->fields[at].ty)->kind == MK_TYPE) {
        entry->nmask = mir_b_declare_var(&fn->b, MIR_INT, MM_MOVE);
        entry->has_nmask = true;
        mir_b_def_var(&fn->b, entry->nmask, mir_b_iconst(&fn->b, 0));
        break;
      }
    }
  }
  return true;
}

bool fn_scope_var_masked(LowerFn *fn, const MsExpr *name) {
  MirVar var = 0;
  for (uint32_t at = fn->nowned_vars; at > 0 && fn_owned_local(fn, name, &var); at--) {
    if (fn->owned_vars[at - 1].var == var) {
      return fn->owned_vars[at - 1].has_mask;
    }
  }
  return false;
}

bool fn_scope_var_moved(LowerFn *fn, MirVar var, uint32_t field, MsTy checked) {
  for (uint32_t at = fn->nowned_vars; at > 0 && field < 32; at--) {
    if (fn->owned_vars[at - 1].var == var) {
      fn->owned_vars[at - 1].moved |= UINT32_C(1) << field;
      fn->owned_vars[at - 1].checked = checked;
      if (fn->owned_vars[at - 1].has_mask) { /* the path taken records the move: another path may keep the field */
        const MirVar mask = fn->owned_vars[at - 1].mask;
        const MirValue bit = mir_b_iconst(&fn->b, (int64_t)(UINT64_C(1) << field));
        mir_b_def_var(&fn->b, mask, mir_b_binop(&fn->b, MOP_Or, mir_b_use_var(&fn->b, mask), bit));
      }
      return true;
    }
  }
  return false;
}

bool fn_scope_var_moved_part(LowerFn *fn, MirVar var, uint32_t field, uint32_t part, MsTy checked, MsTy field_type) {
  for (uint32_t at = fn->nowned_vars; at > 0 && field < 8 && part < 8; at--) {
    LowerOwnedVar *entry = &fn->owned_vars[at - 1];
    if (entry->var != var || !entry->has_nmask) {
      continue;
    }
    entry->moved |= UINT32_C(1) << field;
    entry->partial |= UINT32_C(1) << field;
    entry->nbits |= UINT64_C(1) << (field * 8 + part);
    entry->checked = checked;
    entry->inner[field] = field_type;
    const MirValue bit = mir_b_iconst(&fn->b, (int64_t)(UINT64_C(1) << (field * 8 + part)));
    mir_b_def_var(&fn->b, entry->nmask, mir_b_binop(&fn->b, MOP_Or, mir_b_use_var(&fn->b, entry->nmask), bit));
    return true;
  }
  return false;
}

void fn_scope_var_released(LowerFn *fn, MirVar var, bool released) {
  for (uint32_t at = fn->nowned_vars; at > 0; at--) {
    if (fn->owned_vars[at - 1].var == var) {
      fn->owned_vars[at - 1].released = released;
      return;
    }
  }
}

/* The depth at which `scope` is open; past every depth when it is not open (it ended on a path that returned). */
static uint32_t scope_depth(const LowerFn *fn, uint32_t scope) {
  uint32_t depth = fn->nopen;
  while (depth > 0 && fn->open[depth - 1] != scope) {
    depth--;
  }
  return depth > 0 ? depth - 1 : UINT32_MAX;
}

/* Ending a scope that closes a resource can leave the function when the close fails, and the `var` locals of the scopes
 * around it are owned only where those scopes end: until then the close failure's exit would leak them. The scope
 * that is ending owns them for it. */
static void pin_outer_vars(LowerFn *fn, uint32_t depth) {
  for (uint32_t at = fn->nowned_vars; at > 0; at--) {
    LowerOwnedVar *entry = &fn->owned_vars[at - 1];
    if (entry->released || entry->moved != 0 || entry->pinned != MIR_NONE || scope_depth(fn, entry->scope) >= depth) {
      continue;
    }
    entry->pinned = mir_b_use_var(&fn->b, entry->var);
    fn_own(fn, entry->scope, entry->pinned);
  }
}

/* Ends `scope`. A pinned value whose scope stays open past `keep` is the variable's again afterwards. */
static void emit_end(LowerFn *fn, uint32_t scope, uint32_t keep) {
  own_vars(fn, scope);
  const uint32_t depth = scope_depth(fn, scope);
  if (fn->open_closes[depth]) {
    pin_outer_vars(fn, depth);
  }
  /* A close that fails leaves the function from the scope end, before any code after it. A record declared after
   * the scope's last closing owner closes before that owner, so it settles before the end and that exit has nothing
   * left to release; the others settle after it, once the scope's owners are done. */
  const uint32_t closes_seq = fn->open_closes[depth];
  settle_moved_vars(fn, scope, closes_seq, true);
  (void)mir_b_emit0(&fn->b, MOP_ScopeEnd, (MirImm){.tag = MI_SCOPE, .a = scope, .b = 0}, MIR_NONE);
  settle_moved_vars(fn, scope, closes_seq, false);
  for (uint32_t at = 0; at < fn->nowned_vars; at++) {
    LowerOwnedVar *entry = &fn->owned_vars[at];
    if (entry->pinned != MIR_NONE && scope_depth(fn, entry->scope) < keep) {
      (void)mir_b_emit1(&fn->b, MOP_ScopeUnpin, entry->pinned, mir_imm_none(), MIR_NONE);
      entry->pinned = MIR_NONE;
    }
  }
}

void fn_scope_end(LowerFn *fn) {
  if (fn->nopen == 0) {
    return;
  }
  const uint32_t depth = fn->nopen - 1;
  emit_end(fn, fn->open[depth], depth);
  fn_scope_pop(fn);
}

/* Forgets the innermost scope, whose end the paths that leave it have already emitted. */
void fn_scope_pop(LowerFn *fn) {
  const uint32_t scope = fn->open[fn->nopen - 1];
  fn->nopen--;
  while (fn->nowned_vars > 0 && fn->owned_vars[fn->nowned_vars - 1].scope == scope) {
    fn->nowned_vars--;
  }
}

/* A return puts each `var` parameter's final value back into its caller's slot. */
static void put_var_params(LowerFn *fn) {
  for (uint32_t at = 0; at < fn->nvar_params; at++) {
    const LowerVarParam *param = &fn->var_params[at];
    mir_b_store_or_put(&fn->b, param->slot, mir_b_use_var(&fn->b, param->var),
                       mir_needs_drop(fn->cx->module, param->ty));
  }
}

void fn_scope_unwind(LowerFn *fn, uint32_t keep) {
  fn_writebacks_put(fn, keep);
  if (keep == 0) {
    put_var_params(fn);
  }
  for (uint32_t depth = fn->nopen; depth > keep; depth--) {
    emit_end(fn, fn->open[depth - 1], keep);
  }
  for (uint32_t at = 0; at < fn->nowned_vars; at++) {
    fn->owned_vars[at].pinned = MIR_NONE; /* this path is over: the next one starts without the pins */
  }
}

void fn_own(LowerFn *fn, uint32_t scope, MirValue value) {
  mir_b_emit1(&fn->b, MOP_ScopeOwn, value, (MirImm){.tag = MI_SCOPE, .a = scope, .b = 0}, MIR_NONE);
}

void fn_own_result(LowerFn *fn, MirValue result) {
  if (result == MIR_NONE) {
    return;
  }
  const MirInstList *insts = &fn->b.func.blocks.ptr[fn->b.cur].insts;
  MirMode mode = MM_BORROW;
  if (insts->len == 0 || insts->ptr[insts->len - 1].res != result) {
    return; /* not a result of the last instruction: a parameter or an earlier value already has its owner */
  }
  if (mir_result_mode(fn->cx->module, &fn->b.func, &insts->ptr[insts->len - 1], &mode) && mode == MM_MOVE) {
    fn_own(fn, fn_scope(fn), result);
  }
}

MirValue fn_emit(LowerFn *fn, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty) {
  const MirValue result = fn_checked_emit(fn, op, args, nargs, imm, ty); /* a check that can fault gets its exit here */
  fn_own_result(fn, result);
  return result;
}

bool fn_is_native_view(const LowerFn *fn, MirValue value) {
  for (uint32_t at = 0; at < fn->nnative_views; at++) {
    if (fn->native_views[at] == value) {
      return true;
    }
  }
  return false;
}

bool fn_is_borrowed_view(LowerFn *fn, MirValue value) {
  if (fn_view_owner(fn, value) != MIR_NONE) {
    return true; /* a call's borrowing variant, read as the plain Result */
  }
  const MirInst *last = fn_just_made(fn, value);
  return last != NULL && last->res != MIR_NONE && mir_result_borrowed(fn->cx->module, &fn->b.func, last);
}

MirValue fn_implicit_clone_at(LowerFn *fn, MirValue value, bool own, const char *site, int line) {
  if (value == MIR_NONE) {
    return MIR_NONE;
  }
  const MirTy ty = mir_b_ty(&fn->b, value);
  if (!mir_needs_drop(fn->cx->module, ty)) {
    return value; /* a plain value is its own copy */
  }
  /* A function value never changes, so copying one is how it is shared. */
  if (mir_ty_data(fn->cx->module, ty)->kind != MK_FN) {
    const MsSpan file = fn->b.loc.file < fn->cx->module->files.len ? fn->cx->module->files.ptr[fn->b.loc.file] : ms_span_of_text("?");
    if (fn->cx->copy_probe) {
      const char *base = strrchr(site, '/') != NULL ? strrchr(site, '/') + 1 : site; /* the lowering site that copied, by file name */
      (void)fprintf(stderr, "copy-probe\t%.*s:%u:%u\t%s:%d\n", (int)file.len, (const char *)file.ptr, fn->b.loc.line, fn->b.loc.col, base, line);
    }
    (void)fn_user_fail(fn, "%.*s:%u:%u: this value would be copied implicitly, and nothing copies behind your back; borrow it (a plain parameter or `&` view reads it in place), move it at its last use, or, only if a second owner is truly needed, write `.clone()`",
                       (int)file.len, (const char *)file.ptr, fn->b.loc.line, fn->b.loc.col);
    return MIR_NONE;
  }
  return own ? fn_clone(fn, value, ty) : mir_b_clone(&fn->b, value, ty);
}

MirValue fn_relay_clone(LowerFn *fn, MirValue value) {
  return mir_b_clone(&fn->b, value, mir_b_ty(&fn->b, value));
}

bool fn_owns_result(LowerFn *fn, MirValue value) {
  if (mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, value))) {
    return fn_fresh_owner(fn, value);
  }
  const MirInst *def = mir_b_def_inst(&fn->b, value, NULL);
  return def == NULL || !mir_result_borrowed(fn->cx->module, &fn->b.func, def);
}

/* Walks `insts` back from its end to the instruction that made `value`: 1 when a scope owns it or it is a fresh result,
 * 0 when it was disowned or is a borrow, -1 when the walk did not meet it. */
static int fresh_in(const LowerFn *fn, const MirInstList *insts, MirValue value) {
  for (size_t at = insts->len; at-- > 0;) {
    const MirInst *inst = &insts->ptr[at];
    if (inst->op == MOP_ScopeDisown && inst->nargs == 1 && inst->args[0] == value) {
      return 0;
    }
    if (inst->op == MOP_ScopeOwn && inst->nargs == 1 && inst->args[0] == value) {
      return 1;
    }
    if (inst->res == value) {
      if (inst->op == MOP_OptNone) {
        return 1; /* `none` holds nothing: whoever takes it owns an empty value, so no copy is made */
      }
      MirMode mode = MM_BORROW;
      return mir_result_mode(fn->cx->module, &fn->b.func, inst, &mode) && mode == MM_MOVE;
    }
  }
  return -1;
}

bool fn_fresh_owner(LowerFn *fn, MirValue value) {
  /* Walk back to the instruction that made `value`: a call that wrote its `var` receiver back, or took other
   * values out of their slots, leaves instructions after the result (and its scope.own). An unwind site's test
   * after the result puts the continuation in a new block, so the walk goes on in the block the result is in. */
  int found = fresh_in(fn, &fn->b.func.blocks.ptr[fn->b.cur].insts, value);
  if (found < 0 && fn->site_value == value && fn->site_block != fn->b.cur) {
    found = fresh_in(fn, &fn->b.func.blocks.ptr[fn->site_block].insts, value);
  }
  if (found >= 0) {
    return found != 0;
  }
  /* Made in a block above this one (a `move` parameter, an owner declared before an `if`): the scope that owns it
   * registered it there, and a disown in a sibling block is not on this path. */
  MirBlock def_blk = MIR_NONE;
  const MirInst *def = mir_b_def_inst(&fn->b, value, &def_blk);
  if (def != NULL && def->op == MOP_OptNone && def_blk != fn->b.cur &&
      fn->b.func.blocks.ptr[def_blk].term.kind != MT_RET) {
    return true; /* `none` holds nothing, as in fresh_in */
  }
  const MirBlock own_blk = value < fn->b.own_block.len ? fn->b.own_block.ptr[value] : MIR_NONE;
  if (own_blk == MIR_NONE) {
    return false;
  }
  if (own_blk != fn->b.cur && fn->b.func.blocks.ptr[own_blk].term.kind != MT_RET) {
    return true;
  }
  /* Rare fallback: the recorded own block was cur or became MT_RET; check if another non-MT_RET block owns it. */
  for (uint32_t block = 0; block < fn->b.func.blocks.len; block++) {
    if (block == fn->b.cur || fn->b.func.blocks.ptr[block].term.kind == MT_RET) {
      continue;
    }
    const MirInstList *list = &fn->b.func.blocks.ptr[block].insts;
    for (size_t at = 0; at < list->len; at++) {
      if (list->ptr[at].op == MOP_ScopeOwn && list->ptr[at].nargs == 1 && list->ptr[at].args[0] == value) {
        return true;
      }
    }
  }
  return false;
}

uint32_t lower_ptr_reserve(Lower *cx, const char *what, uint32_t nparams, MirTy ret) {
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)nparams + 1);
  for (uint32_t at = 0; at < nparams; at++) {
    params[at] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  }
  MirFunc func;
  mir_func_init(cx->module, &func, lower_fmt_name(cx, "%s.%zu", what, (size_t)cx->module->funcs.len), params, nparams,
                ret);
  func.linkage = ML_INTERNAL;
  return mir_add_func(cx->module, &func);
}

bool lower_install_built(Lower *cx, uint32_t slot, MirBuilder *b, bool ok, MirFuncKind kind, MirLinkage linkage) {
  MirFunc built = {0};
  if (!mir_b_into_func(b, &built) || !ok) {
    mir_func_release(&built);
    return false;
  }
  MirFunc *target = &cx->module->funcs.ptr[slot];
  built.linkage = (uint8_t)linkage;
  built.kind = (uint8_t)kind;
  built.ret_borrowed = target->ret_borrowed;
  built.keeps_scoped = built.keeps_scoped || target->keeps_scoped;
  built.ret_view = built.ret_view || target->ret_view;
  if (built.display == MS_NAME_EMPTY) {
    built.display = target->display;
  }
  if (!built.closer) {
    built.closer = target->closer;
  }
  if (built.captures == NULL && target->captures != NULL) {
    built.captures = target->captures;
    built.ncaptures = target->ncaptures;
  }
  built.scoped = built.scoped || target->scoped;
  if (built.capture_closers == NULL && target->capture_closers != NULL) {
    built.capture_closers = target->capture_closers;
    built.ncapture_closers = target->ncapture_closers;
  }
  mir_func_release(target);
  *target = built;
  return true;
}

LowerSubst lower_subst_copy(MsArena *arena, LowerSubst subst) {
  if (subst.count == 0) {
    return subst;
  }
  MsTy *vars = MS_ARENA_NEW_ARRAY(arena, MsTy, subst.count * 2 + 1);
  for (size_t index = 0; index < subst.count; index++) {
    vars[index] = subst.vars[index];
    vars[subst.count + index] = subst.args[index];
  }
  return (LowerSubst){vars, vars + subst.count, subst.count};
}

uint32_t lower_rt_extern(Lower *cx, const char *name, const MirParam *params, uint32_t count, MirTy ret, bool leaf) {
  MirParam small[8];
  MirParam *copy = count == 0 ? NULL : count <= 8 ? small : MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, count);
  for (uint32_t index = 0; index < count; index++) {
    copy[index] = params[index];
  }
  const MirExtern def = {
      .name = mir_name(cx->module, ms_span_of_text(name)), .params = copy, .nparams = count, .ret = ret, .leaf = leaf};
  return mir_extern_intern(cx->module, &def);
}

uint32_t lower_drop_thunk(Lower *cx, const char *prefix, MirTy ty) {
  const MsName name = lower_fmt_name(cx, "%s.%u", prefix, (unsigned)ty);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) {
    return found;
  }
  MirBuilder b;
  const MirValue slot = lower_b_thunk_begin(cx, &b, name, MIR_PTR, MM_BORROW, MIR_VOID);
  mir_b_drop(&b, mir_b_take(&b, slot, ty));
  mir_b_ret(&b, mir_b_unit(&b));
  return lower_b_finish(&b);
}

LowerFn lower_fn_begin(Lower *cx, uint32_t module_index, const MirFunc *reserved, MirFuncKind kind, uint32_t nvars,
                       bool init_closing) {
  LowerFn fn = {.cx = cx,
                .facts = &cx->program->modules.ptr[module_index].facts,
                .module_index = module_index,
                .file = lower_file(cx, module_index),
                .ret = reserved->ret,
                .nvars = nvars};
  mir_b_init(&fn.b, cx->module, reserved->name, reserved->params, reserved->nparams, reserved->ret);
  fn.b.func.kind = (uint8_t)kind;
  fn.b.func.ret_borrowed = reserved->ret_borrowed;
  fn.b.func.captures = reserved->captures;
  fn.b.func.ncaptures = reserved->ncaptures;
  fn.b.func.loc = (MirLoc){fn.file, 0, 0, 0};
  (void)fn_scope_begin(&fn);
  if (nvars != 0 || init_closing) {
    fn.vars = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirVar, (size_t)nvars + 1);
  }
  if (init_closing) {
    fn.local_owns = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, (size_t)nvars + 1);
    fn_init_closing(&fn);
  }
  return fn;
}

bool lower_fn_finish(LowerFn *fn, uint32_t slot, bool ok, MirFuncKind kind, MirLinkage linkage, const char *err) {
  if (!lower_install_built(fn->cx, slot, &fn->b, ok && !fn->failed, kind, linkage)) {
    return !fn->failed && err != NULL ? lower_fail(fn->cx, "%s", err) : false;
  }
  return true;
}

void fn_bind_var_param(LowerFn *fn, MirVar *var_out, MirValue addr, MirTy ty) {
  const bool owns = mir_needs_drop(fn->cx->module, ty);
  const MirValue held = mir_b_load_or_take(&fn->b, addr, ty, owns);
  *var_out = mir_b_declare_var(&fn->b, ty, owns ? MM_MOVE : MM_BORROW);
  mir_b_def_var(&fn->b, *var_out, held);
  FN_PUSH(fn, fn->var_params, fn->nvar_params, fn->var_params_cap, ((LowerVarParam){*var_out, addr, ty}));
}

/* ---- unwind / fault sites (`msrt_unwinding`, `fn_unwind_exit`) ---- */

const MirInst *fn_just_made(const LowerFn *fn, MirValue value) {
  if (value == MIR_NONE) {
    return NULL;
  }
  const MirInstList *insts = &fn->b.func.blocks.ptr[fn->b.cur].insts;
  if (insts->len > 0 && insts->ptr[insts->len - 1].res == value) {
    return &insts->ptr[insts->len - 1];
  }
  if (fn->site_value == value && fn->site_block < fn->b.func.blocks.len) {
    const MirInstList *made = &fn->b.func.blocks.ptr[fn->site_block].insts;
    return fn->site_index < made->len && made->ptr[fn->site_index].res == value ? &made->ptr[fn->site_index] : NULL;
  }
  return NULL;
}

bool fn_made_by_call(const LowerFn *fn, MirValue value) {
  if (value == MIR_NONE) {
    return false;
  }
  const MirInstList *insts = &fn->b.func.blocks.ptr[fn->b.cur].insts;
  size_t at = insts->len;
  while (at > 0 && insts->ptr[at - 1].res == MIR_NONE) {
    at--;
  }
  if (at == 0 || insts->ptr[at - 1].res != value) {
    return false;
  }
  const MirInst *call = &insts->ptr[at - 1];
  if (call->op == MOP_CallRt && call->imm.tag == MI_EXT && fn->cx->module->externs.ptr[call->imm.a].leaf) {
    return false;
  }
  const MirOp op = (MirOp)call->op;
  return op == MOP_Call || op == MOP_CallInd || op == MOP_CallRt || op == MOP_CallMethod;
}

static void leave_with_undef(LowerFn *fn) {
  MirValue undef = MIR_NONE;
  if (fn->b.func.ret != MIR_VOID) {
    undef = mir_b_emit0(&fn->b, MOP_Undef, fn->returns_borrow ? mir_imm_int(1) : mir_imm_none(), fn->b.func.ret);
  }
  mir_b_ret(&fn->b, undef);
}

void fn_unwind_exit(LowerFn *fn) {
  if (fn->leaving) {
    mir_b_fault(&fn->b, MF_POSTED);
    return;
  }
  const uint32_t pause = mir_extern_get(fn->cx->module, ms_span_of_text("msrt_unwinding_pause"), NULL, 0, MIR_VOID, false, MR_NONE);
  const uint32_t resume = mir_extern_get(fn->cx->module, ms_span_of_text("msrt_unwinding_resume"), NULL, 0, MIR_VOID, false, MR_NONE);
  (void)mir_b_call_rt(&fn->b, pause, NULL, 0);
  const bool was_leaving = fn->leaving;
  fn->leaving = true;
  fn_scope_unwind(fn, 0);
  fn->leaving = was_leaving;
  (void)mir_b_call_rt(&fn->b, resume, NULL, 0);
  leave_with_undef(fn);
}

void fn_unwind_site(LowerFn *fn, MirValue result) { fn_unwind_site_forgetting(fn, result, NULL, 0); }

void fn_unwind_site_forgetting(LowerFn *fn, MirValue result, const LowerTaken *forget, uint32_t nforget) {
  if (result != MIR_NONE && fn->sited == result + 1) {
    return;
  }
  fn->sited = result == MIR_NONE ? 0 : result + 1;
  const MirInstList *before = &fn->b.func.blocks.ptr[fn->b.cur].insts;
  size_t at = before->len;
  while (result != MIR_NONE && at > 0 && before->ptr[at - 1].res != result && before->ptr[at - 1].res == MIR_NONE) {
    at--;
  }
  const bool made = result != MIR_NONE && at > 0 && before->ptr[at - 1].res == result;
  const uint32_t made_at = made ? (uint32_t)at - 1 : 0;
  const MirBlock made_in = fn->b.cur;
  if (made) {
    const MirOp op = (MirOp)before->ptr[made_at].op;
    if (op == MOP_TypeNew || op == MOP_IfaceNew || op == MOP_AltNew || op == MOP_OptSome) {
      return;
    }
  }
  bool dead_result = false;
  if (made) {
    const MirInst *call = &before->ptr[made_at];
    MirMode mode = MM_BORROW;
    dead_result = (call->op == MOP_Call || call->op == MOP_CallInd || call->op == MOP_CallMethod || call->op == MOP_CallRt) &&
                  mir_result_mode(fn->cx->module, &fn->b.func, call, &mode) && mode == MM_MOVE;
  }
  if (fn->terminated || fn->failed || fn->b.func.closer) {
    return;
  }
  if (fn->cx->unwinding == MIR_NONE) {
    fn->cx->unwinding = mir_extern_get(fn->cx->module, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
  }
  const MirValue set = mir_b_call_rt(&fn->b, fn->cx->unwinding, NULL, 0);
  const MirBlock leave = mir_b_new_block(&fn->b);
  const MirBlock next = mir_b_new_block(&fn->b);
  mir_b_cond(&fn->b, set, leave, next);
  mir_b_enter(&fn->b, leave);
  fn->b.func.blocks.ptr[leave].cold = true;
  for (uint32_t each = 0; each < nforget; each++) {
    mir_b_store(&fn->b, forget[each].slot, forget[each].value);
    mir_b_disown(&fn->b, forget[each].value);
    mir_b_forget(&fn->b, forget[each].value);
  }
  if (dead_result) {
    mir_b_disown(&fn->b, result);
    mir_b_forget(&fn->b, result);
  }
  fn_unwind_exit(fn);
  mir_b_enter(&fn->b, next);
  fn->site_value = made ? result : MIR_NONE;
  fn->site_block = made_in;
  fn->site_index = made_at;
}

void fn_fault_site(LowerFn *fn, MirValue result) {
  const MirInst *made = fn_just_made(fn, result);
  if (made == NULL || !mir_op_has_fault_site((MirOp)made->op) || fn->terminated || fn->failed) {
    return;
  }
  const MirValue site = mir_b_emit1(&fn->b, MOP_FaultSite, result, mir_imm_none(), MIR_BOOL);
  const MirBlock next = lower_branch_fail(&fn->b, site, true, true);
  fn_unwind_exit(fn);
  mir_b_switch_to(&fn->b, next);
}

MirValue fn_checked_emit(LowerFn *fn, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty) {
  const MirValue result = mir_b_emit(&fn->b, op, args, nargs, imm, ty);
  fn_fault_site(fn, result);
  return result;
}

/* ---- per-body local scans ---- */

static void walk_fn_body(const LowerFn *fn, const MsVisitor *visitor) {
  if (fn->func != NULL) {
    ms_walk_block(visitor, fn->func->body);
  } else if (fn->lambda != NULL) {
    ms_walk_block(visitor, fn->lambda->expr->u.lambda.body);
  }
}

typedef struct NarrowedScan {
  const LowerFn *fn;
  uint32_t local;
  bool found;
} NarrowedScan;

static void narrowed_expr(void *ctx, const MsExpr *expr) {
  NarrowedScan *scan = ctx;
  if (expr->kind != MS_E_NAME || scan->found) {
    return;
  }
  const MsRef *ref = ms_facts_ref(scan->fn->facts, expr->id);
  if (ref == NULL || ref->kind != MS_REF_LOCAL || ref->local != scan->local) {
    return;
  }
  const MsConversion *list = scan->fn->facts->conversions.ptr, *last = ms_facts_conversion(scan->fn->facts, expr->id);
  for (size_t idx = last != NULL ? (size_t)(last - list) + 1 : 0; idx-- > 0 && list[idx].node == expr->id;) {
    scan->found |= list[idx].kind == MS_CONV_NARROW;
  }
}

bool fn_narrowed_local(const LowerFn *fn, uint32_t local, MirTy ty) {
  if (mir_ty_data(fn->cx->module, ty)->kind != MK_OPT) {
    return false;
  }
  NarrowedScan scan = {.fn = fn, .local = local};
  const MsVisitor visitor = {.ctx = &scan, .expr = narrowed_expr};
  walk_fn_body(fn, &visitor);
  return scan.found;
}

static bool pos_after(MsPos a, MsPos b) {
  return a.line > b.line || (a.line == b.line && a.column > b.column);
}

static void note_store(void *ctx, const MsStmt *stmt) {
  LowerFn *fn = ctx;
  if (stmt->kind != MS_S_ASSIGN || stmt->u.assign.member_target) {
    return;
  }
  const MsRef *ref = ms_facts_ref(fn->facts, stmt->u.assign.target != NULL ? stmt->u.assign.target->id : stmt->id);
  if (ref == NULL || ref->kind != MS_REF_LOCAL || ref->local >= fn->var_scan_len) {
    return;
  }
  const uint32_t local = ref->local;
  if (pos_after(stmt->pos, fn->var_last_store[local])) {
    fn->var_last_store[local] = stmt->pos;
  }
  if (!fn->var_stores_owned[local]) {
    const MsExpr *stored = stmt->u.assign.value;
    const MsCall *called = stored != NULL && stored->kind == MS_E_CALL && !stmt->u.assign.has_compound
                               ? ms_facts_call(fn->facts, stored->id)
                               : NULL;
    fn->var_stores_owned[local] =
        called == NULL || (called->callee.kind != MS_REF_FUNCTION && called->callee.kind != MS_REF_METHOD) ||
        !ms_own_result_is_borrowed(fn->cx->program, called->callee.decl.module, called->callee.decl.node);
  }
}

static void ensure_var_scan(LowerFn *fn) {
  if (fn->var_scan_done) {
    return;
  }
  fn->var_scan_done = true;
  fn->var_scan_len = fn->nvars;
  if (fn->var_scan_len == 0) {
    return;
  }
  fn->var_stores_owned = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, bool, fn->var_scan_len);
  fn->var_last_store = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MsPos, fn->var_scan_len);
  const MsVisitor visitor = {.ctx = fn, .stmt = note_store};
  walk_fn_body(fn, &visitor);
}

bool fn_var_stores_owned(LowerFn *fn, uint32_t local) {
  ensure_var_scan(fn);
  return local < fn->var_scan_len && fn->var_stores_owned[local];
}

bool fn_stored_after(LowerFn *fn, uint32_t local, MsPos after) {
  ensure_var_scan(fn);
  return local < fn->var_scan_len && pos_after(fn->var_last_store[local], after);
}
