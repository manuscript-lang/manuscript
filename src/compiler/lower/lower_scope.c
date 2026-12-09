/* compiler/lower/lower_scope.c: ownership scopes, unwind/fault sites, writebacks, and resource temporaries. */
#include "compiler/lower/lower_internal.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "base/alloc.h"
#include "compiler/syntax/walk.h"

MsName lower_fmt_name(Lower *cx, const char *fmt, ...) {
  char stack[256];
  va_list ap, ap2;
  va_start(ap, fmt);
  va_copy(ap2, ap);
  const int need = vsnprintf(stack, sizeof stack, fmt, ap);
  va_end(ap);
  if (need < 0) { va_end(ap2); return mir_name(cx->module, ms_span_of_text("")); }
  if ((size_t)need < sizeof stack) { va_end(ap2); return mir_name(cx->module, ms_span_of((const uint8_t *)stack, (size_t)need)); }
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

void *fn_grow(LowerFn *fn, void *items, uint32_t *cap, uint32_t used, size_t size) {
  if (used + 1 <= *cap) return items;
  uint32_t next = *cap == 0 ? 16 : *cap * 2;
  while (next < used + 1) next *= 2;
  void *fresh = ms_arena_alloc_zeroed(&fn->cx->module->arena, size * next, 16);
  if (used > 0) __builtin_memcpy(fresh, items, size * used);
  *cap = next;
  return fresh;
}

MirVar fn_local(LowerFn *fn, uint32_t local, MirTy ty) {
  if (local >= fn->nvars) { (void)fn_fail(fn, "a local binding is outside the function's locals"); return 0; }
  if (fn->vars[local] == 0) fn->vars[local] = mir_b_declare_var(&fn->b, ty, MM_BORROW) + 1;
  return fn->vars[local] - 1;
}

MirValue fn_view_owner(const LowerFn *fn, MirValue value) {
  for (uint32_t i = 0; i < fn->nviewed; i++) if (fn->viewed[i].plain == value) return fn->viewed[i].owner;
  return MIR_NONE;
}

uint32_t fn_scope_begin(LowerFn *fn) {
  const uint32_t id = fn->next_scope++, p1 = fn->nopen > 0 ? fn->open[fn->nopen - 1] + 1 : 0;
  (void)mir_b_emit0(&fn->b, MOP_ScopeBegin, (MirImm){.tag = MI_SCOPE, .a = id, .b = p1}, MIR_NONE);
  uint32_t cap = fn->open_cap;
  fn->open = fn_grow(fn, fn->open, &cap, fn->nopen, sizeof(uint32_t));
  fn->open_closes = fn_grow(fn, fn->open_closes, &fn->open_cap, fn->nopen, sizeof(uint32_t));
  fn->open_closes[fn->nopen] = 0;
  fn->open[fn->nopen++] = id;
  return id;
}

static LowerOwnedVar *find_owned_var(LowerFn *fn, MirVar var) {
  for (uint32_t at = fn->nowned_vars; at > 0; at--) if (fn->owned_vars[at - 1].var == var) return &fn->owned_vars[at - 1];
  return NULL;
}

static void or_mask_var(LowerFn *fn, MirVar mask, uint64_t bit) {
  mir_b_def_var(&fn->b, mask, mir_b_binop(&fn->b, MOP_Or, mir_b_use_var(&fn->b, mask), mir_b_iconst(&fn->b, (int64_t)bit)));
}

static void own_vars(LowerFn *fn, uint32_t scope) {
  for (uint32_t at = fn->nowned_vars; at > 0; at--) {
    const LowerOwnedVar *e = &fn->owned_vars[at - 1];
    if (e->scope != scope || e->released || e->pinned != MIR_NONE) continue;
    const MirValue v = mir_b_use_var(&fn->b, e->var);
    if (e->moved == 0 && !e->leaves) fn_own(fn, scope, v);
    else mir_b_disown(&fn->b, v);
  }
}

static void settle_moved_vars(LowerFn *fn, uint32_t scope, uint32_t closes_seq, bool before) {
  for (uint32_t at = fn->nowned_vars; at > 0; at--) {
    const LowerOwnedVar *e = &fn->owned_vars[at - 1];
    if ((closes_seq != 0 && e->seq > closes_seq) != before || e->scope != scope || e->released || e->pinned != MIR_NONE ||
        (e->moved == 0 && !e->leaves)) continue;
    MirValue val = mir_b_use_var(&fn->b, e->var);
    MsTy checked = e->checked;
    MirBlock join = 0;
    if (fn_val_kind(fn, val) == MK_OPT) {
      const MirBlock present = mir_b_new_block(&fn->b), absent = mir_b_new_block(&fn->b);
      join = mir_b_new_block(&fn->b);
      mir_b_cond(&fn->b, mir_b_opt_is_some(&fn->b, val), present, absent);
      mir_b_enter(&fn->b, absent);
      if (fn_val_drops(fn, val)) mir_b_drop(&fn->b, val);
      mir_b_jmp(&fn->b, join);
      mir_b_enter(&fn->b, present);
      val = mir_b_opt_unbox(&fn->b, val, fn_record_ty(fn, fn_val_ty(fn, val)));
      MsTyTable *types = &fn->cx->program->types;
      if (checked != MS_TY_NONE && ms_ty_is(types, checked, MS_BUILTIN_Nullable)) checked = ms_ty_args(types, checked)[0];
    }
    uint32_t handled = e->moved;
    if (e->has_mask && checked != MS_TY_NONE) {
      const LowerPartMoves parts = {e->partial, e->nbits, e->has_nmask ? mir_b_use_var(&fn->b, e->nmask) : MIR_NONE, e->inner};
      handled |= fn_close_left_fields(fn, val, checked, 0, NULL, e->moved, mir_b_use_var(&fn->b, e->mask), e->partial != 0 ? &parts : NULL);
    }
    mir_b_type_release(&fn->b, val, fn_ty_data(fn, fn_val_ty(fn, val))->id, handled);
    if (join != 0) mir_b_jmp_enter(&fn->b, join);
  }
}

bool fn_scope_own_var_in(LowerFn *fn, uint32_t scope, MirVar var, MsTy leaves) {
  FN_PUSH(fn, fn->owned_vars, fn->nowned_vars, fn->owned_vars_cap,
          ((LowerOwnedVar){.scope = scope, .seq = ++fn->own_seq, .var = var, .checked = leaves, .leaves = leaves != MS_TY_NONE, .pinned = MIR_NONE}));
  LowerOwnedVar *e = &fn->owned_vars[fn->nowned_vars - 1];
  const MirTy record = fn_record_ty(fn, fn->b.vars.ptr[var].ty);
  if (record != MIR_VOID) {
    e->mask = mir_b_declare_var(&fn->b, MIR_INT, MM_MOVE);
    e->has_mask = true;
    mir_b_def_var(&fn->b, e->mask, mir_b_iconst(&fn->b, 0));
    const MirTypeDef *def = &fn->cx->module->type_defs.ptr[fn_ty_data(fn, record)->id];
    for (uint32_t at = 0; at < def->nfields && at < 8; at++) {
      if (fn_ty_data(fn, def->fields[at].ty)->kind == MK_TYPE) {
        e->nmask = mir_b_declare_var(&fn->b, MIR_INT, MM_MOVE);
        e->has_nmask = true;
        mir_b_def_var(&fn->b, e->nmask, mir_b_iconst(&fn->b, 0));
        break;
      }
    }
  }
  return true;
}

bool fn_scope_var_masked(LowerFn *fn, const MsExpr *name) {
  MirVar var = 0;
  LowerOwnedVar *e = fn_owned_local(fn, name, &var) ? find_owned_var(fn, var) : NULL;
  return e != NULL && e->has_mask;
}

bool fn_scope_var_moved(LowerFn *fn, MirVar var, uint32_t field, MsTy checked) {
  LowerOwnedVar *e = field < 32 ? find_owned_var(fn, var) : NULL;
  if (e == NULL) return false;
  e->moved |= UINT32_C(1) << field;
  e->checked = checked;
  if (e->has_mask) or_mask_var(fn, e->mask, UINT64_C(1) << field);
  return true;
}

bool fn_scope_var_moved_part(LowerFn *fn, MirVar var, uint32_t field, uint32_t part, MsTy checked, MsTy field_type) {
  LowerOwnedVar *e = field < 8 && part < 8 ? find_owned_var(fn, var) : NULL;
  if (e == NULL || !e->has_nmask) return false;
  e->moved |= UINT32_C(1) << field;
  e->partial |= UINT32_C(1) << field;
  e->nbits |= UINT64_C(1) << (field * 8 + part);
  e->checked = checked;
  e->inner[field] = field_type;
  or_mask_var(fn, e->nmask, UINT64_C(1) << (field * 8 + part));
  return true;
}

void fn_scope_var_released(LowerFn *fn, MirVar var, bool released) {
  LowerOwnedVar *e = find_owned_var(fn, var);
  if (e != NULL) e->released = released;
}

static uint32_t scope_depth(const LowerFn *fn, uint32_t scope) {
  uint32_t d = fn->nopen;
  while (d > 0 && fn->open[d - 1] != scope) d--;
  return d > 0 ? d - 1 : UINT32_MAX;
}

static void emit_end(LowerFn *fn, uint32_t scope, uint32_t keep) {
  own_vars(fn, scope);
  const uint32_t depth = scope_depth(fn, scope), closes_seq = fn->open_closes[depth];
  if (closes_seq != 0) {
    for (uint32_t at = fn->nowned_vars; at > 0; at--) {
      LowerOwnedVar *e = &fn->owned_vars[at - 1];
      if (!e->released && e->moved == 0 && e->pinned == MIR_NONE && scope_depth(fn, e->scope) < depth) {
        e->pinned = mir_b_use_var(&fn->b, e->var);
        fn_own(fn, e->scope, e->pinned);
      }
    }
  }
  settle_moved_vars(fn, scope, closes_seq, true);
  (void)mir_b_emit0(&fn->b, MOP_ScopeEnd, (MirImm){.tag = MI_SCOPE, .a = scope, .b = 0}, MIR_NONE);
  settle_moved_vars(fn, scope, closes_seq, false);
  for (uint32_t at = 0; at < fn->nowned_vars; at++) {
    LowerOwnedVar *e = &fn->owned_vars[at];
    if (e->pinned != MIR_NONE && scope_depth(fn, e->scope) < keep) {
      (void)mir_b_emit1(&fn->b, MOP_ScopeUnpin, e->pinned, mir_imm_none(), MIR_NONE);
      e->pinned = MIR_NONE;
    }
  }
}

void fn_scope_end(LowerFn *fn) {
  if (fn->nopen == 0) return;
  const uint32_t d = fn->nopen - 1;
  emit_end(fn, fn->open[d], d);
  fn_scope_pop(fn);
}

void fn_scope_pop(LowerFn *fn) {
  const uint32_t scope = fn->open[--fn->nopen];
  while (fn->nowned_vars > 0 && fn->owned_vars[fn->nowned_vars - 1].scope == scope) fn->nowned_vars--;
}

bool fn_lend_writeback(LowerFn *fn, VarSlot *lent) {
  FN_PUSH(fn, fn->writebacks, fn->nwritebacks, fn->writebacks_cap, ((LowerWriteback){.depth = fn->nopen, .env = fn->nouter, .lent = lent}));
  return true;
}

static void put_writeback(LowerFn *fn, const LowerWriteback *back) {
  LowerOuterEnv inner = {0};
  const bool swap = back->env != fn->nouter;
  if (swap) { inner = fn_env_capture(fn); fn_env_install(fn, &fn->outer[back->env]); }
  if (back->lent != NULL) (void)fn_var_slots_back(fn, back->lent, 1);
  else mir_b_store_or_put(&fn->b, back->address, mir_b_use_var(&fn->b, back->var), fn_drops(fn, back->ty));
  if (swap) fn_env_install(fn, &inner);
}

void fn_probe_end(LowerFn *fn, bool falls_out) {
  const LowerWriteback *back = &fn->writebacks[--fn->nwritebacks];
  if (falls_out) put_writeback(fn, back);
}

void fn_scope_unwind(LowerFn *fn, uint32_t keep) {
  for (uint32_t at = fn->nwritebacks; at > 0; at--) if (fn->writebacks[at - 1].depth > keep) put_writeback(fn, &fn->writebacks[at - 1]);
  if (keep == 0) {
    for (uint32_t at = 0; at < fn->nvar_params; at++) {
      const LowerVarParam *p = &fn->var_params[at];
      mir_b_store_or_put(&fn->b, p->slot, mir_b_use_var(&fn->b, p->var), fn_drops(fn, p->ty));
    }
  }
  for (uint32_t d = fn->nopen; d > keep; d--) emit_end(fn, fn->open[d - 1], keep);
  for (uint32_t at = 0; at < fn->nowned_vars; at++) fn->owned_vars[at].pinned = MIR_NONE;
}

void fn_own_result(LowerFn *fn, MirValue result) {
  if (result == MIR_NONE) return;
  const MirInstList *insts = &fn->b.func.blocks.ptr[fn->b.cur].insts;
  MirMode mode = MM_BORROW;
  if (insts->len > 0 && insts->ptr[insts->len - 1].res == result &&
      mir_result_mode(fn->cx->module, &fn->b.func, &insts->ptr[insts->len - 1], &mode) && mode == MM_MOVE) {
    fn_own(fn, fn_scope(fn), result);
  }
}

MirValue fn_emit(LowerFn *fn, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty) {
  const MirValue result = fn_checked_emit(fn, op, args, nargs, imm, ty);
  fn_own_result(fn, result);
  return result;
}

bool fn_is_native_view(const LowerFn *fn, MirValue value) {
  for (uint32_t at = 0; at < fn->nnative_views; at++) if (fn->native_views[at] == value) return true;
  return false;
}

bool fn_is_borrowed_view(LowerFn *fn, MirValue value) {
  if (fn_view_owner(fn, value) != MIR_NONE) return true;
  const MirInst *last = fn_just_made(fn, value);
  return last != NULL && last->res != MIR_NONE && mir_result_borrowed(fn->cx->module, &fn->b.func, last);
}

MirValue fn_implicit_clone_at(LowerFn *fn, MirValue value, bool own, const char *site, int line) {
  if (value == MIR_NONE) return MIR_NONE;
  const MirTy ty = fn_val_ty(fn, value);
  if (!fn_drops(fn, ty)) return value;
  if (fn_ty_data(fn, ty)->kind != MK_FN) {
    const MsSpan file = fn->b.loc.file < fn->cx->module->files.len ? fn->cx->module->files.ptr[fn->b.loc.file] : ms_span_of_text("?");
    if (fn->cx->copy_probe) {
      const char *base = strrchr(site, '/') != NULL ? strrchr(site, '/') + 1 : site;
      (void)fprintf(stderr, "copy-probe\t%.*s:%u:%u\t%s:%d\n", (int)file.len, (const char *)file.ptr, fn->b.loc.line, fn->b.loc.col, base, line);
    }
    (void)fn_user_fail(fn, "%.*s:%u:%u: this value would be copied implicitly, and nothing copies behind your back; borrow it (a plain parameter or `&` view reads it in place), move it at its last use, or, only if a second owner is truly needed, write `.clone()`",
                       (int)file.len, (const char *)file.ptr, fn->b.loc.line, fn->b.loc.col);
    return MIR_NONE;
  }
  return own ? fn_clone(fn, value, ty) : mir_b_clone(&fn->b, value, ty);
}

bool fn_owns_result(LowerFn *fn, MirValue value) {
  if (fn_val_drops(fn, value)) return fn_fresh_owner(fn, value);
  const MirInst *def = mir_b_def_inst(&fn->b, value, NULL);
  return def == NULL || !mir_result_borrowed(fn->cx->module, &fn->b.func, def);
}

static int fresh_in(const LowerFn *fn, const MirInstList *insts, MirValue value) {
  for (size_t at = insts->len; at-- > 0;) {
    const MirInst *inst = &insts->ptr[at];
    if (inst->op == MOP_ScopeDisown && inst->nargs == 1 && inst->args[0] == value) return 0;
    if (inst->op == MOP_ScopeOwn && inst->nargs == 1 && inst->args[0] == value) return 1;
    if (inst->res == value) {
      if (inst->op == MOP_OptNone) return 1;
      MirMode mode = MM_BORROW;
      return mir_result_mode(fn->cx->module, &fn->b.func, inst, &mode) && mode == MM_MOVE;
    }
  }
  return -1;
}

bool fn_fresh_owner(LowerFn *fn, MirValue value) {
  int found = fresh_in(fn, &fn->b.func.blocks.ptr[fn->b.cur].insts, value);
  if (found < 0 && fn->site_value == value && fn->site_block != fn->b.cur) found = fresh_in(fn, &fn->b.func.blocks.ptr[fn->site_block].insts, value);
  if (found >= 0) return found != 0;
  MirBlock def_blk = MIR_NONE;
  const MirInst *def = mir_b_def_inst(&fn->b, value, &def_blk);
  if (def != NULL && def->op == MOP_OptNone && def_blk != fn->b.cur && fn->b.func.blocks.ptr[def_blk].term.kind != MT_RET) return true;
  const MirBlock own_blk = value < fn->b.own_block.len ? fn->b.own_block.ptr[value] : MIR_NONE;
  if (own_blk == MIR_NONE) return false;
  if (own_blk != fn->b.cur && fn->b.func.blocks.ptr[own_blk].term.kind != MT_RET) return true;
  for (uint32_t blk = 0; blk < fn->b.func.blocks.len; blk++) {
    if (blk == fn->b.cur || fn->b.func.blocks.ptr[blk].term.kind == MT_RET) continue;
    const MirInstList *list = &fn->b.func.blocks.ptr[blk].insts;
    for (size_t at = 0; at < list->len; at++) if (list->ptr[at].op == MOP_ScopeOwn && list->ptr[at].nargs == 1 && list->ptr[at].args[0] == value) return true;
  }
  return false;
}

uint32_t lower_ptr_reserve(Lower *cx, const char *what, uint32_t nparams, MirTy ret) {
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)nparams + 1);
  for (uint32_t at = 0; at < nparams; at++) params[at] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  MirFunc func;
  mir_func_init(cx->module, &func, lower_fmt_name(cx, "%s.%zu", what, (size_t)cx->module->funcs.len), params, nparams, ret);
  func.linkage = ML_INTERNAL;
  return mir_add_func(cx->module, &func);
}

