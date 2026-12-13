/* compiler/own/own.c: ownership entry, classification, query helpers, and AST/place utilities. */
#include "compiler/own/own_internal.h"

#include "base/alloc.h"
#include "compiler/check/properties.h"

enum { MS_CLASS_ACTIVE = 255 };

/* A callee's declared borrows (declared_borrow): whether any position or its result borrows, and the positions it
 * holds, receiver first. A callee with 63 or more parameters is not kept. */
typedef struct DeclaredBorrow { uint64_t holds; bool any; } DeclaredBorrow;
MS_MAP_DEFINE(DeclaredBorrows, declared_borrows, uint64_t, DeclaredBorrow, ms_hash_u64_key, ms_equal_u64_key)
struct MsOwnMemo { MsHeldList look_records; DeclaredBorrows borrows; };

/* The findings of one pass, held back until every module has run. Passes once ran one after another over the whole
 * program, and several ran only while nothing had been reported; running module by module keeps that order and those
 * gates by sorting findings into the pass that made them. */
enum { TIER_MIXED, TIER_TAKEN, TIER_USES, TIER_CHANGES, TIER_BORROWS, TIER_STORES, TIER_MOVES, TIER_OVERLAPS, TIER_RELAYS,
       TIER_CLOSERS, TIER_UNUSED, TIER_COUNT };
static const bool tier_gated[TIER_COUNT] = {[TIER_CHANGES] = true, [TIER_BORROWS] = true, [TIER_STORES] = true,
                                            [TIER_OVERLAPS] = true, [TIER_RELAYS] = true, [TIER_UNUSED] = true};

struct MsOwnRun {
  MsCheckProgram *program;
  struct MsOwnMemo memo;
  MsClassifier classes;
  MsTy **written;
  MsCheckDiagList tiers[TIER_COUNT];
  bool checked_clean;
};

static void hold_back(MsOwnRun *run, unsigned tier, size_t from) {
  MsCheckDiagList *found = &run->program->diagnostics;
  for (size_t at = from; at < found->len; at++) ms_check_diag_list_push(&run->tiers[tier], found->ptr[at]);
  found->len = from;
}

MsOwnRun *ms_own_begin(MsCheckProgram *program) {
  MsOwnRun *run = ms_alloc_zeroed(sizeof *run);
  run->program = program;
  run->checked_clean = program->diagnostics.len == 0; /* an unresolved name leaves its uses unknown */
  if (run->checked_clean) {
    for (size_t at = 0; at < program->ownership.len; at++) {
      ms_check_diag_list_push(&program->diagnostics, program->ownership.ptr[at]);
    }
    program->ownership.len = 0;
  }
  program->own_memo = &run->memo;
  run->classes = ms_class_new(program);
  run->written = ms_own_declared_borrows(program);
  return run;
}

void ms_own_module(MsOwnRun *run, uint32_t m) {
  MsCheckProgram *program = run->program;
  MsClassifier *classes = &run->classes;
#define PASS(tier, call) do { const size_t from = program->diagnostics.len; call; hold_back(run, tier, from); } while (0)
  PASS(TIER_USES, ms_own_uses(program, classes, m, true));
  if (ms_own_escapes(program, m)) ms_own_uses(program, classes, m, false);
  if (run->checked_clean) {
    PASS(TIER_MIXED, ms_own_result_mixed(program, classes, run->written, m));
    PASS(TIER_TAKEN, ms_own_uses_taken(program, m));
  }
  PASS(TIER_CHANGES, ms_own_changes(program, m));
  PASS(TIER_BORROWS, ms_own_borrows(program, classes, m));
  PASS(TIER_STORES, ms_own_look_stores(program, m));
  if (run->checked_clean) {
    PASS(TIER_MOVES, ms_own_moves(program, classes, m));
    PASS(TIER_CHANGES, ms_own_held_changes(program, m));
    if (program->diagnostics.len == 0) PASS(TIER_OVERLAPS, ms_own_overlaps(program, classes, m));
    if (program->diagnostics.len == 0) PASS(TIER_RELAYS, ms_own_relays(program, classes, m));
  }
  PASS(TIER_CLOSERS, ms_own_closers(program, classes, m));
  PASS(TIER_UNUSED, ms_own_unused(program, m));
#undef PASS
}

