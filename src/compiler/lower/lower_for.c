/* compiler/lower/lower_for.c: `for x in <list or range>`.
 *
 * A counted loop: block parameters (through MirVars) carry the index; the head compares it with the length, the
 * body binds the element, `step` adds one. A list the loop owns whose elements need a drop lives in a cursor
 * in memory (the list and the index of the first element not yet taken); the loop owner `close` thunk releases
 * what the loop never reached, wherever the loop ends. The checker records the loop variable's local on the
 * statement node. */
#include "compiler/lower/lower_fn.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/own/result_borrows.h"
#include "compiler/syntax/walk.h"

/* What the loop iterates and how it reaches each element. */
typedef struct ForSource {
  MirValue start, len;
  MirTy elem;
  MirValue list; /* a borrowed walk: the list */
  MirValue slot; /* a cursor walk: the slot holding the cursor */
  uint32_t cursor_type;
  MirTy list_ty;
  MirValue text;  /* a `chars` walk: the string, whose scalars are read in place */
  MirValue sep;   /* a `split` walk: the separator */
  MirVar width;   /* a `chars` or `split` walk: the bytes the round reads (a piece and its separator) */
  MirVar var;     /* a borrowed walk of an owning `var`: the loop reads the variable's value, which the loop carries */
  bool has_var;
  bool cursor, range, chars, split;
} ForSource;

static MirImm imm_field(uint32_t type, uint32_t field) {
  return (MirImm){.tag = MI_FIELD, .a = type, .b = field};
}

static MirImm imm_ty(MirTy ty) {
  return (MirImm){.tag = MI_TY, .a = ty};
}

static MirValue emit(LowerFn *fn, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty) {
  return mir_b_emit(&fn->b, op, args, nargs, imm, ty);
}

/* ---- the cursor type and its close thunk ---- */

/* The name `base` or, for the n-th cursor of another list type, `base.n`. */
static MsName numbered(Lower *cx, const char *base, uint32_t n) {
  if (n == 0) {
    return mir_name(cx->module, ms_span_of_text(base));
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "%s.%u", base, n);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return name;
}

static uint32_t add_cursor_type(Lower *cx, MsName name, MirTy list_ty) {
  MirModule *module = cx->module;
  const uint32_t id = mir_add_type(module, name);
  MirField *fields = MS_ARENA_NEW_ARRAY(&module->arena, MirField, 2);
  fields[0] = (MirField){mir_name(module, ms_span_of_text("list")), list_ty, 0, false};
  fields[1] = (MirField){mir_name(module, ms_span_of_text("next")), MIR_INT, 0, false};
  module->type_defs.ptr[id].fields = fields;
  module->type_defs.ptr[id].nfields = 2;
  return id;
}

/* `fn close(cursor: ptr)`: closes the elements the loop never took, first to last, when `part_close` is not none,
 * and releases the list from the first element the loop never took. */
static uint32_t add_cursor_close(Lower *cx, MsName name, uint32_t type, MirTy list_ty, uint32_t part_close) {
  MirBuilder b;
  const MirParam param = {MIR_PTR, (uint8_t)MM_BORROW};
  mir_b_init(&b, cx->module, name, &param, 1, MIR_VOID);
  b.func.linkage = ML_INTERNAL;
  MirValue cursor = MIR_NONE;
  mir_b_params(&b, &cursor, 1);
  const MirValue list_at = mir_b_emit(&b, MOP_PtrField, &cursor, 1, imm_field(type, 0), MIR_PTR);
  const MirValue next_at = mir_b_emit(&b, MOP_PtrField, &cursor, 1, imm_field(type, 1), MIR_PTR);
  const MirValue next = mir_b_emit(&b, MOP_Load, &next_at, 1, imm_ty(MIR_INT), MIR_INT);
  const MirValue list = mir_b_emit(&b, MOP_Take, &list_at, 1, imm_ty(list_ty), list_ty);
  MirValue from = next;
  if (part_close != MIR_NONE) {
    const MirTy elem_ty = mir_ty_data(cx->module, list_ty)->elem;
    const MirVar at = mir_b_declare_var(&b, MIR_INT, MM_BORROW);
    mir_b_def_var(&b, at, next);
    const MirBlock header = mir_b_new_block(&b);
    const MirBlock body = mir_b_new_block(&b);
    const MirBlock exit = mir_b_new_block(&b);
    mir_b_br(&b, header, NULL, 0);
    mir_b_switch_to(&b, header);
    const MirValue length = mir_b_emit(&b, MOP_ListLen, &list, 1, (MirImm){0}, MIR_INT);
    mir_b_br_if(&b, mir_b_icmp(&b, MCC_LT, mir_b_use_var(&b, at), length), body, NULL, 0, exit, NULL, 0);
    mir_b_seal_block(&b, body);
    mir_b_seal_block(&b, exit);
    mir_b_switch_to(&b, body);
    const MirValue take[2] = {list, mir_b_use_var(&b, at)};
    const MirValue item = mir_b_emit(&b, MOP_ListTake, take, 2, (MirImm){0}, elem_ty);
    mir_b_def_var(&b, at, mir_b_binop(&b, MOP_IAdd, mir_b_use_var(&b, at), mir_b_iconst(&b, 1)));
    lower_close_check(&b, mir_b_call(&b, part_close, &item, 1));
    mir_b_br(&b, header, NULL, 0);
    mir_b_seal_block(&b, header);
    mir_b_switch_to(&b, exit);
    from = mir_b_emit(&b, MOP_ListLen, &list, 1, (MirImm){0}, MIR_INT);
  }
  const MirValue release[2] = {list, from};
  (void)mir_b_emit(&b, MOP_ListRelease, release, 2, (MirImm){0}, MIR_NONE);
  mir_b_ret(&b, mir_b_unit(&b));
  uint32_t id = MIR_NONE;
  return mir_b_finish(&b, &id) ? id : MIR_NONE;
}

/* The cursor type for `list_ty` and the function closing it, made on first use. */
static bool cursor_for(LowerFn *fn, MirTy list_ty, uint32_t part_close, uint32_t *type, uint32_t *close) {
  Lower *cx = fn->cx;
  const bool closes = part_close != MIR_NONE;
  for (uint32_t n = 0;; n++) {
    const MsName name = numbered(cx, closes ? "ListCursorClosing" : "ListCursor", n);
    const uint32_t found = mir_type_by_name(cx->module, name);
    if (found == MIR_NONE) {
      *type = add_cursor_type(cx, name, list_ty);
      *close = add_cursor_close(cx, numbered(cx, closes ? "cursor.close.parts" : "cursor.close", n), *type, list_ty, part_close);
      return *close != MIR_NONE || fn_fail(fn, "the loop cursor close function was not built");
    }
    if (cx->module->type_defs.ptr[found].fields[0].ty == list_ty) {
      *type = found;
      *close = mir_func_by_name(cx->module, numbered(cx, closes ? "cursor.close.parts" : "cursor.close", n));
      return *close != MIR_NONE;
    }
  }
}

/* ---- the iterated value ---- */

