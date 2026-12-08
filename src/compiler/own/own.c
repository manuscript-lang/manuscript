/* compiler/own/own.c: ownership entry point, type classification, query APIs, and shared AST/callable helpers. */
#include "compiler/own/own_internal.h"

#include "compiler/check/methods.h"
#include "compiler/check/properties.h"
#include "compiler/natives/native_sigs.h"

#define MS_CLASS_ACTIVE 255

void ms_own_check(MsCheckProgram *program) {
  const bool checked_clean = program->diagnostics.len == 0; /* an unresolved name leaves its uses unknown */
  if (checked_clean) {
    for (size_t at = 0; at < program->ownership.len; at++) {
      ms_check_diag_list_push(&program->diagnostics, program->ownership.ptr[at]);
    }
    program->ownership.len = 0;
  }
  MsClassifier classes = ms_class_new(program);
  MsUsesSeen *seen = NULL;
  ms_own_uses(program, &classes, &seen);
  while (ms_own_taken(program)) { /* a taken parameter moves the caller's argument */
    ms_own_uses(program, &classes, &seen);
  }
  ms_own_escapes(program);
  ms_own_uses(program, &classes, &seen); /* a parameter an escaping closure keeps is taken now: its callers' arguments move */
  ms_own_uses_seen_free(seen);
  ms_own_result_borrows(program, &classes, checked_clean);
  if (checked_clean) {
    ms_own_taken_report(program);
  }
  ms_own_uses_report(program, &classes);
  ms_own_changes(program);
  ms_own_borrows(program, &classes);
  ms_own_look_stores(program);
  if (checked_clean) {
    ms_own_moves(program, &classes);
    if (program->diagnostics.len == 0) {
      ms_own_overlaps(program, &classes);
    }
    if (program->diagnostics.len == 0) {
      ms_own_relays(program, &classes);
    }
  }
  ms_own_closers(program, &classes);
  ms_own_unused(program); /* a clean program only: any other diagnostic leaves unread bindings unreported */
  ms_class_free(&classes);
}

/* ---- value classes ---- */

MsClassifier ms_class_new(MsCheckProgram *program) {
  return (MsClassifier){.program = program};
}

void ms_class_free(MsClassifier *classifier) {
  ms_class_memo_free(&classifier->memo);
}

static MsClass class_in(MsClassifier *classifier, MsTy ty);

static MsClass native_class(const MsTyTable *table, MsTy ty) {
  if (ms_ty_is(table, ty, MS_BUILTIN_Decimal) || ms_ty_is(table, ty, MS_BUILTIN_Ptr) ||
      ms_ty_is(table, ty, MS_BUILTIN_ConstPtr) || ms_ty_is(table, ty, MS_BUILTIN_CFn)) {
    return MS_CLASS_COPY;
  }
  return MS_CLASS_MOVE;
}

static MsClass slot_class(MsClassifier *classifier, const MsDef *def, MsTy ty, MsTy slot) {
  MsTyTable *table = &classifier->program->types;
  const size_t count = def->variables.len < ms_ty_arg_count(table, ty) ? def->variables.len
                                                                       : ms_ty_arg_count(table, ty);
  return class_in(classifier, ms_ty_subst(table, slot, def->variables.ptr, ms_ty_args(table, ty), count));
}

static MsClass alt_class(MsClassifier *classifier, MsTy ty) {
  const MsDef *def = ms_defs_get(&classifier->program->defs, classifier->program->types.rows.ptr[ty].def);
  for (size_t index = 0; index < def->cases.len; index++) {
    const MsTyCase *alternative = &def->cases.ptr[index];
    for (size_t at = 0; at < alternative->fields.len; at++) {
      if (slot_class(classifier, def, ty, alternative->fields.ptr[at].ty) != MS_CLASS_COPY) {
        return MS_CLASS_MOVE;
      }
    }
  }
  return MS_CLASS_COPY;
}

static MsClass compute_class(MsClassifier *classifier, MsTy ty) {
  const MsTyTable *table = &classifier->program->types;
  switch (ms_ty_kind(table, ty)) {
  case MS_TY_PRIMITIVE:
    return ms_ty_is(table, ty, MS_BUILTIN_String) ? MS_CLASS_MOVE : MS_CLASS_COPY;
  case MS_TY_INVALID:
    return MS_CLASS_COPY;
  case MS_TY_VARIABLE:
  case MS_TY_CONTRACT:
  case MS_TY_FUNCTION:
  case MS_TY_TYPE:
    return MS_CLASS_MOVE;
  case MS_TY_NATIVE:
    return native_class(table, ty);
  case MS_TY_ALTERNATIVE:
    return alt_class(classifier, ty);
  }
  return MS_CLASS_MOVE;
}

static uint8_t *memo_slot(MsClassifier *classifier, MsTy ty) {
  const size_t rows = classifier->program->types.rows.len;
  const size_t known = classifier->memo.len;
  if (known < rows) {
    uint8_t *added = ms_class_memo_extend(&classifier->memo, rows - known);
    for (size_t index = 0; index < rows - known; index++) {
      added[index] = 0;
    }
  }
  return &classifier->memo.ptr[ty];
}

static MsClass class_in(MsClassifier *classifier, MsTy ty) {
  uint8_t *slot = memo_slot(classifier, ty);
  if (*slot == MS_CLASS_ACTIVE) {
    classifier->cuts++;
    return MS_CLASS_MOVE;
  }
  if (*slot != 0) {
    return (MsClass)(*slot - 1);
  }
  const uint32_t cuts_before = classifier->cuts;
  *slot = MS_CLASS_ACTIVE;
  classifier->depth++;
  const MsClass class = compute_class(classifier, ty);
  classifier->depth--;
  slot = memo_slot(classifier, ty);
  *slot = classifier->depth == 0 || classifier->cuts == cuts_before ? (uint8_t)(class + 1) : 0;
  return class;
}