void ms_own_end(MsOwnRun *run) {
  MsCheckProgram *program = run->program;
  for (unsigned t = 0; t < TIER_COUNT; t++) {
    MsCheckDiagList *tier = &run->tiers[t];
    const bool keep = !tier_gated[t] || program->diagnostics.len == 0;
    for (size_t at = 0; at < tier->len; at++) {
      if (keep) ms_check_diag_list_push(&program->diagnostics, tier->ptr[at]);
      else { ms_string_release(&tier->ptr[at].message); ms_string_release(&tier->ptr[at].fix_text); }
    }
    ms_check_diag_list_free(tier);
  }
  ms_own_declared_free(program, run->written);
  ms_class_free(&run->classes);
  program->own_memo = NULL;
  ms_held_list_free(&run->memo.look_records);
  declared_borrows_free(&run->memo.borrows);
  ms_free(run);
}

void ms_own_check(MsCheckProgram *program) {
  MsOwnRun *run = ms_own_begin(program);
  for (uint32_t m = 0; m < program->modules.len; m++) ms_own_module(run, m);
  ms_own_end(run);
}

/* ---- value classes ---- */

MsClassifier ms_class_new(MsCheckProgram *program) { return (MsClassifier){.program = program}; }
void ms_class_free(MsClassifier *classifier) { ms_class_memo_free(&classifier->memo); }

static MsClass class_in(MsClassifier *classifier, MsTy ty);

static MsClass slot_class(MsClassifier *classifier, const MsDef *def, MsTy ty, MsTy slot) {
  MsTyTable *table = &classifier->program->types;
  const size_t n = ms_ty_arg_count(table, ty);
  const size_t count = def->variables.len < n ? def->variables.len : n;
  return class_in(classifier, ms_ty_subst(table, slot, def->variables.ptr, ms_ty_args(table, ty), count));
}

static MsClass compute_class(MsClassifier *classifier, MsTy ty) {
  const MsTyTable *table = &classifier->program->types;
  if (ms_ty_is(table, ty, MS_BUILTIN_Simd)) return MS_CLASS_COPY; /* a register of numbers */
  switch (ms_ty_kind(table, ty)) {
  case MS_TY_PRIMITIVE:
  case MS_TY_NATIVE:
    return ms_ty_is_plain_scalar(table, ty) ? MS_CLASS_COPY : MS_CLASS_MOVE;
  case MS_TY_INVALID:
    return MS_CLASS_COPY;
  case MS_TY_ALTERNATIVE: {
    const MsDef *def = ms_defs_get(&classifier->program->defs, classifier->program->types.rows.ptr[ty].def);
    for (size_t i = 0; i < def->cases.len; i++) {
      for (size_t at = 0; at < def->cases.ptr[i].fields.len; at++) {
        if (slot_class(classifier, def, ty, def->cases.ptr[i].fields.ptr[at].ty) != MS_CLASS_COPY) return MS_CLASS_MOVE;
      }
    }
    return MS_CLASS_COPY;
  }
  case MS_TY_VARIABLE:
  case MS_TY_CONTRACT:
  case MS_TY_FUNCTION:
  case MS_TY_TYPE:
    return MS_CLASS_MOVE;
  }
  return MS_CLASS_MOVE;
}

static uint8_t *memo_slot(MsClassifier *classifier, MsTy ty) {
  const size_t rows = classifier->program->types.rows.len, known = classifier->memo.len;
  if (known < rows) {
    uint8_t *added = ms_class_memo_extend(&classifier->memo, rows - known);
    __builtin_memset(added, 0, rows - known);
  }
  return &classifier->memo.ptr[ty];
}