bool lower_install_built(Lower *cx, uint32_t slot, MirBuilder *b, bool ok, MirFuncKind kind, MirLinkage linkage) {
  MirFunc built = {0};
  if (!mir_b_into_func(b, &built) || !ok) { mir_func_release(&built); return false; }
  MirFunc *t = &cx->module->funcs.ptr[slot];
  built.linkage = (uint8_t)linkage;
  built.kind = (uint8_t)kind;
  built.ret_borrowed = t->ret_borrowed;
  built.keeps_scoped |= t->keeps_scoped;
  built.ret_view |= t->ret_view;
  built.scoped |= t->scoped;
  built.closer |= t->closer;
  if (built.display == MS_NAME_EMPTY) built.display = t->display;
  if (built.captures == NULL && t->captures != NULL) { built.captures = t->captures; built.ncaptures = t->ncaptures; }
  if (built.capture_closers == NULL && t->capture_closers != NULL) { built.capture_closers = t->capture_closers; built.ncapture_closers = t->ncapture_closers; }
  mir_func_release(t);
  *t = built;
  return true;
}

LowerSubst lower_subst_copy(MsArena *arena, LowerSubst subst) {
  if (subst.count == 0) return subst;
  MsTy *vars = MS_ARENA_NEW_ARRAY(arena, MsTy, subst.count * 2 + 1);
  for (size_t i = 0; i < subst.count; i++) { vars[i] = subst.vars[i]; vars[subst.count + i] = subst.args[i]; }
  return (LowerSubst){vars, vars + subst.count, subst.count};
}