MsClass ms_class_of(MsClassifier *classifier, MsTy ty) {
  return class_in(classifier, ty);
}

bool ms_class_owns_memory(const MsFacts *facts, MsClassifier *classifier, const MsExpr *expr) {
  const MsTy ty = ms_facts_type(facts, expr->id);
  return ty != MS_TY_NONE && ms_class_of(classifier, ty) != MS_CLASS_COPY;
}

static bool holds_memory_depth(MsClassifier *classifier, MsTy ty, uint32_t depth) {
  MsCheckProgram *program = classifier->program;
  if (ty == MS_TY_NONE || ms_class_of(classifier, ty) == MS_CLASS_COPY) {
    return false;
  }
  const MsTyKind kind = ms_ty_kind(&program->types, ty);
  const MsDef *def = kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE ? ms_check_def_of(program, ty) : NULL;
  if (def == NULL || depth > 8 || (kind == MS_TY_TYPE && ms_ty_builtin(&program->types, ty) != MS_BUILTIN_NONE)) {
    return true;
  }
  for (size_t i = 0; i < def->fields.len; i++) {
    if (holds_memory_depth(classifier, ms_check_part_type(program, ty, def, def->fields.ptr[i].ty), depth + 1)) {
      return true;
    }
  }
  for (size_t i = 0; i < def->cases.len; i++) {
    for (size_t at = 0; at < def->cases.ptr[i].fields.len; at++) {
      if (holds_memory_depth(classifier, ms_check_part_type(program, ty, def, def->cases.ptr[i].fields.ptr[at].ty), depth + 1)) {
        return true;
      }
    }
  }
  return false;
}

bool ms_class_holds_memory(MsClassifier *classifier, MsTy ty) {
  return holds_memory_depth(classifier, ty, 0);
}

/* ---- look fields & entry reads ---- */

static const MsDecl *constructed_decl(const MsCheckProgram *program, const MsCall *call) {
  if (call->callee.kind != MS_REF_TYPE || call->callee.decl.module >= program->modules.len) return NULL;
  const MsTyRow *row = ms_ty_row(&program->types, ms_ty_result(&program->types, call->callee_ty));
  if (row->kind != MS_TY_TYPE || row->def == 0) return NULL;
  const MsSymbol *symbol = &program->symbols.ptr[ms_defs_get(&program->defs, row->def)->symbol];
  const MsDecl *decl = symbol->decl;
  return decl != NULL && decl->kind == MS_D_TYPE && symbol->module == call->callee.decl.module &&
                 decl->id == call->callee.decl.node ? decl : NULL;
}

bool ms_own_look_field(const MsCheckProgram *program, const MsCall *call, uint32_t index) {
  const MsDecl *decl = constructed_decl(program, call);
  return decl != NULL && index < decl->u.type.fields.len && decl->u.type.fields.ptr[index]->ty != NULL &&
         decl->u.type.fields.ptr[index]->ty->is_ref;
}

bool ms_own_look_record(const MsCheckProgram *program, MsTy ty) {
  return ms_check_look_record(program, ty);
}

bool ms_own_look_carrier(const MsCheckProgram *program, const MsCall *call, uint32_t index) {
  if (call->callee.kind != MS_REF_TYPE) return false;
  const MsTyRow *row = ms_ty_row(&program->types, ms_ty_result(&program->types, call->callee_ty));
  if (row->kind != MS_TY_TYPE || row->def == 0) return false;
  const MsDef *def = ms_defs_get(&program->defs, row->def);
  return index < def->fields.len && ms_check_look_record(program, def->fields.ptr[index].ty);
}

bool ms_own_look_member(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *member) {
  const MsTy record = ms_facts_type(facts, member->u.member.left->id);
  const MsTyRow *row = record == MS_TY_NONE ? NULL : ms_ty_row(&program->types, record);
  if (row == NULL || row->kind != MS_TY_TYPE || row->def == 0) return false;
  const MsDef *def = ms_defs_get(&program->defs, row->def);
  const MsDecl *decl = program->symbols.ptr[def->symbol].decl;
  for (uint32_t i = 0; decl != NULL && decl->kind == MS_D_TYPE && i < decl->u.type.fields.len && i < def->fields.len; i++) {
    if (def->fields.ptr[i].name == member->u.member.name) {
      return decl->u.type.fields.ptr[i]->ty != NULL && decl->u.type.fields.ptr[i]->ty->is_ref;
    }
  }
  return false;
}

MsTy ms_own_read_type(const MsFacts *facts, const MsExpr *expr) {
  const MsConversion *conv = ms_facts_conversion(facts, expr->id);
  return (conv != NULL && conv->kind == MS_CONV_NARROW) ? conv->to : ms_facts_type(facts, expr->id);
}

bool ms_own_call_never(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr) {
  if (expr == NULL || expr->kind != MS_E_CALL) return false;
  const MsCall *call = ms_facts_call(facts, expr->id);
  const MsTyTable *types = &program->types;
  MsTy ty = ms_facts_type(facts, expr->id);
  if (call != NULL && call->callee_ty != MS_TY_NONE && ms_ty_kind(types, call->callee_ty) == MS_TY_FUNCTION) {
    ty = ms_ty_result(types, call->callee_ty);
  }
  return ty != MS_TY_NONE && ms_ty_is(types, ty, MS_BUILTIN_Never);
}

