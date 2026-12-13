/* compiler/lower/lower_for.c: `for x in <list, range, string view, borrowed map, or iterator>`. */
#include "compiler/lower/lower_internal.h"
#include "compiler/syntax/walk.h"

typedef enum { MAP_ITER_NONE, MAP_ITER_ENTRIES, MAP_ITER_KEYS, MAP_ITER_VALUES } MapIterKind;

typedef struct ForSource {
  MirValue start, len, list, slot, text, sep, map_slots, entry_slot;
  MirTy elem, list_ty, map_key_ty, map_val_ty, array_ty;
  uint32_t cursor_type, map_slot_id, array_len;
  int64_t map_slot_stride;
  MirVar width, var;
  MapIterKind map_kind;
  bool has_var, cursor, range, chars, split, array;
} ForSource;

static MsName numbered(Lower *cx, const char *base, uint32_t n) {
  return n == 0 ? mir_name(cx->module, ms_span_of_text(base)) : lower_fmt_name(cx, "%s.%u", base, n);
}

static bool cursor_for(LowerFn *fn, MirTy list_ty, uint32_t part_close, uint32_t *type, uint32_t *close) {
  Lower *cx = fn->cx;
  const bool closes = part_close != MIR_NONE;
  for (uint32_t n = 0;; n++) {
    const MsName cname = numbered(cx, closes ? "ListCursorClosing" : "ListCursor", n);
    const uint32_t found = mir_type_by_name(cx->module, cname);
    if (found != MIR_NONE) {
      if (cx->module->type_defs.ptr[found].fields[0].ty != list_ty) continue;
      *type = found;
      *close = mir_func_by_name(cx->module, numbered(cx, closes ? "cursor.close.parts" : "cursor.close", n));
      return *close != MIR_NONE;
    }
    MirModule *m = cx->module;
    const uint32_t id = mir_add_type(m, cname);
    MirField *fields = MS_ARENA_NEW_ARRAY(&m->arena, MirField, 2);
    fields[0] = (MirField){mir_name(m, ms_span_of_text("list")), list_ty, 0, false};
    fields[1] = (MirField){mir_name(m, ms_span_of_text("next")), MIR_INT, 0, false};
    m->type_defs.ptr[id].fields = fields;
    m->type_defs.ptr[id].nfields = 2;
    *type = id;
    MirBuilder b;
    const MirValue cursor = lower_b_thunk_begin(cx, &b, numbered(cx, closes ? "cursor.close.parts" : "cursor.close", n), MIR_PTR, MM_BORROW, MIR_VOID);
    const MirValue next = mir_b_load(&b, mir_b_ptr_field(&b, cursor, id, 1), MIR_INT);
    const MirValue list = mir_b_take(&b, mir_b_ptr_field(&b, cursor, id, 0), list_ty);
    const uint32_t ldef_id = mir_ty_data(m, list_ty)->id;
    const MirTypeDef *ldef = &m->type_defs.ptr[ldef_id];
    const MirTy elem_ty = ldef->seq_elem1 - 1;
    const MirValue buf = mir_b_type_get(&b, list, ldef_id, 0, ldef->fields[0].ty);
    const uint32_t bdef_id = mir_ty_data(m, ldef->fields[0].ty)->id;
    const MirTypeDef *bdef = &m->type_defs.ptr[bdef_id];
    const MirValue ptr = mir_b_opt_get(&b, mir_b_type_get(&b, buf, bdef_id, 0, bdef->fields[0].ty), MIR_PTR);
    const MirValue len = mir_b_emit1(&b, MOP_Conv, mir_b_type_get(&b, buf, bdef_id, 1, bdef->fields[1].ty), mir_imm_none(), MIR_INT);
    const MirValue cap = mir_b_emit1(&b, MOP_Conv, mir_b_type_get(&b, buf, bdef_id, 2, bdef->fields[2].ty), mir_imm_none(), MIR_INT);
    MirLayouts layouts; mir_layouts_init(&layouts, m);
    const int64_t stride = (int64_t)mir_type_mem(&layouts, elem_ty).size;
    mir_layouts_free(&layouts);
    if (closes || mir_needs_drop(m, elem_ty)) {
      const MirVar at = mir_b_declare_var(&b, MIR_INT, MM_BORROW);
      mir_b_def_var(&b, at, next);
      const MirBlock hdr = mir_b_new_block(&b), body = mir_b_new_block(&b), exit = mir_b_new_block(&b);
      mir_b_jmp(&b, hdr);
      mir_b_switch_to(&b, hdr);
      mir_b_cond(&b, mir_b_icmp(&b, MCC_LT, mir_b_use_var(&b, at), len), body, exit);
      mir_b_seal_block(&b, exit);
      mir_b_enter(&b, body);
      const MirValue slot = mir_b_emit2(&b, MOP_PtrAdd, ptr, mir_b_binop(&b, MOP_IMul, mir_b_use_var(&b, at), mir_b_iconst(&b, stride)), mir_imm_none(), MIR_PTR);
      const MirValue item = mir_b_take(&b, slot, elem_ty);
      mir_b_def_var(&b, at, mir_b_binop(&b, MOP_IAdd, mir_b_use_var(&b, at), mir_b_iconst(&b, 1)));
      if (closes) lower_close_check(&b, mir_b_call1(&b, part_close, item));
      else mir_b_drop(&b, item);
      mir_b_jmp(&b, hdr);
      mir_b_seal_block(&b, hdr);
      mir_b_switch_to(&b, exit);
    }
    const MirBlock free_blk = mir_b_new_block(&b), done_blk = mir_b_new_block(&b);
    mir_b_cond(&b, mir_b_icmp(&b, MCC_NE, cap, mir_b_iconst(&b, 0)), free_blk, done_blk);
    mir_b_seal_block(&b, done_blk);
    mir_b_enter(&b, free_blk);
    const MirParam fp = {MIR_PTR, (uint8_t)MM_BORROW};
    (void)mir_b_call_rt1(&b, lower_rt_extern(cx, "msrt_free", &fp, 1, MIR_VOID, false), ptr);
    mir_b_jmp(&b, done_blk);
    mir_b_switch_to(&b, done_blk);
    mir_b_forget(&b, list);
    mir_b_ret(&b, mir_b_unit(&b));
    *close = lower_b_finish(&b);
    return *close != MIR_NONE || fn_fail(fn, "the loop cursor close function was not built");
  }
}

