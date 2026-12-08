/* compiler/mir/mir_print.c: the MIR module, type, and function text form (`ms build --emit mir`). */
#include "compiler/mir/mir.h"

#include "base/fmt.h"
#include "base/strbuild.h"

static void put(MsStrBuild *out, const char *text) { ms_strbuild_append_text(out, text); }
static void put_sep(MsStrBuild *out, size_t index) { put(out, index > 0 ? ", " : ""); }
static void put_uint(MsStrBuild *out, uint64_t value) { ms_strbuild_append_u64(out, value); }
static void put_name(const MirModule *module, MsStrBuild *out, MsName name) {
  ms_strbuild_append(out, ms_names_span(&module->names, name));
}

/* ---- types, quotes, floats, roles, conditions ---- */

static const char *const scalar_names[MK_PTR + 1] = {
    [MK_VOID] = "void",       [MK_BOOL] = "bool",   [MK_INT] = "int",       [MK_FLOAT] = "float",
    [MK_INT8] = "int8",       [MK_INT16] = "int16", [MK_INT32] = "int32",   [MK_FLOAT32] = "float32",
    [MK_UINT8] = "uint8",     [MK_UINT16] = "uint16", [MK_UINT32] = "uint32", [MK_UINT64] = "uint64",
    [MK_STR] = "str",         [MK_BYTES] = "bytes", [MK_PTR] = "ptr"};

static void print_unscoped(const MirModule *module, MirTy type, MsStrBuild *out) {
  const MirTyData *data = mir_ty_data(module, type);
  if (data->kind <= MK_PTR && scalar_names[data->kind] != NULL) {
    put(out, scalar_names[data->kind]);
    return;
  }
  switch ((MirTyKind)data->kind) {
  case MK_TYPE: put_name(module, out, module->type_defs.ptr[data->id].name); break;
  case MK_ALT: put_name(module, out, module->alts.ptr[data->id].name); break;
  case MK_LIST:
  case MK_OPT:
    put(out, data->kind == MK_LIST ? "list<" : "opt<");
    mir_print_ty(module, data->elem, out);
    ms_strbuild_append_byte(out, '>');
    break;
  case MK_OBJ:
    if (data->nargs == 0) {
      put(out, "obj ");
      put_name(module, out, data->name);
      break;
    }
    put_name(module, out, data->name);
    ms_strbuild_append_byte(out, '<');
    for (uint32_t index = 0; index < data->nargs; index++) {
      put_sep(out, index);
      mir_print_ty(module, data->args[index], out);
    }
    ms_strbuild_append_byte(out, '>');
    break;
  case MK_FN:
    put(out, "fn(");
    for (uint32_t index = 0; index < data->nargs; index++) {
      put_sep(out, index);
      put(out, mir_owns(data->owned, index) ? "move " : "");
      mir_print_ty(module, data->args[index], out);
    }
    put(out, data->ret_borrowed ? ") -> &" : ") -> ");
    mir_print_ty(module, data->elem, out);
    break;
  default:
    put(out, "dyn ");
    put_name(module, out, module->ifaces.ptr[data->id].name);
    break;
  }
}

void mir_print_ty(const MirModule *module, MirTy type, MsStrBuild *out) {
  print_unscoped(module, mir_ty_unscoped(type), out);
  if (mir_ty_scope(type) != 0) {
    ms_strbuild_printf(out, "@%u", mir_ty_scope(type));
  }
}

static void mir_print_quoted(MsStrBuild *out, MsSpan text) {
  ms_strbuild_append_byte(out, '"');
  for (size_t index = 0; index < text.len; index++) {
    const uint8_t byte = text.ptr[index];
    switch (byte) {
    case '"': put(out, "\\\""); break;
    case '\\': put(out, "\\\\"); break;
    case '\n': put(out, "\\n"); break;
    case '\t': put(out, "\\t"); break;
    case '\r': put(out, "\\r"); break;
    default:
      if (byte < 0x20 || byte == 0x7f) {
        ms_strbuild_printf(out, "\\x%02x", byte);
      } else {
        ms_strbuild_append_byte(out, byte);
      }
    }
  }
  ms_strbuild_append_byte(out, '"');
}