bool ms_own_entry_read_parts(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *place, MsExpr **container,
                             MsExpr **key) {
  if (place == NULL) return false;
  if (ms_expr_index(place, container, key)) return true;
  const MsExpr *read = place;
  if (read->kind == MS_E_BINARY && read->op == MS_B_OR && ms_own_call_never(program, facts, read->u.bin.right)) {
    read = read->u.bin.left;
    if (read->kind != MS_E_CALL || ms_own_native_get(program, facts, read) != MS_NATIVE_GET_MAP) return false;
    *container = read->u.call.callee->u.member.left;
    *key = read->u.call.args.ptr[0].value;
    return true;
  }
  if (read->kind == MS_E_CALL && read->u.call.args.len == 0 && read->u.call.callee->kind == MS_E_MEMBER &&
      read->u.call.callee->u.member.left->kind == MS_E_CALL &&
      ms_own_native_get(program, facts, read) == MS_NATIVE_GET_PAYLOAD) {
    read = read->u.call.callee->u.member.left;
  }
  const MsNativeGet get = read->kind == MS_E_CALL ? ms_own_native_get(program, facts, read) : MS_NATIVE_GET_NONE;
  if (get != MS_NATIVE_GET_MAP && !(get == MS_NATIVE_GET_LIST && read == place)) return false;
  *container = read->u.call.callee->u.member.left;
  *key = read->u.call.args.ptr[0].value;
  return true;
}

bool ms_own_probe_parts(const MsCheckProgram *program, const MsFacts *facts, const MsStmt *stmt, MsExpr **container,
                        MsExpr **key) {
  if (stmt == NULL || stmt->u.branch.binding == NULL || stmt->u.branch.cond == NULL) return false;
  const MsExpr *cond = stmt->u.branch.cond;
  if (cond->kind == MS_E_PROBE) return ms_expr_index(cond->u.bin.left, container, key);
  const MsExpr *callee = cond->kind == MS_E_CALL ? cond->u.call.callee : NULL;
  const MsCall *call = callee != NULL ? ms_facts_call(facts, cond->id) : NULL;
  if (!stmt->u.branch.is_mutable || call == NULL || call->callee.kind != MS_REF_NATIVE || callee->kind != MS_E_MEMBER ||
      cond->u.call.args.len != 1) {
    return false;
  }
  const MsTyTable *types = &program->types;
  const MsTy held = ms_own_read_type(facts, callee->u.member.left);
  const MsTy result = ms_facts_type(facts, cond->id);
  const MsTy key_ty = ms_facts_type(facts, cond->u.call.args.ptr[0].value->id);
  if (held == MS_TY_NONE || result == MS_TY_NONE || key_ty == MS_TY_NONE || !ms_ty_is(types, result, MS_BUILTIN_Nullable) ||
      ms_ty_arg_count(types, result) != 1) {
    return false;
  }
  const MsTy entry = ms_ty_args(types, result)[0];
  const bool map = ms_ty_is(types, held, MS_BUILTIN_Map) && ms_ty_arg_count(types, held) == 2 &&
                   ms_ty_args(types, held)[0] == key_ty && ms_ty_args(types, held)[1] == entry;
  const bool list = ms_ty_is(types, held, MS_BUILTIN_List) && ms_ty_arg_count(types, held) == 1 &&
                    ms_ty_args(types, held)[0] == entry && ms_ty_is(types, key_ty, MS_BUILTIN_Int);
  if (!map && !list) return false;
  *container = callee->u.member.left;
  *key = cond->u.call.args.ptr[0].value;
  return true;
}

uint64_t ms_own_result_borrow_mask(const MsCheckProgram *program, uint32_t module, MsNode node) {
  if (module >= program->modules.len) return 0;
  const MsFacts *facts = &program->modules.ptr[module].facts;
  return facts->result_borrows != NULL && node < facts->node_count ? facts->result_borrows[node] : 0;
}

static bool flat_argument(const MsCheckProgram *program, MsTy ty) {
  const MsTyTable *types = &program->types;
  return ty != MS_TY_NONE && (ms_ty_is(types, ty, MS_BUILTIN_String) || ms_ty_is(types, ty, MS_BUILTIN_Bytes) ||
                              ms_ty_is(types, ty, MS_BUILTIN_Int) || ms_ty_is(types, ty, MS_BUILTIN_Bool) ||
                              ms_ty_is(types, ty, MS_BUILTIN_Float));
}

static bool has_ref(const MsTypeRef *t);

static bool external_function_is_fresh(const MsCheckProgram *program, const MsCall *call, const MsFunc *func) {
  const MsNativeSig *sig = ms_native_sig_find(ms_names_span(program->names, func->name));
  if (sig == NULL) return ms_own_result_borrow_mask(program, call->callee.decl.module, call->callee.decl.node) == 0;
  const MsTyTable *types = &program->types;
  MsTy result = ms_ty_result(types, call->callee_ty);
  if (result != MS_TY_NONE && ms_ty_is(types, result, MS_BUILTIN_Result) && ms_ty_arg_count(types, result) == 2) {
    result = ms_ty_args(types, result)[0];
  }
  const bool views = sig->borrows || has_ref(func->result); /* the declaration says `&` */
  if (!views && result != MS_TY_NONE &&
      (ms_ty_is(types, result, MS_BUILTIN_Void) || ms_ty_is(types, result, MS_BUILTIN_Int) ||
       ms_ty_is(types, result, MS_BUILTIN_Bool) || ms_ty_is(types, result, MS_BUILTIN_Float))) {
    return true;
  }
  for (uint32_t i = 0; i < call->arg_count; i++) {
    const MsCallArg *arg = &call->args[i];
    const bool known = arg->node.node != 0 && arg->node.module < program->modules.len;
    if (!known || !flat_argument(program, ms_facts_type(&program->modules.ptr[arg->node.module].facts, arg->node.node))) {
      return false;
    }
  }
  return !views;
}

