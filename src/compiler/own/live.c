/* compiler/own/live.c: backward liveness of local bindings. Each (binding, field path) gets a number per body; a live set
   is an array of next uses indexed by it. */
#include "compiler/own/own_internal.h"

#include "base/sort.h"
#include "compiler/syntax/parse.h"

#define MS_LIVE_STORE ((MsName)UINT32_MAX)

/* The places of one body: a binding, or a field path under one (`a`, `a.b`, `a.b.c`), numbered as the walk meets them.
 * `MS_LIVE_STORE` under a path is the write to it. A live set is the next use of each place, by place number. */
typedef struct LivePlace { uint32_t parent, next; MsName name; } LivePlace; /* `next`: the binding's next place */
MS_LIST_DEFINE(LivePlaceList, live_place_list, LivePlace)
MS_MAP_DEFINE(LivePlaceMap, live_place_map, uint64_t, uint32_t, ms_hash_u64_key, ms_equal_u64_key)
MS_LIST_DEFINE(MsLiveSet, ms_live_set, MsNode)
MS_LIST_DEFINE(MsLiveStack, ms_live_stack, MsLiveSet)
#define NO_PLACE UINT32_MAX

typedef struct MsLivePass {
  const MsFacts *facts;
  const MsNames *names;
  MsLiveness *out;
  MsLiveQuery *queries;
  const uint32_t *query_order;
  size_t query_count;
  bool borrow_mode;
  uint32_t gathering;
  MsLiveStack breaks, continues, spare;
  MsLiveSet exit;
  LivePlaceList places;
  LivePlaceMap roots, parts; /* binding -> its place; (parent place, field name) -> the part's place */
} MsLivePass;

static uint32_t place_of(MsLivePass *pass, uint32_t binding) {
  const uint32_t *known = live_place_map_get(&pass->roots, binding);
  if (known != NULL) return *known;
  live_place_list_push(&pass->places, (LivePlace){.parent = NO_PLACE, .next = NO_PLACE});
  live_place_map_put(&pass->roots, binding, (uint32_t)pass->places.len - 1);
  return (uint32_t)pass->places.len - 1;
}

static uint32_t part_of(MsLivePass *pass, uint32_t parent, MsName name) {
  const uint64_t key = ((uint64_t)parent << 32) | name;
  const uint32_t *known = live_place_map_get(&pass->parts, key);
  if (known != NULL) return *known;
  uint32_t root = parent;
  while (pass->places.ptr[root].parent != NO_PLACE) root = pass->places.ptr[root].parent;
  const uint32_t id = (uint32_t)pass->places.len;
  live_place_list_push(&pass->places, (LivePlace){.parent = parent, .next = pass->places.ptr[root].next, .name = name});
  pass->places.ptr[root].next = id;
  live_place_map_put(&pass->parts, key, id);
  return id;
}

static bool is_under(const MsLivePass *pass, uint32_t place, uint32_t top) {
  for (; place != NO_PLACE; place = pass->places.ptr[place].parent) if (place == top) return true;
  return false;
}

/* A walk copies a set at every branch, so ended sets keep their storage for the next copy. */
static MsLiveSet live_clone(MsLivePass *pass, const MsLiveSet *set) {
  MsLiveSet copy = {0};
  if (ms_live_stack_pop(&pass->spare, &copy)) copy.len = 0;
  if (set->len != 0) __builtin_memcpy(ms_live_set_extend(&copy, set->len), set->ptr, set->len * sizeof *set->ptr);
  return copy;
}

static void free_live_stack(MsLiveStack *stack) {
  for (size_t i = 0; i < stack->len; i++) ms_live_set_free(&stack->ptr[i]);
  ms_live_stack_free(stack);
}

static void live_end(MsLivePass *pass, MsLiveSet *set) {
  if (set->ptr != NULL) ms_live_stack_push(&pass->spare, *set);
  *set = (MsLiveSet){0};
}

static void live_insert(MsLiveSet *set, uint32_t place, MsNode node) {
  if (place >= set->len) {
    const size_t old = set->len;
    MsNode *room = ms_live_set_extend(set, place + 1 - old);
    for (size_t i = 0; i < place + 1 - old; i++) room[i] = MS_NO_NODE;
  }
  set->ptr[place] = node;
}

