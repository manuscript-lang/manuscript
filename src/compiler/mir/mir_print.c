/* compiler/mir/mir_print.c: the MIR module, type, and function text form (`ms build --emit mir`). */
#include "compiler/mir/mir.h"

#include "base/fmt.h"
#include "base/strbuild.h"

static void put(MsStrBuild *out, const char *text) { ms_strbuild_append_text(out, text); }
static void put_sep(MsStrBuild *out, size_t index) { if (index > 0) put(out, ", "); }
static void put_uint(MsStrBuild *out, uint64_t value) { ms_strbuild_append_u64(out, value); }
static void put_name(const MirModule *m, MsStrBuild *out, MsName name) { ms_strbuild_append(out, ms_names_span(&m->names, name)); }
static void put_func_name(const MirModule *m, MsStrBuild *out, uint32_t fn) { put(out, "@"); put_name(m, out, m->funcs.ptr[fn].name); }
static void put_param_decl(const MirModule *m, MsStrBuild *out, const MirParam *p) {
  if (p->mode == MM_MOVE) put(out, "move ");
  mir_print_ty(m, p->ty, out);
}
static void fill_none_list(MirIdList *list, size_t count) {
  if (count > 0) __builtin_memset(mir_idlist_extend(list, count), 0xFF, count * sizeof(uint32_t));
}

static const char *const scalar_names[MK_PTR + 1] = {
    [MK_VOID] = "void", [MK_BOOL] = "bool", [MK_INT] = "int", [MK_FLOAT] = "float", [MK_INT8] = "int8",
    [MK_INT16] = "int16", [MK_INT32] = "int32", [MK_FLOAT32] = "float32", [MK_UINT8] = "uint8", [MK_UINT16] = "uint16",
    [MK_UINT32] = "uint32", [MK_UINT64] = "uint64", [MK_STR] = "str", [MK_BYTES] = "bytes", [MK_PTR] = "ptr"};

static void print_unscoped(const MirModule *module, MirTy type, MsStrBuild *out) {
  const MirTyData *data = mir_ty_data(module, type);
  if (data->kind <= MK_PTR && scalar_names[data->kind] != NULL) { put(out, scalar_names[data->kind]); return; }
  switch ((MirTyKind)data->kind) {
  case MK_TYPE: put_name(module, out, module->type_defs.ptr[data->id].name); break;
  case MK_ALT: put_name(module, out, module->alts.ptr[data->id].name); break;
  case MK_LIST:
    put(out, "list<");
    mir_print_ty(module, data->elem, out);
    ms_strbuild_append_byte(out, '>');
    break;
  case MK_OBJ:
    if (data->nargs == 0) { put(out, "obj "); put_name(module, out, data->name); break; }
    put_name(module, out, data->name);
    ms_strbuild_append_byte(out, '<');
    for (uint32_t i = 0; i < data->nargs; i++) { put_sep(out, i); mir_print_ty(module, data->args[i], out); }
    ms_strbuild_append_byte(out, '>');
    break;
  case MK_FN:
    put(out, "fn(");
    for (uint32_t i = 0; i < data->nargs; i++) {
      put_sep(out, i);
      if (mir_owns(data->owned, i)) put(out, "move ");
      mir_print_ty(module, data->args[i], out);
    }
    put(out, data->ret_borrowed ? ") -> &" : ") -> ");
    mir_print_ty(module, data->elem, out);
    break;
  case MK_REF:
    put(out, "ref<");
    mir_print_ty(module, data->elem, out);
    ms_strbuild_append_byte(out, '>');
    break;
  case MK_VEC:
    put(out, "simd<");
    mir_print_ty(module, data->elem, out);
    ms_strbuild_printf(out, ", %u>", data->id);
    break;
  case MK_ARRAY:
    put(out, "array<");
    mir_print_ty(module, data->elem, out);
    ms_strbuild_printf(out, ", %u>", data->id);
    break;
  default: put(out, "dyn "); put_name(module, out, module->ifaces.ptr[data->id].name); break;
  }
}