static bool native_result_is_fresh(const MsCheckProgram *program, const MsCall *call) {
  const MsFunc *func = ms_own_find_func(program, &call->callee);
  const MsMethodEntry *method = ms_check_method_at(program, call->callee.decl.module, call->callee.decl.node);
  if (method == NULL && func != NULL && func->external) return external_function_is_fresh(program, call, func);
  const bool receiver_known = method != NULL || (func != NULL && call->arg_count > 0 && call->args[0].node.node != 0 &&
                                                 call->args[0].node.module < program->modules.len);
  return receiver_known && !ms_ty_result_ref(&program->types, call->callee_ty) && !ms_own_result_is_view(program, call);
}

static const MsMethod *find_iface_method(const MsCheckProgram *program, const MsRef *ref) {
  if (ref->decl.module >= program->modules.len) {
    return NULL;
  }
  const MsModule *tree = program->modules.ptr[ref->decl.module].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    const MsDecl *decl = tree->decls[i];
    if (decl->kind != MS_D_INTERFACE) {
      continue;
    }
    if (ref->kind == MS_REF_OPERATION && decl->id == ref->decl.node && ref->index < decl->u.iface.methods.len) {
      return decl->u.iface.methods.ptr[ref->index];
    }
    for (uint32_t at = 0; at < decl->u.iface.methods.len; at++) {
      if (decl->u.iface.methods.ptr[at]->id == ref->decl.node) {
        return decl->u.iface.methods.ptr[at];
      }
    }
  }
  return NULL;
}

static const MsMethod *find_method(const MsCheckProgram *program, const MsRef *ref) {
  const MsMethodEntry *entry = ms_check_method_at(program, ref->decl.module, ref->decl.node);
  return entry != NULL ? entry->source : find_iface_method(program, ref);
}

static bool has_ref(const MsTypeRef *t) {
  if (t == NULL) {
    return false;
  }
  if (t->is_ref) {
    return true;
  }
  for (uint32_t index = 0; t->kind == MS_TYPE_NAMED && index < t->args.len; index++) {
    if (has_ref(t->args.ptr[index])) {
      return true;
    }
  }
  return false;
}

static bool ref_written(const MsTypeRef *t) {
  return t != NULL && (t->is_ref || (t->args.len >= 1 && ref_written(t->args.ptr[0])));
}

static bool declared_borrow(const MsCheckProgram *program, const MsCall *call, const MsFunc *declared, uint32_t position,
                            bool *answer) {
  const MsMethod *method = find_method(program, &call->callee);
  const bool receiver = method != NULL;
  const MsMethodEntry *entry = method != NULL ? ms_check_method_at(program, call->callee.decl.module, call->callee.decl.node) : NULL;
  const bool receiver_holds = method != NULL && (method->holding || (entry != NULL && ref_written(declared->result) &&
                                                                     ms_own_look_record(program, entry->receiver)));
  bool any = receiver_holds;
  bool holds = receiver_holds && position == 0;
  for (uint32_t index = 0; index < declared->params.len; index++) {
    if (declared->params.ptr[index]->holding) {
      any = true;
      holds = holds || position == index + (receiver ? 1u : 0u);
    }
  }
  if (has_ref(declared->result)) {
    any = true;
  }
  *answer = holds;
  return any;
}

bool ms_own_result_is_view(const MsCheckProgram *program, const MsCall *call) {
  const MsMethod *method = find_method(program, &call->callee);
  return method != NULL && has_ref(method->func.result);
}

bool ms_own_call_borrows(const MsCheckProgram *program, const MsCall *call, uint32_t position) {
  const MsRefKind kind = call->callee.kind;
  if (kind == MS_REF_OPERATION) {
    const MsMethod *operation = find_method(program, &call->callee);
    bool written = false;
    return operation != NULL && declared_borrow(program, call, &operation->func, position, &written) && written;
  }
  if (kind != MS_REF_FUNCTION && kind != MS_REF_METHOD && kind != MS_REF_NATIVE) {
    if (kind == MS_REF_CASE || (kind == MS_REF_TYPE && (ms_own_look_field(program, call, position) || ms_own_look_carrier(program, call, position)))) {
      return true;
    }
    const MsTyTable *types = &program->types;
    return call->callee_ty != MS_TY_NONE && ms_ty_kind(types, call->callee_ty) == MS_TY_FUNCTION &&
           ms_ty_result_ref(types, call->callee_ty) && position < ms_ty_param_count(types, call->callee_ty) &&
           (ms_ty_params(types, call->callee_ty)[position].flags & MS_PARAM_HOLD) != 0;
  }
  const MsFunc *declared = ms_own_find_func(program, &call->callee);
  if (declared == NULL) {
    return !native_result_is_fresh(program, call);
  }
  bool written = false;
  if (declared_borrow(program, call, declared, position, &written)) {
    return written;
  }
  if (declared->external) {
    const MsNativeSig *sig = ms_native_sig_find(ms_names_span(program->names, declared->name));
    return (sig != NULL && sig->borrows) || has_ref(declared->result);
  }
  if (kind == MS_REF_NATIVE || declared->bodiless) {
    return !native_result_is_fresh(program, call);
  }
  return position < 63 && (ms_own_result_borrow_mask(program, call->callee.decl.module, call->callee.decl.node) >> position & UINT64_C(1)) != 0;
}

bool ms_own_result_is_borrowed(const MsCheckProgram *program, uint32_t module, MsNode node) {
  return (ms_own_result_borrow_mask(program, module, node) & MS_RESULT_BORROWED) != 0;
}