uint32_t lower_rt_extern(Lower *cx, const char *name, const MirParam *params, uint32_t count, MirTy ret, bool leaf) {
  MirParam small[8], *copy = count == 0 ? NULL : count <= 8 ? small : MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, count);
  for (uint32_t i = 0; i < count; i++) copy[i] = params[i];
  return mir_extern_intern(cx->module, &(const MirExtern){.name = mir_name(cx->module, ms_span_of_text(name)), .params = copy, .nparams = count, .ret = ret, .leaf = leaf});
}

uint32_t lower_drop_thunk(Lower *cx, const char *prefix, MirTy ty) {
  const MsName name = lower_fmt_name(cx, "%s.%u", prefix, (unsigned)ty);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) return found;
  MirBuilder b;
  const MirValue slot = lower_b_thunk_begin(cx, &b, name, MIR_PTR, MM_BORROW, MIR_VOID);
  mir_b_drop(&b, mir_b_take(&b, slot, ty));
  mir_b_ret(&b, mir_b_unit(&b));
  return lower_b_finish(&b);
}

LowerFn lower_fn_begin(Lower *cx, uint32_t module_index, const MirFunc *reserved, MirFuncKind kind, uint32_t nvars, bool init_closing) {
  LowerFn fn = {.cx = cx, .facts = &cx->program->modules.ptr[module_index].facts, .module_index = module_index,
                .file = lower_file(cx, module_index), .ret = reserved->ret, .nvars = nvars, .returns_borrow = reserved->ret_borrowed,
                .update_thunk = MIR_NONE};
  mir_b_init(&fn.b, cx->module, reserved->name, reserved->params, reserved->nparams, reserved->ret);
  fn.b.func.kind = (uint8_t)kind;
  fn.b.func.display = reserved->display; /* what its closures are named after: a unit function's own name ends in a hash */
  fn.b.func.ret_borrowed = reserved->ret_borrowed;
  fn.b.func.captures = reserved->captures;
  fn.b.func.ncaptures = reserved->ncaptures;
  fn.b.func.loc = (MirLoc){fn.file, 0, 0, 0};
  (void)fn_scope_begin(&fn);
  if (nvars != 0 || init_closing) fn.vars = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirVar, (size_t)nvars + 1);
  if (init_closing) { fn.local_owns = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, (size_t)nvars + 1); fn_init_closing(&fn); }
  return fn;
}