void mir_print_ty(const MirModule *module, MirTy type, MsStrBuild *out) {
  print_unscoped(module, mir_ty_unscoped(type), out);
  if (mir_ty_scope(type) != 0) ms_strbuild_printf(out, "@%u", mir_ty_scope(type));
}

static void mir_print_quoted(MsStrBuild *out, MsSpan text) {
  ms_strbuild_append_byte(out, '"');
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t byte = text.ptr[i];
    switch (byte) {
    case '"': put(out, "\\\""); break; case '\\': put(out, "\\\\"); break;
    case '\n': put(out, "\\n"); break; case '\t': put(out, "\\t"); break; case '\r': put(out, "\\r"); break;
    default: if (byte < 0x20 || byte == 0x7f) ms_strbuild_printf(out, "\\x%02x", byte); else ms_strbuild_append_byte(out, byte);
    }
  }
  ms_strbuild_append_byte(out, '"');
}

static const char *const cc_names[] = {"eq", "ne", "lt", "le", "gt", "ge", "ult", "ule", "ugt", "uge"};
static const char *const role_names[] = {
    [MR_BORROWS_ARGUMENT] = "borrows_argument", [MR_STRING_CONCAT] = "string_concat",
    [MR_STRING_JOIN] = "string_join", [MR_STRING_JOIN_GROW] = "string_join_grow", [MR_STRING_APPEND] = "string_append",
    [MR_INT_TO_STRING] = "int_to_string", [MR_LIST_SORTED] = "list_sorted", [MR_RAW_SLOTS] = "raw_slots",
    [MR_RAW_FREE] = "raw_free", [MR_LIST_SORT_INTS] = "list_sort_ints",
    [MR_LIST_SORTED_BY_DIFFERENCE] = "list_sorted_by_difference", [MR_STRING_EQ] = "string_eq",
    [MR_BYTES_APPEND] = "bytes_append", [MR_BYTES_CONCAT] = "bytes_concat", [MR_BYTES_CONCAT_GROW] = "bytes_concat_grow",
    [MR_VIEW_RESULT] = "view_result", [MR_TAKES_DYING] = "takes_dying",
    [MR_SHIELD_ENTER] = "shield_enter", [MR_SHIELD_EXIT] = "shield_exit", [MR_UNWINDING] = "unwinding",
    [MR_MAP_PROBE_INT] = "map_probe_int", [MR_MAP_PROBE_STR] = "map_probe_str",
    [MR_SET_PROBE_INT] = "set_probe_int", [MR_SET_PROBE_STR] = "set_probe_str", [MR_STRING_SLICE] = "string_slice",
    [MR_BYTES_READ_WORD] = "bytes_read_word", [MR_BYTES_INDEX_OF_BYTE] = "bytes_index_of_byte",
    [MR_STRING_PARSE_INT] = "string_parse_int", [MR_STRING_CONTAINS] = "string_contains",
    [MR_STRING_STARTS_WITH] = "string_starts_with", [MR_STRING_ENDS_WITH] = "string_ends_with",
    [MR_STRING_COMPARE] = "string_compare", [MR_STRING_SCALAR_AT] = "string_scalar_at",
    [MR_STRING_SCALAR_TEXT] = "string_scalar_text", [MR_STRING_TO_BYTES] = "string_to_bytes",
    [MR_LIST_SORT_IN_PLACE] = "list_sort_in_place", [MR_BYTES_RESERVE] = "bytes_reserve"};

static void mir_print_float(MsStrBuild *out, double value) {
  uint8_t text[64];
  size_t length = 0;
  if (!ms_fmt_float(value, text, sizeof text, &length)) return;
  bool plain = true;
  for (size_t i = 0; i < length; i++) plain = plain && text[i] != '.' && text[i] != 'e';
  ms_strbuild_append(out, ms_span_of(text, length));
  if (plain) put(out, ".0");
}

