/* compiler/own/overlaps.c: the operands of one call that overlap (see overlaps.h). */
#include "compiler/own/own_internal.h"

#include "compiler/own/class.h"
#include "compiler/syntax/parse.h"

typedef enum StepKind { STEP_FIELD, STEP_ELEMENT, STEP_INDEX } StepKind;
typedef struct Step {
  StepKind kind;
  MsName name;
  uint64_t index;
} Step;
typedef struct Place {
  uint32_t root;
  const Step *steps;
  uint32_t count;
} Place;

typedef enum Mode { MODE_BORROW, MODE_MOVE, MODE_MUTATE } Mode;
typedef enum OperandKind { OP_RECEIVER, OP_CALLEE, OP_ARGUMENT } OperandKind;

typedef struct Held {
  Place place;
  bool write;
} Held;

MS_LIST_DEFINE(HeldList, held_list, Held)
MS_LIST_DEFINE(PlaceList, place_list, Place)

typedef struct BoundFn {
  uint32_t binding;
  const MsExpr *value;
} BoundFn;

MS_LIST_DEFINE(BoundFnList, bound_fn_list, BoundFn)

typedef struct Operand {
  OperandKind kind;
  const MsExpr *expr;
  HeldList held;
  PlaceList passing;
} Operand;

MS_LIST_DEFINE(OperandList, operand_list, Operand)

typedef struct Overlaps {
  MsCheckProgram *program;
  MsClassifier *classes;
  MsArena *arena;
  uint32_t module;
  const MsFacts *facts;
  MsSpan source;
  BoundFnList bound_fns;
} Overlaps;

static MsSpan name_span(const Overlaps *pass, MsName name) {
  return ms_names_span(pass->program->names, name);
}

static Place place_then(MsArena *arena, Place place, Step step) {
  Step *steps = MS_ARENA_NEW_ARRAY(arena, Step, (size_t)place.count + 1);
  for (uint32_t i = 0; i < place.count; i++) {
    steps[i] = place.steps[i];
  }
  steps[place.count] = step;
  return (Place){.root = place.root, .steps = steps, .count = place.count + 1};
}

static bool place_overlaps(const Place *a, const Place *b) {
  if (a->root != b->root) {
    return false;
  }
  const uint32_t shared = a->count < b->count ? a->count : b->count;
  for (uint32_t i = 0; i < shared; i++) {
    const Step *sa = &a->steps[i];
    const Step *sb = &b->steps[i];
    if (sa->kind == STEP_INDEX && sb->kind == STEP_INDEX) {
      if (sa->index != sb->index) {
        return false;
      }
    } else if (sa->kind == STEP_FIELD && sb->kind == STEP_FIELD) {
      if (sa->name != sb->name) {
        return false;
      }
    } else if (sa->kind == STEP_FIELD || sb->kind == STEP_FIELD) {
      return false;
    }
  }
  return true;
}

static bool literal_index(const Overlaps *pass, const MsExpr *index, uint64_t *value) {
  if (index->kind != MS_E_NUMBER) {
    return false;
  }
  const MsSpan text = ms_names_span(pass->program->names, index->u.sym);
  unsigned base = 10;
  size_t at = 0;
  if (text.len > 2 && text.ptr[0] == '0' && (text.ptr[1] == 'x' || text.ptr[1] == 'b')) {
    base = text.ptr[1] == 'x' ? 16 : 2;
    at = 2;
  }
  uint64_t number = 0;
  for (; at < text.len; at++) {
    const char c = (char)text.ptr[at];
    const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (c == '_') {
      continue;
    }
    if (digit < 0 || (unsigned)digit >= base || number > (UINT64_MAX - (uint64_t)digit) / base) {
      return false;
    }
    number = number * base + (uint64_t)digit;
  }
  *value = number;
  return true;
}