/* `from..to` (the call `..`) written as the iterable. */
static bool is_range(const LowerFn *fn, const MsExpr *iter) {
  if (iter->kind != MS_E_CALL || iter->u.call.args.len != 2 || iter->u.call.callee->kind != MS_E_NAME) {
    return false;
  }
  const MsSpan name = ms_names_span(fn->cx->program->names, iter->u.call.callee->u.sym);
  return ms_span_is_text(name, "..");
}

/* `text.chars()` on a String written as the iterable: the loop reads each scalar from the string, with no list of
 * them. */
static const MsExpr *chars_receiver(const LowerFn *fn, const MsExpr *iter) {
  if (iter->kind != MS_E_CALL || iter->u.call.args.len != 0 || iter->u.call.callee->kind != MS_E_MEMBER ||
      !ms_span_is_text(ms_names_span(fn->cx->program->names, iter->u.call.callee->u.member.name), "chars")) {
    return NULL;
  }
  const MsExpr *receiver = iter->u.call.callee->u.member.left;
  const MsTy type = ms_ty_subst(&fn->cx->program->types, ms_facts_type(fn->facts, receiver->id), fn->subst.vars,
                                fn->subst.args, fn->subst.count);
  return ms_ty_is(&fn->cx->program->types, type, MS_BUILTIN_String) ? receiver : NULL;
}

/* `text.split(sep)` on a String written as the iterable: the loop reads each piece from the text by byte offset, with
 * no list of them. The pieces view the text in place, as in `native_on`; the checker keeps them from outliving it. */
static const MsExpr *split_receiver(const LowerFn *fn, const MsExpr *iter) {
  if (iter->kind != MS_E_CALL || iter->u.call.args.len != 1 || iter->u.call.callee->kind != MS_E_MEMBER ||
      !ms_span_is_text(ms_names_span(fn->cx->program->names, iter->u.call.callee->u.member.name), "split")) {
    return NULL;
  }
  const MsExpr *receiver = iter->u.call.callee->u.member.left;
  const MsTy type = ms_ty_subst(&fn->cx->program->types, ms_facts_type(fn->facts, receiver->id), fn->subst.vars,
                                fn->subst.args, fn->subst.count);
  return ms_ty_is(&fn->cx->program->types, type, MS_BUILTIN_String) ? receiver : NULL;
}

static bool source_chars(LowerFn *fn, const MsExpr *receiver, ForSource *src) {
  const MirValue text = fn_expr(fn, receiver, LW_BORROW);
  if (text == MIR_NONE) {
    return false;
  }
  *src = (ForSource){.elem = MIR_STR, .text = text, .chars = true};
  src->start = mir_b_iconst(&fn->b, 0);
  src->len = emit(fn, MOP_StrBytes, &text, 1, (MirImm){0}, MIR_INT);
  src->width = mir_b_declare_var(&fn->b, MIR_INT, MM_BORROW);
  mir_b_def_var(&fn->b, src->width, mir_b_iconst(&fn->b, 1));
  return true;
}

/* The offsets a split walk visits: 0 up to the text's length, one past it when the separator has bytes (the piece after
 * the last separator is empty). The separator is read before the first piece, as a list's would be. */
static bool source_split(LowerFn *fn, const MsExpr *receiver, const MsExpr *separator, ForSource *src) {
  const MirValue text = fn_expr(fn, receiver, LW_BORROW);
  const MirValue sep = text == MIR_NONE ? MIR_NONE : fn_expr(fn, separator, LW_BORROW);
  if (sep == MIR_NONE) {
    return false;
  }
  *src = (ForSource){.elem = MIR_STR, .text = text, .sep = sep, .split = true};
  src->start = mir_b_iconst(&fn->b, 0);
  const MirValue bytes = emit(fn, MOP_StrBytes, &text, 1, (MirImm){0}, MIR_INT);
  const MirValue cut = emit(fn, MOP_StrBytes, &sep, 1, (MirImm){0}, MIR_INT);
  const MirValue zero = mir_b_iconst(&fn->b, 0);
  const MirValue has_bytes = mir_b_icmp(&fn->b, MCC_GT, cut, zero);
  const MirValue extra = mir_b_select(&fn->b, has_bytes, mir_b_iconst(&fn->b, 1), zero);
  src->len = mir_b_binop(&fn->b, MOP_IAdd, bytes, extra);
  src->width = mir_b_declare_var(&fn->b, MIR_INT, MM_BORROW);
  mir_b_def_var(&fn->b, src->width, zero);
  return true;
}

/* The piece that starts at byte offset `index`: a view or an inline string, which the loop body's scope drops. The
 * round advances past the piece and its separator. */
static MirValue split_piece(LowerFn *fn, const ForSource *src, MirValue index) {
  MirParam *wanted = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirParam, 3);
  wanted[0] = (MirParam){MIR_STR, (uint8_t)MM_BORROW};
  wanted[1] = (MirParam){MIR_STR, (uint8_t)MM_BORROW};
  wanted[2] = (MirParam){MIR_INT, (uint8_t)MM_BORROW};
  const MirExtern def = {.name = mir_name(fn->cx->module, ms_span_of_text("msrt_string_split_at")),
                         .params = wanted, .nparams = 3, .ret = MIR_STR, .leaf = true, .role = MR_VIEW_RESULT};
  const uint32_t ext = mir_extern_intern(fn->cx->module, &def);
  const MirValue args[3] = {src->text, src->sep, index};
  const MirValue piece = mir_b_call_rt(&fn->b, ext, args, 3);
  fn_own_result(fn, piece);
  const MirValue used = emit(fn, MOP_StrBytes, &piece, 1, (MirImm){0}, MIR_INT);
  const MirValue cut = emit(fn, MOP_StrBytes, &src->sep, 1, (MirImm){0}, MIR_INT);
  mir_b_def_var(&fn->b, src->width, mir_b_binop(&fn->b, MOP_IAdd, used, cut));
  return piece;
}

/* The scalar at byte offset `index` of the string, an inline string whose length is the bytes the round used. */
static MirValue scalar_at(LowerFn *fn, const ForSource *src, MirValue index) {
  MirParam *wanted = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirParam, 3);
  wanted[0] = (MirParam){MIR_STR, (uint8_t)MM_BORROW};
  wanted[1] = (MirParam){MIR_INT, (uint8_t)MM_BORROW};
  const MirExtern def = {.name = mir_name(fn->cx->module, ms_span_of_text("msrt_string_scalar_text")),
                         .params = wanted, .nparams = 2, .ret = MIR_STR, .leaf = true,
                         .role = MR_STRING_SCALAR_TEXT};
  const uint32_t ext = mir_extern_intern(fn->cx->module, &def);
  const MirValue args[2] = {src->text, index};
  const MirValue scalar = mir_b_call_rt(&fn->b, ext, args, 2);
  fn_own_result(fn, scalar); /* a String like any other: the loop body's scope drops it */
  mir_b_def_var(&fn->b, src->width, emit(fn, MOP_StrBytes, &scalar, 1, (MirImm){0}, MIR_INT));
  return scalar;
}