const MsFunc *ms_own_find_func(const MsCheckProgram *program, const MsRef *ref) {
  const MsMethodEntry *entry = ms_check_method_at(program, ref->decl.module, ref->decl.node);
  if (entry != NULL) {
    return &entry->source->func;
  }
  if (program->decl_symbols != NULL && ref->decl.module < program->decl_modules_len) {
    const uint32_t base = program->decl_base[ref->decl.module];
    if (ref->decl.node < program->decl_base[ref->decl.module + 1] - base) {
      const MsSymbolId sid = program->decl_symbols[base + ref->decl.node];
      if (sid != 0 && sid < program->symbols.len) {
        const MsSymbol *sym = &program->symbols.ptr[sid];
        if (sym->module == ref->decl.module && sym->decl != NULL && sym->decl->kind == MS_D_FN &&
            sym->decl->id == ref->decl.node) {
          return &sym->decl->u.fn;
        }
      }
    }
  }
  if (ref->decl.module >= program->modules.len) {
    return NULL;
  }
  const MsMethod *iface = find_iface_method(program, ref);
  if (iface != NULL) {
    return &iface->func;
  }
  const MsModule *tree = program->modules.ptr[ref->decl.module].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (tree->decls[i]->kind == MS_D_FN && tree->decls[i]->id == ref->decl.node) {
      return &tree->decls[i]->u.fn;
    }
  }
  return NULL;
}

MsNativeGet ms_own_native_get(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  const MsExpr *callee = call->kind == MS_E_CALL ? call->u.call.callee : NULL;
  const MsCall *fact = callee != NULL ? ms_facts_call(facts, call->id) : NULL;
  if (fact == NULL || callee->kind != MS_E_MEMBER || !ms_span_is_text(ms_names_span(program->names, callee->u.member.name), "get")) {
    return MS_NATIVE_GET_NONE;
  }
  const MsTyTable *types = &program->types;
  const MsTy held = ms_own_read_type(facts, callee->u.member.left);
  if (held == MS_TY_NONE) {
    return MS_NATIVE_GET_NONE;
  }
  if (call->u.call.args.len == 1) {
    return ms_ty_is(types, held, MS_BUILTIN_Map) ? MS_NATIVE_GET_MAP
           : ms_ty_is(types, held, MS_BUILTIN_List) ? MS_NATIVE_GET_LIST
                                                    : MS_NATIVE_GET_NONE;
  }
  return call->u.call.args.len == 0 && (ms_ty_is(types, held, MS_BUILTIN_Nullable) || ms_ty_is(types, held, MS_BUILTIN_Result))
             ? MS_NATIVE_GET_PAYLOAD
             : MS_NATIVE_GET_NONE;
}

bool ms_own_declared_ref_result(const MsCheckProgram *program, const MsRef *callee) {
  const MsFunc *declared = ms_own_find_func(program, callee);
  return declared != NULL && declared->result != NULL && declared->result->is_ref;
}

bool ms_own_declared_view_result(const MsCheckProgram *program, const MsRef *callee) {
  const MsFunc *declared = ms_own_find_func(program, callee);
  return declared != NULL && has_ref(declared->result);
}

bool ms_own_written_ok_is_ref(const MsCheckProgram *program, const MsTypeRef *result) {
  if (result == NULL || result->kind != MS_TYPE_NAMED || result->args.len < 1) {
    return false;
  }
  const MsTypeRef *ok = result->args.ptr[0];
  while (ok->kind == MS_TYPE_NAMED && !ok->is_ref && ok->args.len == 1 &&
         ms_span_is_text(ms_names_span(program->names, ok->name), "Nullable")) {
    ok = ok->args.ptr[0];
  }
  return ok->is_ref;
}

/* ---- bindings, AST, diagnostic & callable helpers ---- */

bool ms_bind_of(const MsFacts *facts, MsNode node, uint32_t *binding) {
  const MsRef *ref = ms_facts_ref(facts, node);
  if (ref == NULL || (ref->kind != MS_REF_LOCAL && ref->kind != MS_REF_PARAM)) {
    return false;
  }
  *binding = ref->decl.node;
  return true;
}

typedef struct CaptureScan {
  const MsFacts *facts;
  MsBindIdList seen;
  MsBindIdList used;
} CaptureScan;

static void note_pattern_id(void *context, const MsPattern *pattern) {
  CaptureScan *scan = context;
  ms_bind_id_list_push(&scan->seen, pattern->id);
}

static void scan_capture_stmt(void *context, const MsStmt *stmt) {
  CaptureScan *scan = context;
  ms_bind_id_list_push(&scan->seen, stmt->id);
  if (stmt->kind == MS_S_BIND) {
    ms_walk_pattern(stmt->u.bind.pattern, note_pattern_id, scan);
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    ms_walk_pattern(stmt->u.branch.binding, note_pattern_id, scan);
  }
}

static void scan_capture_expr(void *context, const MsExpr *expr) {
  CaptureScan *scan = context;
  ms_bind_id_list_push(&scan->seen, expr->id);
  if (expr->kind == MS_E_LAMBDA) {
    for (uint32_t i = 0; i < expr->u.lambda.params.len; i++) {
      ms_bind_id_list_push(&scan->seen, expr->u.lambda.params.ptr[i]->id);
    }
  } else if (expr->kind == MS_E_MATCH) {
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      for (uint32_t at = 0; at < expr->u.match.arms.ptr[i]->bindings.len; at++) {
        ms_bind_id_list_push(&scan->seen, expr->u.match.arms.ptr[i]->bindings.ptr[at].id);
      }
    }
  } else if (expr->kind == MS_E_NAME) {
    uint32_t binding = 0;
    if (ms_bind_of(scan->facts, expr->id, &binding)) {
      ms_bind_id_list_push(&scan->used, binding);
    }
  }
}