/* Adds `from` to `into`; a place in both keeps the earlier next use. */
static void live_join(MsLiveSet *into, const MsLiveSet *from) {
  if (from->len > into->len) live_insert(into, (uint32_t)from->len - 1, MS_NO_NODE);
  for (size_t i = 0; i < from->len; i++) if (from->ptr[i] < into->ptr[i]) into->ptr[i] = from->ptr[i];
}

/* Ends every place of `binding`, or with `top` only that place and its parts. */
static void remove_group(const MsLivePass *pass, MsLiveSet *set, uint32_t binding, uint32_t top) {
  const uint32_t *root = live_place_map_get(&pass->roots, binding);
  for (uint32_t at = root != NULL ? *root : NO_PLACE; at != NO_PLACE; at = pass->places.ptr[at].next) {
    if (at < set->len && (top == NO_PLACE || is_under(pass, at, top))) set->ptr[at] = MS_NO_NODE;
  }
}

/* The next read of any part of a binding; `stored` is set when a later store still reaches it. */
static MsNode live_next_use(const MsLivePass *pass, const MsLiveSet *set, uint32_t binding, bool *stored) {
  const uint32_t *root = live_place_map_get(&pass->roots, binding);
  MsNode best = MS_NO_NODE;
  for (uint32_t at = root != NULL ? *root : NO_PLACE; at != NO_PLACE; at = pass->places.ptr[at].next) {
    if (at >= set->len || set->ptr[at] == MS_NO_NODE) continue;
    if (pass->places.ptr[at].name == MS_LIVE_STORE) *stored = true;
    else if (set->ptr[at] < best) best = set->ptr[at];
  }
  return best;
}

static void live_record(MsLivePass *pass, MsNode node, uint32_t binding, uint32_t place, MsLiveSet *live) {
  if (pass->out != NULL && pass->gathering == 0) {
    bool stored = false;
    const MsNode next = live_next_use(pass, live, binding, &stored);
    ms_live_map_put(&pass->out->uses, ms_live_key(node, binding), (MsUseLive){.next = next, .last = next == MS_NO_NODE, .stored = stored});
  }
  live_insert(live, place, node);
}

static void live_answer(MsLivePass *pass, MsNode at, const MsLiveSet *live) {
  if (pass->query_count == 0 || pass->gathering != 0) return;
  size_t lo = 0, hi = pass->query_count;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (pass->queries[pass->query_order[mid]].at < at) lo = mid + 1;
    else hi = mid;
  }
  for (size_t idx = lo; idx < pass->query_count && pass->queries[pass->query_order[idx]].at == at; idx++) {
    MsLiveQuery *q = &pass->queries[pass->query_order[idx]];
    bool stored = false;
    if (!q->live_after && live_next_use(pass, live, q->binding, &stored) != MS_NO_NODE) q->live_after = true;
  }
}

/* The place a field chain on a binding names (`a.b.c`), with `store` the write to it. */
static bool field_chain(MsLivePass *pass, const MsExpr *expr, bool store, const MsExpr **root, uint32_t *binding, uint32_t *place) {
  if (expr->kind == MS_E_NAME) {
    if (!ms_bind_of(pass->facts, expr->id, binding)) return false;
    *root = expr;
    *place = place_of(pass, *binding);
    return true;
  }
  if (expr->kind != MS_E_MEMBER || !field_chain(pass, expr->u.member.left, false, root, binding, place)) return false;
  *place = part_of(pass, *place, expr->u.member.name);
  if (store) *place = part_of(pass, *place, MS_LIVE_STORE);
  return true;
}

static MsLiveSet live_block(MsLivePass *pass, MsStmts body, MsLiveSet live);