bool lower_fn_finish(LowerFn *fn, uint32_t slot, bool ok, MirFuncKind kind, MirLinkage linkage, const char *err) {
  if (lower_install_built(fn->cx, slot, &fn->b, ok && !fn->failed, kind, linkage)) return true;
  return !fn->failed && err != NULL ? lower_fail(fn->cx, "%s", err) : false;
}

void fn_bind_var_param(LowerFn *fn, MirVar *var_out, MirValue addr, MirTy ty) {
  const bool owns = fn_drops(fn, ty);
  *var_out = mir_b_declare_var(&fn->b, ty, owns ? MM_MOVE : MM_BORROW);
  mir_b_def_var(&fn->b, *var_out, mir_b_load_or_take(&fn->b, addr, ty, owns));
  FN_PUSH(fn, fn->var_params, fn->nvar_params, fn->var_params_cap, ((LowerVarParam){*var_out, addr, ty}));
}

const MirInst *fn_just_made(const LowerFn *fn, MirValue value) {
  if (value == MIR_NONE) return NULL;
  const MirInstList *insts = &fn->b.func.blocks.ptr[fn->b.cur].insts;
  if (insts->len > 0 && insts->ptr[insts->len - 1].res == value) return &insts->ptr[insts->len - 1];
  if (fn->site_value == value && fn->site_block < fn->b.func.blocks.len) {
    const MirInstList *made = &fn->b.func.blocks.ptr[fn->site_block].insts;
    return fn->site_index < made->len && made->ptr[fn->site_index].res == value ? &made->ptr[fn->site_index] : NULL;
  }
  return NULL;
}

bool fn_made_by_call(const LowerFn *fn, MirValue value) {
  if (value == MIR_NONE) return false;
  const MirInstList *insts = &fn->b.func.blocks.ptr[fn->b.cur].insts;
  size_t at = insts->len;
  while (at > 0 && insts->ptr[at - 1].res == MIR_NONE) at--;
  if (at == 0 || insts->ptr[at - 1].res != value) return false;
  const MirInst *call = &insts->ptr[at - 1];
  if (call->op == MOP_CallRt && call->imm.tag == MI_EXT && fn->cx->module->externs.ptr[call->imm.a].leaf) return false;
  return call->op == MOP_Call || call->op == MOP_CallInd || call->op == MOP_CallRt || call->op == MOP_CallMethod;
}

void fn_unwind_exit(LowerFn *fn) {
  if (fn->leaving) { mir_b_fault(&fn->b, MF_POSTED); return; }
  const uint32_t pause = mir_extern_get(fn->cx->module, ms_span_of_text("msrt_unwinding_pause"), NULL, 0, MIR_VOID, false, MR_NONE);
  const uint32_t resume = mir_extern_get(fn->cx->module, ms_span_of_text("msrt_unwinding_resume"), NULL, 0, MIR_VOID, false, MR_NONE);
  (void)mir_b_call_rt(&fn->b, pause, NULL, 0);
  for (uint32_t each = 0; each < fn->nheld; each++) {
    mir_b_store(&fn->b, fn->held[each].slot, fn->held[each].value);
    mir_b_disown(&fn->b, fn->held[each].value);
    mir_b_forget(&fn->b, fn->held[each].value);
  }
  fn->leaving = true;
  fn_scope_unwind(fn, 0);
  fn->leaving = false;
  (void)mir_b_call_rt(&fn->b, resume, NULL, 0);
  lower_ret_undef(&fn->b, fn->returns_borrow);
}

