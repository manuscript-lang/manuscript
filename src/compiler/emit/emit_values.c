/* compiler/emit/emit_values.c: records, alternatives, optionals, closures, interfaces, and string/bytes data ops. */
#include "compiler/emit/emit_cx.h"

#include "abi/layout.h"
#include "base/alloc.h"
#include "base/fatal.h"
#include <stdio.h>

/* ---- records ---- */

bool emit_record_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  if (inst->op == MOP_TypeNew) {
    uint32_t at = 0;
    for (uint32_t arg = 0; arg < inst->nargs; arg++) {
      uint32_t count = (uint32_t)emit_value_leaves(cx, inst->args[arg]).len;
      for (uint32_t leaf = 0; leaf < count; leaf++) emit_copy_leaf(cx, inst->res, at++, inst->args[arg], leaf);
    }
    return true;
  }
  if (inst->op == MOP_TypeGet) {
    uint32_t start = 0, count = 0;
    if (!mir_record_field_span(cx->layouts, emit_value_type(cx, inst->args[0]), inst->imm.b, &start, &count)) {
      cx->why = "record behind a pointer";
      return false;
    }
    for (uint32_t leaf = 0; leaf < count; leaf++) emit_copy_leaf(cx, inst->res, leaf, inst->args[0], start + leaf);
    return true;
  }
  *handled = false;
  return true;
}

/* ---- alternatives and optionals ---- */

#define NONE_STRING_WORD ((uint64_t)MS_STRING_TAG_STATIC << MS_STRING_TAG_SHIFT)

static void alt_retag(EmitCx *cx, const MirInst *inst, bool to_variant) {
  const uint32_t count = (uint32_t)emit_value_leaves(cx, inst->res).len;
  const char *from = emit_leaf_type(emit_value_leaves(cx, inst->args[0]).ptr[0]);
  const char *to = emit_leaf_type(emit_value_leaves(cx, inst->res).ptr[0]);
  const uint32_t wide = cx->next++, moved = cx->next++, flag = cx->next++;
  ms_strbuild_printf(cx->out, "  %%t%u = ", wide);
  ms_strbuild_printf(cx->out, from[1] == '6' ? "add i64 0, " : "zext %s ", from);
  emit_name(cx, cx->out, inst->args[0], 0);
  ms_strbuild_append_text(cx->out, from[1] == '6' ? "\n" : " to i64\n");
  if (to_variant) ms_strbuild_printf(cx->out, "  %%t%u = shl i64 %%t%u, 1\n", moved, wide);
  else ms_strbuild_printf(cx->out, "  %%t%u = icmp ne i64 %%t%u, 0\n  %%t%u = zext i1 %%t%u to i64\n", flag, wide, moved, flag);
  ms_strbuild_append_text(cx->out, "  ");
  emit_name(cx, cx->out, inst->res, 0);
  ms_strbuild_printf(cx->out, to[1] == '6' ? " = add i64 0, %%t%u\n" : " = trunc i64 %%t%u to %s\n", moved, to);
  for (uint32_t leaf = 1; leaf < count; leaf++) emit_copy_leaf(cx, inst->res, leaf, inst->args[0], leaf);
}