static bool source_range(LowerFn *fn, const MsExpr *iter, ForSource *src) {
  const MirValue from = fn_expr(fn, iter->u.call.args.ptr[0].value, LW_BORROW);
  const MirValue to = fn_expr(fn, iter->u.call.args.ptr[1].value, LW_BORROW);
  if (from == MIR_NONE || to == MIR_NONE) {
    return false;
  }
  *src = (ForSource){.start = from, .len = to, .elem = MIR_INT, .range = true};
  return true;
}

/* A map or set walks the list of its entries or values, a copy the loop owns: the `entries` of a map, the `values`
 * of a set. MIR_NONE when `value` is neither. */
static MirValue collection_items(LowerFn *fn, const MsExpr *iter, MirValue value) {
  MsTyTable *types = &fn->cx->program->types;
  const MsTy type = ms_ty_subst(types, fn_read_type(fn, iter), fn->subst.vars, fn->subst.args, fn->subst.count);
  const bool map = ms_ty_is(types, type, MS_BUILTIN_Map);
  if (!map && !ms_ty_is(types, type, MS_BUILTIN_Set)) {
    return MIR_NONE;
  }
  const uint32_t method = lower_named_method(fn->cx, type, map ? MS_HOOK_ENTRIES : MS_HOOK_VALUES);
  if (method != MIR_NONE) {
    const MirValue items = mir_b_call(&fn->b, method, &value, 1);
    fn_own_result(fn, items);
    return items;
  }
  /* a bodiless `values` is the runtime's own */
  const MirTyData *set = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, value));
  MirValue items = MIR_NONE;
  const MirTy list_ty = set->nargs == 1 ? mir_ty_list(fn->cx->module, set->args[0]) : MIR_NONE;
  const MsSpan operation = ms_span_of_text("values");
  if (list_ty == MIR_NONE || !fn_native_on(fn, iter, type, operation, 1, &value, list_ty, &items)) {
    return MIR_NONE;
  }
  return items;
}

static bool source_list(LowerFn *fn, const MsExpr *iter, ForSource *src) {
  MsTyTable *types = &fn->cx->program->types;
  const MsTy checked = ms_ty_subst(types, fn_read_type(fn, iter), fn->subst.vars, fn->subst.args, fn->subst.count);
  const bool is_list = ms_ty_is(types, checked, MS_BUILTIN_List) && ms_ty_arg_count(types, checked) == 1;
  /* A narrowed local reads as its payload, which the variable itself does not hold. */
  const bool narrowed = fn_read_type(fn, iter) != ms_facts_type(fn->facts, iter->id);
  /* Elements that are closed (a resource with `close` and nothing else to drop) need the cursor too. */
  const uint32_t part_close = is_list ? lower_part_close(fn->cx, ms_ty_args(types, checked)[0]) : MIR_NONE;
  const bool elem_owned = is_list && (mir_needs_drop(fn->cx->module, fn_type(fn, ms_ty_args(types, checked)[0])) ||
                                      part_close != MIR_NONE);
  const bool last_owner = !narrowed && elem_owned && iter->kind == MS_E_NAME && fn->facts->last != NULL && fn->facts->last[iter->id] != 0;
  bool moved = ms_facts_use(fn->facts, iter->id) == MS_USE_MOVE || last_owner;
  /* `for x in make()?`: the payload of a Result the call made is the loop's own, so each element leaves it. */
  const bool unwrapped = iter->kind == MS_E_UNARY && iter->op == MS_U_TRY;
  MirValue list = fn_expr(fn, iter, moved || unwrapped ? LW_MOVE : LW_BORROW);
  if (list == MIR_NONE) {
    return false;
  }
  const MirValue items = collection_items(fn, iter, list);
  if (items != MIR_NONE) {
    list = items;
    moved = false;
  }
  const MirModule *module = fn->cx->module;
  const MirTy list_ty = mir_b_ty(&fn->b, list);
  if (mir_ty_data(module, list_ty)->kind != MK_LIST) {
    return fn_fail(fn, "`for` iterates a list or a range for now");
  }
  const MirTy elem = mir_ty_data(module, list_ty)->elem;
  /* A name or field reads a value its binding owns, though the instruction that made it may still be in reach. */
  const bool place = iter->kind == MS_E_NAME || iter->kind == MS_E_MEMBER;
  const bool fresh = !place && fn_fresh_owner(fn, list);
  *src = (ForSource){.elem = elem, .list_ty = list_ty, .list = list};
  src->has_var = !moved && !fresh && !narrowed && items == MIR_NONE && fn_owned_local(fn, iter, &src->var);
  if ((moved || fresh) && (mir_needs_drop(module, elem) || part_close != MIR_NONE)) {
    if (fresh) {
      const MirImm none = {0};
      (void)mir_b_emit(&fn->b, MOP_ScopeDisown, &list, 1, none, MIR_NONE);
    }
    uint32_t close = 0;
    if (!cursor_for(fn, list_ty, part_close, &src->cursor_type, &close)) {
      return false;
    }
    const MirTy cursor_ty = mir_ty_type(fn->cx->module, src->cursor_type);
    src->slot = emit(fn, MOP_Slot, NULL, 0, imm_ty(cursor_ty), MIR_PTR);
    const MirValue zero = mir_b_iconst(&fn->b, 0);
    const MirValue parts[2] = {list, zero};
    const MirImm type_imm = {.tag = MI_TYPE, .a = src->cursor_type};
    const MirValue held = emit(fn, MOP_TypeNew, parts, 2, type_imm, cursor_ty);
    const MirValue put[2] = {src->slot, held};
    (void)emit(fn, MOP_Put, put, 2, (MirImm){0}, MIR_NONE);
    const MirImm own = {.tag = MI_SCOPE, .a = fn_scope(fn), .b = close + 2};
    (void)emit(fn, MOP_ScopeOwn, &src->slot, 1, own, MIR_NONE);
    src->cursor = true;
  } else if (moved && !fresh) {
    fn_own(fn, fn_scope(fn), list);
  }
  return true;
}

/* ---- the loop ---- */

/* The list a cursor walk reads, as a borrow. */
static MirValue cursor_list(LowerFn *fn, const ForSource *src) {
  const MirValue at = emit(fn, MOP_PtrField, &src->slot, 1, imm_field(src->cursor_type, 0), MIR_PTR);
  return emit(fn, MOP_Load, &at, 1, imm_ty(src->list_ty), src->list_ty);
}

/* The element at `index`: the index itself for a range, a taken one when the loop owns the list. */
static MirValue element(LowerFn *fn, const ForSource *src, MirValue index, MirValue one) {
  if (src->range) {
    return index;
  }
  if (src->chars) {
    return scalar_at(fn, src, index);
  }
  if (src->split) {
    return split_piece(fn, src, index);
  }
  if (!src->cursor) {
    const MirValue args[2] = {src->has_var ? mir_b_use_var(&fn->b, src->var) : src->list, index};
    const MirValue element = emit(fn, MOP_ListGet, args, 2, (MirImm){0}, src->elem);
    fn_fault_site(fn, element);
    return element;
  }
  /* The cursor moves past the element before it is taken, so that leaving the loop anywhere after releases
   * only what comes after. */
  const MirValue sum[2] = {index, one};
  const MirValue next = emit(fn, MOP_IAdd, sum, 2, (MirImm){0}, MIR_INT);
  const MirValue at = emit(fn, MOP_PtrField, &src->slot, 1, imm_field(src->cursor_type, 1), MIR_PTR);
  const MirValue store[2] = {at, next};
  (void)emit(fn, MOP_Store, store, 2, (MirImm){0}, MIR_NONE);
  const MirValue args[2] = {cursor_list(fn, src), index};
  return fn_emit(fn, MOP_ListTake, args, 2, (MirImm){0}, src->elem);
}