static MsClass class_in(MsClassifier *classifier, MsTy ty) {
  uint8_t *slot = memo_slot(classifier, ty);
  if (*slot == MS_CLASS_ACTIVE) { classifier->cuts++; return MS_CLASS_MOVE; }
  if (*slot != 0) return (MsClass)(*slot - 1);
  const uint32_t cuts_before = classifier->cuts;
  *slot = MS_CLASS_ACTIVE;
  classifier->depth++;
  const MsClass cls = compute_class(classifier, ty);
  classifier->depth--;
  slot = memo_slot(classifier, ty);
  *slot = classifier->depth == 0 || classifier->cuts == cuts_before ? (uint8_t)(cls + 1) : 0;
  return cls;
}

MsClass ms_class_of(MsClassifier *classifier, MsTy ty) { return class_in(classifier, ty); }

bool ms_class_owns_memory(const MsFacts *facts, MsClassifier *classifier, const MsExpr *expr) {
  return ms_own_is_move_ty(classifier, ms_facts_type(facts, expr->id));
}

static bool holds_memory_depth(MsClassifier *classifier, MsTy ty, uint32_t depth) {
  MsCheckProgram *program = classifier->program;
  if (!ms_own_is_move_ty(classifier, ty)) return false;
  const MsTyKind kind = ms_ty_kind(&program->types, ty);
  const MsDef *def = kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE ? ms_check_def_of(program, ty) : NULL;
  if (def == NULL || depth > 8 || (kind == MS_TY_TYPE && ms_ty_builtin(&program->types, ty) != MS_BUILTIN_NONE)) {
    return true;
  }
  for (size_t i = 0; i < def->fields.len; i++) {
    if (holds_memory_depth(classifier, ms_check_part_type(program, ty, def, def->fields.ptr[i].ty), depth + 1)) return true;
  }
  for (size_t i = 0; i < def->cases.len; i++) {
    for (size_t at = 0; at < def->cases.ptr[i].fields.len; at++) {
      if (holds_memory_depth(classifier, ms_check_part_type(program, ty, def, def->cases.ptr[i].fields.ptr[at].ty),
                             depth + 1)) {
        return true;
      }
    }
  }
  return false;
}

bool ms_class_holds_memory(MsClassifier *classifier, MsTy ty) { return holds_memory_depth(classifier, ty, 0); }

/* ---- look fields, entry reads & masks ---- */

static const MsDecl *constructed_decl(const MsCheckProgram *program, const MsCall *call) {
  if (call->callee.kind != MS_REF_TYPE || call->callee.decl.module >= program->modules.len) return NULL;
  const MsTyRow *row = ms_ty_row(&program->types, ms_ty_result(&program->types, call->callee_ty));
  if (row->kind != MS_TY_TYPE || row->def == 0) return NULL;
  const MsSymbol *symbol = &program->symbols.ptr[ms_defs_get(&program->defs, row->def)->symbol];
  const MsDecl *decl = symbol->decl;
  return decl != NULL && decl->kind == MS_D_TYPE && symbol->module == call->callee.decl.module &&
                 decl->id == call->callee.decl.node
             ? decl
             : NULL;
}

bool ms_own_look_field(const MsCheckProgram *program, const MsCall *call, uint32_t index) {
  const MsDecl *decl = constructed_decl(program, call);
  return decl != NULL && index < decl->u.type.fields.len && decl->u.type.fields.ptr[index]->ty != NULL &&
         decl->u.type.fields.ptr[index]->ty->is_ref;
}

bool ms_own_look_record(const MsCheckProgram *program, MsTy ty) {
  if (program->own_memo == NULL) return ms_check_look_record(program, ty);
  MsHeldList *known = &program->own_memo->look_records;
  while (known->len <= ty) ms_held_list_push(known, (MsHeld){0});
  if (known->ptr[ty].stamp == 0) known->ptr[ty] = (MsHeld){.stamp = 1, .result = ms_check_look_record(program, ty)};
  return known->ptr[ty].result;
}