typedef struct PrintCx {
  const MirModule *module;
  const MirFunc *func;
  MirIdList numbers;
  MsStrBuild *out;
} PrintCx;

static void put_value(PrintCx *cx, MirValue v) {
  const uint32_t n = cx->numbers.ptr[v];
  put(cx->out, "%"); put_uint(cx->out, n == MIR_NONE ? UINT64_MAX : n);
}
static void put_values(PrintCx *cx, const MirValue *values, uint32_t count) {
  for (uint32_t i = 0; i < count; i++) { put_sep(cx->out, i); put_value(cx, values[i]); }
}
static void put_target(PrintCx *cx, const MirTarget *target) {
  put(cx->out, "b"); put_uint(cx->out, target->block); put(cx->out, "(");
  put_values(cx, target->args, target->nargs); put(cx->out, ")");
}
static void put_loc(PrintCx *cx, MirLoc loc) {
  if (mir_loc_none(loc)) return;
  ms_strbuild_printf(cx->out, " !%u:%u:%u", loc.file, loc.line, loc.col);
  if (loc.scope != 0) ms_strbuild_printf(cx->out, ":%u", loc.scope);
}
static void put_pair(PrintCx *cx, MsName a, MsName b) {
  put_name(cx->module, cx->out, a); put(cx->out, "."); put_name(cx->module, cx->out, b);
}

static void put_imm(PrintCx *cx, const MirImm *imm) {
  const MirModule *module = cx->module;
  switch ((MirImmTag)imm->tag) {
  case MI_INT: ms_strbuild_append_i64(cx->out, imm->i); return;
  case MI_FLOAT: {
    const uint64_t bits = (uint64_t)imm->i;
    double value = 0;
    __builtin_memcpy(&value, &bits, sizeof value);
    if (__builtin_isfinite(value)) mir_print_float(cx->out, value);
    else ms_strbuild_printf(cx->out, "0x%016llx", (unsigned long long)bits);
    return;
  }
  case MI_BOOL: put(cx->out, imm->a != 0 ? "true" : "false"); return;
  case MI_STR: mir_print_quoted(cx->out, ms_names_span(&module->strings, imm->a)); return;
  case MI_TY: mir_print_ty(module, imm->a, cx->out); return;
  case MI_IDX: case MI_KIND: put_uint(cx->out, imm->a); return;
  case MI_SCOPE: ms_strbuild_printf(cx->out, "%u %u", imm->a, imm->b); return;
  case MI_FUNC: put_func_name(module, cx->out, imm->a); return;
  case MI_EXT: put(cx->out, "@"); put_name(module, cx->out, module->externs.ptr[imm->a].name); return;
  case MI_TYPE: put_name(module, cx->out, module->type_defs.ptr[imm->a].name); return;
  case MI_FIELD: put_pair(cx, module->type_defs.ptr[imm->a].name, module->type_defs.ptr[imm->a].fields[imm->b].name); return;
  case MI_CASE: put_pair(cx, module->alts.ptr[imm->a].name, module->alts.ptr[imm->a].cases[imm->b].name); return;
  case MI_ALTFIELD: {
    const MirCaseDef *d = &module->alts.ptr[imm->a].cases[imm->b];
    put_pair(cx, module->alts.ptr[imm->a].name, d->name); put(cx->out, "."); put_name(module, cx->out, d->fields[imm->c].name);
    return;
  }
  case MI_ALTMASK: {
    const MirCaseDef *d = &module->alts.ptr[imm->a].cases[imm->b];
    put_pair(cx, module->alts.ptr[imm->a].name, d->name);
    for (uint32_t i = 0; i < d->nfields && i < 32; i++) if (((imm->c >> i) & 1) != 0) {
      put(cx->out, "."); put_name(module, cx->out, d->fields[i].name);
    }
    return;
  }
  case MI_TYPEMASK: {
    const MirTypeDef *d = &module->type_defs.ptr[imm->a];
    put_name(module, cx->out, d->name);
    for (uint32_t i = 0; i < d->nfields; i++) if (mir_type_mask_has(module, imm, i)) {
      put(cx->out, "."); put_name(module, cx->out, d->fields[i].name);
    }
    return;
  }
  case MI_VTABLE: put(cx->out, "@"); put_name(module, cx->out, module->vtables.ptr[imm->a].name); return;
  case MI_METHOD: put_pair(cx, module->ifaces.ptr[imm->a].name, module->ifaces.ptr[imm->a].methods[imm->b].name); return;
  default: return;
  }
}