static void enter(LowerFn *fn, MirBlock block) {
  mir_b_switch_to(&fn->b, block);
  fn->terminated = false;
}

static bool for_body(LowerFn *fn, const MsStmt *stmt, const ForSource *src, MirVar index, MirValue one,
                     MirBlock step, MirBlock exit, uint32_t local) {
  fn_loop_push(fn, exit, step);
  (void)fn_scope_begin(fn);
  const MirValue item = element(fn, src, mir_b_use_var(&fn->b, index), one);
  bool ok = item != MIR_NONE;
  if (ok) {
    MsTyTable *types = &fn->cx->program->types;
    const MsTy list = ms_ty_subst(types, fn_read_type(fn, stmt->u.each.iter), fn->subst.vars, fn->subst.args,
                                  fn->subst.count);
    const bool closes = src->cursor && ms_ty_arg_count(types, list) == 1 &&
                        fn_closer_for(fn, ms_facts_closer(fn->facts, stmt->id), ms_ty_args(types, list)[0]);
    if (closes) { /* each element of a consumed list closes in its round unless the body moves it on */
      ok = fn_bind_closing(fn, local, ms_ty_args(types, list)[0], item, false);
    } else {
      if (!src->cursor && !src->split && fn->local_owns != NULL && local < fn->nvars && mir_needs_drop(fn->cx->module, src->elem)) {
        fn->local_owns[local] = 2; /* an element of a list the loop only borrows: moving it out copies it */
      }
      if ((src->cursor || src->split) && fn->local_owns != NULL && local < fn->nvars && mir_needs_drop(fn->cx->module, src->elem)) {
        fn->local_owns[local] = 1; /* an element the loop took out of a list it owns: the body owns it */
      }
      if (src->cursor && local < fn->nvars && fn->vars[local] == 0 && mir_needs_drop(fn->cx->module, src->elem)) {
        fn->vars[local] = mir_b_declare_single(&fn->b, src->elem, MM_BORROW) + 1;
      }
      mir_b_def_var(&fn->b, fn_local(fn, local, src->elem), item);
    }
  }
  if (ok) {
    ok = fn_stmts(fn, stmt->u.each.body);
  }
  if (!fn->terminated) {
    fn_scope_end(fn);
  } else {
    fn->nopen--;
  }
  fn->nloops--;
  if (!fn->terminated) {
    mir_b_br(&fn->b, step, NULL, 0);
  }
  return ok;
}


/* ---- any iterator ---- */

/* `fn close(slot: ptr)`: drops the value a slot holds, for the loop that owns an iterator. */
static uint32_t drop_close_for(Lower *cx, MirTy ty) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "drop.%u", (unsigned)ty);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) {
    return found;
  }
  MirBuilder b;
  const MirParam param = {MIR_PTR, (uint8_t)MM_BORROW};
  mir_b_init(&b, cx->module, name, &param, 1, MIR_VOID);
  b.func.linkage = ML_INTERNAL;
  MirValue slot = MIR_NONE;
  mir_b_params(&b, &slot, 1);
  const MirValue value = mir_b_emit(&b, MOP_Take, &slot, 1, imm_ty(ty), ty);
  (void)mir_b_emit(&b, MOP_Drop, &value, 1, (MirImm){0}, MIR_NONE);
  mir_b_ret(&b, mir_b_unit(&b));
  uint32_t id = MIR_NONE;
  return mir_b_finish(&b, &id) ? id : MIR_NONE;
}

/* The slot an iterator loop advances. An iterator held in a variable is advanced in place: its value sits in a slot
 * for the loop, and goes back to the variable when the loop ends. Any other source is moved into a slot the loop owns.
 * Returns MIR_NONE after a failure. */
static MirValue iterator_slot(LowerFn *fn, const MsExpr *iter, bool on_variable, VarSlot *held, bool *lent) {
  const MsRef *iter_ref = iter->kind == MS_E_NAME ? ms_facts_ref(fn->facts, iter->id) : NULL;
  const uint32_t closing_at = fn_closing_at(fn, iter_ref, iter->kind == MS_E_NAME ? iter->u.sym : 0);
  if (on_variable && closing_at != UINT32_MAX) {
    /* A resource variable is advanced where it lives, so the body can still name it (`input.close()`). */
    const MirValue slot = fn->closing[closing_at];
    *held = (VarSlot){NULL, slot, MIR_VOID, MIR_NONE, true, MIR_NONE, MIR_NONE, NULL};
    return slot;
  }
  if (on_variable) {
    *lent = true;
    const MirValue slot = fn_var_slot(fn, iter, held, NULL, 0);
    return slot != MIR_NONE && fn_lend_writeback(fn, held) ? slot : MIR_NONE;
  }
  MirValue value = fn_expr(fn, iter, LW_MOVE);
  if (value == MIR_NONE) {
    return MIR_NONE;
  }
  const MirTy iter_ty = mir_b_ty(&fn->b, value);
  const bool owns = mir_needs_drop(fn->cx->module, iter_ty);
  if (owns) {
    if (fn_fresh_owner(fn, value)) {
      (void)mir_b_emit(&fn->b, MOP_ScopeDisown, &value, 1, (MirImm){0}, MIR_NONE);
    } else {
      value = fn_implicit_clone(fn, value, false);
    }
  }
  const MirValue slot = emit(fn, MOP_Slot, NULL, 0, imm_ty(iter_ty), MIR_PTR);
  const MirValue stored[2] = {slot, value};
  (void)emit(fn, owns ? MOP_Put : MOP_Store, stored, 2, (MirImm){0}, MIR_NONE);
  if (owns) {
    const uint32_t close = drop_close_for(fn->cx, iter_ty);
    if (close == MIR_NONE) {
      (void)fn_fail(fn, "the iterator close function was not built");
      return MIR_NONE;
    }
    const MirImm own = {.tag = MI_SCOPE, .a = fn_scope(fn), .b = close + 2};
    (void)emit(fn, MOP_ScopeOwn, &slot, 1, own, MIR_NONE);
  }
  return slot;
}

/* `for item in source { ... }` for a source that is not a list: the iterator lives in a slot the loop owns, and each
 * round calls the type's `next` on the slot; a `none` ends the loop. The item borrows from the result of `next`,
 * which the round owns. */