static void live_expr(MsLivePass *pass, const MsExpr *expr, MsLiveSet *live) {
  live_answer(pass, expr->id, live);
  uint32_t binding = 0;
  switch ((MsExprKind)expr->kind) {
  case MS_E_NUMBER: case MS_E_BOOL: case MS_E_VOID:
    return;
  case MS_E_TEXT:
    for (uint32_t i = expr->u.text.len; i > 0; i--) {
      if (expr->u.text.ptr[i - 1].expr != NULL) live_expr(pass, expr->u.text.ptr[i - 1].expr, live);
    }
    return;
  case MS_E_NAME:
    if (ms_bind_of(pass->facts, expr->id, &binding)) live_record(pass, expr->id, binding, place_of(pass, binding), live);
    return;
  case MS_E_MEMBER: {
    const MsExpr *root = NULL;
    uint32_t place = 0;
    if (field_chain(pass, expr, false, &root, &binding, &place)) live_record(pass, root->id, binding, place, live);
    else live_expr(pass, expr->u.member.left, live);
    return;
  }
  case MS_E_APPLY:
    if (expr->u.apply.value != NULL) live_expr(pass, expr->u.apply.value, live);
    live_expr(pass, expr->u.apply.left, live);
    return;
  case MS_E_INDEX:
    live_expr(pass, expr->u.bin.right, live);
    live_expr(pass, expr->u.bin.left, live);
    return;
  case MS_E_PROBE: case MS_E_UNARY:
    live_expr(pass, expr->u.bin.left, live);
    return;
  case MS_E_LIST:
    for (uint32_t i = expr->u.list.len; i > 0; i--) live_expr(pass, expr->u.list.ptr[i - 1], live);
    return;
  case MS_E_MAP:
    for (uint32_t i = expr->u.map.len; i > 0; i--) {
      live_expr(pass, expr->u.map.ptr[i - 1].value, live);
      live_expr(pass, expr->u.map.ptr[i - 1].key, live);
    }
    return;
  case MS_E_BINARY:
    if (expr->op == MS_B_AND || expr->op == MS_B_OR) {
      MsLiveSet skipped = live_clone(pass, live);
      live_expr(pass, expr->u.bin.right, live);
      live_join(live, &skipped);
      live_end(pass, &skipped);
    } else live_expr(pass, expr->u.bin.right, live);
    live_expr(pass, expr->u.bin.left, live);
    return;
  case MS_E_LAMBDA: {
    MsBindIdList captures = ms_bind_captures(pass->facts, expr);
    MsLiveSet captured = pass->borrow_mode ? live_clone(pass, live) : (MsLiveSet){0};
    for (size_t i = 0; i < captures.len; i++) live_insert(&captured, place_of(pass, captures.ptr[i]), expr->id);
    const MsLiveSet saved_exit = pass->exit;
    const MsLiveStack saved_breaks = pass->breaks, saved_continues = pass->continues;
    pass->exit = live_clone(pass, &captured);
    pass->breaks = (MsLiveStack){0};
    pass->continues = (MsLiveStack){0};
    MsLiveSet inner = live_block(pass, expr->u.lambda.body, captured);
    live_end(pass, &inner);
    live_end(pass, &pass->exit);
    free_live_stack(&pass->breaks);
    free_live_stack(&pass->continues);
    pass->exit = saved_exit;
    pass->breaks = saved_breaks;
    pass->continues = saved_continues;
    for (size_t i = 0; i < captures.len; i++) live_record(pass, expr->id, captures.ptr[i], place_of(pass, captures.ptr[i]), live);
    ms_bind_id_list_free(&captures);
    return;
  }
  case MS_E_CALL: {
    if (pass->borrow_mode && expr->u.call.callee->kind == MS_E_NAME &&
        ms_bind_of(pass->facts, expr->u.call.callee->id, &binding)) {
      live_insert(live, place_of(pass, binding), expr->id);
    }
    const MsExpr *callee = expr->u.call.callee;
    const uint32_t count = expr->u.call.args.len;
    const bool store = count == 2 && callee->kind == MS_E_MEMBER &&
                       ms_span_is_text(ms_names_span(pass->names, callee->u.member.name), MS_INDEX_SET) &&
                       ms_own_member_root(expr->u.call.args.ptr[0].value)->kind == MS_E_NAME;
    for (uint32_t i = 0; i < count; i++) live_expr(pass, expr->u.call.args.ptr[store ? i : count - 1 - i].value, live);
    live_expr(pass, callee, live);
    return;
  }
  case MS_E_MATCH: {
    MsLiveSet after = live_clone(pass, live), joined = {0};
    for (uint32_t i = expr->u.match.arms.len; i > 0; i--) {
      const MsArm *arm = expr->u.match.arms.ptr[i - 1];
      MsLiveSet arm_live = live_clone(pass, &after);
      if (arm->value != NULL) live_expr(pass, arm->value, &arm_live);
      arm_live = live_block(pass, arm->body, arm_live);
      for (uint32_t at = 0; at < arm->bindings.len; at++) remove_group(pass, &arm_live, arm->bindings.ptr[at].id, NO_PLACE);
      live_join(&joined, &arm_live);
      live_end(pass, &arm_live);
    }
    live_end(pass, &after);
    live_end(pass, live);
    *live = joined;
    live_expr(pass, expr->u.match.scrutinee, live);
    return;
  }
  }
}