MsBindIdList ms_bind_captures(const MsFacts *facts, const MsExpr *lambda) {
  CaptureScan scan = {.facts = facts};
  const MsVisitor visitor = {.ctx = &scan, .stmt = scan_capture_stmt, .expr = scan_capture_expr};
  ms_walk_expr(&visitor, lambda);
  MsBindIdList captures = {0};
  for (size_t i = 0; i < scan.used.len; i++) {
    const uint32_t binding = scan.used.ptr[i];
    if (!ms_bind_id_list_contains(&scan.seen, binding) && !ms_bind_id_list_contains(&captures, binding)) {
      ms_bind_id_list_push(&captures, binding);
    }
  }
  ms_bind_id_list_free(&scan.used);
  ms_bind_id_list_free(&scan.seen);
  return captures;
}

bool ms_bind_is_constructor(const MsFacts *facts, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind == MS_E_APPLY && callee->u.apply.types.len != 0) {
    callee = callee->u.apply.left;
  }
  const MsRef *ref = ms_facts_ref(facts, callee->id);
  return ref != NULL && (ref->kind == MS_REF_TYPE || ref->kind == MS_REF_CASE);
}

const MsExpr *ms_own_unwrap_callable(const MsExpr *expr) {
  return expr != NULL && expr->kind == MS_E_APPLY ? expr->u.apply.left : expr;
}

bool ms_own_is_method_value(const MsFacts *facts, const MsExpr *expr) {
  const MsExpr *inner = ms_own_unwrap_callable(expr);
  if (inner == NULL || inner->kind != MS_E_MEMBER) {
    return false;
  }
  const MsRef *ref = ms_facts_ref(facts, inner->id);
  return ref != NULL && (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE || ref->kind == MS_REF_OPERATION);
}

bool ms_own_method_mutates(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr, bool include_consuming) {
  const MsExpr *inner = ms_own_unwrap_callable(expr);
  if (inner == NULL || inner->kind != MS_E_MEMBER) {
    return false;
  }
  const MsRef *ref = ms_facts_ref(facts, inner->id);
  if (ref == NULL) {
    return false;
  }
  if (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE) {
    const MsMethodEntry *entry = ms_check_method_at(program, ref->decl.module, ref->decl.node);
    if (entry != NULL) {
      return entry->source->mutating || (include_consuming && entry->source->consuming);
    }
    const MsTy receiver = ms_facts_type(facts, inner->u.member.left->id);
    const char *type_name = receiver == MS_TY_NONE ? NULL : ms_builtin_name(ms_ty_builtin(&program->types, receiver));
    const MsNativeSig *sig =
        type_name == NULL ? NULL
                          : ms_native_sig_find_method(ms_span_of_text(type_name),
                                                      ms_names_span(program->names, inner->u.member.name));
    return sig != NULL &&
           (sig->keeps || (sig->count > 0 && (sig->kinds[0] == NS_VEC_MUT || sig->kinds[0] == NS_STR_MUT ||
                                             sig->kinds[0] == NS_MAP_MUT || sig->kinds[0] == NS_ADDR_MUT)));
  }
  if (ref->kind == MS_REF_OPERATION) {
    const MsMethod *op = find_iface_method(program, ref);
    return op != NULL && (op->mutating || (include_consuming && op->consuming));
  }
  return false;
}

bool ms_own_fresh_value(const MsFacts *facts, const MsExpr *value) {
  while (value->kind == MS_E_UNARY && value->op == MS_U_TRY) {
    value = value->u.bin.left;
  }
  if (value->kind == MS_E_MATCH) {
    bool yields = false;
    for (uint32_t arm = 0; arm < value->u.match.arms.len; arm++) {
      const MsExpr *arm_value = value->u.match.arms.ptr[arm]->value;
      if (arm_value == NULL) {
        continue;
      }
      if (!ms_own_fresh_value(facts, arm_value)) {
        return false;
      }
      yields = true;
    }
    return yields;
  }
  if (value->kind == MS_E_NAME) {
    const MsRef *ref = ms_facts_ref(facts, value->id);
    return ref == NULL || ref->kind == MS_REF_NONE || ref->kind == MS_REF_CASE;
  }
  return value->kind == MS_E_CALL || value->kind == MS_E_LIST || value->kind == MS_E_MAP || value->kind == MS_E_TEXT;
}

void ms_own_expr_text(MsStrBuild *out, const MsNames *names, const MsExpr *expr) {
  MsExpr *left = NULL, *index = NULL;
  if (expr->kind == MS_E_NAME) {
    ms_strbuild_append(out, ms_names_span(names, expr->u.sym));
  } else if (expr->kind == MS_E_MEMBER) {
    ms_own_expr_text(out, names, expr->u.member.left);
    ms_strbuild_append_text(out, ".");
    ms_strbuild_append(out, ms_names_span(names, expr->u.member.name));
  } else if (expr->kind == MS_E_CALL) {
    ms_own_expr_text(out, names, expr->u.call.callee);
    ms_strbuild_append_text(out, "(..)");
  } else if (ms_expr_index(expr, &left, &index)) {
    ms_own_expr_text(out, names, left);
    ms_strbuild_append_text(out, "[..]");
  } else {
    ms_strbuild_append_text(out, "this value");
  }
}

static bool own_fmt_ext(MsStrBuild *out, const MsCheckProgram *program, char verb, va_list *ap) {
  if (verb != 'E') {
    return false;
  }
  ms_own_expr_text(out, program->names, va_arg(*ap, const MsExpr *));
  return true;
}

void ms_own_appendf(const MsCheckProgram *program, MsStrBuild *out, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(program, out, own_fmt_ext, fmt, &ap);
  va_end(ap);
}