static bool place_of(Overlaps *pass, const MsExpr *expr, Place *out) {
  MsExpr *left = NULL;
  MsExpr *index = NULL;
  uint32_t binding = 0;
  if (expr->kind == MS_E_NAME) {
    if (!ms_bind_of(pass->facts, expr->id, &binding)) {
      return false;
    }
    *out = (Place){.root = binding};
    return true;
  }
  if (expr->kind == MS_E_MEMBER) {
    Place base;
    if (!place_of(pass, expr->u.member.left, &base)) {
      return false;
    }
    *out = place_then(pass->arena, base, (Step){.kind = STEP_FIELD, .name = expr->u.member.name});
    return true;
  }
  if (ms_expr_index(expr, &left, &index)) {
    Place base;
    if (!place_of(pass, left, &base)) {
      return false;
    }
    uint64_t at = 0;
    const Step step = literal_index(pass, index, &at) ? (Step){.kind = STEP_INDEX, .index = at}
                                                        : (Step){.kind = STEP_ELEMENT};
    *out = place_then(pass->arena, base, step);
    return true;
  }
  return false;
}

static bool is_copy(Overlaps *pass, const MsExpr *expr) {
  const MsTy ty = ms_facts_type(pass->facts, expr->id);
  return ty == MS_TY_NONE || ms_class_of(pass->classes, ty) == MS_CLASS_COPY;
}

static void selecting_keys(Overlaps *pass, const MsExpr *expr, HeldList *out) {
  MsExpr *left = NULL;
  MsExpr *index = NULL;
  if (expr->kind == MS_E_MEMBER) {
    selecting_keys(pass, expr->u.member.left, out);
  } else if (ms_expr_index(expr, &left, &index)) {
    selecting_keys(pass, left, out);
    Place key;
    if (!is_copy(pass, index) && place_of(pass, index, &key)) {
      held_list_push(out, (Held){.place = key, .write = false});
    }
  }
}

static void held_of(Overlaps *pass, const MsExpr *expr, Mode mode, HeldList *out) {
  if (expr->kind == MS_E_LAMBDA || (mode != MODE_MUTATE && is_copy(pass, expr))) {
    return;
  }
  Place place;
  if (place_of(pass, expr, &place)) {
    held_list_push(out, (Held){.place = place, .write = mode != MODE_BORROW});
    selecting_keys(pass, expr, out);
  }
}

static Mode mode_of_flags(uint8_t flags) {
  return (flags & MS_PARAM_VAR) != 0 ? MODE_MUTATE : (flags & MS_PARAM_MOVE) != 0 ? MODE_MOVE : MODE_BORROW;
}

static bool callback_changes_elements(Overlaps *pass, const MsExpr *call) {
  const MsTyTable *types = &pass->program->types;
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    const MsTy ty = ms_facts_type(pass->facts, call->u.call.args.ptr[at].value->id);
    if (ty == MS_TY_NONE || ms_ty_kind(types, ty) != MS_TY_FUNCTION) {
      continue;
    }
    for (size_t param = 0; param < ms_ty_param_count(types, ty); param++) {
      if ((ms_ty_params(types, ty)[param].flags & MS_PARAM_VAR) != 0) {
        return true;
      }
    }
  }
  return false;
}

static Mode receiver_mode(Overlaps *pass, const MsExpr *call, const MsCallArg *arg) {
  const Mode declared = mode_of_flags(arg->flags);
  return declared == MODE_BORROW && callback_changes_elements(pass, call) ? MODE_MUTATE : declared;
}

static void own_writes(Overlaps *pass, const MsExpr *call, PlaceList *out) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL || fact->constructor) {
    return;
  }
  for (uint32_t i = 0; i < fact->arg_count; i++) {
    bool is_recv = false;
    const MsExpr *value = ms_own_call_arg_expr(call, &fact->args[i], &is_recv);
    if (value == NULL) {
      continue;
    }
    const Mode mode = is_recv ? receiver_mode(pass, call, &fact->args[i]) : mode_of_flags(fact->args[i].flags);
    Place place;
    if (mode != MODE_BORROW && place_of(pass, value, &place)) {
      place_list_push(out, place);
    }
  }
}