static bool for_iterator(LowerFn *fn, const MsStmt *stmt, const MsRef *binding) {
  const MsExpr *iter = stmt->u.each.iter;
  const MsTy type = ms_ty_subst(&fn->cx->program->types, fn_read_type(fn, iter), fn->subst.vars,
                                fn->subst.args, fn->subst.count);
  const MirTyData *iterator_data = mir_ty_data(fn->cx->module, fn_type(fn, type));
  /* An iterator behind an interface is advanced through its vtable: `next` is found in the interface by name. */
  const bool dispatched = iterator_data->kind == MK_IFACE;
  uint32_t next_index = UINT32_MAX;
  const MirIfaceDef *iface = dispatched ? &fn->cx->module->ifaces.ptr[iterator_data->id] : NULL;
  for (uint32_t at = 0; iface != NULL && at < iface->nmethods; at++) {
    if (ms_span_is_text(ms_names_span(&fn->cx->module->names, iface->methods[at].name), "next")) {
      next_index = at;
    }
  }
  const uint32_t next = dispatched ? MIR_NONE : lower_named_method(fn->cx, type, MS_HOOK_NEXT);
  if (next == MIR_NONE && next_index == UINT32_MAX) {
    return fn_fail(fn, "`for` needs a list, a range, or a value whose `next` has a body");
  }
  const bool on_variable = fn_place_changeable(fn, iter);
  VarSlot held = {0};
  bool lent = false; /* registered a writeback that the loop's end pops */
  const MirValue slot = iterator_slot(fn, iter, on_variable, &held, &lent);
  if (slot == MIR_NONE) {
    return false;
  }
  const MirBlock head = mir_b_new_block(&fn->b);
  const MirBlock body = mir_b_new_block(&fn->b);
  const MirBlock done = mir_b_new_block(&fn->b);
  const MirBlock exit = mir_b_new_block(&fn->b);
  mir_b_br(&fn->b, head, NULL, 0);
  enter(fn, head);
  mir_b_set_loc(&fn->b, fn_loc(fn, stmt->pos));
  /* The iterator is the receiver; each other parameter of `next` is an optional the loop leaves out. */
  const MirMethodSig *next_sig = dispatched ? &iface->methods[next_index] : NULL;
  const uint32_t next_nparams = dispatched ? next_sig->nparams + 1 : fn->cx->module->funcs.ptr[next].nparams;
  const MirParam *next_params = dispatched ? NULL : fn->cx->module->funcs.ptr[next].params;
  MirValue next_args[LOWER_MAX_ARGS] = {slot};
  if (next_nparams > LOWER_MAX_ARGS) {
    return fn_fail(fn, "`next` takes too many parameters");
  }
  for (uint32_t at = 1; at < next_nparams; at++) {
    const MirTy param_ty = dispatched ? next_sig->params[at - 1] : next_params[at].ty;
    if (param_ty != MIR_VOID && mir_ty_data(fn->cx->module, param_ty)->kind != MK_OPT) {
      return fn_fail(fn, "`next` of a `for` source takes only optional parameters");
    }
    next_args[at] = param_ty == MIR_VOID ? mir_b_unit(&fn->b) : fn_emit(fn, MOP_OptNone, NULL, 0, (MirImm){0}, param_ty);
  }
  const MirImm method = {.tag = MI_METHOD, .a = iterator_data->id, .b = next_index};
  if (dispatched) { /* the vtable call takes the interface value; its payload changes in place */
    next_args[0] = fn_emit(fn, MOP_Load, &slot, 1, imm_ty(fn_type(fn, type)), fn_type(fn, type));
  }
  const MirValue result = dispatched ? fn_emit(fn, MOP_CallMethod, next_args, next_nparams, method, next_sig->ret)
                                     : mir_b_call(&fn->b, next, next_args, next_nparams);
  const MirInstList *insts = &fn->b.func.blocks.ptr[fn->b.cur].insts;
  MirMode mode = MM_BORROW;
  const bool result_owned = result != MIR_NONE && mir_result_mode(fn->cx->module, &fn->b.func, &insts->ptr[insts->len - 1], &mode) &&
                            mode == MM_MOVE;
  if (result != MIR_NONE) {
    fn_unwind_site(fn, result); /* a cancel or fault `next` posted leaves here: its result is dead, not an answer to test */
  }
  const MirValue more = fn_iflet_test(fn, result);
  if (more == MIR_NONE) {
    return false;
  }
  /* A source that can fail answers `T?!`: an error leaves the function, `none` inside an ok ends the loop. */
  const MirTyData *answer = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, result));
  MirValue payload = result;
  if (answer->kind == MK_ALT) {
    const MirCaseDef *ok_case = &fn->cx->module->alts.ptr[answer->id].cases[0];
    const MirTy payload_ty = ok_case->nfields > 0 ? ok_case->fields[0].ty : MIR_VOID;
    const MirBlock inner = mir_b_new_block(&fn->b);
    const MirBlock failed = mir_b_new_block(&fn->b);
    mir_b_br_if(&fn->b, more, inner, NULL, 0, failed, NULL, 0);
    mir_b_seal_block(&fn->b, inner);
    mir_b_seal_block(&fn->b, failed);
    enter(fn, failed); /* a failed read leaves the loop with its error, as `?` would */
    if (result_owned) { /* the error leaves the answer; the scope drops what is left of it */
      fn_own(fn, fn_scope(fn), result);
    }
    if (!fn_return_error(fn, result)) {
      return false;
    }
    enter(fn, inner);
    const MirImm field = {.tag = MI_ALTFIELD, .a = answer->id, .b = 0, .c = 0};
    payload = mir_b_emit(&fn->b, MOP_AltGet, &result, 1, field, payload_ty);
    mir_b_br_if(&fn->b, mir_b_emit(&fn->b, MOP_OptIsSome, &payload, 1, (MirImm){0}, MIR_BOOL), body, NULL, 0, done, NULL, 0);
  } else {
    mir_b_br_if(&fn->b, more, body, NULL, 0, done, NULL, 0);
  }
  mir_b_seal_block(&fn->b, body);
  mir_b_seal_block(&fn->b, done);
  enter(fn, done);
  if (result_owned) {
    (void)emit(fn, MOP_Drop, &result, 1, (MirImm){0}, MIR_NONE);
  }
  mir_b_br(&fn->b, exit, NULL, 0);
  enter(fn, body);
  fn_loop_push(fn, exit, head);
  (void)fn_scope_begin(fn);
  MirValue item = MIR_NONE;
  /* An item a resource closes at the end of its round, unless the body moves it on. */
  const MsTy item_checked = ms_ty_subst(&fn->cx->program->types, ms_facts_type(fn->facts, stmt->id), fn->subst.vars,
                                        fn->subst.args, fn->subst.count);
  const bool closes = result_owned && answer->kind != MK_ALT && fn_closer_for(fn, ms_facts_closer(fn->facts, stmt->id), item_checked);
  bool bound = false;
  if (result_owned && answer->kind == MK_ALT) { /* the item leaves the owned answer: the loop variable owns it */
    MirTy inner_ty = MIR_VOID;
    const MirValue inner = fn_take_payload(fn, result, &inner_ty);
    const MirTy elem = mir_ty_data(fn->cx->module, inner_ty)->elem;
    item = emit(fn, MOP_OptUnbox, &inner, 1, (MirImm){0}, elem);
    if (mir_needs_drop(fn->cx->module, elem)) {
      fn_own(fn, fn_scope(fn), item);
    }
  } else if (result_owned) { /* the item leaves the owned Optional: the loop variable owns it */
    MirTy elem = MIR_VOID;
    item = fn_take_payload(fn, result, &elem);
    if (closes) {
      bound = fn_bind_closing(fn, binding->local, item_checked, item, false);
    } else if (mir_needs_drop(fn->cx->module, elem)) {
      fn_own(fn, fn_scope(fn), item);
    }
  } else {
    const MirTyData *opt = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, payload));
    item = emit(fn, MOP_OptGet, &payload, 1, (MirImm){0}, opt->elem);
  }
  const MirTyData *opt = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, payload));
  if (!bound) {
    mir_b_def_var(&fn->b, fn_local(fn, binding->local, opt->elem), item);
  }
  bool ok = fn_stmts(fn, stmt->u.each.body);
  if (!fn->terminated) {
    fn_scope_end(fn);
  } else {
    fn->nopen--;
  }
  fn->nloops--;
  if (!fn->terminated) {
    mir_b_br(&fn->b, head, NULL, 0);
  }
  mir_b_seal_block(&fn->b, head);
  mir_b_seal_block(&fn->b, exit);
  enter(fn, exit);
  if (on_variable) {
    if (lent) {
      fn_probe_end(fn, false);
    }
    if (!fn_var_slots_back(fn, &held, 1)) {
      return false;
    }
  }
  fn_scope_end(fn);
  return ok && !fn->failed;
}