bool emit_alt_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_AltNew: {
    const MirShape *shape = mir_shape(cx->layouts, emit_value_type(cx, inst->res));
    const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a);
    uint32_t case_index = inst->imm.b;
    const bool unit = fields->case_start[case_index + 1] == fields->case_start[case_index];
    if (shape->alt == MIR_ALT_BOXED) {
      if (unit && shape->niche == MIR_NICHE_CELL) { ms_strbuild_printf(cx->out, "  %%v%u = add i64 0, 0\n", inst->res); return true; }
      if (unit) {
        uint32_t symbol = cx->data == NULL ? MIR_NONE : mir_data_unit(cx->data, inst->imm.a, case_index);
        if (symbol == MIR_NONE) { cx->why = "alt.new without a unit block"; return false; }
        ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr ", inst->res);
        emit_symbol(cx->out, cx->data->syms.ptr[symbol].name);
        ms_strbuild_append_text(cx->out, " to i64\n");
        return true;
      }
      uint32_t *offsets = mir_block_offsets(cx->arena, shape), size = mir_block_size(shape);
      char base[40], bytes[24];
      snprintf(bytes, sizeof bytes, "%u", size > 0 ? size : 1);
      emit_alloc(cx, inst->res, bytes, base, sizeof base);
      if (shape->niche == MIR_NICHE_NONE) ms_strbuild_printf(cx->out, "  store i64 %u, ptr %s\n", case_index, emit_address(cx, base, offsets[0]).text);
      uint32_t first = fields->case_start[case_index];
      for (uint32_t f = first; f < fields->case_start[case_index + 1]; f++)
        for (uint32_t leaf = 0; leaf < fields->fields[f].nleaves; leaf++) {
          uint32_t slot = fields->fields[f].leaves[leaf];
          const MirLeaf lt = (MirLeaf)shape->block.ptr[slot];
          const uint32_t ls = mir_leaf_size(lt);
          const bool prev_u = cx->unaligned;
          if (ls > 1 && (offsets[slot] % ls) != 0) cx->unaligned = true;
          emit_store_leaf(cx, lt, inst->args[f - first], leaf, emit_address(cx, base, offsets[slot]));
          cx->unaligned = prev_u;
        }
      return true;
    }
    MsSpan leaves = emit_value_leaves(cx, inst->res);
    if (shape->niche != MIR_NICHE_NONE) {
      for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
        uint32_t op = 0, src = 0;
        if (mir_alt_slot_source(fields, case_index, leaf, &op, &src)) emit_copy_leaf(cx, inst->res, leaf, inst->args[op], src);
        else if (shape->niche == MIR_NICHE_STR && leaf == 1) ms_strbuild_printf(cx->out, "  %%v%u.1 = add i64 %lld, 0\n", inst->res, (long long)NONE_STRING_WORD);
        else emit_zero_leaf(cx, inst->res, leaf, leaves.ptr[leaf]);
      }
      return true;
    }
    if (leaves.ptr[0] == MIR_LEAF_I8) ms_strbuild_printf(cx->out, "  %%v%u = or i1 false, %s\n", inst->res, case_index != 0 ? "true" : "false");
    else ms_strbuild_printf(cx->out, "  %%v%u = add i64 %u, 0\n", inst->res, case_index);
    for (uint32_t leaf = 1; leaf < leaves.len; leaf++) {
      uint32_t op = 0, src = 0;
      if (mir_alt_slot_source(fields, case_index, leaf, &op, &src)) emit_copy_leaf(cx, inst->res, leaf, inst->args[op], src);
      else emit_zero_leaf(cx, inst->res, leaf, leaves.ptr[leaf]);
    }
    return true;
  }
  case MOP_AltGet: {
    if (mir_alt_is_tag(inst)) {
      const MirValue src = inst->args[0];
      const MirShape *shape = mir_shape(cx->layouts, emit_value_type(cx, src));
      if (shape->niche == MIR_NICHE_STR) {
        uint32_t n = cx->next++;
        ms_strbuild_printf(cx->out, "  %%t%u = xor i64 %%v%u.1, %lld\n  %%o%u = or i64 %%v%u, %%t%u\n  %%c%u = icmp ne i64 %%o%u, 0\n  %%v%u = zext i1 %%c%u to i64\n",
                           n, src, (long long)NONE_STRING_WORD, n, src, n, n, n, inst->res, n);
      } else if (shape->niche != MIR_NICHE_NONE) {
        uint32_t n = cx->next++;
        ms_strbuild_printf(cx->out, "  %%c%u = icmp ne i64 %%v%u, 0\n  %%v%u = zext i1 %%c%u to i64\n", n, src, inst->res, n);
      } else if (shape->alt == MIR_ALT_BOXED) {
        char base[24];
        emit_pointer(cx, src, base, sizeof base);
        ms_strbuild_printf(cx->out, "  %%v%u = load i64, ptr %s\n", inst->res, base);
      } else emit_copy_leaf(cx, inst->res, 0, src, 0);
      return true;
    }
    const MirShape *shape = mir_shape(cx->layouts, emit_value_type(cx, inst->args[0]));
    const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a);
    const MirAltField *field = &fields->fields[fields->case_start[inst->imm.b] + inst->imm.c];
    if (shape->alt != MIR_ALT_BOXED) {
      for (uint32_t l = 0; l < field->nleaves; l++) emit_copy_leaf(cx, inst->res, l, inst->args[0], field->leaves[l]);
      return true;
    }
    uint32_t *offsets = mir_block_offsets(cx->arena, shape);
    char base[24];
    emit_pointer(cx, inst->args[0], base, sizeof base);
    for (uint32_t l = 0; l < field->nleaves; l++) {
      const uint32_t slot = field->leaves[l];
      const MirLeaf lt = (MirLeaf)shape->block.ptr[slot];
      const uint32_t ls = mir_leaf_size(lt);
      const bool prev_u = cx->unaligned;
      if (ls > 1 && (offsets[slot] % ls) != 0) cx->unaligned = true;
      emit_load_leaf(cx, lt, inst->res, l, emit_address(cx, base, offsets[slot]));
      cx->unaligned = prev_u;
    }
    return true;
  }
  case MOP_Conv: {
    if (!mir_conv_alt_plain(inst) && !mir_conv_alt_borrow(inst)) { *handled = false; return true; }
    if (mir_conv_alt_borrow(inst)) { alt_retag(cx, inst, true); return true; }
    const MirTyData *from = mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]));
    const MirTyData *to = mir_ty_data(cx->module, emit_value_type(cx, inst->res));
    if (from->kind == MK_ALTERNATIVE && to->kind == MK_ALTERNATIVE && cx->module->alts.ptr[from->id].ncases != cx->module->alts.ptr[to->id].ncases) {
      alt_retag(cx, inst, false);
      return true;
    }
    uint32_t count = (uint32_t)emit_value_leaves(cx, inst->res).len;
    for (uint32_t l = 0; l < count; l++) emit_copy_leaf(cx, inst->res, l, inst->args[0], l);
    return true;
  }
  default: *handled = false; return true;
  }
}