typedef struct Collect {
  Overlaps *pass;
  PlaceList *out;
  uint32_t lambdas;
} Collect;

static void collect_stmt(void *context, const MsStmt *stmt) {
  Collect *collect = context;
  if (collect->lambdas != 0 || stmt->kind != MS_S_ASSIGN) {
    return;
  }
  Place place;
  if (stmt->u.assign.member_target) {
    if (place_of(collect->pass, stmt->u.assign.target, &place)) {
      place_list_push(collect->out, place);
    }
    return;
  }
  const MsRef *ref = ms_facts_ref(collect->pass->facts, stmt->id);
  if (ref != NULL && (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM)) {
    place_list_push(collect->out, (Place){.root = ref->decl.node});
  }
}

static void collect_expr(void *context, const MsExpr *expr) {
  Collect *collect = context;
  if (expr->kind == MS_E_LAMBDA) {
    collect->lambdas++;
  } else if (collect->lambdas == 0 && expr->kind == MS_E_CALL) {
    own_writes(collect->pass, expr, collect->out);
  }
}

static void collect_leave(void *context, const MsExpr *expr) {
  Collect *collect = context;
  if (expr->kind == MS_E_LAMBDA && collect->lambdas > 0) {
    collect->lambdas--;
  }
}

static void nested_writes(Overlaps *pass, const MsExpr *expr, PlaceList *out) {
  Collect collect = {.pass = pass, .out = out};
  ms_walk_expr(&(MsVisitor){.ctx = &collect, .stmt = collect_stmt, .expr = collect_expr, .leave_expr = collect_leave}, expr);
}

static void lambda_held(Overlaps *pass, const MsExpr *lambda, HeldList *out) {
  PlaceList writes = {0};
  Collect collect = {.pass = pass, .out = &writes};
  ms_walk_block(&(MsVisitor){.ctx = &collect, .stmt = collect_stmt, .expr = collect_expr, .leave_expr = collect_leave},
                lambda->u.lambda.body);
  MsBindIdList captures = ms_bind_captures(pass->facts, lambda);
  for (size_t i = 0; i < captures.len; i++) {
    bool written = false;
    for (size_t at = 0; at < writes.len; at++) {
      if (writes.ptr[at].root == captures.ptr[i]) {
        held_list_push(out, (Held){.place = writes.ptr[at], .write = true});
        written = true;
      }
    }
    const MsTy ty = ms_facts_type(pass->facts, captures.ptr[i]);
    if (!written && ty != MS_TY_NONE && ms_class_of(pass->classes, ty) != MS_CLASS_COPY) {
      held_list_push(out, (Held){.place = {.root = captures.ptr[i]}, .write = false});
    }
  }
  ms_bind_id_list_free(&captures);
  place_list_free(&writes);
}

static bool callable_held(Overlaps *pass, const MsExpr *expr, HeldList *out, uint32_t depth) {
  const MsExpr *inner = ms_own_unwrap_callable(expr);
  if (inner == NULL) {
    return false;
  }
  if (inner->kind == MS_E_LAMBDA) {
    lambda_held(pass, inner, out);
    return true;
  }
  if (ms_own_is_method_value(pass->facts, inner)) {
    Place recv;
    if (place_of(pass, inner->u.member.left, &recv)) {
      const bool write = ms_own_method_mutates(pass->program, pass->facts, inner, true);
      if (write || !is_copy(pass, inner->u.member.left)) {
        held_list_push(out, (Held){.place = recv, .write = write});
        selecting_keys(pass, inner->u.member.left, out);
      }
    }
    return true;
  }
  uint32_t binding = 0;
  if (inner->kind == MS_E_NAME && depth < 8 && ms_bind_of(pass->facts, inner->id, &binding)) {
    for (size_t i = 0; i < pass->bound_fns.len; i++) {
      if (pass->bound_fns.ptr[i].binding == binding) {
        (void)callable_held(pass, pass->bound_fns.ptr[i].value, out, depth + 1);
      }
    }
  }
  return false;
}