/* ---- zero-allocation borrowed Map iteration ---- */

typedef enum MapIterKind {
  MAP_ITER_NONE,
  MAP_ITER_ENTRIES,
  MAP_ITER_KEYS,
  MAP_ITER_VALUES,
} MapIterKind;

static const MsExpr *expr_local_root(const MsExpr *expr) {
  while (expr != NULL && expr->kind == MS_E_MEMBER) {
    expr = expr->u.member.left;
  }
  return expr;
}

static bool expr_is_local(const LowerFn *fn, const MsExpr *expr, uint32_t local) {
  const MsExpr *root = expr_local_root(expr);
  if (root == NULL || root->kind != MS_E_NAME) {
    return false;
  }
  const MsRef *ref = ms_facts_ref(fn->facts, root->id);
  return ref != NULL && ref->kind == MS_REF_LOCAL && ref->local == local;
}

static bool expr_needs_drop(LowerFn *fn, const MsExpr *expr) {
  if (expr == NULL) {
    return false;
  }
  const MsTy checked = ms_ty_subst(&fn->cx->program->types, fn_read_type(fn, expr), fn->subst.vars, fn->subst.args, fn->subst.count);
  return checked != MS_TY_NONE && mir_needs_drop(fn->cx->module, fn_type(fn, checked));
}

typedef struct MapBorrowScan {
  LowerFn *fn;
  uint32_t map_local;
  uint32_t loop_local;
  bool map_mutable;
  bool unsafe;
} MapBorrowScan;

static bool loop_owned_use(const MapBorrowScan *s, const MsExpr *expr) {
  return expr_is_local(s->fn, expr, s->loop_local) && expr_needs_drop(s->fn, expr);
}

static void map_scan_stmt(void *ctx, const MsStmt *stmt) {
  MapBorrowScan *s = ctx;
  if (s->unsafe) { return; }
  if (stmt->kind == MS_S_ASSIGN) {
    if (!stmt->u.assign.member_target) {
      const MsRef *ref = ms_facts_ref(s->fn->facts, stmt->id);
      if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local == s->map_local) { s->unsafe = true; return; }
    } else if (expr_is_local(s->fn, stmt->u.assign.target, s->map_local)) {
      s->unsafe = true;
      return;
    }
    if (!stmt->u.assign.has_compound && loop_owned_use(s, stmt->u.assign.value)) { s->unsafe = true; }
  } else if (stmt->kind == MS_S_BIND) {
    if (loop_owned_use(s, stmt->u.bind.value)) { s->unsafe = true; }
  } else if (stmt->kind == MS_S_RETURN) {
    if (loop_owned_use(s, stmt->u.expr)) { s->unsafe = true; }
  } else if (stmt->kind == MS_S_FOR) {
    if (expr_is_local(s->fn, stmt->u.each.iter, s->loop_local) &&
        ms_facts_use(s->fn->facts, stmt->u.each.iter->id) == MS_USE_MOVE) { s->unsafe = true; }
  }
}

static void map_scan_expr(void *ctx, const MsExpr *expr) {
  MapBorrowScan *s = ctx;
  if (s->unsafe) { return; }
  if (expr->kind == MS_E_LAMBDA) { s->unsafe = true; return; }
  if (expr_is_local(s->fn, expr, s->loop_local) &&
      (ms_facts_use(s->fn->facts, expr->id) == MS_USE_MOVE ||
       (s->fn->facts->last != NULL && expr->id < s->fn->facts->node_count && s->fn->facts->last[expr->id] != 0))) {
    s->unsafe = true;
    return;
  }
  if (expr->kind == MS_E_CALL) {
    const MsCall *call = ms_facts_call(s->fn->facts, expr->id);
    const MsFunc *callee = call != NULL ? ms_own_find_func(s->fn->cx->program, &call->callee) : NULL;
    const bool ctor = call != NULL && (call->callee.kind == MS_REF_TYPE || call->callee.kind == MS_REF_CASE);
    const MsExpr *recv = expr->u.call.callee->kind == MS_E_MEMBER ? expr->u.call.callee->u.member.left : NULL;
    if (recv != NULL) {
      const bool recv_non_borrow = callee == NULL || (callee->params.len > 0 && (callee->params.ptr[0]->is_mutable || callee->params.ptr[0]->moving));
      if (recv_non_borrow && ((s->map_mutable && expr_is_local(s->fn, recv, s->map_local)) || loop_owned_use(s, recv))) {
        s->unsafe = true;
        return;
      }
    }
    const uint32_t offset = recv != NULL ? 1u : 0u;
    for (uint32_t i = 0; i < expr->u.call.args.len; i++) {
      const MsExpr *arg = expr->u.call.args.ptr[i].value;
      const uint32_t pidx = i + offset;
      const bool non_borrow = ctor || callee == NULL || pidx >= callee->params.len ||
                              callee->params.ptr[pidx]->is_mutable || callee->params.ptr[pidx]->moving;
      if (non_borrow && ((s->map_mutable && expr_is_local(s->fn, arg, s->map_local)) || loop_owned_use(s, arg))) {
        s->unsafe = true;
        return;
      }
    }
  } else if (expr->kind == MS_E_LIST) {
    for (uint32_t i = 0; i < expr->u.list.len; i++) {
      if (loop_owned_use(s, expr->u.list.ptr[i])) { s->unsafe = true; return; }
    }
  } else if (expr->kind == MS_E_MAP) {
    for (uint32_t i = 0; i < expr->u.map.len; i++) {
      if (loop_owned_use(s, expr->u.map.ptr[i].key) || loop_owned_use(s, expr->u.map.ptr[i].value)) { s->unsafe = true; return; }
    }
  } else if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR) {
    if (loop_owned_use(s, expr->u.bin.left) || loop_owned_use(s, expr->u.bin.right)) { s->unsafe = true; }
  } else if (expr->kind == MS_E_MATCH) {
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      if (loop_owned_use(s, expr->u.match.arms.ptr[i]->value)) { s->unsafe = true; return; }
    }
  }
}