void ms_own_reportf(MsCheckProgram *program, uint32_t module, MsPos pos, const char *fmt, ...) {
  MsStrBuild text = ms_strbuild_new();
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(program, &text, own_fmt_ext, fmt, &ap);
  va_end(ap);
  ms_check_report(program, module, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

const MsExpr *ms_own_member_root(const MsExpr *expr) {
  while (expr != NULL && expr->kind == MS_E_MEMBER) {
    expr = expr->u.member.left;
  }
  return expr;
}

const MsExpr *ms_own_place_root(const MsExpr *expr, bool *indexed) {
  MsExpr *left = NULL, *index = NULL;
  while (expr != NULL) {
    if (expr->kind == MS_E_MEMBER) {
      expr = expr->u.member.left;
    } else if (ms_expr_index(expr, &left, &index)) {
      if (indexed != NULL) {
        *indexed = true;
      }
      expr = left;
    } else {
      break;
    }
  }
  return expr;
}

/* The pointer `place` lies behind in C memory (`p.f`, `p.inner.buf[i]`): its type, `Ptr[T]` or `ConstPtr[T]`, or
 * MS_TY_NONE when `place` is not in C memory. Changing such a place changes no binding: the pointer stays as it is. */
MsTy ms_own_place_pointer(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *place) {
  MsExpr *left = NULL, *index = NULL;
  while (place != NULL) {
    if (place->kind == MS_E_MEMBER) {
      const MsTy ty = ms_facts_read_type(facts, place->u.member.left->id);
      if (ms_ty_is(&program->types, ty, MS_BUILTIN_Ptr) || ms_ty_is(&program->types, ty, MS_BUILTIN_ConstPtr)) {
        return ty;
      }
      place = place->u.member.left;
    } else if (ms_expr_index(place, &left, &index)) {
      place = left;
    } else {
      return MS_TY_NONE;
    }
  }
  return MS_TY_NONE;
}

const MsExpr *ms_own_call_arg_expr(const MsExpr *call, const MsCallArg *arg, bool *is_receiver) {
  if (is_receiver != NULL) {
    *is_receiver = false;
  }
  if (arg->source != MS_ARG_WRITTEN) {
    return NULL;
  }
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind == MS_E_MEMBER && arg->node.node == callee->u.member.left->id) {
    if (is_receiver != NULL) {
      *is_receiver = true;
    }
    return callee->u.member.left;
  }
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    if (call->u.call.args.ptr[at].value->id == arg->node.node) {
      return call->u.call.args.ptr[at].value;
    }
  }
  return NULL;
}

const MsCallArg *ms_own_call_arg_for(const MsCall *fact, const MsExpr *value, uint32_t *index) {
  for (uint32_t at = 0; at < fact->arg_count; at++) {
    if (fact->args[at].source == MS_ARG_WRITTEN && fact->args[at].node.node == value->id) {
      if (index != NULL) {
        *index = at;
      }
      return &fact->args[at];
    }
  }
  return NULL;
}

uint64_t ms_own_moving_mask(const MsFacts *facts, MsParams params, bool consuming) {
  uint64_t moving = consuming ? UINT64_C(1) : 0;
  for (uint32_t at = 0; at < params.len; at++) {
    const MsRef *ref = ms_facts_ref(facts, params.ptr[at]->id);
    if (params.ptr[at]->moving && ref != NULL && ref->kind == MS_REF_PARAM && ref->local < 64) {
      moving |= UINT64_C(1) << ref->local;
    }
  }
  return moving;
}

bool ms_own_decl_callables(const MsDecl *decl, unsigned flags, MsOwnCallableFn fn, void *ctx) {
  const bool deferred = (flags & MS_OWN_CALL_DEFERRED) != 0;
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN:
    if (deferred || !decl->u.fn.deferred) {
      const MsOwnCallable c = {.decl = decl, .func = &decl->u.fn, .node = decl->id,
                               .params = decl->u.fn.params, .body = decl->u.fn.body};
      fn(ctx, &c);
    }
    return true;
  case MS_D_IMPL:
    for (uint32_t at = 0; at < decl->u.impl.methods.len; at++) {
      const MsMethod *method = decl->u.impl.methods.ptr[at];
      if (deferred || !method->func.deferred) {
        const MsOwnCallable c = {.decl = decl, .func = &method->func, .method = method, .node = method->id,
                                 .params = method->func.params, .body = method->func.body,
                                 .consuming = method->consuming};
        fn(ctx, &c);
      }
    }
    return true;
  case MS_D_TEST:
    if ((flags & MS_OWN_CALL_TESTS) != 0) {
      const MsOwnCallable c = {.decl = decl, .node = decl->id, .body = decl->u.test.body};
      fn(ctx, &c);
      return true;
    }
    return false;
  case MS_D_CONST:
  case MS_D_TYPE:
  case MS_D_ENUM:
  case MS_D_ALIAS:
  case MS_D_INTERFACE:
    return false;
  }
  return false;
}

void ms_own_module_callables(const MsModule *tree, unsigned flags, MsOwnCallableFn fn, void *ctx) {
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    (void)ms_own_decl_callables(tree->decls[i], flags, fn, ctx);
  }
}

static bool own_literal_index(const MsNames *names, const MsExpr *index, uint64_t *value) {
  if (index->kind != MS_E_NUMBER) {
    return false;
  }
  const MsSpan text = ms_names_span(names, index->u.sym);
  unsigned base = 10;
  size_t at = 0;
  if (text.len > 2 && text.ptr[0] == '0' && (text.ptr[1] == 'x' || text.ptr[1] == 'b')) {
    base = text.ptr[1] == 'x' ? 16 : 2;
    at = 2;
  }
  uint64_t number = 0;
  for (; at < text.len; at++) {
    const char c = (char)text.ptr[at];
    const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (c == '_') {
      continue;
    }
    if (d < 0 || (unsigned)d >= base || number > (UINT64_MAX - (uint64_t)d) / base) {
      return false;
    }
    number = number * base + (uint64_t)d;
  }
  *value = number;
  return true;
}