static void collect_bound_stmt(void *context, const MsStmt *stmt) {
  Overlaps *pass = context;
  uint32_t binding = 0;
  const MsExpr *rhs = NULL;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME && stmt->u.bind.value != NULL) {
    binding = stmt->u.bind.pattern->id;
    rhs = stmt->u.bind.value;
  } else if (stmt->kind == MS_S_ASSIGN && !stmt->u.assign.member_target && stmt->u.assign.value != NULL &&
             ms_bind_of(pass->facts, stmt->id, &binding)) {
    rhs = stmt->u.assign.value;
  }
  const MsExpr *inner = ms_own_unwrap_callable(rhs);
  if (inner == NULL) {
    return;
  }
  if (inner->kind == MS_E_LAMBDA || ms_own_is_method_value(pass->facts, inner) ||
      (inner->kind == MS_E_NAME && ms_facts_type(pass->facts, inner->id) != MS_TY_NONE &&
       ms_ty_kind(&pass->program->types, ms_facts_type(pass->facts, inner->id)) == MS_TY_FUNCTION)) {
    bound_fn_list_push(&pass->bound_fns, (BoundFn){.binding = binding, .value = rhs});
  }
}

static void append_operand(const Overlaps *pass, MsStrBuild *out, const Operand *operand) {
  if (operand->expr->kind == MS_E_LAMBDA) {
    ms_own_appendf(pass->program, out, "the closure at %u:%u", operand->expr->pos.line, operand->expr->pos.column);
    return;
  }
  ms_own_appendf(pass->program, out, "%s%E`",
                 operand->kind == OP_RECEIVER ? "the receiver `"
                                              : operand->kind == OP_CALLEE ? "the called value `" : "argument `",
                 operand->expr);
}

static bool clashes(const OperandList *operands, size_t first, const Place *place, bool held, size_t *other) {
  for (size_t i = 0; i < operands->len; i++) {
    if (i == first) {
      continue;
    }
    for (size_t at = 0; at < operands->ptr[i].held.len; at++) {
      const Held *entry = &operands->ptr[i].held.ptr[at];
      if (place_overlaps(&entry->place, place) && (held || !entry->write || entry->place.count != 0)) {
        *other = i;
        return true;
      }
    }
  }
  return false;
}