static bool counter_range(LowerFn *fn, const MsExpr *iter, MirTy *type) {
  if (iter->kind != MS_E_CALL || iter->u.call.args.len != 2 || iter->u.call.callee->kind != MS_E_NAME ||
      !lower_name_is(fn->cx, iter->u.call.callee->u.sym, "..")) return false;
  *type = fn_type(fn, fn_read_type(fn, iter->u.call.args.ptr[0].value));
  return *type == MIR_INT || *type == MIR_UINT64;
}

static const MsExpr *string_method_receiver(const LowerFn *fn, const MsExpr *iter, uint32_t argc, const char *method) {
  if (iter->kind != MS_E_CALL || iter->u.call.args.len != argc || iter->u.call.callee->kind != MS_E_MEMBER ||
      !ms_span_is_text(ms_names_span(fn->cx->program->names, iter->u.call.callee->u.member.name), method)) return NULL;
  const MsExpr *recv = iter->u.call.callee->u.member.left;
  return ms_ty_is(&fn->cx->program->types, fn_node_checked(fn, recv->id), MS_BUILTIN_String) ? recv : NULL;
}

static bool source_string_walk(LowerFn *fn, const MsExpr *receiver, const MsExpr *separator, ForSource *src) {
  const MirValue text = fn_expr(fn, receiver, LW_BORROW);
  const MirValue sep = text == MIR_NONE || separator == NULL ? MIR_NONE : fn_expr(fn, separator, LW_BORROW);
  if (text == MIR_NONE || (separator != NULL && sep == MIR_NONE)) return false;
  *src = (ForSource){.elem = MIR_STR, .text = text, .sep = sep, .start = mir_b_iconst(&fn->b, 0), .chars = separator == NULL, .split = separator != NULL};
  const MirValue bytes = mir_b_emit1(&fn->b, MOP_StrBytes, text, mir_imm_none(), MIR_INT);
  src->len = separator == NULL ? bytes
             : mir_b_binop(&fn->b, MOP_IAdd, bytes,
                           mir_b_select(&fn->b, mir_b_icmp(&fn->b, MCC_GT, mir_b_emit1(&fn->b, MOP_StrBytes, sep, mir_imm_none(), MIR_INT), src->start),
                                        mir_b_iconst(&fn->b, 1), src->start));
  src->width = mir_b_declare_var(&fn->b, MIR_INT, MM_BORROW);
  mir_b_def_var(&fn->b, src->width, mir_b_iconst(&fn->b, separator == NULL ? 1 : 0));
  return true;
}

static MirValue collection_items(LowerFn *fn, const MsExpr *iter, MirValue value) {
  MsTyTable *types = &fn->cx->program->types;
  const MsTy type = fn_subst(fn, fn_read_type(fn, iter));
  const bool map = ms_ty_is(types, type, MS_BUILTIN_Map);
  if (!map && !ms_ty_is(types, type, MS_BUILTIN_Set)) return MIR_NONE;
  const uint32_t method = lower_named_method(fn->cx, type, map ? MS_HOOK_ENTRIES : MS_HOOK_VALUES);
  if (method != MIR_NONE) { const MirValue items = mir_b_call1(&fn->b, method, value); fn_own_result(fn, items); return items; }
  const MsTy elem = ms_ty_arg_count(types, type) == 1 ? ms_ty_args(types, type)[0] : MS_TY_NONE;
  MsTy list_ms = MS_TY_NONE;
  for (size_t i = 1; elem != MS_TY_NONE && i < types->rows.len; i++) {
    const MsTyRow *r = &types->rows.ptr[i];
    if (r->builtin == MS_BUILTIN_List && r->arg_count == 1) {
      list_ms = ms_ty_intern(types, &(const MsTyDesc){.name = r->name, .id = r->id, .kind = (MsTyKind)r->kind,
                                                      .builtin = MS_BUILTIN_List, .def = r->def, .args = &elem, .arg_count = 1});
      break;
    }
  }
  const MirTy list_ty = list_ms != MS_TY_NONE ? fn_type(fn, list_ms) : MIR_NONE;
  MirValue items = MIR_NONE;
  return list_ty != MIR_NONE && fn_native_on(fn, iter, type, ms_span_of_text("values"), 1, &value, list_ty, &items) ? items : MIR_NONE;
}