bool ms_own_look_carrier(const MsCheckProgram *program, const MsCall *call, uint32_t index) {
  if (call->callee.kind != MS_REF_TYPE) return false;
  const MsTyRow *row = ms_ty_row(&program->types, ms_ty_result(&program->types, call->callee_ty));
  if (row->kind != MS_TY_TYPE || row->def == 0) return false;
  const MsDef *def = ms_defs_get(&program->defs, row->def);
  return index < def->fields.len && ms_own_look_record(program, def->fields.ptr[index].ty);
}

bool ms_own_look_member(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *member) {
  const MsTy record = ms_facts_type(facts, member->u.member.left->id);
  const MsTyRow *row = record == MS_TY_NONE ? NULL : ms_ty_row(&program->types, record);
  if (row == NULL || row->kind != MS_TY_TYPE || row->def == 0) return false;
  const MsDef *def = ms_defs_get(&program->defs, row->def);
  const MsDecl *decl = program->symbols.ptr[def->symbol].decl;
  for (uint32_t i = 0; decl != NULL && decl->kind == MS_D_TYPE && i < decl->u.type.fields.len && i < def->fields.len;
       i++) {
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

bool ms_own_entry_read_parts(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *place,
                             MsExpr **container, MsExpr **key) {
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
  const MsExpr *callee = ms_own_call_receiver(cond) != NULL ? cond->u.call.callee : NULL;
  const MsCall *call = callee != NULL ? ms_facts_call(facts, cond->id) : NULL;
  if (!stmt->u.branch.is_mutable || call == NULL || call->callee.kind != MS_REF_NATIVE || cond->u.call.args.len != 1) {
    return false;
  }
  const MsTyTable *types = &program->types;
  const MsTy held = ms_own_read_type(facts, callee->u.member.left);
  const MsTy result = ms_facts_type(facts, cond->id);
  const MsTy key_ty = ms_facts_type(facts, cond->u.call.args.ptr[0].value->id);
  if (held == MS_TY_NONE || result == MS_TY_NONE || key_ty == MS_TY_NONE ||
      !ms_ty_is(types, result, MS_BUILTIN_Nullable) || ms_ty_arg_count(types, result) != 1) {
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
  const MsFacts *f = &program->modules.ptr[module].facts;
  return f->result_borrows != NULL && node < f->node_count ? f->result_borrows[node] : 0;
}



static bool native_result_is_fresh(const MsCheckProgram *program, const MsCall *call) {
  const MsFunc *func = ms_own_find_func(program, &call->callee);
  const MsMethodEntry *method = ms_check_method_at(program, call->callee.decl.module, call->callee.decl.node);
  if (method == NULL && func != NULL && func->external) {
    return ms_own_result_borrow_mask(program, call->callee.decl.module, call->callee.decl.node) == 0;
  }
  const bool receiver_known = method != NULL || (func != NULL && call->arg_count > 0 && call->args[0].node.node != 0 &&
                                                 call->args[0].node.module < program->modules.len);
  return receiver_known && !ms_ty_result_ref(&program->types, call->callee_ty) && !ms_own_result_is_view(program, call);
}

static const MsMethod *find_iface_method(const MsCheckProgram *program, const MsRef *ref) {
  if (ref->decl.module >= program->modules.len) return NULL;
  const MsModule *tree = program->modules.ptr[ref->decl.module].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    const MsDecl *decl = tree->decls[i];
    if (decl->kind != MS_D_INTERFACE) continue;
    if (ref->kind == MS_REF_OPERATION && decl->id == ref->decl.node && ref->index < decl->u.iface.methods.len) {
      return decl->u.iface.methods.ptr[ref->index];
    }
    for (uint32_t at = 0; at < decl->u.iface.methods.len; at++) {
      if (decl->u.iface.methods.ptr[at]->id == ref->decl.node) return decl->u.iface.methods.ptr[at];
    }
  }
  return NULL;
}

static const MsMethod *find_method(const MsCheckProgram *program, const MsRef *ref) {
  const MsMethodEntry *entry = ms_check_method_at(program, ref->decl.module, ref->decl.node);
  return entry != NULL ? entry->source : find_iface_method(program, ref);
}

const MsFunc *ms_own_operation_func(const MsCheckProgram *program, const MsRef *ref) {
  const MsMethod *op = find_method(program, ref);
  return op != NULL ? &op->func : NULL;
}

static bool has_ref(const MsTypeRef *t) {
  if (t == NULL) return false;
  if (t->is_ref) return true;
  for (uint32_t i = 0; t->kind == MS_TYPE_NAMED && i < t->args.len; i++) {
    if (has_ref(t->args.ptr[i])) return true;
  }
  return false;
}

static bool ref_written(const MsTypeRef *t) {
  return t != NULL && (t->is_ref || (t->args.len >= 1 && ref_written(t->args.ptr[0])));
}

static bool declared_borrow_of(const MsCheckProgram *program, const MsCall *call, const MsFunc *declared,
                               uint32_t position, bool *answer) {
  const MsMethod *method = find_method(program, &call->callee);
  const bool receiver = method != NULL;
  const MsMethodEntry *entry =
      method != NULL ? ms_check_method_at(program, call->callee.decl.module, call->callee.decl.node) : NULL;
  const bool receiver_holds =
      method != NULL && (method->holding || (entry != NULL && ref_written(declared->result) &&
                                             ms_own_look_record(program, entry->receiver)));
  bool any = receiver_holds || has_ref(declared->result);
  bool holds = receiver_holds && position == 0;
  for (uint32_t i = 0; i < declared->params.len; i++) {
    if (declared->params.ptr[i]->holding) {
      any = true;
      holds = holds || position == i + (receiver ? 1u : 0u);
    }
  }
  *answer = holds;
  return any;
}

static bool declared_borrow(const MsCheckProgram *program, const MsCall *call, const MsFunc *declared,
                            uint32_t position, bool *answer) {
  struct MsOwnMemo *memo = program->own_memo;
  if (memo == NULL || call->callee.kind == MS_REF_OPERATION || declared->params.len >= 63) {
    return declared_borrow_of(program, call, declared, position, answer);
  }
  const uint64_t key = (uint64_t)call->callee.decl.module << 32 | call->callee.decl.node;
  const DeclaredBorrow *known = declared_borrows_get(&memo->borrows, key);
  if (known == NULL) {
    DeclaredBorrow found = {0};
    for (uint32_t at = 0; at <= declared->params.len; at++) {
      bool holds = false;
      found.any = declared_borrow_of(program, call, declared, at, &holds);
      found.holds |= holds ? UINT64_C(1) << at : 0;
    }
    declared_borrows_put(&memo->borrows, key, found);
    known = declared_borrows_get(&memo->borrows, key);
  }
  *answer = ms_own_bit(known->holds, position);
  return known->any;
}

bool ms_own_result_is_view(const MsCheckProgram *program, const MsCall *call) {
  const MsMethod *method = find_method(program, &call->callee);
  return method != NULL && has_ref(method->func.result);

}
bool ms_own_call_borrows(const MsCheckProgram *program, const MsCall *call, uint32_t position) {
  const MsRefKind kind = call->callee.kind;
  if (kind == MS_REF_OPERATION) {
    const MsMethod *op = find_method(program, &call->callee);
    bool written = false;
    return op != NULL && declared_borrow(program, call, &op->func, position, &written) && written;
  }
  if (!ms_own_is_fn_or_method(kind) && kind != MS_REF_NATIVE) {
    if (kind == MS_REF_CASE || (kind == MS_REF_TYPE && ms_own_look_arg(program, call, position))) return true;
    const MsTyTable *types = &program->types;
    return ms_own_fn_returns_ref(types, call->callee_ty) && position < ms_ty_param_count(types, call->callee_ty) &&
           (ms_ty_params(types, call->callee_ty)[position].flags & MS_PARAM_HOLD) != 0;
  }
  const MsFunc *declared = ms_own_find_func(program, &call->callee);
  if (declared == NULL) return !native_result_is_fresh(program, call);
  bool written = false;
  if (declared_borrow(program, call, declared, position, &written)) return written;
  if (declared->external) {
    return has_ref(declared->result);
  }
  if (kind == MS_REF_NATIVE || declared->bodiless) return !native_result_is_fresh(program, call);
  return position < 63 &&
         ms_own_bit(ms_own_result_borrow_mask(program, call->callee.decl.module, call->callee.decl.node), position);
}

bool ms_own_result_is_borrowed(const MsCheckProgram *program, uint32_t module, MsNode node) {
  return (ms_own_result_borrow_mask(program, module, node) & MS_RESULT_BORROWED) != 0;
}

const MsFunc *ms_own_find_func(const MsCheckProgram *program, const MsRef *ref) {
  const MsMethodEntry *entry = ms_check_method_at(program, ref->decl.module, ref->decl.node);
  if (entry != NULL) return &entry->source->func;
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
  if (ref->decl.module >= program->modules.len) return NULL;
  const MsMethod *iface = find_iface_method(program, ref);
  if (iface != NULL) return &iface->func;
  const MsModule *tree = program->modules.ptr[ref->decl.module].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (tree->decls[i]->kind == MS_D_FN && tree->decls[i]->id == ref->decl.node) return &tree->decls[i]->u.fn;
  }
  return NULL;
}

MsNativeGet ms_own_native_get(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  const MsExpr *callee = call->kind == MS_E_CALL ? call->u.call.callee : NULL;
  const MsCall *fact = callee != NULL ? ms_facts_call(facts, call->id) : NULL;
  if (fact == NULL || callee->kind != MS_E_MEMBER ||
      !ms_span_is_text(ms_names_span(program->names, callee->u.member.name), "get")) {
    return MS_NATIVE_GET_NONE;
  }
  const MsTyTable *types = &program->types;
  const MsTy held = ms_own_read_type(facts, callee->u.member.left);
  if (held == MS_TY_NONE) return MS_NATIVE_GET_NONE;
  if (call->u.call.args.len == 1) {
    return ms_ty_is(types, held, MS_BUILTIN_Map)    ? MS_NATIVE_GET_MAP
           : ms_ty_is(types, held, MS_BUILTIN_List) ? MS_NATIVE_GET_LIST
                                                    : MS_NATIVE_GET_NONE;
  }
  return call->u.call.args.len == 0 &&
                 (ms_ty_is(types, held, MS_BUILTIN_Nullable) || ms_ty_is(types, held, MS_BUILTIN_Result))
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
  if (result == NULL || result->kind != MS_TYPE_NAMED || result->args.len < 1) return false;
  const MsTypeRef *ok = result->args.ptr[0];
  while (!ok->is_ref && ok->args.len == 1 && ms_own_type_named(program, ok, "Nullable")) ok = ok->args.ptr[0];
  return ok->is_ref;
}

/* ---- bindings, AST, diagnostic & callable helpers ---- */

typedef struct CaptureScan { const MsFacts *facts; MsBindIdList seen, used; } CaptureScan;

static void note_pattern_id(void *ctx, const MsPattern *p) { ms_bind_id_list_push(&((CaptureScan *)ctx)->seen, p->id); }

static void scan_capture_stmt(void *ctx, const MsStmt *stmt) {
  CaptureScan *scan = ctx;
  ms_bind_id_list_push(&scan->seen, stmt->id);
  if (stmt->kind == MS_S_BIND) ms_walk_pattern(stmt->u.bind.pattern, note_pattern_id, scan);
  else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    ms_walk_pattern(stmt->u.branch.binding, note_pattern_id, scan);
  }
}