static MsSpan mir_cc_name(MirCc cc) {
  static const char *const names[] = {"eq", "ne", "lt", "le", "gt", "ge", "ult", "ule", "ugt", "uge"};
  return ms_span_of_text(names[cc]);
}

static const char *const role_names[] = {
    [MR_BORROWS_ARGUMENT] = "borrows_argument", [MR_STRING_CONCAT] = "string_concat",
    [MR_STRING_JOIN] = "string_join", [MR_STRING_JOIN_GROW] = "string_join_grow", [MR_STRING_APPEND] = "string_append",
    [MR_INT_TO_STRING] = "int_to_string", [MR_LIST_SORTED] = "list_sorted", [MR_RAW_SLOTS] = "raw_slots",
    [MR_RAW_FREE] = "raw_free", [MR_LIST_SORT_INTS] = "list_sort_ints",
    [MR_LIST_SORTED_BY_DIFFERENCE] = "list_sorted_by_difference", [MR_STRING_EQ] = "string_eq",
    [MR_BYTES_APPEND] = "bytes_append", [MR_BYTES_CONCAT] = "bytes_concat", [MR_BYTES_CONCAT_GROW] = "bytes_concat_grow",
    [MR_VIEW_RESULT] = "view_result", [MR_TAKES_DYING] = "takes_dying", [MR_KEEPS_SLOT] = "keeps_slot",
    [MR_SHIELD_ENTER] = "shield_enter", [MR_SHIELD_EXIT] = "shield_exit", [MR_UNWINDING] = "unwinding",
    [MR_MAP_PROBE_INT] = "map_probe_int", [MR_MAP_PROBE_STR] = "map_probe_str",
    [MR_SET_PROBE_INT] = "set_probe_int", [MR_SET_PROBE_STR] = "set_probe_str", [MR_STRING_SLICE] = "string_slice",
    [MR_BYTES_READ_WORD] = "bytes_read_word", [MR_BYTES_INDEX_OF_BYTE] = "bytes_index_of_byte",
    [MR_STRING_PARSE_INT] = "string_parse_int", [MR_STRING_CONTAINS] = "string_contains",
    [MR_STRING_STARTS_WITH] = "string_starts_with", [MR_STRING_ENDS_WITH] = "string_ends_with",
    [MR_STRING_COMPARE] = "string_compare", [MR_STRING_SCALAR_AT] = "string_scalar_at",
    [MR_STRING_SCALAR_TEXT] = "string_scalar_text", [MR_STRING_TO_BYTES] = "string_to_bytes",
    [MR_LIST_SORT_IN_PLACE] = "list_sort_in_place", [MR_BYTES_RESERVE] = "bytes_reserve"};

static MsSpan mir_role_name(MirRole role) {
  const char *name = (size_t)role < MS_COUNT_OF(role_names) ? role_names[role] : NULL;
  return name != NULL ? ms_span_of_text(name) : (MsSpan){0};
}

static void mir_print_float(MsStrBuild *out, double value) {
  uint8_t text[64];
  size_t length = 0;
  if (!ms_fmt_float(value, text, sizeof text, &length)) {
    return;
  }
  bool plain = true;
  for (size_t index = 0; index < length; index++) {
    plain = plain && text[index] != '.' && text[index] != 'e';
  }
  ms_strbuild_append(out, ms_span_of(text, length));
  put(out, plain ? ".0" : "");
}

/* ---- functions ---- */

typedef struct PrintCx {
  const MirModule *module;
  const MirFunc *func;
  MirIdList numbers;
  MsStrBuild *out;
} PrintCx;

static void put_value(PrintCx *cx, MirValue value) {
  const uint32_t number = cx->numbers.ptr[value];
  put(cx->out, "%");
  put_uint(cx->out, number == MIR_NONE ? UINT64_MAX : number);
}

static void put_values(PrintCx *cx, const MirValue *values, uint32_t count) {
  for (uint32_t index = 0; index < count; index++) {
    put_sep(cx->out, index);
    put_value(cx, values[index]);
  }
}