static bool source_list(LowerFn *fn, const MsExpr *iter, ForSource *src) {
  MsTyTable *types = &fn->cx->program->types;
  const MsTy checked = fn_subst(fn, fn_read_type(fn, iter));
  const bool is_list = ms_ty_is(types, checked, MS_BUILTIN_List) && ms_ty_arg_count(types, checked) == 1;
  const bool narrowed = fn_is_narrowed(fn, iter);
  const uint32_t part_close = is_list ? lower_part_close(fn->cx, ms_ty_args(types, checked)[0]) : MIR_NONE;
  const bool elem_owned = is_list && (fn_drops(fn, fn_type(fn, ms_ty_args(types, checked)[0])) || part_close != MIR_NONE);
  bool moved = ms_facts_use(fn->facts, iter->id) == MS_USE_MOVE || (!narrowed && elem_owned && iter->kind == MS_E_NAME && fn_is_last(fn, iter->id));
  MirValue list = fn_expr(fn, iter, moved || (iter->kind == MS_E_UNARY && iter->op == MS_U_TRY) ? LW_MOVE : LW_BORROW);
  if (list == MIR_NONE) return false;
  const MirValue items = collection_items(fn, iter, list);
  if (items != MIR_NONE) { list = items; moved = false; }
  const MirTy list_ty = fn_val_ty(fn, list);
  MirTy elem = MIR_NONE;
  if (!mir_ty_is_list(fn->cx->module, list_ty, &elem)) return fn_fail(fn, "`for` iterates a list or a range for now");
  const bool fresh = iter->kind != MS_E_NAME && iter->kind != MS_E_MEMBER && fn_fresh_owner(fn, list);
  *src = (ForSource){.elem = elem, .list_ty = list_ty, .list = list};
  src->has_var = !moved && !fresh && !narrowed && items == MIR_NONE && fn_owned_local(fn, iter, &src->var);
  if ((moved || fresh) && (fn_drops(fn, elem) || part_close != MIR_NONE)) {
    if (fresh) mir_b_disown(&fn->b, list);
    uint32_t close = 0;
    if (!cursor_for(fn, list_ty, part_close, &src->cursor_type, &close)) return false;
    const MirTy cty = mir_ty_type(fn->cx->module, src->cursor_type);
    src->slot = mir_b_slot(&fn->b, cty);
    mir_b_put(&fn->b, src->slot, mir_b_emit2(&fn->b, MOP_TypeNew, list, mir_b_iconst(&fn->b, 0), mir_imm_type(src->cursor_type), cty));
    (void)mir_b_emit1(&fn->b, MOP_Scope, src->slot, (MirImm){.tag = MI_SCOPE, .i = MSO_OWN, .a = fn_scope(fn), .b = close + 2}, MIR_NONE);
    src->cursor = true;
  } else if (moved && !fresh) fn_own(fn, fn_scope(fn), list);
  return true;
}

/* ---- zero-allocation borrowed Map iteration scan & setup ---- */

static bool expr_is_local(const LowerFn *fn, const MsExpr *expr, uint32_t local) {
  const MsRef *ref = fn_name_fact(fn, fn_member_root(expr));
  return ref != NULL && ref->kind == MS_REF_LOCAL && ref->local == local;
}

typedef struct MapBorrowScan { LowerFn *fn; uint32_t map_local, loop_local; bool map_mutable, unsafe; } MapBorrowScan;

static bool loop_owned_use(const MapBorrowScan *s, const MsExpr *expr) {
  if (expr == NULL || !expr_is_local(s->fn, expr, s->loop_local)) return false;
  const MsTy c = fn_subst_or_none(s->fn, fn_read_type(s->fn, expr));
  return c != MS_TY_NONE && fn_drops(s->fn, fn_type(s->fn, c));
}

static void map_scan_stmt(void *ctx, const MsStmt *stmt) {
  MapBorrowScan *s = ctx;
  if (s->unsafe) return;
  if (stmt->kind == MS_S_ASSIGN) {
    if (!stmt->u.assign.member_target) {
      const MsRef *ref = ms_facts_ref(s->fn->facts, stmt->id);
      if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local == s->map_local) { s->unsafe = true; return; }
    } else if (expr_is_local(s->fn, stmt->u.assign.target, s->map_local)) { s->unsafe = true; return; }
    s->unsafe |= !stmt->u.assign.has_compound && loop_owned_use(s, stmt->u.assign.value);
  } else if (stmt->kind == MS_S_BIND || stmt->kind == MS_S_RETURN) {
    s->unsafe |= loop_owned_use(s, stmt->kind == MS_S_BIND ? stmt->u.bind.value : stmt->u.expr);
  } else if (stmt->kind == MS_S_FOR) {
    s->unsafe |= expr_is_local(s->fn, stmt->u.each.iter, s->loop_local) && ms_facts_use(s->fn->facts, stmt->u.each.iter->id) == MS_USE_MOVE;
  }
}

static void map_scan_expr(void *ctx, const MsExpr *expr) {
  MapBorrowScan *s = ctx;
  if (s->unsafe) return;
  if (expr->kind == MS_E_LAMBDA || (expr_is_local(s->fn, expr, s->loop_local) &&
      (ms_facts_use(s->fn->facts, expr->id) == MS_USE_MOVE || (expr->id < s->fn->facts->node_count && fn_is_last(s->fn, expr->id))))) {
    s->unsafe = true;
    return;
  }
  if (expr->kind == MS_E_CALL) {
    const MsCall *call = ms_facts_call(s->fn->facts, expr->id);
    const MsFunc *callee = call != NULL ? ms_own_find_func(s->fn->cx->program, &call->callee) : NULL;
    const bool ctor = call != NULL && (call->callee.kind == MS_REF_TYPE || call->callee.kind == MS_REF_CASE);
    const MsExpr *ce = expr->u.call.callee;
    const bool has_recv = ce->kind == MS_E_MEMBER;
    for (uint32_t pos = 0; pos < expr->u.call.args.len + (has_recv ? 1u : 0u); pos++) {
      const MsExpr *arg = fn_call_arg(expr, ce, has_recv, pos);
      const bool non_borrow = (has_recv && pos == 0)
                              ? (callee == NULL || (callee->params.len > 0 && (callee->params.ptr[0]->is_mutable || callee->params.ptr[0]->moving)))
                              : (ctor || callee == NULL || pos >= callee->params.len || callee->params.ptr[pos]->is_mutable || callee->params.ptr[pos]->moving);
      if (non_borrow && arg != NULL && ((s->map_mutable && expr_is_local(s->fn, arg, s->map_local)) || loop_owned_use(s, arg))) { s->unsafe = true; return; }
    }
  } else if (expr->kind == MS_E_LIST) {
    for (uint32_t i = 0; i < expr->u.list.len; i++) if (loop_owned_use(s, expr->u.list.ptr[i])) { s->unsafe = true; return; }
  } else if (expr->kind == MS_E_MAP) {
    for (uint32_t i = 0; i < expr->u.map.len; i++) if (loop_owned_use(s, expr->u.map.ptr[i].key) || loop_owned_use(s, expr->u.map.ptr[i].value)) { s->unsafe = true; return; }
  } else if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR) {
    s->unsafe |= loop_owned_use(s, expr->u.bin.left) || loop_owned_use(s, expr->u.bin.right);
  } else if (expr->kind == MS_E_MATCH) {
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) if (loop_owned_use(s, expr->u.match.arms.ptr[i]->value)) { s->unsafe = true; return; }
  }
}