static void scan_capture_expr(void *ctx, const MsExpr *expr) {
  CaptureScan *scan = ctx;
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
    if (ms_bind_of(scan->facts, expr->id, &binding)) ms_bind_id_list_push(&scan->used, binding);
  }
}

MsBindIdList ms_bind_captures(const MsFacts *facts, const MsExpr *lambda) {
  CaptureScan scan = {.facts = facts};
  const MsVisitor visitor = {.ctx = &scan, .stmt = scan_capture_stmt, .expr = scan_capture_expr};
  ms_walk_expr(&visitor, lambda);
  MsBindIdList captures = {0};
  for (size_t i = 0; i < scan.used.len; i++) {
    const uint32_t b = scan.used.ptr[i];
    if (!ms_bind_id_list_contains(&scan.seen, b) && !ms_bind_id_list_contains(&captures, b)) {
      ms_bind_id_list_push(&captures, b);
    }
  }
  ms_bind_id_list_free(&scan.used);
  ms_bind_id_list_free(&scan.seen);
  return captures;
}

bool ms_bind_is_constructor(const MsFacts *facts, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind == MS_E_APPLY && callee->u.apply.types.len != 0) callee = callee->u.apply.left;
  const MsRef *ref = ms_facts_ref(facts, callee->id);
  return ref != NULL && (ref->kind == MS_REF_TYPE || ref->kind == MS_REF_CASE);
}