static void put_block(PrintCx *cx, size_t index) {
  static const char *const fault_names[] = {"posted", "unreachable_code"};
  const MirBlockData *block = &cx->func->blocks.ptr[index];
  if (index == 0) {
    put(cx->out, "b0:\n");
  } else {
    ms_strbuild_printf(cx->out, "b%zu(", index);
    for (size_t i = 0; i < block->params.len; i++) {
      const MirBlockParam *p = &block->params.ptr[i];
      put_sep(cx->out, i); put_value(cx, p->value); put(cx->out, ": ");
      if (p->mode == MM_MOVE) put(cx->out, "move ");
      mir_print_ty(cx->module, mir_value_ty(cx->func, p->value), cx->out);
    }
    put(cx->out, "):\n");
  }
  for (size_t i = 0; i < block->insts.len; i++) {
    const MirInst *inst = &block->insts.ptr[i];
    put(cx->out, "  ");
    if (inst->res != MIR_NONE) {
      put_value(cx, inst->res); put(cx->out, ": "); mir_print_ty(cx->module, mir_value_ty(cx->func, inst->res), cx->out);
      put(cx->out, " = ");
    }
    put(cx->out, mir_op_info[inst->op].name);
    if (inst->op == MOP_Scope) { static const char *const scope_ops[] = {".begin", ".own", ".end"}; put(cx->out, scope_ops[inst->imm.i]); }
    if (inst->imm.tag == MI_KIND) {
      put(cx->out, "."); put(cx->out, mir_kind_name((MirOp)inst->op, inst->imm.a));
      if ((inst->op == MOP_Cast || inst->op == MOP_VecShuffle) && inst->imm.i != 0) { put(cx->out, " "); ms_strbuild_append_i64(cx->out, inst->imm.i); }
    }
    else if (inst->imm.tag == MI_CC) { put(cx->out, "."); put(cx->out, cc_names[inst->imm.a]); }
    else if (inst->imm.tag != MI_NONE) { put(cx->out, " "); put_imm(cx, &inst->imm); }
    if (mir_op_is_call((MirOp)inst->op)) { put(cx->out, " ("); put_values(cx, inst->args, inst->nargs); put(cx->out, ")"); }
    else if (inst->nargs > 0) { put(cx->out, " "); put_values(cx, inst->args, inst->nargs); }
    put_loc(cx, inst->loc);
    put(cx->out, "\n");
  }
  put(cx->out, "  ");
  const MirTerm *term = &block->term;
  switch ((MirTermKind)term->kind) {
  case MT_BR: put(cx->out, "br "); put_target(cx, &term->a); break;
  case MT_CONDBR:
    put(cx->out, "br_if "); put_value(cx, term->value); put(cx->out, ", ");
    put_target(cx, &term->a); put(cx->out, ", "); put_target(cx, &term->b);
    break;
  case MT_SWITCH:
    put(cx->out, "switch "); put_value(cx, term->value); put(cx->out, " [");
    for (uint32_t i = 0; i < term->ncases; i++) {
      put_sep(cx->out, i); ms_strbuild_append_i64(cx->out, term->cases[i].value);
      put(cx->out, ": "); put_target(cx, &term->cases[i].target);
    }
    put(cx->out, "] default "); put_target(cx, &term->b);
    break;
  case MT_RET:
    put(cx->out, "ret");
    if (term->value != MIR_NONE) { put(cx->out, " "); put_value(cx, term->value); }
    break;
  case MT_FAULT: put(cx->out, "fault "); put(cx->out, fault_names[term->fault]); break;
  case MT_UNREACHABLE: put(cx->out, "unreachable"); break;
  }
  put_loc(cx, block->term_loc);
  put(cx->out, "\n");
}