static bool try_map_source(LowerFn *fn, const MsStmt *stmt, const MsRef *binding, ForSource *src, bool *matched) {
  *matched = false;
  const MsExpr *iter = stmt->u.each.iter, *map_expr = NULL;
  MsTyTable *types = &fn->cx->program->types;
  MapIterKind kind = MAP_ITER_NONE;
  if (iter->kind == MS_E_CALL && iter->u.call.args.len == 0 && iter->u.call.callee->kind == MS_E_MEMBER) {
    const MsSpan name = ms_names_span(fn->cx->program->names, iter->u.call.callee->u.member.name);
    kind = ms_span_is_text(name, "entries") ? MAP_ITER_ENTRIES : ms_span_is_text(name, "keys") ? MAP_ITER_KEYS : ms_span_is_text(name, "values") ? MAP_ITER_VALUES : MAP_ITER_NONE;
    if (kind != MAP_ITER_NONE && ms_ty_is(types, fn_subst(fn, fn_read_type(fn, iter->u.call.callee->u.member.left)), MS_BUILTIN_Map)) map_expr = iter->u.call.callee->u.member.left;
    else kind = MAP_ITER_NONE;
  } else if (ms_ty_is(types, fn_subst(fn, fn_read_type(fn, iter)), MS_BUILTIN_Map)) {
    map_expr = iter;
    kind = MAP_ITER_ENTRIES;
  }
  if (kind == MAP_ITER_NONE || ms_facts_use(fn->facts, iter->id) == MS_USE_MOVE) return true;
  const MsExpr *root = fn_member_root(map_expr);
  const MsRef *map_ref = fn_name_fact(fn, root);
  if (map_ref == NULL || map_ref->kind != MS_REF_LOCAL) return true;
  const MirTy map_ty = fn_type(fn, fn_subst(fn, fn_read_type(fn, map_expr)));
  MirTy map_k = MIR_NONE, map_v = MIR_NONE;
  const MirTy elem_ty = fn_node_ty(fn, stmt->id);
  if (!mir_ty_is_map(fn->cx->module, map_ty, &map_k, &map_v) || map_k == MIR_VOID || map_v == MIR_VOID ||
      elem_ty == MIR_VOID || (kind == MAP_ITER_ENTRIES && fn_ty_data(fn, elem_ty)->kind != MK_TYPE)) return true;
  MirVar unused = 0;
  MapBorrowScan scan = {fn, map_ref->local, binding->local, fn_owned_local(fn, root, &unused), false};
  ms_walk_block(&(const MsVisitor){.ctx = &scan, .stmt = map_scan_stmt, .expr = map_scan_expr}, stmt->u.each.body);
  if (scan.unsafe) return true;
  *matched = true;
  const MirValue map = fn_expr(fn, map_expr, LW_BORROW);
  if (map == MIR_NONE) return false;
  const uint32_t mdef_id = fn_ty_data(fn, map_ty)->id;
  const MirTypeDef *mdef = &fn->cx->module->type_defs.ptr[mdef_id];
  const MirTy slot_ty = mdef->map_slot1 - 1;
  const MirValue tbl = mir_b_type_get(&fn->b, map, mdef_id, 0, mdef->fields[0].ty);
  const uint32_t tdef_id = fn_ty_data(fn, mdef->fields[0].ty)->id;
  const MirTypeDef *tdef = &fn->cx->module->type_defs.ptr[tdef_id];
  const MirValue slots = mir_b_opt_get(&fn->b, mir_b_type_get(&fn->b, tbl, tdef_id, 0, tdef->fields[0].ty), MIR_PTR);
  const MirValue used = mir_b_emit1(&fn->b, MOP_Conv, mir_b_type_get(&fn->b, tbl, tdef_id, 3, tdef->fields[3].ty), mir_imm_none(), MIR_INT);
  MirLayouts layouts; mir_layouts_init(&layouts, fn->cx->module);
  const int64_t stride = (int64_t)mir_type_mem(&layouts, slot_ty).size;
  mir_layouts_free(&layouts);
  *src = (ForSource){
    .start = mir_b_iconst(&fn->b, 0), .len = used, .map_slots = slots,
    .entry_slot = kind == MAP_ITER_ENTRIES ? mir_b_slot(&fn->b, elem_ty) : MIR_NONE,
    .elem = elem_ty, .map_key_ty = map_k, .map_val_ty = map_v,
    .map_slot_id = fn_ty_data(fn, slot_ty)->id, .map_slot_stride = stride, .map_kind = kind};
  return true;
}

/* ---- counted, map, and iterator loop bodies ---- */