static void check_overlap(Overlaps *pass, MsPos pos, MsSpan context, const OperandList *operands) {
  for (size_t i = 0; i < operands->len; i++) {
    const Operand *operand = &operands->ptr[i];
    size_t other = 0;
    bool found = false;
    for (size_t at = 0; !found && at < operand->held.len; at++) {
      found = operand->held.ptr[at].write && clashes(operands, i, &operand->held.ptr[at].place, true, &other);
    }
    for (size_t at = 0; !found && at < operand->passing.len; at++) {
      found = clashes(operands, i, &operand->passing.ptr[at], false, &other);
    }
    if (!found) {
      continue;
    }
    MsStrBuild text = ms_strbuild_new();
    append_operand(pass, &text, operand);
    ms_own_appendf(pass->program, &text, " of `%S` is moved or changed in place but overlaps ", context);
    append_operand(pass, &text, &operands->ptr[other]);
    ms_strbuild_append_text(&text, "; a moved or changed value cannot also be read or changed through another operand, so pass "
                                   "distinct variables, or finish with one operand before using the other");
    ms_check_report(pass->program, pass->module, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
    return;
  }
}

static void operands_free(OperandList *operands) {
  for (size_t i = 0; i < operands->len; i++) {
    held_list_free(&operands->ptr[i].held);
    place_list_free(&operands->ptr[i].passing);
  }
  operand_list_free(operands);
}

static void judge(Overlaps *pass, MsPos pos, MsSpan context, OperandList *operands) {
  bool any = false;
  for (size_t i = 0; i < operands->len; i++) {
    any = any || operands->ptr[i].held.len != 0;
  }
  if (any) {
    for (size_t i = 0; i < operands->len; i++) {
      nested_writes(pass, operands->ptr[i].expr, &operands->ptr[i].passing);
    }
    check_overlap(pass, pos, context, operands);
  }
  operands_free(operands);
}

static Operand *add_operand(OperandList *operands, OperandKind kind, const MsExpr *expr) {
  operand_list_push(operands, (Operand){.kind = kind, .expr = expr});
  return &operands->ptr[operands->len - 1];
}

static void visit_call(Overlaps *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL || fact->constructor) {
    return;
  }
  const MsExpr *callee = call->u.call.callee;
  OperandList operands = {0};
  if (callee->kind == MS_E_MEMBER) {
    for (uint32_t i = 0; i < fact->arg_count; i++) {
      bool is_recv = false;
      const MsExpr *recv = ms_own_call_arg_expr(call, &fact->args[i], &is_recv);
      if (is_recv && recv != NULL) {
        Operand *operand = add_operand(&operands, OP_RECEIVER, recv);
        held_of(pass, recv, receiver_mode(pass, call, &fact->args[i]), &operand->held);
      }
    }
  } else if (callee->kind == MS_E_NAME) {
    uint32_t binding = 0;
    Place place;
    if (ms_bind_of(pass->facts, callee->id, &binding) && place_of(pass, callee, &place)) {
      Operand *op = add_operand(&operands, OP_CALLEE, callee);
      held_list_push(&op->held, (Held){.place = place, .write = false});
      (void)callable_held(pass, callee, &op->held, 0);
    }
  } else if (callee->kind == MS_E_LAMBDA) {
    Operand *op = add_operand(&operands, OP_CALLEE, callee);
    lambda_held(pass, callee, &op->held);
  }
  const bool store = callee->kind == MS_E_MEMBER && ms_span_is_text(name_span(pass, callee->u.member.name), MS_INDEX_SET);
  bool first_argument = true;
  for (uint32_t i = 0; i < fact->arg_count; i++) {
    bool is_recv = false;
    const MsExpr *value = ms_own_call_arg_expr(call, &fact->args[i], &is_recv);
    if (value == NULL || is_recv) {
      continue;
    }
    Operand *operand = add_operand(&operands, OP_ARGUMENT, value);
    if (!callable_held(pass, value, &operand->held, 0)) {
      held_of(pass, value, mode_of_flags(fact->args[i].flags), &operand->held);
      if (store && first_argument) {
        held_of(pass, value, MODE_BORROW, &operand->held);
      }
    }
    first_argument = false;
  }
  const MsSpan context = callee->kind == MS_E_MEMBER ? name_span(pass, callee->u.member.name)
                         : callee->kind == MS_E_NAME  ? name_span(pass, callee->u.sym)
                                                      : ms_span_of_text("the callee");
  judge(pass, call->pos, context, &operands);
}

static void visit_expr(void *context, const MsExpr *expr) {
  if (expr->kind == MS_E_CALL) {
    visit_call(context, expr);
  }
}

void ms_own_overlaps(MsCheckProgram *program, MsClassifier *classes) {
  MsArena arena = ms_arena_new();
  for (uint32_t module = 0; module < (uint32_t)program->modules.len; module++) {
    Overlaps pass = {.program = program, .classes = classes, .arena = &arena, .module = module,
                     .facts = &program->modules.ptr[module].facts, .source = program->modules.ptr[module].source};
    const MsModule *tree = program->modules.ptr[module].tree;
    const MsVisitor collector = {.ctx = &pass, .stmt = collect_bound_stmt};
    const MsVisitor visitor = {.ctx = &pass, .expr = visit_expr};
    for (uint32_t index = 0; index < tree->ndecls; index++) {
      pass.bound_fns.len = 0;
      ms_walk_decl(&collector, tree->decls[index]);
      ms_walk_decl(&visitor, tree->decls[index]);
    }
    bound_fn_list_free(&pass.bound_fns);
  }
  ms_arena_free(&arena);
}