static MapIterKind map_iter_source(const LowerFn *fn, const MsExpr *iter, const MsExpr **map_out) {
  MsTyTable *types = &fn->cx->program->types;
  if (iter->kind == MS_E_CALL && iter->u.call.args.len == 0 && iter->u.call.callee->kind == MS_E_MEMBER) {
    const MsSpan name = ms_names_span(fn->cx->program->names, iter->u.call.callee->u.member.name);
    MapIterKind kind = MAP_ITER_NONE;
    if (ms_span_is_text(name, "entries")) {
      kind = MAP_ITER_ENTRIES;
    } else if (ms_span_is_text(name, "keys")) {
      kind = MAP_ITER_KEYS;
    } else if (ms_span_is_text(name, "values")) {
      kind = MAP_ITER_VALUES;
    }
    if (kind != MAP_ITER_NONE) {
      const MsExpr *recv = iter->u.call.callee->u.member.left;
      const MsTy recv_ty = ms_ty_subst(types, fn_read_type(fn, recv), fn->subst.vars, fn->subst.args, fn->subst.count);
      if (ms_ty_is(types, recv_ty, MS_BUILTIN_Map)) {
        *map_out = recv;
        return kind;
      }
    }
  }
  const MsTy iter_ty = ms_ty_subst(types, fn_read_type(fn, iter), fn->subst.vars, fn->subst.args, fn->subst.count);
  if (ms_ty_is(types, iter_ty, MS_BUILTIN_Map)) {
    *map_out = iter;
    return MAP_ITER_ENTRIES;
  }
  return MAP_ITER_NONE;
}

static uint32_t map_iter_extern(Lower *cx, const char *name, const MirParam *params, uint32_t count, MirTy ret) {
  MirParam *own = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, count);
  for (uint32_t i = 0; i < count; i++) {
    own[i] = params[i];
  }
  const MirExtern def = {.name = mir_name(cx->module, ms_span_of_text(name)), .params = own, .nparams = count, .ret = ret, .leaf = true};
  return mir_extern_intern(cx->module, &def);
}

static bool try_for_map_borrowed(LowerFn *fn, const MsStmt *stmt, const MsRef *binding, bool *handled) {
  *handled = false;
  const MsExpr *iter = stmt->u.each.iter;
  const MsExpr *map_expr = NULL;
  const MapIterKind kind = map_iter_source(fn, iter, &map_expr);
  if (kind == MAP_ITER_NONE || ms_facts_use(fn->facts, iter->id) == MS_USE_MOVE) {
    return true;
  }
  const MsExpr *root = expr_local_root(map_expr);
  if (root == NULL || root->kind != MS_E_NAME) {
    return true;
  }
  const MsRef *map_ref = ms_facts_ref(fn->facts, root->id);
  if (map_ref == NULL || map_ref->kind != MS_REF_LOCAL) {
    return true;
  }
  const MsTy map_checked = ms_ty_subst(&fn->cx->program->types, fn_read_type(fn, map_expr), fn->subst.vars, fn->subst.args, fn->subst.count);
  const MirTy map_ty = fn_type(fn, map_checked);
  const MirTyData *map_data = mir_ty_data(fn->cx->module, map_ty);
  if (map_data->kind != MK_OBJ || map_data->obj_class != MIR_OBJ_COLLECTION || map_data->nargs != 2) {
    return true;
  }
  const MirTy key_ty = map_data->args[0];
  const MirTy val_ty = map_data->args[1];
  const MirTy elem_ty = fn_type(fn, ms_ty_subst(&fn->cx->program->types, ms_facts_type(fn->facts, stmt->id), fn->subst.vars,
                                                fn->subst.args, fn->subst.count));
  if (key_ty == MIR_VOID || val_ty == MIR_VOID || elem_ty == MIR_VOID) {
    return true;
  }
  if (kind == MAP_ITER_ENTRIES && mir_ty_data(fn->cx->module, elem_ty)->kind != MK_TYPE) {
    return true;
  }
  MirVar unused_var = 0;
  MapBorrowScan scan = {.fn = fn, .map_local = map_ref->local, .loop_local = binding->local,
                        .map_mutable = fn_owned_local(fn, root, &unused_var)};
  const MsVisitor visitor = {.ctx = &scan, .stmt = map_scan_stmt, .expr = map_scan_expr};
  ms_walk_block(&visitor, stmt->u.each.body);
  if (scan.unsafe) {
    return true;
  }
  *handled = true;
  const MirValue map = fn_expr(fn, map_expr, LW_BORROW);
  if (map == MIR_NONE) {
    return false;
  }
  const MirParam on_map = {map_ty, (uint8_t)MM_BORROW}, ptr = {MIR_PTR, (uint8_t)MM_BORROW}, num = {MIR_INT, (uint8_t)MM_BORROW};
  const MirParam entry_params[] = {on_map, ptr, ptr, num, ptr, ptr};
  const uint32_t count_fn = map_iter_extern(fn->cx, "msrt_map_slot_count", &on_map, 1, MIR_INT);
  const uint32_t entry_fn = map_iter_extern(fn->cx, "msrt_map_entry_ptrs", entry_params, 6, MIR_BOOL);
  const MirValue kd = emit(fn, MOP_TypeDesc, NULL, 0, imm_ty(key_ty), MIR_PTR);
  const MirValue vd = emit(fn, MOP_TypeDesc, NULL, 0, imm_ty(val_ty), MIR_PTR);
  const MirValue kp = emit(fn, MOP_Slot, NULL, 0, imm_ty(MIR_PTR), MIR_PTR);
  const MirValue vp = emit(fn, MOP_Slot, NULL, 0, imm_ty(MIR_PTR), MIR_PTR);
  const MirValue entry_slot = kind == MAP_ITER_ENTRIES ? emit(fn, MOP_Slot, NULL, 0, imm_ty(elem_ty), MIR_PTR) : MIR_NONE;
  const MirValue total = mir_b_call_rt(&fn->b, count_fn, &map, 1);
  const MirValue one = mir_b_iconst(&fn->b, 1);
  const MirVar index = mir_b_declare_var(&fn->b, MIR_INT, MM_BORROW);
  mir_b_def_var(&fn->b, index, mir_b_iconst(&fn->b, 0));
  const MirBlock head = mir_b_new_block(&fn->b);
  const MirBlock probe = mir_b_new_block(&fn->b);
  const MirBlock body = mir_b_new_block(&fn->b);
  const MirBlock step = mir_b_new_block(&fn->b);
  const MirBlock exit = mir_b_new_block(&fn->b);
  mir_b_br(&fn->b, head, NULL, 0);
  enter(fn, head);
  const MirValue more = mir_b_icmp(&fn->b, MCC_LT, mir_b_use_var(&fn->b, index), total);
  mir_b_br_if(&fn->b, more, probe, NULL, 0, exit, NULL, 0);
  mir_b_seal_block(&fn->b, probe);
  enter(fn, probe);
  const MirValue entry_args[] = {map, kd, vd, mir_b_use_var(&fn->b, index), kp, vp};
  mir_b_br_if(&fn->b, mir_b_call_rt(&fn->b, entry_fn, entry_args, 6), body, NULL, 0, step, NULL, 0);
  mir_b_seal_block(&fn->b, body);
  enter(fn, body);
  fn_loop_push(fn, exit, step);
  (void)fn_scope_begin(fn);
  MirValue item = MIR_NONE;
  if (kind == MAP_ITER_KEYS) {
    const MirValue kptr = emit(fn, MOP_Load, &kp, 1, imm_ty(MIR_PTR), MIR_PTR);
    item = emit(fn, MOP_Load, &kptr, 1, imm_ty(key_ty), key_ty);
  } else if (kind == MAP_ITER_VALUES) {
    const MirValue vptr = emit(fn, MOP_Load, &vp, 1, imm_ty(MIR_PTR), MIR_PTR);
    item = emit(fn, MOP_Load, &vptr, 1, imm_ty(val_ty), val_ty);
  } else {
    const uint32_t entry_id = mir_ty_data(fn->cx->module, elem_ty)->id;
    const MirValue kptr = emit(fn, MOP_Load, &kp, 1, imm_ty(MIR_PTR), MIR_PTR);
    const MirValue k = emit(fn, MOP_Load, &kptr, 1, imm_ty(key_ty), key_ty);
    const MirValue vptr = emit(fn, MOP_Load, &vp, 1, imm_ty(MIR_PTR), MIR_PTR);
    const MirValue v = emit(fn, MOP_Load, &vptr, 1, imm_ty(val_ty), val_ty);
    const MirValue kdst = emit(fn, MOP_PtrField, &entry_slot, 1, imm_field(entry_id, 0), MIR_PTR);
    const MirValue kstore[2] = {kdst, k};
    (void)emit(fn, MOP_Store, kstore, 2, (MirImm){0}, MIR_NONE);
    const MirValue vdst = emit(fn, MOP_PtrField, &entry_slot, 1, imm_field(entry_id, 1), MIR_PTR);
    const MirValue vstore[2] = {vdst, v};
    (void)emit(fn, MOP_Store, vstore, 2, (MirImm){0}, MIR_NONE);
    item = emit(fn, MOP_Load, &entry_slot, 1, imm_ty(elem_ty), elem_ty);
  }
  mir_b_def_var(&fn->b, fn_local(fn, binding->local, elem_ty), item);
  const bool ok = fn_stmts(fn, stmt->u.each.body);
  if (!fn->terminated) {
    fn_scope_end(fn);
  } else {
    fn->nopen--;
  }
  fn->nloops--;
  if (!fn->terminated) {
    mir_b_br(&fn->b, step, NULL, 0);
  }
  mir_b_seal_block(&fn->b, step);
  if (fn->b.links.ptr[step].preds.len > 0) {
    enter(fn, step);
    mir_b_set_loc(&fn->b, fn_loc(fn, stmt->pos));
    mir_b_def_var(&fn->b, index, mir_b_binop(&fn->b, MOP_IAdd, mir_b_use_var(&fn->b, index), one));
    mir_b_br(&fn->b, head, NULL, 0);
  }
  mir_b_seal_block(&fn->b, head);
  mir_b_seal_block(&fn->b, exit);
  enter(fn, exit);
  fn_scope_end(fn);
  return ok && !fn->failed;
}