static MirValue element(LowerFn *fn, const ForSource *src, MirValue index, MirValue one) {
  if (src->map_kind != MAP_ITER_NONE) {
    const MirValue entry = mir_b_emit2(&fn->b, MOP_PtrAdd, src->map_slots, mir_b_binop(&fn->b, MOP_IMul, index, mir_b_iconst(&fn->b, src->map_slot_stride)), mir_imm_none(), MIR_PTR);
    if (src->map_kind == MAP_ITER_KEYS || src->map_kind == MAP_ITER_VALUES) {
      const bool keys = src->map_kind == MAP_ITER_KEYS;
      const MirValue at = mir_b_ptr_field(&fn->b, entry, src->map_slot_id, keys ? 1 : 2);
      /* Where the list would hold borrows, the element is the entry's own address. */
      if (fn_ty_data(fn, src->elem)->kind == MK_REF) return mir_b_emit1(&fn->b, MOP_Conv, at, mir_imm_none(), src->elem);
      return mir_b_load(&fn->b, at, keys ? src->map_key_ty : src->map_val_ty);
    }
    const uint32_t eid = fn_ty_data(fn, src->elem)->id;
    mir_b_store(&fn->b, mir_b_ptr_field(&fn->b, src->entry_slot, eid, 0), mir_b_load(&fn->b, mir_b_ptr_field(&fn->b, entry, src->map_slot_id, 1), src->map_key_ty));
    mir_b_store(&fn->b, mir_b_ptr_field(&fn->b, src->entry_slot, eid, 1), mir_b_load(&fn->b, mir_b_ptr_field(&fn->b, entry, src->map_slot_id, 2), src->map_val_ty));
    return mir_b_load(&fn->b, src->entry_slot, src->elem);
  }
  if (src->range) return index;
  if (src->array) return fn_c_array_get(fn, src->list, index, src->array_ty, src->array_len, src->elem);
  if (src->chars || src->split) {
    const char *sym = src->chars ? "msrt_string_scalar_text" : "msrt_string_split_at";
    const MirTy wt[3] = {MIR_STR, src->chars ? MIR_INT : MIR_STR, MIR_INT};
    const uint32_t ext = mir_extern_get(fn->cx->module, ms_span_of_text(sym), wt, src->chars ? 2 : 3, MIR_STR, true, src->chars ? MR_NONE : MR_VIEW_RESULT);
    const MirValue piece = mir_b_call_rt(&fn->b, ext, src->chars ? (const MirValue[]){src->text, index} : (const MirValue[]){src->text, src->sep, index}, src->chars ? 2 : 3);
    fn_own_result(fn, piece);
    MirValue used = mir_b_emit1(&fn->b, MOP_StrBytes, piece, mir_imm_none(), MIR_INT);
    if (src->split) used = mir_b_binop(&fn->b, MOP_IAdd, used, mir_b_emit1(&fn->b, MOP_StrBytes, src->sep, mir_imm_none(), MIR_INT));
    mir_b_def_var(&fn->b, src->width, used);
    return piece;
  }
  if (!src->cursor) {
    const MirValue list = src->has_var ? mir_b_use_var(&fn->b, src->var) : src->list;
    return mir_b_load(&fn->b, fn_seq_addr(fn, list, index, src->elem), src->elem);
  }
  mir_b_store(&fn->b, mir_b_ptr_field(&fn->b, src->slot, src->cursor_type, 1), mir_b_binop(&fn->b, MOP_IAdd, index, one));
  const MirValue cur_list = mir_b_load(&fn->b, mir_b_ptr_field(&fn->b, src->slot, src->cursor_type, 0), src->list_ty);
  const MirValue taken = mir_b_take(&fn->b, fn_seq_addr(fn, cur_list, index, src->elem), src->elem);
  fn_own_result(fn, taken);
  return taken;
}

static uint32_t resolve_next_method(LowerFn *fn, MsTy type, const MirTyData **id_out, const MirIfaceDef **iface_out, uint32_t *next_idx_out) {
  const MirTyData *id = fn_ty_data(fn, fn_type(fn, type));
  const MirIfaceDef *iface = id->kind == MK_IFACE ? &fn->cx->module->ifaces.ptr[id->id] : NULL;
  uint32_t next_idx = UINT32_MAX;
  for (uint32_t at = 0; iface != NULL && at < iface->nmethods; at++) {
    if (ms_span_is_text(ms_names_span(&fn->cx->module->names, iface->methods[at].name), "next")) next_idx = at;
  }
  *id_out = id; *iface_out = iface; *next_idx_out = next_idx;
  return iface != NULL ? MIR_NONE : lower_named_method(fn->cx, type, MS_HOOK_NEXT);
}

static MirValue iter_own_slot(LowerFn *fn, MirValue val, bool clone_if_borrowed) {
  const MirTy ity = fn_val_ty(fn, val);
  const bool owns = fn_drops(fn, ity);
  if (owns) {
    if (!clone_if_borrowed || fn_fresh_owner(fn, val)) mir_b_disown(&fn->b, val);
    else val = fn_implicit_clone(fn, val, false);
  }
  const MirValue slot = mir_b_slot_with(&fn->b, ity, val, owns);
  if (owns) {
    const uint32_t close = lower_drop_thunk(fn->cx, "drop", ity);
    if (close == MIR_NONE) return fn_fail_val(fn, "the iterator close function was not built");
    (void)mir_b_emit1(&fn->b, MOP_Scope, slot, (MirImm){.tag = MI_SCOPE, .i = MSO_OWN, .a = fn_scope(fn), .b = close + 2}, MIR_NONE);
  }
  return slot;
}