/* ---- closures, interfaces, string/bytes ---- */

bool emit_closure_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  char env[40], callee[24], lead[48];
  switch ((MirOp)inst->op) {
  case MOP_Call:
    if (!mir_call_ind(inst)) { *handled = false; return true; }
    emit_pointer(cx, inst->args[0], env, sizeof env);
    { uint32_t n = cx->next++; ms_strbuild_printf(cx->out, "  %%k%u = load ptr, ptr %s\n", n, emit_address(cx, env, 16).text); emit_register_name(callee, sizeof callee, "k", n); }
    snprintf(lead, sizeof lead, "ptr %s", env);
    emit_call_to(cx, inst, callee, lead);
    return true;
  default: *handled = false; return true;
  }
}

static void data_argument(EmitCx *cx, MirValue iface, char *out, size_t cap) {
  char data[40];
  emit_pointer(cx, iface, data, sizeof data);
  snprintf(out, cap, "ptr %s", data);
}

static void untag(EmitCx *cx, MirValue iface, char *out, size_t cap) {
  uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%t%u = and i64 %%v%u.1, %d\n", n, iface, -(MIR_IFACE_TAG_MASK + 1));
  emit_register_name(out, cap, "t", n);
}

static bool vtable_word(EmitCx *cx, uint32_t vtable, char *out, size_t cap) {
  if (cx->data == NULL || vtable >= cx->module->vtables.len) { cx->why = "vtable without static data"; return false; }
  uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%t%u = ptrtoint ptr ", n);
  emit_symbol(cx->out, cx->data->syms.ptr[cx->data->vtables.ptr[vtable]].name);
  ms_strbuild_append_text(cx->out, " to i64\n");
  emit_register_name(out, cap, "t", n);
  return true;
}