bool fn_for(LowerFn *fn, const MsStmt *stmt) {
  const MsRef *binding = ms_facts_ref(fn->facts, stmt->id);
  if (binding == NULL || binding->kind != MS_REF_LOCAL) {
    return fn_fail(fn, "a `for` loop has no loop variable");
  }
  const MsExpr *iter = stmt->u.each.iter;
  (void)fn_scope_begin(fn);
  bool map_handled = false;
  if (!try_for_map_borrowed(fn, stmt, binding, &map_handled)) {
    return false;
  }
  if (map_handled) {
    return true;
  }
  const MsExpr *chars = chars_receiver(fn, iter);
  const MsExpr *split = split_receiver(fn, iter);
  const MirTy iter_ty = is_range(fn, iter) || chars != NULL || split != NULL ? MIR_INT : fn_type(fn, fn_read_type(fn, iter));
  const MirTyData *iter_data = mir_ty_data(fn->cx->module, iter_ty);
  const bool collection = iter_data->kind == MK_OBJ && iter_data->obj_class == MIR_OBJ_COLLECTION;
  if (iter_ty != MIR_INT && iter_data->kind != MK_LIST && !collection) {
    return for_iterator(fn, stmt, binding);
  }
  ForSource src;
  const bool sourced = chars != NULL ? source_chars(fn, chars, &src)
                       : split != NULL ? source_split(fn, split, iter->u.call.args.ptr[0].value, &src)
                       : is_range(fn, iter) ? source_range(fn, iter, &src) : source_list(fn, iter, &src);
  if (!sourced) {
    return false;
  }
  if (!src.range && !src.chars && !src.split) {
    src.start = mir_b_iconst(&fn->b, 0);
    const MirValue list = src.cursor ? cursor_list(fn, &src) : src.list;
    src.len = emit(fn, MOP_ListLen, &list, 1, (MirImm){0}, MIR_INT);
  }
  const MirValue one = mir_b_iconst(&fn->b, 1);
  const MirVar index = mir_b_declare_var(&fn->b, MIR_INT, MM_BORROW);
  mir_b_def_var(&fn->b, index, src.start);
  const MirBlock head = mir_b_new_block(&fn->b);
  const MirBlock body = mir_b_new_block(&fn->b);
  const MirBlock step = mir_b_new_block(&fn->b);
  const MirBlock exit = mir_b_new_block(&fn->b);
  mir_b_br(&fn->b, head, NULL, 0);
  enter(fn, head);
  const MirValue more = mir_b_icmp(&fn->b, MCC_LT, mir_b_use_var(&fn->b, index), src.len);
  mir_b_br_if(&fn->b, more, body, NULL, 0, exit, NULL, 0);
  mir_b_seal_block(&fn->b, body);
  enter(fn, body);
  const bool ok = for_body(fn, stmt, &src, index, one, step, exit, binding->local);
  mir_b_seal_block(&fn->b, step);
  if (fn->b.links.ptr[step].preds.len > 0) {
    enter(fn, step);
    mir_b_set_loc(&fn->b, fn_loc(fn, stmt->pos));
    const MirValue by = src.chars || src.split ? mir_b_use_var(&fn->b, src.width) : one;
    mir_b_def_var(&fn->b, index, mir_b_binop(&fn->b, MOP_IAdd, mir_b_use_var(&fn->b, index), by));
    mir_b_br(&fn->b, head, NULL, 0);
  }
  mir_b_seal_block(&fn->b, head);
  mir_b_seal_block(&fn->b, exit);
  enter(fn, exit);
  fn_scope_end(fn);
  return ok && !fn->failed;
}