static bool for_iterator(LowerFn *fn, const MsStmt *stmt, const MsRef *binding) {
  const MsExpr *iter = stmt->u.each.iter;
  MsTy type = fn_subst(fn, fn_read_type(fn, iter));
  const MirTyData *id = NULL;
  const MirIfaceDef *iface = NULL;
  uint32_t next_idx = UINT32_MAX, next = resolve_next_method(fn, type, &id, &iface, &next_idx), iter_fn = MIR_NONE;
  if (next == MIR_NONE && next_idx == UINT32_MAX) {
    iter_fn = iface != NULL ? MIR_NONE : lower_named_method(fn->cx, type, MS_HOOK_ITERATE);
    if (iter_fn != MIR_NONE) {
      MsMethodMatchList found = {0};
      MsName iname = MS_NAME_EMPTY;
      if (ms_names_find(fn->cx->program->names, ms_span_of_text("iterate"), &iname)) ms_check_find_method(fn->cx->program, type, iname, &found);
      if (found.len != 0) {
        type = ms_ty_unref(&fn->cx->program->types, ms_ty_result(&fn->cx->program->types, found.ptr[0].ty));
        next = resolve_next_method(fn, type, &id, &iface, &next_idx);
      }
      ms_method_match_list_free(&found);
    }
  }
  const bool disp = iface != NULL;
  if (next == MIR_NONE && next_idx == UINT32_MAX) return fn_fail(fn, "`for` needs a list, a range, or a value whose `next` or `iterate` has a body");
  const bool on_var = iter_fn == MIR_NONE && fn_place_changeable(fn, iter);
  VarSlot held = {0};
  bool lent = false;
  MirValue slot = MIR_NONE;
  const MsRef *iref = fn_name_fact(fn, iter);
  const uint32_t cat = fn_closing_at(fn, iref, iter->kind == MS_E_NAME ? iter->u.sym : 0);
  if (iter_fn != MIR_NONE) {
    const MirValue container = fn_expr(fn, iter, LW_BORROW);
    const MirValue val = container == MIR_NONE ? MIR_NONE : mir_b_call1(&fn->b, iter_fn, container);
    if (val == MIR_NONE) return false;
    fn_unwind_site(fn, val);
    if ((slot = iter_own_slot(fn, val, false)) == MIR_NONE) return false;
  } else if (on_var && cat != UINT32_MAX) { slot = fn->slots[cat].closing; held = (VarSlot){.slot = slot, .record = MIR_NONE, .home = MIR_NONE, .ty = MIR_VOID, .optional = MIR_NONE, .in_place = true}; }
  else if (on_var) { lent = true; if ((slot = fn_var_slot(fn, iter, &held, NULL, 0)) == MIR_NONE || !fn_lend_writeback(fn, &held)) return false; }
  else {
    const MirValue val = fn_expr(fn, iter, LW_MOVE);
    if (val == MIR_NONE || (slot = iter_own_slot(fn, val, true)) == MIR_NONE) return false;
  }
  const MirBlock head = mir_b_new_block(&fn->b), body = mir_b_new_block(&fn->b), done = mir_b_new_block(&fn->b), exit = mir_b_new_block(&fn->b);
  mir_b_jmp(&fn->b, head);
  fn_switch_to(fn, head);
  mir_b_set_loc(&fn->b, fn_loc(fn, stmt->pos));
  const MirMethodSig *nsig = disp ? &iface->methods[next_idx] : NULL;
  const uint32_t nparams = disp ? nsig->nparams + 1 : fn->cx->module->funcs.ptr[next].nparams;
  if (nparams > LOWER_MAX_ARGS) return fn_fail(fn, "`next` takes too many parameters");
  MirValue args[LOWER_MAX_ARGS] = {disp ? mir_b_load(&fn->b, slot, fn_type(fn, type)) : slot};
  for (uint32_t at = 1; at < nparams; at++) {
    const MirTy pty = disp ? nsig->params[at - 1] : fn->cx->module->funcs.ptr[next].params[at].ty;
    if (pty != MIR_VOID && fn_ty_data(fn, pty)->is_opt == false) return fn_fail(fn, "`next` of a `for` source takes only optional parameters");
    args[at] = pty == MIR_VOID ? mir_b_unit(&fn->b) : mir_b_opt_none(&fn->b, pty);
  }
  const MirValue res = disp ? fn_emit(fn, MOP_Call, args, nparams, (MirImm){.tag = MI_METHOD, .a = id->id, .b = next_idx}, nsig->ret)
                            : mir_b_call(&fn->b, next, args, nparams);
  const MirInstList *insts = &fn->b.func.blocks.ptr[fn->b.cur].insts;
  MirMode mode = MM_BORROW;
  const bool res_owned = res != MIR_NONE && mir_result_mode(fn->cx->module, &fn->b.func, &insts->ptr[insts->len - 1], &mode) && mode == MM_MOVE;
  if (res != MIR_NONE) fn_unwind_site(fn, res);
  const MirValue more = fn_iflet_test(fn, res);
  if (more == MIR_NONE) return false;
  const MirTyData *ans = fn_ty_data(fn, fn_val_ty(fn, res));
  MirValue payload = res;
  if (mir_tydata_is_alt(ans)) {
    const MirCaseDef *okc = &fn->cx->module->alts.ptr[ans->id].cases[0];
    const MirBlock inner = mir_b_new_block(&fn->b), failed = mir_b_new_block(&fn->b);
    mir_b_cond_seal(&fn->b, more, inner, failed);
    fn_switch_to(fn, failed);
    if (res_owned) fn_own(fn, fn_scope(fn), res);
    if (!fn_return_error(fn, res)) return false;
    fn_switch_to(fn, inner);
    payload = mir_b_alt_get(&fn->b, res, ans->id, 0, 0, okc->nfields > 0 ? okc->fields[0].ty : MIR_VOID);
    mir_b_cond(&fn->b, mir_b_opt_is_some(&fn->b, payload), body, done);
  } else mir_b_cond(&fn->b, more, body, done);
  mir_b_seal_block(&fn->b, body);
  mir_b_enter(&fn->b, done);
  fn->terminated = false;
  if (res_owned) mir_b_drop(&fn->b, res);
  mir_b_jmp(&fn->b, exit);
  fn_switch_to(fn, body);
  fn_loop_push(fn, exit, head);
  (void)fn_scope_begin(fn);
  MirValue item = MIR_NONE;
  const MsTy icheck = fn_node_checked(fn, stmt->id);
  const bool closes = res_owned && !mir_tydata_is_alt(ans) && fn_closer_for(fn, ms_facts_closer(fn->facts, stmt->id), icheck, false);
  bool bound = false;
  if (res_owned) {
    MirTy ety = MIR_VOID;
    const MirValue inner = fn_take_payload(fn, res, &ety);
    item = mir_tydata_is_alt(ans) ? mir_b_opt_unbox(&fn->b, inner, fn_ty_data(fn, ety)->elem) : inner;
    if (closes) bound = fn_bind_closing(fn, binding->local, icheck, item, false);
    else fn_own_if_drop(fn, item);
  } else item = mir_b_opt_get(&fn->b, payload, fn_ty_data(fn, fn_val_ty(fn, payload))->elem);
  if (!bound) mir_b_def_var(&fn->b, fn_local(fn, binding->local, fn_ty_data(fn, fn_val_ty(fn, payload))->elem), item);
  const bool ok = fn_stmts(fn, stmt->u.each.body);
  fn_scope_finish(fn);
  fn->nloops--;
  if (!fn->terminated) mir_b_jmp(&fn->b, head);
  mir_b_seal_block(&fn->b, head);
  fn_enter(fn, exit);
  if (on_var) { if (lent) fn_probe_end(fn, false); if (!fn_var_slots_back(fn, &held, 1)) return false; }
  fn_scope_end(fn);
  return ok && !fn->failed;
}