bool emit_iface_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  char table[24], object[40], callee[24], lead[48], bytes[24];
  switch ((MirOp)inst->op) {
  case MOP_IfaceNew: {
    if (mir_iface_is_own(inst)) {
      const MirTyData *data = mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]));
      untag(cx, inst->args[0], table, sizeof table);
      const uint32_t n = cx->next++;
      ms_strbuild_printf(cx->out,
                         "  %%t%ua = add i64 %s, %u\n  %%p%u = inttoptr i64 %%t%ua to ptr\n  %%k%u = load i64, ptr %%p%u\n"
                         "  %%z%u = icmp eq i64 %%k%u, 0\n  %%m%u = select i1 %%z%u, i64 1, i64 %%k%u\n"
                         "  %%d%u = call ptr @%s(i64 %%m%u)\n  %%v%u = ptrtoint ptr %%d%u to i64\n"
                         "  %%from%u = inttoptr i64 %%v%u to ptr\n  call void @llvm.memcpy.p0.p0.i64(ptr %%d%u, ptr %%from%u, i64 %%k%u, i1 false)\n"
                         "  %%v%u.1 = add i64 %s, %u\n",
                         n, table, 8 * (2 + cx->module->ifaces.ptr[data->id].nmethods), n, n, n, n, n, n, n, n, n,
                         n, emit_builtin(cx, EMIT_ALLOC), n, inst->res, n, n, inst->args[0], n, n, n, inst->res, table, MIR_IFACE_TAG_BOX);
      return true;
    }
    if (mir_iface_is_is(inst)) {
      if (inst->imm.a >= cx->module->vtables.len) return false;
      const MirVtable *vt = &cx->module->vtables.ptr[inst->imm.a];
      untag(cx, inst->args[0], table, sizeof table);
      if (vt->type_id != 0) {
        const uint32_t n = cx->next++;
        ms_strbuild_printf(cx->out, "  %%t%uid = add i64 %s, %u\n  %%p%uid = inttoptr i64 %%t%uid to ptr\n"
                                    "  %%k%uid = load i64, ptr %%p%uid, align 8\n  %%v%u = icmp eq i64 %%k%uid, %lld\n",
                           n, table, (vt->nmethods + 3) * 8, n, n, n, n, inst->res, n, (long long)vt->type_id);
        return true;
      }
      char want[24];
      if (!vtable_word(cx, inst->imm.a, want, sizeof want)) return false;
      ms_strbuild_printf(cx->out, "  %%v%u = icmp eq i64 %s, %s\n", inst->res, table, want);
      return true;
    }
    if (mir_iface_is_view(inst)) {
      if (!vtable_word(cx, inst->imm.a, table, sizeof table)) return false;
      emit_pointer(cx, inst->args[0], object, sizeof object);
      ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr %s to i64\n  %%v%u.1 = add i64 %s, %u\n",
                         inst->res, object, inst->res, table, MIR_IFACE_TAG_VIEW);
      return true;
    }
    MirTy type = emit_value_type(cx, inst->args[0]);
    bool borrow = mir_iface_is_borrow(inst);
    bool framed = borrow && cx->borrowed != NULL && cx->borrowed[inst->res];
    if (!vtable_word(cx, inst->imm.a, table, sizeof table)) return false;
    uint32_t tag = framed ? MIR_IFACE_TAG_VIEW : (!borrow ? MIR_IFACE_TAG_OWNED : MIR_IFACE_TAG_BOX);
    if (framed) {
      emit_text_name(object, sizeof object, "i", cx->cur_block, "_", cx->cur_index);
      ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr %s to i64\n", inst->res, object);
    } else {
      uint32_t size = mir_type_mem(cx->layouts, type).size;
      snprintf(bytes, sizeof bytes, "%u", size > 0 ? size : 1);
      emit_alloc(cx, inst->res, bytes, object, sizeof object);
    }
    if (emit_leaves(cx, type).len > 0) emit_store_value(cx, inst->args[0], object);
    ms_strbuild_printf(cx->out, "  %%v%u.1 = add i64 %s, %u\n", inst->res, table, tag);
    return true;
  }
  case MOP_Call:
    if (!mir_call_method(inst)) { *handled = false; return true; }
    untag(cx, inst->args[0], table, sizeof table);
    { uint32_t n = cx->next++; ms_strbuild_printf(cx->out, "  %%p%u = inttoptr i64 %s to ptr\n", n, table); emit_register_name(table, sizeof table, "p", n); }
    { uint32_t code = cx->next++; ms_strbuild_printf(cx->out, "  %%k%u = load ptr, ptr %s\n", code, emit_address(cx, table, 8 * (1 + inst->imm.b)).text); emit_register_name(callee, sizeof callee, "k", code); }
    data_argument(cx, inst->args[0], lead, sizeof lead);
    emit_call_to(cx, inst, callee, lead);
    return true;
  case MOP_Clone: {
    const MirTyData *data = mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]));
    if (data->kind != MK_IFACE) { *handled = false; return true; }
    untag(cx, inst->args[0], table, sizeof table);
    uint32_t n = cx->next++;
    data_argument(cx, inst->args[0], lead, sizeof lead);
    ms_strbuild_printf(cx->out, "  %%t%ua = add i64 %s, %u\n  %%p%u = inttoptr i64 %%t%ua to ptr\n  %%k%u = load ptr, ptr %%p%u\n"
                                "  %%c%u = call ptr %%k%u(%s)\n  %%v%u = ptrtoint ptr %%c%u to i64\n  %%v%u.1 = add i64 %s, 0\n",
                       n, table, 8 * (1 + cx->module->ifaces.ptr[data->id].nmethods), n, n, n, n, n, n, lead, inst->res, n, inst->res, table);
    return true;
  }
  case MOP_Release:
    if (!mir_release_is_iface_destroy(inst)) { *handled = false; return true; }
    untag(cx, inst->args[0], table, sizeof table);
    data_argument(cx, inst->args[0], lead, sizeof lead);
    { uint32_t n = cx->next++; ms_strbuild_printf(cx->out, "  %%p%u = inttoptr i64 %s to ptr\n  %%k%u = load ptr, ptr %%p%u\n  call void %%k%u(%s)\n", n, table, n, n, n, lead); }
    return true;
  default: *handled = false; return true;
  }
}