bool ms_own_place_of(const MsFacts *facts, const MsNames *names, const MsExpr *expr, bool track_indices, MsOwnPlace *out) {
  *out = (MsOwnPlace){0};
  while (expr != NULL) {
    MsExpr *left = NULL, *index = NULL;
    if (expr->kind == MS_E_MEMBER) {
      if (out->count < MS_COUNT_OF(out->steps)) out->steps[out->count++] = (MsOwnStep){.kind = MS_STEP_FIELD, .name = expr->u.member.name};
      else out->overflow = true;
      expr = expr->u.member.left;
    } else if (ms_expr_index(expr, &left, &index)) {
      if (track_indices) {
        uint64_t val = 0;
        const MsOwnStep s = own_literal_index(names, index, &val) ? (MsOwnStep){.kind = MS_STEP_INDEX, .index = val}
                                                                  : (MsOwnStep){.kind = MS_STEP_ELEMENT};
        if (out->count < MS_COUNT_OF(out->steps)) out->steps[out->count++] = s;
        else out->overflow = true;
      }
      expr = left;
    } else {
      break;
    }
  }
  for (uint8_t i = 0; i < out->count / 2; i++) {
    const MsOwnStep tmp = out->steps[i];
    out->steps[i] = out->steps[out->count - 1 - i];
    out->steps[out->count - 1 - i] = tmp;
  }
  out->root_expr = expr;
  return expr != NULL && expr->kind == MS_E_NAME && ms_bind_of(facts, expr->id, &out->root);
}

bool ms_own_places_overlap(const MsOwnPlace *a, const MsOwnPlace *b) {
  if (a->root != b->root) return false;
  if (a->overflow || b->overflow) return true;
  const uint8_t shared = a->count < b->count ? a->count : b->count;
  for (uint8_t i = 0; i < shared; i++) {
    const MsOwnStep *sa = &a->steps[i], *sb = &b->steps[i];
    if (sa->kind == MS_STEP_INDEX && sb->kind == MS_STEP_INDEX) { if (sa->index != sb->index) return false; }
    else if (sa->kind == MS_STEP_FIELD && sb->kind == MS_STEP_FIELD) { if (sa->name != sb->name) return false; }
    else if (sa->kind == MS_STEP_FIELD || sb->kind == MS_STEP_FIELD) return false;
  }
  return true;
}

MsSpan ms_own_place_text(MsSpan source, const MsExpr *expr) {
  const MsPos start = ms_expr_start(expr);
  return (MsSpan){source.ptr + start.offset, expr->end.offset - start.offset};
}

bool ms_own_is_optional_or(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *value) {
  return value->kind == MS_E_BINARY && value->op == MS_B_OR &&
         ms_ty_is(&program->types, ms_facts_type(facts, value->u.bin.left->id), MS_BUILTIN_Nullable) &&
         !ms_ty_is(&program->types, ms_facts_type(facts, value->u.bin.right->id), MS_BUILTIN_Never);
}

bool ms_own_takes_payload(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  const MsExpr *callee = call != NULL && call->kind == MS_E_CALL ? call->u.call.callee : NULL;
  if (callee == NULL || callee->kind != MS_E_MEMBER) return false;
  const MsTy held = ms_facts_type(facts, callee->u.member.left->id);
  return held != MS_TY_NONE && ms_ty_arg_count(&program->types, held) != 0 &&
         (ms_ty_is(&program->types, held, MS_BUILTIN_Nullable) || ms_ty_is(&program->types, held, MS_BUILTIN_Result)) &&
         ms_facts_type(facts, call->id) == ms_ty_args(&program->types, held)[0];
}

void ms_own_note_if_var(MsCheckProgram *program, uint32_t module, MsPos pos, const MsExpr *cond) {
  ms_own_reportf(program, module, pos,
                 "`if var` borrows an entry written as `place[key]?` or `map.get(key)`, but `%E` is not one; read the "
                 "payload by testing `if value != null { ... }`, then write the changed value back with "
                 "`place[key] = value`, or use `var copy = x.clone()` only if you need an independent mutable copy",
                 cond);
}

const MsMethodEntry *ms_own_close_method(MsCheckProgram *program, MsTy ty, MsName close_name) {
  MsMethodMatchList found = {0};
  ms_check_find_method(program, ty, close_name, &found);
  const MsMethodEntry *entry = NULL;
  for (size_t i = 0; entry == NULL && i < found.len; i++) {
    const MsMethodEntry *cand = found.ptr[i].entry;
    if (cand != NULL && cand->source->func.params.len == 0 && !cand->source->func.external) entry = cand;
  }
  ms_method_match_list_free(&found);
  return entry;
}

bool ms_own_writes_name(const MsTypeRef *t, MsName name) {
  if (t == NULL) return false;
  if (t->kind == MS_TYPE_FN) {
    for (uint32_t i = 0; i < t->params.len; i++) if (ms_own_writes_name(t->params.ptr[i]->ty, name)) return true;
    return ms_own_writes_name(t->result, name);
  }
  if (t->kind == MS_TYPE_ARRAY) return ms_own_writes_name(t->result, name);
  for (uint32_t i = 0; i < t->args.len; i++) if (ms_own_writes_name(t->args.ptr[i], name)) return true;
  return t->kind == MS_TYPE_NAMED && t->args.len == 0 && t->name == name;
}