bool fn_for(LowerFn *fn, const MsStmt *stmt) {
  const MsRef *binding = ms_facts_ref(fn->facts, stmt->id);
  if (binding == NULL || binding->kind != MS_REF_LOCAL) return fn_fail(fn, "a `for` loop has no loop variable");
  const MsExpr *iter = stmt->u.each.iter;
  (void)fn_scope_begin(fn);
  ForSource src = {0};
  bool map_ok = false;
  if (!try_map_source(fn, stmt, binding, &src, &map_ok)) return false;
  MirTy counter_ty = MIR_INT;
  const MsExpr *chars = map_ok ? NULL : string_method_receiver(fn, iter, 0, "chars");
  const MsExpr *split = map_ok ? NULL : string_method_receiver(fn, iter, 1, "split");
  const bool counted = !map_ok && counter_range(fn, iter, &counter_ty);
  uint32_t array_len = 0;
  MsTy array_elem = MS_TY_NONE;
  const bool fixed = !map_ok && !counted && chars == NULL && split == NULL && fn_c_array_info(fn, fn_read_type(fn, iter), &array_len, &array_elem);
  if (fixed) {
    const MirValue arr = fn_expr(fn, iter, LW_BORROW);
    if (arr == MIR_NONE) return false;
    src = (ForSource){.array = true, .list = arr, .array_ty = fn_val_ty(fn, arr), .array_len = array_len, .elem = fn_type(fn, array_elem),
                      .start = mir_b_iconst(&fn->b, 0), .len = mir_b_iconst(&fn->b, (int64_t)array_len)};
  } else if (!map_ok) {
    const MirTy iter_ty = counted || chars != NULL || split != NULL ? MIR_INT : fn_type(fn, fn_read_type(fn, iter));
    if (iter_ty != MIR_INT && !mir_ty_is_list(fn->cx->module, iter_ty, NULL) && !mir_ty_is_map_or_set(fn->cx->module, iter_ty)) return for_iterator(fn, stmt, binding);
    bool sourced = false;
    if (chars != NULL || split != NULL) sourced = source_string_walk(fn, chars != NULL ? chars : split, split != NULL ? iter->u.call.args.ptr[0].value : NULL, &src);
    else if (counted) {
      const MirValue from = fn_expr(fn, iter->u.call.args.ptr[0].value, LW_BORROW), to = fn_expr(fn, iter->u.call.args.ptr[1].value, LW_BORROW);
      sourced = from != MIR_NONE && to != MIR_NONE;
      src = (ForSource){.start = from, .len = to, .elem = counter_ty, .range = true};
    } else sourced = source_list(fn, iter, &src);
    if (!sourced) return false;
    if (!src.range && !src.chars && !src.split) {
      src.start = mir_b_iconst(&fn->b, 0);
      const MirValue list = src.cursor ? mir_b_load(&fn->b, mir_b_ptr_field(&fn->b, src.slot, src.cursor_type, 0), src.list_ty) : src.list;
      src.len = fn_seq_len(fn, list);
    }
  }
  const MirTy index_ty = src.range ? counter_ty : MIR_INT;
  const MirValue one = index_ty == MIR_INT ? mir_b_iconst(&fn->b, 1) : mir_b_emit0(&fn->b, MOP_Const, (MirImm){.tag = MI_INT, .i = 1}, index_ty);
  const MirVar index = mir_b_declare_var(&fn->b, index_ty, MM_BORROW);
  mir_b_def_var(&fn->b, index, src.start);
  /* The counter rule (`MIR_COUNTER_LIMIT`): a counter that starts below the limit cannot reach 2^63 - 1, so for such
     a start an unsigned bound of 2^63 or more ends the loop where INT64_MAX does. Clamping it tells the back end the
     bound is non-negative, the trip count an `Int` range has, instead of a full 64-bit word with extra induction
     variables. A start at or above the limit keeps its bound. */
  if (src.range && index_ty == MIR_UINT64) {
    const MirValue top = mir_b_emit0(&fn->b, MOP_Const, (MirImm){.tag = MI_INT, .i = INT64_MAX}, MIR_UINT64);
    const MirValue half = mir_b_emit0(&fn->b, MOP_Const, (MirImm){.tag = MI_INT, .i = INT64_MIN}, MIR_UINT64);
    const MirValue near = mir_b_emit0(&fn->b, MOP_Const, (MirImm){.tag = MI_INT, .i = MIR_COUNTER_LIMIT + 1}, MIR_UINT64);
    const MirValue small_start = mir_b_icmp(&fn->b, MCC_ULT, src.start, near);
    const MirValue clamped = mir_b_select(&fn->b, small_start, top, src.len);
    src.len = mir_b_select(&fn->b, mir_b_icmp(&fn->b, MCC_ULT, src.len, half), src.len, clamped);
  }
  const MirBlock head = mir_b_new_block(&fn->b), probe = map_ok ? mir_b_new_block(&fn->b) : 0;
  const MirBlock body = mir_b_new_block(&fn->b), step = mir_b_new_block(&fn->b), exit = mir_b_new_block(&fn->b);
  mir_b_jmp(&fn->b, head);
  fn_switch_to(fn, head);
  mir_b_cond(&fn->b, mir_b_icmp(&fn->b, index_ty == MIR_UINT64 ? MCC_ULT : MCC_LT, mir_b_use_var(&fn->b, index), src.len), map_ok ? probe : body, exit);
  if (map_ok) {
    fn_enter(fn, probe);
    const MirValue entry = mir_b_emit2(&fn->b, MOP_PtrAdd, src.map_slots, mir_b_binop(&fn->b, MOP_IMul, mir_b_use_var(&fn->b, index), mir_b_iconst(&fn->b, src.map_slot_stride)), mir_imm_none(), MIR_PTR);
    const MirValue hash = mir_b_load(&fn->b, entry, MIR_INT);
    const MirValue live = mir_b_icmp(&fn->b, MCC_LT, hash, mir_b_iconst(&fn->b, 0));
    mir_b_cond(&fn->b, live, body, step);
  }
  fn_enter(fn, body);
  fn_loop_push(fn, exit, step);
  (void)fn_scope_begin(fn);
  const MirValue item = element(fn, &src, mir_b_use_var(&fn->b, index), one);
  bool ok = item != MIR_NONE;
  if (ok) {
    MsTyTable *types = &fn->cx->program->types;
    const MsTy list = map_ok ? MS_TY_NONE : fn_subst(fn, fn_read_type(fn, iter));
    if (src.cursor && ms_ty_arg_count(types, list) == 1 && fn_closer_for(fn, ms_facts_closer(fn->facts, stmt->id), ms_ty_args(types, list)[0], false)) {
      ok = fn_bind_closing(fn, binding->local, ms_ty_args(types, list)[0], item, false);
    } else {
      const uint32_t local = binding->local;
      /* An element that is a stored borrow: the name is the value at that address, which something else owns. */
      const MirTyData *held = fn_ty_data(fn, src.elem);
      const MsTyTable *checked = &fn->cx->program->types;
      const MsTy written = ms_facts_type(fn->facts, stmt->id); /* a type parameter that stands for a borrow stays one */
      if (held->kind == MK_REF && written != MS_TY_NONE && ms_ty_unref(checked, written) != written) {
        if (fn->slots != NULL && local < fn->nvars && fn_drops(fn, held->elem)) fn->slots[local].owns = 2;
        if (!fn_bind_address(fn, local, held->elem, item)) mir_b_def_var(&fn->b, fn_local(fn, local, held->elem), mir_b_load(&fn->b, item, held->elem));
      } else {
      if (!map_ok && fn->slots != NULL && local < fn->nvars && fn_drops(fn, src.elem)) fn->slots[local].owns = (src.cursor || src.split) ? 1 : 2;
      if (src.cursor && local < fn->nvars && fn->slots[local].var == 0 && fn_drops(fn, src.elem)) fn->slots[local].var = mir_b_declare_single(&fn->b, src.elem, MM_BORROW) + 1;
      /* In a function that returns an address, an element of a list that outlives the call is named by its
       * address in the list's buffer, so `return item` gives that address. */
      const bool wanted = fn->place || fn_borrow_stored(fn, local);
      const bool part = wanted && !map_ok && !src.cursor && !src.range && !src.chars && !src.split && src.list != MIR_NONE && (!fn->place || fn_names_outer_part(fn, iter)) &&
                        fn_bind_address(fn, local, src.elem, fn_seq_addr(fn, src.list, mir_b_use_var(&fn->b, index), src.elem));
      if (!part) mir_b_def_var(&fn->b, fn_local(fn, local, src.elem), item);
      }
    }
  }
  if (ok) ok = fn_stmts(fn, stmt->u.each.body);
  fn_scope_finish(fn);
  fn->nloops--;
  if (!fn->terminated) mir_b_jmp(&fn->b, step);
  mir_b_seal_block(&fn->b, step);
  if (fn->b.links.ptr[step].preds.len > 0) {
    fn_switch_to(fn, step);
    mir_b_set_loc(&fn->b, fn_loc(fn, stmt->pos));
    mir_b_def_var(&fn->b, index, mir_b_binop(&fn->b, MOP_IAdd, mir_b_use_var(&fn->b, index), src.chars || src.split ? mir_b_use_var(&fn->b, src.width) : one));
    mir_b_jmp(&fn->b, head);
  }
  mir_b_seal_block(&fn->b, head);
  fn_enter(fn, exit);
  fn_scope_end(fn);
  return ok && !fn->failed;
}