bool emit_string_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  uint32_t n = cx->next++;
  switch ((MirOp)inst->op) {
  case MOP_Leaf: {
    if (emit_value_type(cx, inst->args[0]) != MIR_STR) {
      emit_copy_leaf(cx, inst->res, 0, inst->args[0], mir_word_leaf((MirWord)inst->imm.a));
      return true;
    }
    if (inst->imm.a == MWD_LEN) {
      ms_strbuild_printf(cx->out,
                       "  %%o%uk = lshr i64 %%v%u.1, %d\n  %%o%ui = icmp eq i64 %%o%uk, %u\n"
                       "  %%o%us = lshr i64 %%v%u.1, %d\n  %%o%ush = and i64 %%o%us, %d\n"
                       "  %%o%ul = and i64 %%v%u.1, %llu\n  %%v%u = select i1 %%o%ui, i64 %%o%ush, i64 %%o%ul\n",
                       n, inst->args[0], MS_STRING_TAG_SHIFT, n, n, MS_STRING_TAG_INLINE,
                       n, inst->args[0], MS_STRING_INLINE_SHIFT, n, n, MS_STRING_INLINE_MAX,
                       n, inst->args[0], (unsigned long long)MS_STRING_LENGTH_MASK, inst->res, n, n, n);
      return true;
    }
    char base[32];
    emit_text_name(base, sizeof base, "y", cx->cur_block, "_", cx->cur_index);
    ms_strbuild_printf(cx->out,
                       "  store i64 %%v%u, ptr %s\n  %%o%ua = getelementptr i8, ptr %s, i64 8\n"
                       "  store i64 %%v%u.1, ptr %%o%ua\n  %%o%uk = lshr i64 %%v%u.1, %d\n"
                       "  %%o%ui = icmp eq i64 %%o%uk, %u\n  %%o%uy = inttoptr i64 %%v%u to ptr\n"
                       "  %%o%ux = select i1 %%o%ui, ptr %s, ptr %%o%uy\n",
                       inst->args[0], base, n, base, inst->args[0], n, n, inst->args[0], MS_STRING_TAG_SHIFT,
                       n, n, MS_STRING_TAG_INLINE, n, inst->args[0], n, n, base, n);
    emit_text_name(base, sizeof base, "o", n, "x", MIR_NONE);
    emit_define_leaf(cx, inst->res, 0, MIR_LEAF_PTR, ms_span_of_text(base));
    return true;
  }
  case MOP_MemCopy: {
    char to[40], from[40];
    emit_pointer(cx, inst->args[0], to, sizeof to);
    emit_pointer(cx, inst->args[1], from, sizeof from);
    ms_strbuild_printf(cx->out, "  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %s, i64 %%v%u, i1 false)\n", to, from, inst->args[2]);
    return true;
  }
  case MOP_Const: {
    if (!mir_lit_bytes(inst) && !mir_lit_view(inst)) { *handled = false; return true; }
    const uint32_t id = (uint32_t)inst->imm.i; const bool is_bytes = mir_lit_bytes(inst);
    const uint32_t count = is_bytes ? (uint32_t)cx->module->blobs.ptr[id].len : mir_const_view_count(&cx->module->list_consts.ptr[id]);
    const bool is_map = !is_bytes && mir_ty_is_map_or_set(cx->module, mir_value_ty(cx->func, inst->res));
    if (count == 0) {
      ms_strbuild_printf(cx->out, "  %%v%u = add i64 0, 0\n", inst->res);
      for (uint32_t word = 1; word < (is_map ? MIR_MAP_WORDS : 3u); word++)
        ms_strbuild_printf(cx->out, "  %%v%u.%u = add i64 0, 0\n", inst->res, word);
      return true;
    }
    uint32_t sym = cx->data == NULL ? MIR_NONE : (is_bytes ? cx->data->blobs.ptr[id] : cx->data->list_consts.ptr[id]);
    if (sym == MIR_NONE) { cx->why = "constant data without a symbol"; return false; }
    ms_strbuild_printf(cx->out, "  %%t%u = ptrtoint ptr ", n);
    emit_symbol(cx->out, cx->data->syms.ptr[sym].name);
    if (is_map) {
      ms_strbuild_append_text(cx->out, " to i64\n");
      for (uint32_t word = 0; word < MIR_MAP_WORDS; word++) {
        ms_strbuild_printf(cx->out, "  %%o%up%u = add i64 %%t%u, %u\n  %%o%uq%u = inttoptr i64 %%o%up%u to ptr\n  %%v%u", n, word, n, word * 8, n, word, n, word, inst->res);
        if (word != 0) ms_strbuild_printf(cx->out, ".%u", word);
        ms_strbuild_printf(cx->out, " = load i64, ptr %%o%uq%u\n", n, word);
      }
      return true;
    }
    ms_strbuild_printf(cx->out, " to i64\n  %%v%u = add i64 %%t%u, 0\n  %%v%u.1 = add i64 0, %u\n  %%v%u.2 = add i64 0, 0\n",
                       inst->res, n, inst->res, count, inst->res);
    return true;
  }
  default: *handled = false; return true;
  }
}