static void put_target(PrintCx *cx, const MirTarget *target) {
  put(cx->out, "b");
  put_uint(cx->out, target->block);
  put(cx->out, "(");
  put_values(cx, target->args, target->nargs);
  put(cx->out, ")");
}

static void put_term(PrintCx *cx, const MirTerm *term) {
  static const char *const fault_names[] = {"posted", "unreachable_code"};
  switch ((MirTermKind)term->kind) {
  case MT_BR: put(cx->out, "br "); put_target(cx, &term->a); return;
  case MT_CONDBR:
    put(cx->out, "br_if ");
    put_value(cx, term->value);
    put(cx->out, ", ");
    put_target(cx, &term->a);
    put(cx->out, ", ");
    put_target(cx, &term->b);
    return;
  case MT_SWITCH:
    put(cx->out, "switch ");
    put_value(cx, term->value);
    put(cx->out, " [");
    for (uint32_t index = 0; index < term->ncases; index++) {
      put_sep(cx->out, index);
      ms_strbuild_append_i64(cx->out, term->cases[index].value);
      put(cx->out, ": ");
      put_target(cx, &term->cases[index].target);
    }
    put(cx->out, "] default ");
    put_target(cx, &term->b);
    return;
  case MT_RET:
    put(cx->out, "ret");
    if (term->value != MIR_NONE) {
      put(cx->out, " ");
      put_value(cx, term->value);
    }
    return;
  case MT_FAULT: put(cx->out, "fault "); put(cx->out, fault_names[term->fault]); return;
  case MT_UNREACHABLE: put(cx->out, "unreachable"); return;
  }
}

static void put_loc(PrintCx *cx, MirLoc loc) {
  if (mir_loc_none(loc)) {
    return;
  }
  ms_strbuild_printf(cx->out, " !%u:%u:%u", loc.file, loc.line, loc.col);
  if (loc.scope != 0) {
    ms_strbuild_printf(cx->out, ":%u", loc.scope);
  }
}

static void put_pair(PrintCx *cx, MsName first, MsName second) {
  put_name(cx->module, cx->out, first);
  put(cx->out, ".");
  put_name(cx->module, cx->out, second);
}

static void put_imm_declared(PrintCx *cx, const MirImm *imm) {
  const MirModule *module = cx->module;
  switch ((MirImmTag)imm->tag) {
  case MI_FUNC: put(cx->out, "@"); put_name(module, cx->out, module->funcs.ptr[imm->a].name); return;
  case MI_EXT: put(cx->out, "@"); put_name(module, cx->out, module->externs.ptr[imm->a].name); return;
  case MI_TYPE: put_name(module, cx->out, module->type_defs.ptr[imm->a].name); return;
  case MI_FIELD: put_pair(cx, module->type_defs.ptr[imm->a].name, module->type_defs.ptr[imm->a].fields[imm->b].name); return;
  case MI_CASE: put_pair(cx, module->alts.ptr[imm->a].name, module->alts.ptr[imm->a].cases[imm->b].name); return;
  case MI_ALTFIELD: {
    const MirCaseDef *def = &module->alts.ptr[imm->a].cases[imm->b];
    put_pair(cx, module->alts.ptr[imm->a].name, def->name);
    put(cx->out, ".");
    put_name(module, cx->out, def->fields[imm->c].name);
    return;
  }
  case MI_ALTMASK: {
    const MirCaseDef *def = &module->alts.ptr[imm->a].cases[imm->b];
    put_pair(cx, module->alts.ptr[imm->a].name, def->name);
    for (uint32_t index = 0; index < def->nfields && index < 32; index++) {
      if (((imm->c >> index) & 1) != 0) {
        put(cx->out, ".");
        put_name(module, cx->out, def->fields[index].name);
      }
    }
    return;
  }
  case MI_TYPEMASK: {
    const MirTypeDef *def = &module->type_defs.ptr[imm->a];
    put_name(module, cx->out, def->name);
    for (uint32_t index = 0; index < def->nfields; index++) {
      if (mir_type_mask_has(module, imm, index)) {
        put(cx->out, ".");
        put_name(module, cx->out, def->fields[index].name);
      }
    }
    return;
  }
  case MI_VTABLE: put(cx->out, "@"); put_name(module, cx->out, module->vtables.ptr[imm->a].name); return;
  case MI_METHOD: put_pair(cx, module->ifaces.ptr[imm->a].name, module->ifaces.ptr[imm->a].methods[imm->b].name); return;
  default: return;
  }
}