void mir_print_func(const MirModule *module, const MirFunc *func, MsStrBuild *out) {
  PrintCx cx = {module, func, {0}, out};
  fill_none_list(&cx.numbers, func->values.len);
  uint32_t next = 0;
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *block = &func->blocks.ptr[b];
    for (size_t i = 0; i < block->params.len; i++) {
      uint32_t *n = &cx.numbers.ptr[block->params.ptr[i].value];
      if (*n == MIR_NONE) *n = next++;
    }
    for (size_t i = 0; i < block->insts.len; i++) {
      const MirValue r = block->insts.ptr[i].res;
      if (r != MIR_NONE && cx.numbers.ptr[r] == MIR_NONE) cx.numbers.ptr[r] = next++;
    }
  }
  put(out, "fn @"); put_name(module, out, func->name); put(out, "(");
  for (uint32_t i = 0; i < func->nparams; i++) {
    put_sep(out, i); put_value(&cx, func->blocks.ptr[0].params.ptr[i].value);
    put(out, ": "); put_param_decl(module, out, &func->params[i]);
  }
  put(out, ") -> "); mir_print_ty(module, func->ret, out);
  if (func->linkage == ML_EXPORT) put(out, " export");
  if (func->inline_hint == MINL_ALWAYS) put(out, " inline(always)");
  if (func->inline_hint == MINL_NEVER) put(out, " inline(never)");
  if (func->kind == MFK_METHOD) put(out, " method");
  if (func->kind == MFK_CLOSURE) {
    put(out, " closure(");
    for (uint32_t i = 0; i < func->ncaptures; i++) { put_sep(out, i); mir_print_ty(module, func->captures[i], out); }
    put(out, ")");
  }
  if (func->sort == MSORT_GENERIC) put(out, " sort_cmp");
  if (func->sort == MSORT_SPECIALIZED) put(out, " sort_cmp_for");
  if (func->ncapture_closers > 0) {
    put(out, " capture_closers(");
    for (uint32_t i = 0; i < func->ncapture_closers; i++) {
      put_sep(out, i); ms_strbuild_printf(out, "%u ", func->capture_closers[i].capture);
      put_func_name(module, out, func->capture_closers[i].func);
    }
    put(out, ")");
  }
  if (func->has_slot_result) { put(out, " slot_result("); put_func_name(module, out, func->slot_result); put(out, ")"); }
  if (func->has_close_exit) {
    put(out, " close_exit("); put_func_name(module, out, func->close_exit[0]);
    put(out, ", "); put_func_name(module, out, func->close_exit[1]); put(out, ")");
  }
  if (func->ret_borrowed) put(out, " ret_borrowed");
  if (func->ret_view) put(out, " ret_view");
  if (func->scoped) put(out, " scoped");
  if (func->keeps_scoped) put(out, " keeps_scoped");
  if (func->raw_scratch) put(out, " raw_scratch");
  if (func->has_slot_close) { put(out, " slot_close("); mir_print_ty(module, func->slot_close, out); put(out, ")"); }
  put_loc(&cx, func->loc); put(out, " {\n");
  for (size_t i = 0; i < func->blocks.len; i++) put_block(&cx, i);
  for (size_t i = 0; i < func->scopes.len; i++) {
    const MirScope *s = &func->scopes.ptr[i];
    put(out, "  scope "); mir_print_quoted(out, ms_names_span(&module->names, s->name));
    ms_strbuild_printf(out, " %u %u %u\n", s->file, s->parent, s->call_line);
  }
  for (size_t i = 0; i < func->names.len; i++) {
    const MirNamedValue *nv = &func->names.ptr[i];
    if (nv->value < func->values.len && cx.numbers.ptr[nv->value] != MIR_NONE) {
      ms_strbuild_printf(out, "  name %%%u ", cx.numbers.ptr[nv->value]);
      mir_print_quoted(out, ms_names_span(&module->names, nv->name));
      ms_strbuild_printf(out, " %s %u\n", nv->param ? "param" : "local", nv->scope);
    }
  }
  if (func->nexact > 0) {
    MirIdList by_number = {0};
    fill_none_list(&by_number, func->values.len);
    for (uint32_t v = 0; v < func->values.len; v++) if (cx.numbers.ptr[v] != MIR_NONE) by_number.ptr[cx.numbers.ptr[v]] = v;
    for (uint32_t n = 0; n < by_number.len; n++) {
      const uint32_t v = by_number.ptr[n];
      if (v != MIR_NONE && (v >> 6) < func->nexact && ((func->exact[v >> 6] >> (v & 63)) & 1) != 0) {
        ms_strbuild_printf(out, "  exact %%%u\n", n);
      }
    }
    mir_idlist_free(&by_number);
  }
  put(out, "}\n");
  mir_idlist_free(&cx.numbers);
}