typedef struct PatternLive { MsLivePass *pass; MsLiveSet *live; bool keep; } PatternLive;

static void on_pattern_name(void *ctx, const MsPattern *name) {
  PatternLive *pl = ctx;
  uint32_t binding = 0;
  if (!ms_bind_of(pl->pass->facts, name->id, &binding)) return;
  if (pl->keep) live_insert(pl->live, place_of(pl->pass, binding), name->id);
  else remove_group(pl->pass, pl->live, binding, NO_PLACE);
}

static void walk_pattern_live(MsLivePass *pass, const MsPattern *pattern, MsLiveSet *live, bool keep) {
  PatternLive pl = {.pass = pass, .live = live, .keep = keep};
  ms_walk_pattern(pattern, on_pattern_name, &pl);
}

static MsLiveSet looping(MsLivePass *pass, const MsExpr *cond, const MsExpr *iter, const MsStmt *each,
                         MsStmts body, MsLiveSet after) {
  MsLiveSet head = live_clone(pass, &after);
  uint32_t variable = 0;
  const bool has_var = each != NULL && ms_bind_of(pass->facts, each->id, &variable);
  for (int round = 0; round < 2; round++) {
    if (round == 0) pass->gathering++;
    else if (pass->gathering != 0) break;
    ms_live_stack_push(&pass->breaks, live_clone(pass, &after));
    MsLiveSet body_end = live_clone(pass, &head);
    if (pass->borrow_mode && has_var) live_insert(&body_end, place_of(pass, variable), each->id);
    ms_live_stack_push(&pass->continues, live_clone(pass, &body_end));
    MsLiveSet entry = live_block(pass, body, body_end), popped = {0};
    if (ms_live_stack_pop(&pass->continues, &popped)) live_end(pass, &popped);
    if (ms_live_stack_pop(&pass->breaks, &popped)) live_end(pass, &popped);
    if (has_var) remove_group(pass, &entry, variable, NO_PLACE);
    live_join(&entry, &after);
    if (cond != NULL) live_expr(pass, cond, &entry);
    live_join(&head, &entry);
    live_end(pass, &entry);
    if (round == 0) pass->gathering--;
  }
  live_end(pass, &after);
  if (iter != NULL) live_expr(pass, iter, &head);
  return head;
}