void fn_unwind_site_forgetting(LowerFn *fn, MirValue result, const LowerTaken *forget, uint32_t nforget) {
  if (result != MIR_NONE && fn->sited == result + 1) return;
  fn->sited = result == MIR_NONE ? 0 : result + 1;
  const MirInstList *before = &fn->b.func.blocks.ptr[fn->b.cur].insts;
  size_t at = before->len;
  while (result != MIR_NONE && at > 0 && before->ptr[at - 1].res != result && before->ptr[at - 1].res == MIR_NONE) at--;
  const bool made = result != MIR_NONE && at > 0 && before->ptr[at - 1].res == result;
  const uint32_t made_at = made ? (uint32_t)at - 1 : 0;
  const MirBlock made_in = fn->b.cur;
  if (made) {
    const MirOp op = (MirOp)before->ptr[made_at].op;
    if (op == MOP_TypeNew || op == MOP_IfaceNew || op == MOP_AltNew || op == MOP_OptSome) return;
  }
  MirMode mode = MM_BORROW;
  const MirInst *c = made ? &before->ptr[made_at] : NULL;
  const bool dead = c != NULL && (c->op == MOP_Call || c->op == MOP_CallInd || c->op == MOP_CallMethod || c->op == MOP_CallRt) &&
                    mir_result_mode(fn->cx->module, &fn->b.func, c, &mode) && mode == MM_MOVE;
  if (fn->terminated || fn->failed || fn->b.func.closer) return;
  if (fn->cx->unwinding == MIR_NONE) fn->cx->unwinding = mir_extern_get(fn->cx->module, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
  const MirBlock next = lower_branch_fail(&fn->b, mir_b_call_rt(&fn->b, fn->cx->unwinding, NULL, 0), true, true);
  for (uint32_t i = 0; i < nforget; i++) {
    mir_b_store(&fn->b, forget[i].slot, forget[i].value);
    mir_b_disown(&fn->b, forget[i].value);
    mir_b_forget(&fn->b, forget[i].value);
  }
  if (dead) { mir_b_disown(&fn->b, result); mir_b_forget(&fn->b, result); }
  fn_unwind_exit(fn);
  mir_b_switch_to(&fn->b, next);
  fn->site_value = made ? result : MIR_NONE;
  fn->site_block = made_in;
  fn->site_index = made_at;
}

void fn_fault_site(LowerFn *fn, MirValue result) {
  const MirInst *made = fn_just_made(fn, result);
  if (made == NULL || !mir_op_has_fault_site((MirOp)made->op) || fn->terminated || fn->failed) return;
  const MirBlock next = lower_branch_fail(&fn->b, mir_b_emit1(&fn->b, MOP_FaultSite, result, mir_imm_none(), MIR_BOOL), true, true);
  fn_unwind_exit(fn);
  mir_b_switch_to(&fn->b, next);
}

MirValue fn_checked_emit(LowerFn *fn, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty) {
  const MirValue result = mir_b_emit(&fn->b, op, args, nargs, imm, ty);
  fn_fault_site(fn, result);
  return result;
}

/* ---- resource temporaries (absorbed from lower_temp.c) ---- */

typedef struct Consumed { const MsFacts *facts; uint32_t param; bool found, moving, ref_result; } Consumed;

static void note_consumed(void *ctx, const MsExpr *expr) {
  Consumed *s = ctx;
  const MsRef *ref = fn_name_fact(&(const LowerFn){.facts = s->facts}, expr);
  s->found |= s->moving && ref != NULL && ref->kind == MS_REF_PARAM && ref->local == s->param && ms_facts_use(s->facts, expr->id) == MS_USE_MOVE;
}

static void note_handed_on(void *ctx, const MsStmt *stmt) {
  const MsExpr *v = stmt->kind == MS_S_BIND ? stmt->u.bind.value : stmt->kind == MS_S_ASSIGN ? stmt->u.assign.value : stmt->kind == MS_S_RETURN ? stmt->u.expr : NULL;
  if (v == NULL) return;
  note_consumed(ctx, v);
  Consumed *s = ctx;
  const MsRef *ref = v->kind == MS_E_NAME ? ms_facts_ref(s->facts, v->id) : NULL;
  s->found |= ref != NULL && ref->kind == MS_REF_PARAM && ref->local == s->param && !(s->ref_result && !s->moving && stmt->kind == MS_S_RETURN);
}

static bool callee_consumes(LowerFn *fn, const MsCall *call, uint32_t index) {
  LowerTarget target;
  if (!fn_callee_target(fn, call, &target)) return false;
  Consumed state = {&fn->cx->program->modules.ptr[target.module].facts, index, false,
                    index < target.func->params.len && target.func->params.ptr[index]->moving,
                    ms_own_result_is_borrowed(fn->cx->program, target.module, target.node)};
  ms_walk_block(&(const MsVisitor){.ctx = &state, .expr = note_consumed, .stmt = note_handed_on}, target.func->body);
  return state.found;
}

static bool part_of_place(LowerFn *fn, const MsExpr *call, uint32_t depth) {
  const MsCall *fact = depth < 8 ? ms_facts_call(fn->facts, call->id) : NULL;
  if (fact == NULL || (fact->callee.kind != MS_REF_METHOD && fact->callee.kind != MS_REF_NATIVE && fact->callee.kind != MS_REF_FUNCTION)) return false;
  const MsExpr *callee = call->u.call.callee;
  const bool has_recv = callee->kind == MS_E_MEMBER && fact->callee.kind != MS_REF_FUNCTION;
  for (uint32_t pos = 0; pos <= call->u.call.args.len + (has_recv ? 1u : 0u); pos++) {
    const MsExpr *src = ms_own_call_borrows(fn->cx->program, fact, pos) ? fn_call_arg(call, callee, has_recv, pos) : NULL;
    if (src != NULL && (src->kind != MS_E_CALL || part_of_place(fn, src, depth + 1))) return true;
  }
  return false;
}

static bool callee_has_body(LowerFn *fn, const MsCall *call) {
  if (call->callee.kind == MS_REF_NATIVE || call->callee.kind == MS_REF_OPERATION) return false;
  if (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD) return true;
  const MsFunc *callee = ms_own_find_func(fn->cx->program, &call->callee);
  return callee != NULL && !callee->bodiless && !callee->external;
}

static bool fn_call_answers_argument(LowerFn *fn, const MsExpr *expr);

static bool temp_type(LowerFn *fn, const MsExpr *expr, uint32_t index, const MsExpr *written, MsTy *checked) {
  const MsCall *call = ms_facts_call(fn->facts, expr->id);
  MsTyTable *types = &fn->cx->program->types;
  if (call == NULL || (written->kind != MS_E_CALL && !(written->kind == MS_E_LIST && callee_has_body(fn, call))) ||
      fn_arg_moves(fn, expr, call, index, written) || callee_consumes(fn, call, index) ||
      ms_own_native_get(fn->cx->program, fn->facts, written) == MS_NATIVE_GET_MAP || part_of_place(fn, written, 0)) return false;
  const MsTy result = fn_node_checked(fn, expr->id);
  if (result == MS_TY_NONE || (ms_check_holds_resource(fn->cx->program, result) && fn->temps_keep &&
                               ms_own_call_borrows(fn->cx->program, call, index) && fn_call_answers_argument(fn, expr))) return false;
  *checked = fn_subst(fn, fn_read_type(fn, written));
  const size_t declared = ms_ty_param_count(types, call->callee_ty);
  if (declared != 0 && index + declared >= call->arg_count) {
    const MsTy param = fn_subst(fn, ms_ty_params(types, call->callee_ty)[index + declared - call->arg_count].ty);
    if (!(ms_ty_kind(types, param) == MS_TY_CONTRACT && ms_ty_kind(types, *checked) != MS_TY_CONTRACT && fn_temp_closes(fn, *checked)) &&
        ((ms_ty_is(types, param, MS_BUILTIN_Nullable) && !ms_ty_is(types, *checked, MS_BUILTIN_Nullable)) || ms_ty_kind(types, param) == MS_TY_CONTRACT)) {
      *checked = param;
    }
  }
  return *checked != MS_TY_NONE && fn_temp_closes(fn, *checked);
}

static bool member_temp_type(LowerFn *fn, const MsExpr *member, MsTy *checked) {
  const MsExpr *base = member->u.member.left;
  MsTyTable *types = &fn->cx->program->types;
  const MsRef *ref = ms_facts_ref(fn->facts, member->id);
  if (ref == NULL || ref->kind != MS_REF_FIELD) return false;
  if (base->kind == MS_E_BINARY && base->op == MS_B_OR && ms_ty_is(types, ms_facts_type(fn->facts, base->u.bin.left->id), MS_BUILTIN_Nullable)) {
    *checked = fn_node_checked(fn, base->id);
    return *checked != MS_TY_NONE && fn_temp_closes(fn, *checked);
  }
  if (base->kind != MS_E_CALL) return false;
  const MsTy field = fn_node_checked(fn, member->id);
  *checked = fn_node_checked(fn, base->id);
  const bool kept = !ms_check_holds_resource(fn->cx->program, field) || ms_facts_use(fn->facts, member->id) != MS_USE_MOVE;
  const MsCall *call = ms_facts_call(fn->facts, base->id);
  const MsFunc *callee = call != NULL ? ms_own_find_func(fn->cx->program, &call->callee) : NULL;
  for (uint32_t i = 0; callee != NULL && i < callee->params.len; i++) if (callee->params.ptr[i]->moving) { call = NULL; break; }
  const MsExpr *ce = base->u.call.callee;
  const bool has_recv = ce->kind == MS_E_MEMBER && call != NULL && call->callee.kind == MS_REF_METHOD;
  bool bp = false, bt = false;
  for (uint32_t pos = 0; call != NULL && pos <= base->u.call.args.len + (has_recv ? 1u : 0u); pos++) {
    if (!ms_own_call_borrows(fn->cx->program, call, pos)) continue;
    const MsExpr *src = fn_call_arg(base, ce, has_recv, pos);
    const MsNativeGet view = src != NULL && src->kind == MS_E_CALL ? ms_own_native_get(fn->cx->program, fn->facts, src) : MS_NATIVE_GET_NONE;
    if (src != NULL && src->kind == MS_E_CALL && view != MS_NATIVE_GET_LIST && view != MS_NATIVE_GET_MAP) {
      if (part_of_place(fn, src, 0)) bp = true; else bt = true;
    } else bp = true;
  }
  return !(bp && !bt) && field != MS_TY_NONE && kept && *checked != MS_TY_NONE && fn_temp_closes(fn, *checked);
}

static bool operand_temp_type(LowerFn *fn, const MsExpr *operand, MsTy *checked) {
  if (operand->kind != MS_E_CALL) return false;
  *checked = fn_node_checked(fn, operand->id);
  return *checked != MS_TY_NONE && fn_temp_closes(fn, *checked);
}

static bool index_temp_type(LowerFn *fn, const MsExpr *index, MsTy *checked) {
  MsExpr *left = NULL, *at = NULL;
  if (!ms_expr_index(index, &left, &at) || left->kind != MS_E_CALL || ms_facts_use(fn->facts, index->id) == MS_USE_MOVE) return false;
  *checked = fn_node_checked(fn, left->id);
  return *checked != MS_TY_NONE && ms_ty_is(&fn->cx->program->types, *checked, MS_BUILTIN_List) && fn_temp_closes(fn, *checked);
}

MirValue fn_closing_expr(LowerFn *fn, const MsExpr *expr, MirValue value, uint8_t kind) {
  MsTy checked = MS_TY_NONE;
  const bool ok = fn->temps && (kind == LOWER_CLOSE_INDEXED ? index_temp_type(fn, expr, &checked)
                              : kind == LOWER_CLOSE_BASE ? member_temp_type(fn, expr, &checked)
                                                         : operand_temp_type(fn, expr, &checked));
  return ok && fn_type(fn, checked) == fn_val_ty(fn, value) && fn_owns_result(fn, value) ? fn_own_temporary(fn, checked, value) : value;
}

MirValue fn_closing_temporary(LowerFn *fn, const MsExpr *expr, uint32_t index, const MsExpr *written, MirValue value) {
  MsTy checked = MS_TY_NONE;
  if (!fn->temps || !temp_type(fn, expr, index, written, &checked) || fn_type(fn, checked) != fn_val_ty(fn, value) || !fn_owns_result(fn, value)) return value;
  const MsCall *call = ms_facts_call(fn->facts, expr->id);
  const MsTy result = fn_node_checked(fn, expr->id);
  const bool in_bind = fn->temps_keep && fn->bind_scope != 0 && call != NULL && ms_check_holds_resource(fn->cx->program, result) &&
                       ms_own_call_borrows(fn->cx->program, call, index);
  return fn_own_temporary_in(fn, in_bind ? fn->bind_scope - 1 : fn_scope(fn), checked, value);
}

typedef struct TempScan { LowerFn *fn; bool found, receiver; } TempScan;

static bool temp_scan_enter(void *ctx, const MsExpr *expr) {
  TempScan *scan = ctx;
  MsTy m = MS_TY_NONE;
  if (expr->kind == MS_E_MATCH) { scan->found |= operand_temp_type(scan->fn, expr->u.match.scrutinee, &m); return true; }
  if (expr->kind == MS_E_LAMBDA || (expr->kind == MS_E_BINARY && (expr->op == MS_B_AND || expr->op == MS_B_OR))) return true;
  if (expr->kind == MS_E_BINARY && (expr->op == MS_B_EQ || expr->op == MS_B_NE)) {
    scan->found |= operand_temp_type(scan->fn, expr->u.bin.left, &m) || operand_temp_type(scan->fn, expr->u.bin.right, &m);
  }
  scan->found |= expr->kind == MS_E_MEMBER && member_temp_type(scan->fn, expr, &m);
  scan->found |= expr->kind == MS_E_INDEX && index_temp_type(scan->fn, expr, &m);
  if (expr->kind != MS_E_CALL) return false;
  const MsCall *call = ms_facts_call(scan->fn->facts, expr->id);
  const MsExpr *callee = call != NULL ? fn_call_callee(expr) : NULL;
  if (callee != NULL && callee->kind == MS_E_MEMBER) {
    if (callee->u.member.left->kind == MS_E_LIST) {
      const MsTy listed = fn_node_checked(scan->fn, callee->u.member.left->id);
      scan->receiver |= listed != MS_TY_NONE && fn_temp_closes(scan->fn, listed);
    }
    const MsSpan op = ms_names_span(scan->fn->cx->program->names, callee->u.member.name);
    if (ms_span_is_text(op, "remove") || ms_span_is_text(op, "splice") || ms_span_is_text(op, "add") ||
        ms_span_is_text(op, "clear") || ms_span_is_text(op, "set")) {
      const MsTy owner = fn_subst_or_none(scan->fn, fn_read_type(scan->fn, callee->u.member.left));
      MsTyTable *types = &scan->fn->cx->program->types;
      const bool list = owner != MS_TY_NONE && ms_ty_is(types, owner, MS_BUILTIN_List) && ms_ty_arg_count(types, owner) == 1;
      const bool map = owner != MS_TY_NONE && ms_ty_is(types, owner, MS_BUILTIN_Map) && ms_ty_arg_count(types, owner) == 2;
      if ((list || map) && fn_temp_closes(scan->fn, fn_subst(scan->fn, ms_ty_args(types, owner)[list ? 0 : 1]))) scan->found = true;
    }
  }
  for (uint32_t i = 0; call != NULL && !scan->found && i < call->arg_count; i++) {
    const MsExpr *w = call->args[i].source == MS_ARG_WRITTEN ? fn_written_arg(expr, call->args[i].node.node) : NULL;
    if (w == NULL) continue;
    MsTy checked = MS_TY_NONE;
    const MsTy cty = w->kind == MS_E_CALL ? fn_subst_or_none(scan->fn, fn_read_type(scan->fn, w)) : MS_TY_NONE;
    const bool clos = cty != MS_TY_NONE && !fn_arg_moves(scan->fn, expr, call, i, w) && !callee_consumes(scan->fn, call, i) &&
                      ms_ty_kind(&scan->fn->cx->program->types, cty) == MS_TY_FUNCTION && fn_drops(scan->fn, fn_type(scan->fn, cty));
    scan->found = temp_type(scan->fn, expr, i, w, &checked) || clos;
  }
  return false;
}

static bool pattern_is_discard(const LowerFn *fn, const MsPattern *p) {
  return p != NULL && p->kind == MS_P_NAME && lower_name_is(fn->cx, p->u.name, "_");
}

bool fn_expr_has_temporary(LowerFn *fn, const MsExpr *expr) {
  if (fn->closing == NULL) return false;
  TempScan scan = {.fn = fn};
  ms_walk_expr(&(const MsVisitor){.ctx = &scan, .enter_expr = temp_scan_enter}, expr);
  return scan.found || scan.receiver;
}

bool fn_stmt_has_temporary(LowerFn *fn, const MsStmt *stmt, bool *keeps_out) {
  const bool binds = stmt->kind == MS_S_BIND && !pattern_is_discard(fn, stmt->u.bind.pattern);
  const MsNode knode = binds ? stmt->u.bind.pattern->id : (stmt->kind == MS_S_RETURN && stmt->u.expr != NULL ? stmt->u.expr->id : 0);
  const MsTy kept = knode == 0 ? MS_TY_NONE : fn_node_checked(fn, knode);
  const bool keeps = (binds || stmt->kind == MS_S_RETURN) && kept != MS_TY_NONE && ms_check_holds_resource(fn->cx->program, kept);
  if (keeps_out != NULL) *keeps_out = keeps;
  const MsExpr *value = stmt->kind == MS_S_CALL || stmt->kind == MS_S_RETURN ? stmt->u.expr : stmt->kind == MS_S_BIND ? stmt->u.bind.value : NULL;
  if (value == NULL || fn->closing == NULL) return false;
  TempScan scan = {.fn = fn};
  fn->temps_keep = keeps;
  ms_walk_expr(&(const MsVisitor){.ctx = &scan, .enter_expr = temp_scan_enter}, value);
  fn->temps_keep = false;
  if (binds || stmt->kind == MS_S_RETURN) {
    const MsTy bound = fn_node_checked(fn, stmt->kind == MS_S_BIND ? stmt->u.bind.pattern->id : value->id);
    if (bound == MS_TY_NONE) return false;
    if (stmt->kind == MS_S_BIND && fn_temp_closes(fn, bound)) return scan.receiver || scan.found;
    const MsCall *vcall = value->kind == MS_E_CALL ? ms_facts_call(fn->facts, value->id) : NULL;
    const MsFunc *vcallee = vcall != NULL && (vcall->callee.kind == MS_REF_FUNCTION || vcall->callee.kind == MS_REF_METHOD)
                            ? ms_own_find_func(fn->cx->program, &vcall->callee) : NULL;
    const bool ans_owner = vcallee != NULL && !vcallee->bodiless && !vcallee->external && !ms_own_result_is_borrowed(fn->cx->program, vcall->callee.decl.module, vcall->callee.decl.node);
    const bool outer = ((stmt->kind == MS_S_BIND && !stmt->u.bind.is_mutable) || stmt->kind == MS_S_RETURN) && !fn_temp_closes(fn, bound) && ans_owner;
    bool plain_case = vcall != NULL && vcall->callee.kind == MS_REF_CASE;
    for (uint32_t i = 0; plain_case && i < vcall->arg_count; i++) {
      const MsTy c = fn_subst_or_none(fn, vcall->args[i].node.node == 0 ? MS_TY_NONE : ms_facts_type(fn->facts, vcall->args[i].node.node));
      if (c == MS_TY_NONE || fn_drops(fn, fn_type(fn, c))) plain_case = false;
    }
    if (!outer && !(stmt->kind == MS_S_RETURN && plain_case) && (fn_drops(fn, fn_type(fn, bound)) || fn_temp_closes(fn, bound))) return false;
  }
  return scan.found || scan.receiver;
}

typedef struct WholeReturn {
  const MsFacts *facts;
  uint32_t returns, params, local, npayloads, payload_returns;
  bool same;
  MsName payloads[8];
  const MsExpr *receiver;
} WholeReturn;

static void note_payload_match(void *ctx, const MsExpr *expr) {
  WholeReturn *c = ctx;
  const MsRef *ref = expr->kind == MS_E_MATCH && expr->u.match.scrutinee->kind == MS_E_NAME ? ms_facts_ref(c->facts, expr->u.match.scrutinee->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_PARAM || ref->local != 0 || c->receiver != NULL) return;
  c->receiver = expr->u.match.scrutinee;
  for (uint32_t arm = 0; arm < expr->u.match.arms.len; arm++) {
    for (uint32_t b = 0; b < expr->u.match.arms.ptr[arm]->bindings.len && c->npayloads < 8; b++) c->payloads[c->npayloads++] = expr->u.match.arms.ptr[arm]->bindings.ptr[b].name;
  }
}

static void count_whole_returns(void *ctx, const MsStmt *stmt) {
  WholeReturn *c = ctx;
  if (stmt->kind != MS_S_RETURN || stmt->u.expr == NULL) return;
  c->returns++;
  const MsRef *ref = stmt->u.expr->kind == MS_E_NAME ? ms_facts_ref(c->facts, stmt->u.expr->id) : NULL;
  if (ref != NULL && ref->kind == MS_REF_LOCAL) {
    for (uint32_t at = 0; at < c->npayloads; at++) c->payload_returns += c->payloads[at] == stmt->u.expr->u.sym ? 1u : 0u;
  }
  if (ref != NULL && ref->kind == MS_REF_PARAM) { c->same = c->params == 0 || c->local == ref->local; c->local = ref->local; c->params++; }
}

static bool answers_argument(LowerFn *fn, const MsCall *call, bool *whole, bool *payload, uint32_t *local) {
  *whole = *payload = false;
  if (call == NULL || (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD)) return false;
  const MsFunc *callee = ms_own_find_func(fn->cx->program, &call->callee);
  if (callee == NULL || callee->bodiless || callee->external) return false;
  WholeReturn c = {.facts = &fn->cx->program->modules.ptr[call->callee.decl.module].facts, .same = true};
  ms_walk_block(&(const MsVisitor){.ctx = &c, .stmt = count_whole_returns, .expr = note_payload_match}, callee->body);
  *whole = c.returns != 0 && c.returns == c.params && c.same;
  *payload = c.returns != 0 && c.returns == c.payload_returns && call->callee.kind == MS_REF_METHOD;
  *local = c.local;
  return *whole || *payload;
}

static bool fn_call_answers_argument(LowerFn *fn, const MsExpr *expr) {
  bool w = false, p = false; uint32_t l = 0;
  return answers_argument(fn, ms_facts_call(fn->facts, expr->id), &w, &p, &l);
}

bool fn_view_keeps_resource(LowerFn *fn, const MsExpr *call, MsTy bound) {
  return ms_check_holds_resource(fn->cx->program, bound) && !fn_call_answers_argument(fn, call);
}

MirValue fn_take_from_temporary(LowerFn *fn, const MsExpr *expr, MirValue value) {
  const MsCall *call = ms_facts_call(fn->facts, expr->id);
  bool whole = false, payload = false;
  uint32_t returned = 0;
  if (!answers_argument(fn, call, &whole, &payload, &returned)) return MIR_NONE;
  const MirValue variant = fn_view_owner(fn, value);
  const MirInst *last = variant != MIR_NONE ? mir_b_def_inst(&fn->b, variant, NULL) : fn_just_made(fn, value);
  const uint32_t pos = whole ? returned + (call->callee.kind == MS_REF_METHOD ? 1u : 0u) : 0;
  if (last == NULL || (!whole && !payload) || pos >= last->nargs) return MIR_NONE;
  const MsExpr *recv = fn_call_callee(expr)->kind == MS_E_MEMBER ? fn_call_callee(expr)->u.member.left : NULL;
  const MsRef *dying_ref = payload && !whole ? fn_name_fact(fn, recv) : NULL;
  const bool name_dies = dying_ref != NULL && (dying_ref->kind == MS_REF_LOCAL || dying_ref->kind == MS_REF_PARAM) && fn_leaves_binding(fn, recv);
  if (!name_dies && !fn_fresh_owner(fn, last->args[pos])) return MIR_NONE;
  MirValue temporary = last->args[pos];
  if (whole) {
    if (fn_val_ty(fn, temporary) != fn_val_ty(fn, value)) return MIR_NONE;
    const MirValue ans = fn_move_out(fn, value, fn_val_ty(fn, value));
    mir_b_disown(&fn->b, temporary);
    mir_b_forget(&fn->b, temporary);
    return ans;
  }
  const MsTy held = recv == NULL ? MS_TY_NONE : ms_facts_type(fn->facts, recv->id);
  const MsTyTable *types = &fn->cx->program->types;
  if (held == MS_TY_NONE || (!ms_ty_is(types, held, MS_BUILTIN_Nullable) && !ms_ty_is(types, held, MS_BUILTIN_Result)) ||
      ms_ty_args(types, held)[0] != ms_facts_type(fn->facts, expr->id)) return MIR_NONE;
  if (name_dies && !fn_fresh_owner(fn, temporary) && (temporary = fn_expr(fn, recv, LW_MOVE)) == MIR_NONE) return MIR_NONE;
  MirTy ty = MIR_VOID;
  const MirValue taken = fn_take_payload(fn, temporary, &ty);
  if (taken != MIR_NONE) fn_own_if_drop(fn, taken);
  return taken;
}