static const char *std_name(uint8_t std) {
  return std == MSTD_RESULT ? "result" : (std == MSTD_JSON_VALUE ? "json_value" : NULL);
}
static void print_fields(const MirModule *m, MsStrBuild *out, const MirField *fields, uint32_t count) {
  for (uint32_t i = 0; i < count; i++) {
    put_sep(out, i); put_name(m, out, fields[i].name); put(out, ": "); mir_print_ty(m, fields[i].ty, out);
  }
}

void mir_print_module(const MirModule *module, MsStrBuild *out) {
  put(out, "module "); mir_print_quoted(out, ms_names_span(&module->names, module->name));
  ms_strbuild_append_byte(out, '\n');
  for (size_t i = 0; i < module->files.len; i++) {
    ms_strbuild_printf(out, "file %zu ", i); mir_print_quoted(out, module->files.ptr[i]); ms_strbuild_append_byte(out, '\n');
  }
  for (size_t i = 0; i < module->blobs.len; i++) {
    ms_strbuild_printf(out, "blob %zu \"", i);
    for (size_t b = 0; b < module->blobs.ptr[i].len; b++) ms_strbuild_printf(out, "%02x", module->blobs.ptr[i].ptr[b]);
    put(out, "\"\n");
  }
  for (size_t i = 0; i < module->list_consts.len; i++) {
    const MirListConst *l = &module->list_consts.ptr[i];
    ms_strbuild_printf(out, "consts %zu [", i);
    for (uint32_t k = 0; k < l->words; k++) { put_sep(out, k); ms_strbuild_append_i64(out, module->list_const_values.ptr[l->start + k]); }
    put(out, "]\n");
  }
  for (size_t i = 0; i < module->type_defs.len; i++) {
    const MirTypeDef *d = &module->type_defs.ptr[i];
    put(out, "type "); put_name(module, out, d->name); put(out, d->indirect ? " indirect { " : " { ");
    print_fields(module, out, d->fields, d->nfields); put(out, " }\n");
  }
  for (size_t i = 0; i < module->alts.len; i++) {
    const MirAltDef *a = &module->alts.ptr[i];
    if (a->std == MSTD_OPTION) continue; /* `opt<T>` is written where it is used */
    put(out, "alt "); put_name(module, out, a->name);
    if (a->borrowed != 0) ms_strbuild_printf(out, " borrowed %llu", (unsigned long long)a->borrowed);
    put(out, " { ");
    for (uint32_t c = 0; c < a->ncases; c++) {
      put_sep(out, c); put_name(module, out, a->cases[c].name);
      if (a->cases[c].nfields > 0) {
        ms_strbuild_append_byte(out, '('); print_fields(module, out, a->cases[c].fields, a->cases[c].nfields);
        ms_strbuild_append_byte(out, ')');
      }
    }
    put(out, " }");
    if (std_name(a->std) != NULL) ms_strbuild_printf(out, " %s", std_name(a->std));
    ms_strbuild_append_byte(out, '\n');
  }
  for (size_t i = 0; i < module->ifaces.len; i++) {
    const MirIfaceDef *iface = &module->ifaces.ptr[i];
    put(out, "iface "); put_name(module, out, iface->name); put(out, " { ");
    for (uint32_t m = 0; m < iface->nmethods; m++) {
      const MirMethodSig *sig = &iface->methods[m];
      put_sep(out, m); put_name(module, out, sig->name); ms_strbuild_append_byte(out, '(');
      for (uint32_t p = 0; p < sig->nparams; p++) {
        put_sep(out, p); if (mir_owns(sig->owned, p)) put(out, "move "); mir_print_ty(module, sig->params[p], out);
      }
      put(out, ") -> "); mir_print_ty(module, sig->ret, out);
    }
    put(out, " }");
    if (std_name(iface->std) != NULL) ms_strbuild_printf(out, " %s", std_name(iface->std));
    ms_strbuild_append_byte(out, '\n');
  }
  for (size_t i = 0; i < module->externs.len; i++) {
    const MirExtern *e = &module->externs.ptr[i];
    put(out, "extern @"); put_name(module, out, e->name); ms_strbuild_append_byte(out, '(');
    for (uint32_t p = 0; p < e->nparams; p++) { put_sep(out, p); put_param_decl(module, out, &e->params[p]); }
    put(out, ") -> "); mir_print_ty(module, e->ret, out);
    if (e->pure) put(out, " pure");
    if (e->noreturn) put(out, " noreturn");
    if (e->fresh) put(out, " fresh");
    if (e->leaf) put(out, " leaf");
    if (e->reads) put(out, " reads");
    const char *role = (size_t)e->role < MS_COUNT_OF(role_names) ? role_names[e->role] : NULL;
    if (role != NULL) { ms_strbuild_append_byte(out, ' '); put(out, role); }
    ms_strbuild_append_byte(out, '\n');
  }
  for (size_t i = 0; i < module->vtables.len; i++) {
    const MirVtable *vt = &module->vtables.ptr[i];
    put(out, "vtable @"); put_name(module, out, vt->name); put(out, ": ");
    put_name(module, out, module->ifaces.ptr[vt->iface].name); put(out, " for ");
    mir_print_ty(module, vt->data_ty, out); put(out, " { ");
    for (uint32_t m = 0; m < vt->nmethods; m++) { put_sep(out, m); put_func_name(module, out, vt->methods[m]); }
    put(out, " }\n");
  }
  for (size_t i = 0; i < module->desc_glue.len; i++) {
    const MirDescGlue *g = &module->desc_glue.ptr[i];
    put(out, "desc_glue "); mir_print_ty(module, g->ty, out); put(out, " ");
    put_func_name(module, out, g->eq); put(out, " "); put_func_name(module, out, g->hash);
    ms_strbuild_append_byte(out, '\n');
  }
  if (module->entry != MIR_NONE) { put(out, "entry "); put_func_name(module, out, module->entry); ms_strbuild_append_byte(out, '\n'); }
  for (size_t i = 0; i < module->funcs.len; i++) { ms_strbuild_append_byte(out, '\n'); mir_print_func(module, &module->funcs.ptr[i], out); }
}