static void put_imm(PrintCx *cx, const MirImm *imm) {
  switch ((MirImmTag)imm->tag) {
  case MI_INT: ms_strbuild_append_i64(cx->out, imm->i); return;
  case MI_FLOAT: {
    const uint64_t bits = (uint64_t)imm->i;
    double value = 0;
    __builtin_memcpy(&value, &bits, sizeof value);
    if (__builtin_isfinite(value)) {
      mir_print_float(cx->out, value);
    } else {
      ms_strbuild_printf(cx->out, "0x%016llx", (unsigned long long)bits);
    }
    return;
  }
  case MI_BOOL: put(cx->out, imm->a != 0 ? "true" : "false"); return;
  case MI_STR: mir_print_quoted(cx->out, ms_names_span(&cx->module->strings, imm->a)); return;
  case MI_TY: mir_print_ty(cx->module, imm->a, cx->out); return;
  case MI_IDX: put_uint(cx->out, imm->a); return;
  case MI_SCOPE: ms_strbuild_printf(cx->out, "%u %u", imm->a, imm->b); return;
  case MI_NONE:
  case MI_CC: return;
  default: put_imm_declared(cx, imm); return;
  }
}

static void put_inst(PrintCx *cx, const MirInst *inst) {
  put(cx->out, mir_op_info[inst->op].name);
  if (inst->imm.tag == MI_CC) {
    put(cx->out, ".");
    ms_strbuild_append(cx->out, mir_cc_name((MirCc)inst->imm.a));
  } else if (inst->imm.tag != MI_NONE) {
    put(cx->out, " ");
    put_imm(cx, &inst->imm);
  }
  if (mir_op_is_call((MirOp)inst->op)) {
    put(cx->out, " (");
    put_values(cx, inst->args, inst->nargs);
    put(cx->out, ")");
  } else if (inst->nargs > 0) {
    put(cx->out, " ");
    put_values(cx, inst->args, inst->nargs);
  }
}

static void put_header(PrintCx *cx) {
  const MirFunc *func = cx->func;
  put(cx->out, "fn @");
  put_name(cx->module, cx->out, func->name);
  put(cx->out, "(");
  for (uint32_t i = 0; i < func->nparams; i++) {
    put_sep(cx->out, i);
    put_value(cx, func->blocks.ptr[0].params.ptr[i].value);
    put(cx->out, ": ");
    put(cx->out, func->params[i].mode == MM_MOVE ? "move " : "");
    mir_print_ty(cx->module, func->params[i].ty, cx->out);
  }
  put(cx->out, ") -> ");
  mir_print_ty(cx->module, func->ret, cx->out);
  put(cx->out, func->linkage == ML_EXPORT ? " export" : "");
  put(cx->out, func->inline_hint == MINL_ALWAYS ? " inline(always)" : "");
  put(cx->out, func->inline_hint == MINL_NEVER ? " inline(never)" : "");
  put(cx->out, func->kind == MFK_METHOD ? " method" : "");
  if (func->kind == MFK_CLOSURE) {
    put(cx->out, " closure(");
    for (uint32_t i = 0; i < func->ncaptures; i++) {
      put_sep(cx->out, i);
      mir_print_ty(cx->module, func->captures[i], cx->out);
    }
    put(cx->out, ")");
  }
  put(cx->out, func->sort == MSORT_GENERIC ? " sort_cmp" : "");
  put(cx->out, func->sort == MSORT_SPECIALIZED ? " sort_cmp_for" : "");
  if (func->ncapture_closers > 0) {
    put(cx->out, " capture_closers(");
    for (uint32_t i = 0; i < func->ncapture_closers; i++) {
      put_sep(cx->out, i);
      ms_strbuild_printf(cx->out, "%u @", func->capture_closers[i].capture);
      put_name(cx->module, cx->out, cx->module->funcs.ptr[func->capture_closers[i].func].name);
    }
    put(cx->out, ")");
  }
  if (func->has_slot_result) {
    put(cx->out, " slot_result(@");
    put_name(cx->module, cx->out, cx->module->funcs.ptr[func->slot_result].name);
    put(cx->out, ")");
  }
  if (func->has_close_exit) {
    put(cx->out, " close_exit(@");
    put_name(cx->module, cx->out, cx->module->funcs.ptr[func->close_exit[0]].name);
    put(cx->out, ", @");
    put_name(cx->module, cx->out, cx->module->funcs.ptr[func->close_exit[1]].name);
    put(cx->out, ")");
  }
  put(cx->out, func->ret_borrowed ? " ret_borrowed" : "");
  put(cx->out, func->ret_view ? " ret_view" : "");
  put(cx->out, func->scoped ? " scoped" : "");
  put(cx->out, func->keeps_scoped ? " keeps_scoped" : "");
  put(cx->out, func->raw_scratch ? " raw_scratch" : "");
  if (func->has_slot_close) {
    put(cx->out, " slot_close(");
    mir_print_ty(cx->module, func->slot_close, cx->out);
    put(cx->out, ")");
  }
  put_loc(cx, func->loc);
  put(cx->out, " {\n");
}