static MsLiveSet walk_live_stmt(MsLivePass *pass, const MsStmt *stmt, MsLiveSet live) {
  uint32_t binding = 0;
  switch ((MsStmtKind)stmt->kind) {
  case MS_S_BIND:
    walk_pattern_live(pass, stmt->u.bind.pattern, &live, false);
    live_expr(pass, stmt->u.bind.value, &live);
    return live;
  case MS_S_ASSIGN: {
    live_answer(pass, stmt->id, &live);
    const MsExpr *target = stmt->u.assign.target, *root = NULL;
    uint32_t place = 0;
    if (!stmt->u.assign.member_target) {
      if (ms_bind_of(pass->facts, stmt->id, &binding)) {
        if (pass->borrow_mode) live_insert(&live, place_of(pass, binding), stmt->id);
        else remove_group(pass, &live, binding, NO_PLACE);
      }
    } else if (target->kind == MS_E_MEMBER && field_chain(pass, target, true, &root, &binding, &place)) {
      remove_group(pass, &live, binding, pass->places.ptr[place].parent);
      live_record(pass, root->id, binding, place, &live);
      if (pass->borrow_mode) live_insert(&live, place_of(pass, binding), stmt->id); /* writing a field writes through a borrow */
    } else live_expr(pass, target, &live);
    live_expr(pass, stmt->u.assign.value, &live);
    return live;
  }
  case MS_S_CALL: live_expr(pass, stmt->u.expr, &live); return live;
  case MS_S_RETURN:
    live_end(pass, &live);
    live = live_clone(pass, &pass->exit);
    if (stmt->u.expr != NULL) live_expr(pass, stmt->u.expr, &live);
    return live;
  case MS_S_BREAK:
    live_end(pass, &live);
    return pass->breaks.len == 0 ? (MsLiveSet){0} : live_clone(pass, &pass->breaks.ptr[pass->breaks.len - 1]);
  case MS_S_CONTINUE:
    live_end(pass, &live);
    return pass->continues.len == 0 ? (MsLiveSet){0} : live_clone(pass, &pass->continues.ptr[pass->continues.len - 1]);
  case MS_S_IF: {
    MsLiveSet body_live = live_clone(pass, &live);
    if (pass->borrow_mode && stmt->u.branch.is_mutable) walk_pattern_live(pass, stmt->u.branch.binding, &body_live, true);
    MsLiveSet joined = live_block(pass, stmt->u.branch.body, body_live);
    walk_pattern_live(pass, stmt->u.branch.binding, &joined, false);
    MsLiveSet other = live_block(pass, stmt->u.branch.else_body, live);
    live_join(&joined, &other);
    live_end(pass, &other);
    live_expr(pass, stmt->u.branch.cond, &joined);
    return joined;
  }
  case MS_S_WHILE: return looping(pass, stmt->u.loop.cond, NULL, NULL, stmt->u.loop.body, live);
  case MS_S_FOR:   return looping(pass, NULL, stmt->u.each.iter, stmt, stmt->u.each.body, live);
  }
  return live;
}

static MsLiveSet live_block(MsLivePass *pass, MsStmts body, MsLiveSet live) {
  for (uint32_t i = body.len; i > 0; i--) live = walk_live_stmt(pass, body.ptr[i - 1], live);
  return live;
}

static void run_live_walk(MsLivePass *pass, MsStmts body) {
  MsLiveSet end = live_block(pass, body, (MsLiveSet){0});
  live_end(pass, &end);
  free_live_stack(&pass->breaks);
  free_live_stack(&pass->continues);
  live_end(pass, &pass->exit);
  free_live_stack(&pass->spare);
  live_place_list_free(&pass->places);
  live_place_map_free(&pass->roots);
  live_place_map_free(&pass->parts);
}

MsLiveness ms_live_compute(const MsFacts *facts, const MsNames *names, MsStmts body) {
  MsLiveness out = {0};
  MsLivePass pass = {.facts = facts, .names = names, .out = &out};
  run_live_walk(&pass, body);
  return out;
}

static int64_t cmp_query(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  const MsLiveQuery *queries = (const MsLiveQuery *)(const void *)env;
  const uint32_t ia = *(const uint32_t *)(const void *)a, ib = *(const uint32_t *)(const void *)b;
  return queries[ia].at < queries[ib].at ? -1 : queries[ia].at > queries[ib].at;
}

void ms_live_compute_queries(const MsFacts *facts, const MsNames *names, MsStmts body, MsLiveQuery *queries,
                             size_t query_count) {
  if (query_count == 0) return;
  MsArena arena = ms_arena_new();
  uint32_t *order = MS_ARENA_NEW_ARRAY(&arena, uint32_t, query_count);
  for (size_t i = 0; i < query_count; i++) { queries[i].live_after = false; order[i] = (uint32_t)i; }
  ms_sort((uint8_t *)(void *)order, query_count, sizeof *order, cmp_query, (uint8_t *)(void *)queries);
  MsLivePass pass = {.facts = facts, .names = names, .queries = queries,
                     .query_order = order, .query_count = query_count, .borrow_mode = true};
  run_live_walk(&pass, body);
  ms_arena_free(&arena);
}

void ms_liveness_free(MsLiveness *liveness) { ms_live_map_free(&liveness->uses); }