static bool ty_contains_ptr_rec(const MirModule *m, MirTy ty, MirTy *seen, uint32_t nseen) {
  if (ty == MIR_NONE || ty == MIR_VOID) return false;
  const MirTyData *d = mir_ty_data(m, ty);
  if (d == NULL) return false;
  if (d->kind == MK_PTR || d->kind == MK_REF || d->kind == MK_FN || d->kind == MK_IFACE || d->kind == MK_OBJ) return true;
  if (d->kind == MK_ARRAY) return ty_contains_ptr_rec(m, d->elem, seen, nseen);
  if (d->kind != MK_TYPE && d->kind != MK_ALTERNATIVE) return false;
  if (d->kind == MK_ALTERNATIVE && d->is_opt) return ty_contains_ptr_rec(m, d->elem, seen, nseen);
  for (uint32_t i = 0; i < nseen; i++) if (seen[i] == ty) return false;
  if (nseen >= 64) return true;
  seen[nseen++] = ty;
  if (d->kind == MK_TYPE) {
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    if (td->bytes) return false;
    if (td->seq_elem1 != 0) return ty_contains_ptr_rec(m, td->seq_elem1 - 1, seen, nseen);
    if (td->map_key1 != 0) {
      return ty_contains_ptr_rec(m, td->map_key1 - 1, seen, nseen) ||
             (td->map_val1 != 0 && ty_contains_ptr_rec(m, td->map_val1 - 1, seen, nseen));
    }
    for (uint32_t f = 0; f < td->nfields; f++) {
      if (ty_contains_ptr_rec(m, td->fields[f].ty, seen, nseen)) return true;
    }
    for (uint32_t f = 0; f < td->nunion_members; f++) {
      if (ty_contains_ptr_rec(m, td->union_members[f].ty, seen, nseen)) return true;
    }
    return false;
  }
  const MirAltDef *ad = &m->alts.ptr[d->id];
  for (uint32_t c = 0; c < ad->ncases; c++) {
    for (uint32_t f = 0; f < ad->cases[c].nfields; f++) {
      if (ty_contains_ptr_rec(m, ad->cases[c].fields[f].ty, seen, nseen)) return true;
    }
  }
  return false;
}

static bool emit_ty_contains_ptr(const MirModule *m, MirTy ty) {
  MirTy seen[64];
  return ty_contains_ptr_rec(m, ty, seen, 0);
}

bool emit_func_allows_var_noalias(const MirModule *m, const MirFunc *func) {
  bool has_var = false;
  for (uint32_t p = 0; p < func->nparams; p++) {
    if (func->params[p].mode == MM_VAR && func->params[p].ty == MIR_PTR) {
      has_var = true;
      if (func->var_pointees == NULL || emit_ty_contains_ptr(m, func->var_pointees[p])) return false;
    } else if (emit_ty_contains_ptr(m, func->params[p].ty)) {
      return false;
    }
  }
  return has_var;
}