static void put_block(PrintCx *cx, size_t index) {
  const MirBlockData *block = &cx->func->blocks.ptr[index];
  if (index == 0) {
    put(cx->out, "b0:\n");
  } else {
    ms_strbuild_printf(cx->out, "b%zu(", index);
    for (size_t i = 0; i < block->params.len; i++) {
      const MirBlockParam *param = &block->params.ptr[i];
      put_sep(cx->out, i);
      put_value(cx, param->value);
      put(cx->out, ": ");
      put(cx->out, param->mode == MM_MOVE ? "move " : "");
      mir_print_ty(cx->module, mir_value_ty(cx->func, param->value), cx->out);
    }
    put(cx->out, "):\n");
  }
  for (size_t i = 0; i < block->insts.len; i++) {
    const MirInst *inst = &block->insts.ptr[i];
    put(cx->out, "  ");
    if (inst->res != MIR_NONE) {
      put_value(cx, inst->res);
      put(cx->out, ": ");
      mir_print_ty(cx->module, mir_value_ty(cx->func, inst->res), cx->out);
      put(cx->out, " = ");
    }
    put_inst(cx, inst);
    put_loc(cx, inst->loc);
    put(cx->out, "\n");
  }
  put(cx->out, "  ");
  put_term(cx, &block->term);
  put_loc(cx, block->term_loc);
  put(cx->out, "\n");
}