bool ms_own_is_method_value(const MsFacts *facts, const MsExpr *expr) {
  const MsExpr *inner = ms_own_unwrap_callable(expr);
  const MsRef *ref = inner != NULL && inner->kind == MS_E_MEMBER ? ms_facts_ref(facts, inner->id) : NULL;
  return ref != NULL && (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE || ref->kind == MS_REF_OPERATION);
}

bool ms_own_method_mutates(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr,
                           bool include_consuming) {
  const MsExpr *inner = ms_own_unwrap_callable(expr);
  const MsRef *ref = inner != NULL && inner->kind == MS_E_MEMBER ? ms_facts_ref(facts, inner->id) : NULL;
  if (ref == NULL) return false;
  if (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE) {
    const MsMethodEntry *entry = ms_check_method_at(program, ref->decl.module, ref->decl.node);
    if (entry != NULL) {
      return entry->source->mutating || (include_consuming && entry->source->consuming);
    }
    return false;
  }
  if (ref->kind == MS_REF_OPERATION) {
    const MsMethod *op = find_iface_method(program, ref);
    return op != NULL && (op->mutating || (include_consuming && op->consuming));
  }
  return false;
}

bool ms_own_fresh_value(const MsFacts *facts, const MsExpr *value) {
  value = ms_own_strip_try(value);
  if (value->kind == MS_E_MATCH) {
    bool yields = false;
    for (uint32_t arm = 0; arm < value->u.match.arms.len; arm++) {
      const MsExpr *arm_value = value->u.match.arms.ptr[arm]->value;
      if (arm_value == NULL) continue;
      if (!ms_own_fresh_value(facts, arm_value)) return false;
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
  if (expr->kind == MS_E_NAME) ms_strbuild_append(out, ms_names_span(names, expr->u.sym));
  else if (expr->kind == MS_E_MEMBER) {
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
  if (verb != 'E') return false;
  ms_own_expr_text(out, program->names, va_arg(*ap, const MsExpr *));
  return true;
}

void ms_own_appendf_(const MsCheckProgram *program, MsStrBuild *out, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(program, out, own_fmt_ext, fmt, &ap);
  va_end(ap);
}

void ms_own_reportf_(MsCheckProgram *program, uint32_t module, MsPos pos, MsCode code, const char *fmt, ...) {
  MsStrBuild text = ms_strbuild_new();
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(program, &text, own_fmt_ext, fmt, &ap);
  va_end(ap);
  ms_check_report(program, module, pos, code, ms_strbuild_finish(&text));
}

const MsExpr *ms_own_place_root(const MsExpr *expr, bool *indexed) {
  MsExpr *left = NULL, *index = NULL;
  while (expr != NULL) {
    if (expr->kind == MS_E_MEMBER) expr = expr->u.member.left;
    else if (ms_expr_index(expr, &left, &index)) {
      if (indexed != NULL) *indexed = true;
      expr = left;
    } else break;
  }
  return expr;
}

const MsExpr *ms_own_call_arg_expr(const MsExpr *call, const MsCallArg *arg, bool *is_receiver) {
  if (is_receiver != NULL) *is_receiver = false;
  if (arg->source != MS_ARG_WRITTEN) return NULL;
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind == MS_E_MEMBER && arg->node.node == callee->u.member.left->id) {
    if (is_receiver != NULL) *is_receiver = true;
    return callee->u.member.left;
  }
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    if (call->u.call.args.ptr[at].value->id == arg->node.node) return call->u.call.args.ptr[at].value;
  }
  return NULL;
}

const MsCallArg *ms_own_call_arg_for(const MsCall *fact, const MsExpr *value, uint32_t *index) {
  for (uint32_t at = 0; at < fact->arg_count; at++) {
    if (fact->args[at].source == MS_ARG_WRITTEN && fact->args[at].node.node == value->id) {
      if (index != NULL) *index = at;
      return &fact->args[at];
    }
  }
  return NULL;
}

uint64_t ms_own_moving_mask(const MsFacts *facts, MsParams params, bool consuming) {
  uint64_t moving = consuming ? UINT64_C(1) : 0;
  for (uint32_t at = 0; at < params.len; at++) {
    uint32_t local = 0;
    if (params.ptr[at]->moving && ms_own_is_param(facts, params.ptr[at]->id, &local) && local < 64) {
      moving |= UINT64_C(1) << local;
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
      const MsMethod *m = decl->u.impl.methods.ptr[at];
      if (deferred || !m->func.deferred) {
        const MsOwnCallable c = {.decl = decl, .func = &m->func, .method = m, .node = m->id,
                                 .params = m->func.params, .body = m->func.body, .consuming = m->consuming};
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
  case MS_D_INTERFACE:
    for (uint32_t i = 0; i < decl->u.iface.methods.len; i++) {
      const MsMethod *m = decl->u.iface.methods.ptr[i];
      if (ms_func_has_body(&m->func) && (deferred || !m->func.deferred)) {
        const MsOwnCallable c = {.decl = decl, .func = &m->func, .method = m, .node = m->id,
                                 .params = m->func.params, .body = m->func.body, .consuming = m->consuming};
        fn(ctx, &c);
      }
    }
    return true;
  case MS_D_CONST:
  case MS_D_TYPE:
  case MS_D_ENUM:
  case MS_D_ALIAS:
    return false;
  }
  return false;
}

void ms_own_module_callables(const MsModule *tree, unsigned flags, MsOwnCallableFn fn, void *ctx) {
  for (uint32_t i = 0; i < tree->ndecls; i++) (void)ms_own_decl_callables(tree->decls[i], flags, fn, ctx);
}

static bool own_literal_index(const MsNames *names, const MsExpr *index, uint64_t *value) {
  if (index->kind != MS_E_NUMBER) return false;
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
    if (c == '_') continue;
    const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (d < 0 || (unsigned)d >= base || number > (UINT64_MAX - (uint64_t)d) / base) return false;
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
    } else break;
  }
  for (uint8_t i = 0; i < out->count / 2; i++) {
    const MsOwnStep tmp = out->steps[i];
    out->steps[i] = out->steps[out->count - 1 - i];
    out->steps[out->count - 1 - i] = tmp;
  }
  return ms_own_is_name(expr) && ms_bind_of(facts, expr->id, &out->root);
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

bool ms_own_takes_payload(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  const MsExpr *recv = ms_own_call_receiver(call);
  if (recv == NULL) return false;
  const MsTy held = ms_facts_type(facts, recv->id);
  return held != MS_TY_NONE && ms_ty_arg_count(&program->types, held) != 0 &&
         (ms_ty_is(&program->types, held, MS_BUILTIN_Nullable) || ms_ty_is(&program->types, held, MS_BUILTIN_Result)) &&
         ms_facts_type(facts, call->id) == ms_ty_args(&program->types, held)[0];
}

void ms_own_note_if_var(MsCheckProgram *program, uint32_t module, MsPos pos, const MsExpr *cond) {
  ms_own_reportf(program, module, pos, MS_CHECK_TYPE,
                 "`if var` borrows an entry written as `place[key]?` or `map.get(key)`, but `%E` is not one; read the "
                 "payload by testing `if value != null { ... }`, then write the changed value back with "
                 "`place[key] = value`",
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