void mir_print_func(const MirModule *module, const MirFunc *func, MsStrBuild *out) {
  PrintCx cx = {module, func, {0}, out};
  mir_idlist_reserve(&cx.numbers, func->values.len);
  for (size_t i = 0; i < func->values.len; i++) {
    mir_idlist_push(&cx.numbers, MIR_NONE);
  }
  uint32_t next = 0;
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *block = &func->blocks.ptr[b];
    for (size_t i = 0; i < block->params.len; i++) {
      uint32_t *number = &cx.numbers.ptr[block->params.ptr[i].value];
      if (*number == MIR_NONE) {
        *number = next++;
      }
    }
    for (size_t i = 0; i < block->insts.len; i++) {
      const MirValue result = block->insts.ptr[i].res;
      if (result != MIR_NONE && cx.numbers.ptr[result] == MIR_NONE) {
        cx.numbers.ptr[result] = next++;
      }
    }
  }
  put_header(&cx);
  for (size_t i = 0; i < func->blocks.len; i++) {
    put_block(&cx, i);
  }
  for (size_t i = 0; i < func->scopes.len; i++) {
    const MirScope *scope = &func->scopes.ptr[i];
    put(cx.out, "  scope ");
    mir_print_quoted(cx.out, ms_names_span(&cx.module->names, scope->name));
    ms_strbuild_printf(cx.out, " %u %u %u\n", scope->file, scope->parent, scope->call_line);
  }
  for (size_t i = 0; i < func->names.len; i++) {
    const MirNamedValue *named = &func->names.ptr[i];
    if (named->value < func->values.len && cx.numbers.ptr[named->value] != MIR_NONE) {
      ms_strbuild_printf(cx.out, "  name %%%u ", cx.numbers.ptr[named->value]);
      mir_print_quoted(cx.out, ms_names_span(&cx.module->names, named->name));
      ms_strbuild_printf(cx.out, " %s %u\n", named->param ? "param" : "local", named->scope);
    }
  }
  if (func->nexact > 0) {
    MirIdList by_number = {0};
    mir_idlist_reserve(&by_number, func->values.len);
    for (size_t i = 0; i < func->values.len; i++) {
      mir_idlist_push(&by_number, MIR_NONE);
    }
    for (uint32_t value = 0; value < func->values.len; value++) {
      if (cx.numbers.ptr[value] != MIR_NONE) {
        by_number.ptr[cx.numbers.ptr[value]] = value;
      }
    }
    for (uint32_t number = 0; number < by_number.len; number++) {
      const uint32_t value = by_number.ptr[number];
      if (value != MIR_NONE && (value >> 6) < func->nexact && ((func->exact[value >> 6] >> (value & 63)) & 1) != 0) {
        ms_strbuild_printf(cx.out, "  exact %%%u\n", number);
      }
    }
    mir_idlist_free(&by_number);
  }
  put(out, "}\n");
  mir_idlist_free(&cx.numbers);
}

/* ---- module ---- */

static const char *std_name(uint8_t std) {
  return std == MSTD_RESULT ? "result" : (std == MSTD_JSON_VALUE ? "json_value" : NULL);
}

static void print_fields(const MirModule *module, MsStrBuild *out, const MirField *fields, uint32_t count) {
  for (uint32_t index = 0; index < count; index++) {
    put_sep(out, index);
    put_name(module, out, fields[index].name);
    put(out, ": ");
    mir_print_ty(module, fields[index].ty, out);
  }
}

void mir_print_module(const MirModule *module, MsStrBuild *out) {
  put(out, "module ");
  mir_print_quoted(out, ms_names_span(&module->names, module->name));
  ms_strbuild_append_byte(out, '\n');
  for (size_t index = 0; index < module->files.len; index++) {
    ms_strbuild_printf(out, "file %zu ", index);
    mir_print_quoted(out, module->files.ptr[index]);
    ms_strbuild_append_byte(out, '\n');
  }
  for (size_t index = 0; index < module->blobs.len; index++) {
    ms_strbuild_printf(out, "blob %zu \"", index);
    for (size_t byte = 0; byte < module->blobs.ptr[index].len; byte++) {
      ms_strbuild_printf(out, "%02x", module->blobs.ptr[index].ptr[byte]);
    }
    put(out, "\"\n");
  }
  for (size_t index = 0; index < module->list_consts.len; index++) {
    const MirListConst *list = &module->list_consts.ptr[index];
    ms_strbuild_printf(out, "consts %zu [", index);
    for (uint32_t item = 0; item < list->count; item++) {
      put_sep(out, item);
      ms_strbuild_append_i64(out, module->list_const_values.ptr[list->start + item]);
    }
    put(out, "]\n");
  }
  for (size_t index = 0; index < module->type_defs.len; index++) {
    const MirTypeDef *def = &module->type_defs.ptr[index];
    put(out, "type ");
    put_name(module, out, def->name);
    put(out, def->indirect ? " indirect { " : " { ");
    print_fields(module, out, def->fields, def->nfields);
    put(out, " }\n");
  }
  for (size_t index = 0; index < module->alts.len; index++) {
    const MirAltDef *alt = &module->alts.ptr[index];
    put(out, "alt ");
    put_name(module, out, alt->name);
    if (alt->borrowed != 0) {
      ms_strbuild_printf(out, " borrowed %llu", (unsigned long long)alt->borrowed);
    }
    put(out, " { ");
    for (uint32_t c = 0; c < alt->ncases; c++) {
      put_sep(out, c);
      put_name(module, out, alt->cases[c].name);
      if (alt->cases[c].nfields > 0) {
        ms_strbuild_append_byte(out, '(');
        print_fields(module, out, alt->cases[c].fields, alt->cases[c].nfields);
        ms_strbuild_append_byte(out, ')');
      }
    }
    put(out, " }");
    if (std_name(alt->std) != NULL) {
      ms_strbuild_printf(out, " %s", std_name(alt->std));
    }
    ms_strbuild_append_byte(out, '\n');
  }
  for (size_t index = 0; index < module->ifaces.len; index++) {
    const MirIfaceDef *iface = &module->ifaces.ptr[index];
    put(out, "iface ");
    put_name(module, out, iface->name);
    put(out, " { ");
    for (uint32_t m = 0; m < iface->nmethods; m++) {
      const MirMethodSig *sig = &iface->methods[m];
      put_sep(out, m);
      put_name(module, out, sig->name);
      ms_strbuild_append_byte(out, '(');
      for (uint32_t p = 0; p < sig->nparams; p++) {
        put_sep(out, p);
        put(out, mir_owns(sig->owned, p) ? "move " : "");
        mir_print_ty(module, sig->params[p], out);
      }
      put(out, ") -> ");
      mir_print_ty(module, sig->ret, out);
    }
    put(out, " }");
    if (std_name(iface->std) != NULL) {
      ms_strbuild_printf(out, " %s", std_name(iface->std));
    }
    ms_strbuild_append_byte(out, '\n');
  }
  for (size_t index = 0; index < module->externs.len; index++) {
    const MirExtern *external = &module->externs.ptr[index];
    put(out, "extern @");
    put_name(module, out, external->name);
    ms_strbuild_append_byte(out, '(');
    for (uint32_t p = 0; p < external->nparams; p++) {
      put_sep(out, p);
      put(out, external->params[p].mode == MM_MOVE ? "move " : "");
      mir_print_ty(module, external->params[p].ty, out);
    }
    put(out, ") -> ");
    mir_print_ty(module, external->ret, out);
    put(out, external->pure ? " pure" : "");
    put(out, external->noreturn ? " noreturn" : "");
    put(out, external->fresh ? " fresh" : "");
    put(out, external->leaf ? " leaf" : "");
    put(out, external->reads ? " reads" : "");
    const MsSpan role = mir_role_name((MirRole)external->role);
    if (role.len != 0) {
      ms_strbuild_append_byte(out, ' ');
      ms_strbuild_append(out, role);
    }
    ms_strbuild_append_byte(out, '\n');
  }
  for (size_t index = 0; index < module->vtables.len; index++) {
    const MirVtable *vtable = &module->vtables.ptr[index];
    put(out, "vtable @");
    put_name(module, out, vtable->name);
    put(out, ": ");
    put_name(module, out, module->ifaces.ptr[vtable->iface].name);
    put(out, " for ");
    mir_print_ty(module, vtable->data_ty, out);
    put(out, " { ");
    for (uint32_t m = 0; m < vtable->nmethods; m++) {
      put(out, m > 0 ? ", @" : "@");
      put_name(module, out, module->funcs.ptr[vtable->methods[m]].name);
    }
    put(out, " }\n");
  }
  for (size_t index = 0; index < module->desc_glue.len; index++) {
    const MirDescGlue *glue = &module->desc_glue.ptr[index];
    put(out, "desc_glue ");
    mir_print_ty(module, glue->ty, out);
    put(out, " @");
    put_name(module, out, module->funcs.ptr[glue->eq].name);
    put(out, " @");
    put_name(module, out, module->funcs.ptr[glue->hash].name);
    ms_strbuild_append_byte(out, '\n');
  }
  if (module->entry != MIR_NONE) {
    put(out, "entry @");
    put_name(module, out, module->funcs.ptr[module->entry].name);
    ms_strbuild_append_byte(out, '\n');
  }
  for (size_t index = 0; index < module->funcs.len; index++) {
    ms_strbuild_append_byte(out, '\n');
    mir_print_func(module, &module->funcs.ptr[index], out);
  }
}
