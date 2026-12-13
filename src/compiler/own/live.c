/* compiler/own/live.c: backward liveness of local bindings. Each (binding, field path) gets a number per body; a live set
 * is an array of next uses indexed by it. */
#include "compiler/own/own_internal.h"
#include "base/sort.h"
#include "compiler/syntax/parse.h"

#define MS_LIVE_STORE ((MsName)UINT32_MAX)
#define NO_PLACE UINT32_MAX

typedef struct LivePlace { uint32_t parent, next; MsName name; } LivePlace;
MS_LIST_DEFINE(LivePlaceList, live_place_list, LivePlace)
MS_MAP_DEFINE(LivePlaceMap, live_place_map, uint64_t, uint32_t, ms_hash_u64_key, ms_equal_u64_key)
MS_LIST_DEFINE(MsLiveSet, ms_live_set, MsNode)
MS_LIST_DEFINE(MsLiveStack, ms_live_stack, MsLiveSet)

typedef struct MsLivePass {
  const MsFacts *facts; const MsNames *names; MsLiveness *out;
  MsLiveQuery *queries; const uint32_t *query_order; size_t query_count;
  bool borrow_mode; uint32_t gathering;
  MsLiveStack breaks, continues, spare; MsLiveSet exit;
  LivePlaceList places; LivePlaceMap roots, parts;
} MsLivePass;

static uint32_t place_of(MsLivePass *p, uint32_t binding) {
  const uint32_t *k = live_place_map_get(&p->roots, binding);
  if (k != NULL) return *k;
  const uint32_t id = (uint32_t)p->places.len;
  live_place_list_push(&p->places, (LivePlace){.parent = NO_PLACE, .next = NO_PLACE});
  live_place_map_put(&p->roots, binding, id);
  return id;
}

static uint32_t part_of(MsLivePass *p, uint32_t parent, MsName name) {
  const uint64_t key = ((uint64_t)parent << 32) | name;
  const uint32_t *k = live_place_map_get(&p->parts, key);
  if (k != NULL) return *k;
  uint32_t root = parent;
  while (p->places.ptr[root].parent != NO_PLACE) root = p->places.ptr[root].parent;
  const uint32_t id = (uint32_t)p->places.len;
  live_place_list_push(&p->places, (LivePlace){.parent = parent, .next = p->places.ptr[root].next, .name = name});
  p->places.ptr[root].next = id;
  live_place_map_put(&p->parts, key, id);
  return id;
}

static bool is_under(const MsLivePass *p, uint32_t place, uint32_t top) {
  for (; place != NO_PLACE; place = p->places.ptr[place].parent) if (place == top) return true;
  return false;
}

static MsLiveSet live_clone(MsLivePass *p, const MsLiveSet *set) {
  MsLiveSet copy = {0};
  if (ms_live_stack_pop(&p->spare, &copy)) copy.len = 0;
  if (set->len != 0) __builtin_memcpy(ms_live_set_extend(&copy, set->len), set->ptr, set->len * sizeof *set->ptr);
  return copy;
}
static void free_live_stack(MsLiveStack *s) { for (size_t i = 0; i < s->len; i++) ms_live_set_free(&s->ptr[i]); ms_live_stack_free(s); }
static void live_end(MsLivePass *p, MsLiveSet *set) { if (set->ptr != NULL) ms_live_stack_push(&p->spare, *set); *set = (MsLiveSet){0}; }

static void live_insert(MsLiveSet *set, uint32_t place, MsNode node) {
  if (place >= set->len) {
    const size_t n = place + 1 - set->len;
    MsNode *room = ms_live_set_extend(set, n);
    for (size_t i = 0; i < n; i++) room[i] = MS_NO_NODE;
  }
  set->ptr[place] = node;
}

static void live_join(MsLiveSet *into, const MsLiveSet *from) {
  if (from->len > into->len) live_insert(into, (uint32_t)from->len - 1, MS_NO_NODE);
  for (size_t i = 0; i < from->len; i++) if (from->ptr[i] < into->ptr[i]) into->ptr[i] = from->ptr[i];
}

static void remove_group(const MsLivePass *p, MsLiveSet *set, uint32_t binding, uint32_t top) {
  const uint32_t *root = live_place_map_get(&p->roots, binding);
  for (uint32_t at = root != NULL ? *root : NO_PLACE; at != NO_PLACE; at = p->places.ptr[at].next) {
    if (at < set->len && (top == NO_PLACE || is_under(p, at, top))) set->ptr[at] = MS_NO_NODE;
  }
}

static MsNode live_next_use(const MsLivePass *p, const MsLiveSet *set, uint32_t binding, bool *stored) {
  const uint32_t *root = live_place_map_get(&p->roots, binding);
  MsNode best = MS_NO_NODE;
  for (uint32_t at = root != NULL ? *root : NO_PLACE; at != NO_PLACE; at = p->places.ptr[at].next) {
    if (at >= set->len || set->ptr[at] == MS_NO_NODE) continue;
    if (p->places.ptr[at].name == MS_LIVE_STORE) *stored = true;
    else if (set->ptr[at] < best) best = set->ptr[at];
  }
  return best;
}

static void live_record(MsLivePass *p, MsNode node, uint32_t binding, uint32_t place, MsLiveSet *live) {
  if (p->out != NULL && p->gathering == 0) {
    bool stored = false;
    const MsNode next = live_next_use(p, live, binding, &stored);
    ms_live_map_put(&p->out->uses, ms_live_key(node, binding), (MsUseLive){.next = next, .last = next == MS_NO_NODE, .stored = stored});
  }
  live_insert(live, place, node);
}

static void live_answer(MsLivePass *p, MsNode at, const MsLiveSet *live) {
  if (p->query_count == 0 || p->gathering != 0) return;
  size_t lo = 0, hi = p->query_count;
  while (lo < hi) { const size_t mid = lo + (hi - lo) / 2; if (p->queries[p->query_order[mid]].at < at) lo = mid + 1; else hi = mid; }
  for (size_t i = lo; i < p->query_count && p->queries[p->query_order[i]].at == at; i++) {
    MsLiveQuery *q = &p->queries[p->query_order[i]];
    bool stored = false;
    if (!q->live_after && live_next_use(p, live, q->binding, &stored) != MS_NO_NODE) q->live_after = true;
  }
}

static bool field_chain(MsLivePass *p, const MsExpr *e, bool store, const MsExpr **root, uint32_t *binding, uint32_t *place) {
  if (e->kind == MS_E_NAME) {
    if (!ms_bind_of(p->facts, e->id, binding)) return false;
    *root = e; *place = place_of(p, *binding);
    return true;
  }
  if (e->kind != MS_E_MEMBER || !field_chain(p, e->u.member.left, false, root, binding, place)) return false;
  *place = part_of(p, *place, e->u.member.name);
  if (store) *place = part_of(p, *place, MS_LIVE_STORE);
  return true;
}

static MsLiveSet live_block(MsLivePass *p, MsStmts body, MsLiveSet live);

static void live_expr(MsLivePass *p, const MsExpr *e, MsLiveSet *live) {
  live_answer(p, e->id, live);
  uint32_t b = 0;
  switch ((MsExprKind)e->kind) {
  case MS_E_NUMBER: case MS_E_BOOL: case MS_E_VOID: return;
  case MS_E_TEXT: for (uint32_t i = e->u.text.len; i > 0; i--) if (e->u.text.ptr[i - 1].expr != NULL) live_expr(p, e->u.text.ptr[i - 1].expr, live); return;
  case MS_E_NAME: if (ms_bind_of(p->facts, e->id, &b)) live_record(p, e->id, b, place_of(p, b), live); return;
  case MS_E_MEMBER: {
    const MsExpr *root = NULL; uint32_t place = 0;
    if (field_chain(p, e, false, &root, &b, &place)) live_record(p, root->id, b, place, live);
    else live_expr(p, e->u.member.left, live);
    return;
  }
  case MS_E_APPLY: if (e->u.apply.value != NULL) live_expr(p, e->u.apply.value, live); live_expr(p, e->u.apply.left, live); return;
  case MS_E_INDEX: live_expr(p, e->u.bin.right, live); live_expr(p, e->u.bin.left, live); return;
  case MS_E_PROBE: case MS_E_UNARY: live_expr(p, e->u.bin.left, live); return;
  case MS_E_LIST: for (uint32_t i = e->u.list.len; i > 0; i--) live_expr(p, e->u.list.ptr[i - 1], live); return;
  case MS_E_MAP: for (uint32_t i = e->u.map.len; i > 0; i--) { live_expr(p, e->u.map.ptr[i - 1].value, live); live_expr(p, e->u.map.ptr[i - 1].key, live); } return;
  case MS_E_BINARY:
    if (e->op == MS_B_AND || e->op == MS_B_OR) {
      MsLiveSet skipped = live_clone(p, live); live_expr(p, e->u.bin.right, live); live_join(live, &skipped); live_end(p, &skipped);
    } else live_expr(p, e->u.bin.right, live);
    live_expr(p, e->u.bin.left, live);
    return;
  case MS_E_LAMBDA: {
    MsBindIdList caps = ms_bind_captures(p->facts, e);
    MsLiveSet cap = p->borrow_mode ? live_clone(p, live) : (MsLiveSet){0};
    for (size_t i = 0; i < caps.len; i++) live_insert(&cap, place_of(p, caps.ptr[i]), e->id);
    const MsLiveSet saved_exit = p->exit; const MsLiveStack sb = p->breaks, sc = p->continues;
    p->exit = live_clone(p, &cap); p->breaks = (MsLiveStack){0}; p->continues = (MsLiveStack){0};
    MsLiveSet inner = live_block(p, e->u.lambda.body, cap);
    live_end(p, &inner); live_end(p, &p->exit); free_live_stack(&p->breaks); free_live_stack(&p->continues);
    p->exit = saved_exit; p->breaks = sb; p->continues = sc;
    for (size_t i = 0; i < caps.len; i++) live_record(p, e->id, caps.ptr[i], place_of(p, caps.ptr[i]), live);
    ms_bind_id_list_free(&caps);
    return;
  }
  case MS_E_CALL: {
    const MsExpr *callee = e->u.call.callee; const uint32_t cnt = e->u.call.args.len;
    if (p->borrow_mode && callee->kind == MS_E_NAME && ms_bind_of(p->facts, callee->id, &b)) live_insert(live, place_of(p, b), e->id);
    const bool store = cnt == 2 && callee->kind == MS_E_MEMBER && ms_span_is_text(ms_names_span(p->names, callee->u.member.name), MS_INDEX_SET) &&
                       ms_own_member_root(e->u.call.args.ptr[0].value)->kind == MS_E_NAME;
    for (uint32_t i = 0; i < cnt; i++) live_expr(p, e->u.call.args.ptr[store ? i : cnt - 1 - i].value, live);
    live_expr(p, callee, live);
    return;
  }
  case MS_E_MATCH: {
    MsLiveSet after = live_clone(p, live), joined = {0};
    for (uint32_t i = e->u.match.arms.len; i > 0; i--) {
      const MsArm *arm = e->u.match.arms.ptr[i - 1];
      MsLiveSet al = live_clone(p, &after);
      if (arm->value != NULL) live_expr(p, arm->value, &al);
      al = live_block(p, arm->body, al);
      for (uint32_t at = 0; at < arm->bindings.len; at++) remove_group(p, &al, arm->bindings.ptr[at].id, NO_PLACE);
      live_join(&joined, &al); live_end(p, &al);
    }
    live_end(p, &after); live_end(p, live); *live = joined;
    live_expr(p, e->u.match.scrutinee, live);
    return;
  }
  }
}

typedef struct PatLive { MsLivePass *p; MsLiveSet *live; bool keep; } PatLive;
static void on_pat_name(void *ctx, const MsPattern *n) {
  PatLive *pl = ctx; uint32_t b = 0;
  if (!ms_bind_of(pl->p->facts, n->id, &b)) return;
  if (pl->keep) live_insert(pl->live, place_of(pl->p, b), n->id);
  else remove_group(pl->p, pl->live, b, NO_PLACE);
}
static void walk_pat(MsLivePass *p, const MsPattern *pat, MsLiveSet *live, bool keep) {
  ms_walk_pattern(pat, on_pat_name, &(PatLive){p, live, keep});
}

static MsLiveSet looping(MsLivePass *p, const MsExpr *cond, const MsExpr *iter, const MsStmt *each, MsStmts body, MsLiveSet after) {
  MsLiveSet head = live_clone(p, &after); uint32_t var = 0;
  const bool has_var = each != NULL && ms_bind_of(p->facts, each->id, &var);
  for (int round = 0; round < 2; round++) {
    if (round == 0) p->gathering++;
    else if (p->gathering != 0) break;
    ms_live_stack_push(&p->breaks, live_clone(p, &after));
    MsLiveSet bend = live_clone(p, &head);
    if (p->borrow_mode && has_var) live_insert(&bend, place_of(p, var), each->id);
    ms_live_stack_push(&p->continues, live_clone(p, &bend));
    MsLiveSet entry = live_block(p, body, bend), pop = {0};
    if (ms_live_stack_pop(&p->continues, &pop)) live_end(p, &pop);
    if (ms_live_stack_pop(&p->breaks, &pop)) live_end(p, &pop);
    if (has_var) remove_group(p, &entry, var, NO_PLACE);
    live_join(&entry, &after);
    if (cond != NULL) live_expr(p, cond, &entry);
    live_join(&head, &entry); live_end(p, &entry);
    if (round == 0) p->gathering--;
  }
  live_end(p, &after);
  if (iter != NULL) live_expr(p, iter, &head);
  return head;
}

static MsLiveSet walk_live_stmt(MsLivePass *p, const MsStmt *s, MsLiveSet live) {
  uint32_t b = 0;
  switch ((MsStmtKind)s->kind) {
  case MS_S_BIND: walk_pat(p, s->u.bind.pattern, &live, false); live_expr(p, s->u.bind.value, &live); return live;
  case MS_S_ASSIGN: {
    live_answer(p, s->id, &live);
    const MsExpr *target = s->u.assign.target, *root = NULL; uint32_t place = 0;
    if (!s->u.assign.member_target) {
      if (ms_bind_of(p->facts, s->id, &b)) { if (p->borrow_mode) live_insert(&live, place_of(p, b), s->id); else remove_group(p, &live, b, NO_PLACE); }
    } else if (target->kind == MS_E_MEMBER && field_chain(p, target, true, &root, &b, &place)) {
      remove_group(p, &live, b, p->places.ptr[place].parent);
      live_record(p, root->id, b, place, &live);
      if (p->borrow_mode) live_insert(&live, place_of(p, b), s->id);
    } else live_expr(p, target, &live);
    live_expr(p, s->u.assign.value, &live);
    return live;
  }
  case MS_S_CALL: live_expr(p, s->u.expr, &live); return live;
  case MS_S_RETURN: live_end(p, &live); live = live_clone(p, &p->exit); if (s->u.expr != NULL) live_expr(p, s->u.expr, &live); return live;
  case MS_S_BREAK: live_end(p, &live); return p->breaks.len == 0 ? (MsLiveSet){0} : live_clone(p, &p->breaks.ptr[p->breaks.len - 1]);
  case MS_S_CONTINUE: live_end(p, &live); return p->continues.len == 0 ? (MsLiveSet){0} : live_clone(p, &p->continues.ptr[p->continues.len - 1]);
  case MS_S_IF: {
    MsLiveSet bl = live_clone(p, &live);
    if (p->borrow_mode && s->u.branch.is_mutable) walk_pat(p, s->u.branch.binding, &bl, true);
    MsLiveSet joined = live_block(p, s->u.branch.body, bl);
    walk_pat(p, s->u.branch.binding, &joined, false);
    MsLiveSet other = live_block(p, s->u.branch.else_body, live);
    live_join(&joined, &other); live_end(p, &other);
    live_expr(p, s->u.branch.cond, &joined);
    return joined;
  }
  case MS_S_WHILE: return looping(p, s->u.loop.cond, NULL, NULL, s->u.loop.body, live);
  case MS_S_FOR:   return looping(p, NULL, s->u.each.iter, s, s->u.each.body, live);
  }
  return live;
}

static MsLiveSet live_block(MsLivePass *p, MsStmts body, MsLiveSet live) {
  for (uint32_t i = body.len; i > 0; i--) live = walk_live_stmt(p, body.ptr[i - 1], live);
  return live;
}

static void run_live_walk(MsLivePass *p, MsStmts body) {
  MsLiveSet end = live_block(p, body, (MsLiveSet){0});
  live_end(p, &end); free_live_stack(&p->breaks); free_live_stack(&p->continues); live_end(p, &p->exit);
  free_live_stack(&p->spare); live_place_list_free(&p->places); live_place_map_free(&p->roots); live_place_map_free(&p->parts);
}

MsLiveness ms_live_compute(const MsFacts *facts, const MsNames *names, MsStmts body) {
  MsLiveness out = {0};
  MsLivePass p = {.facts = facts, .names = names, .out = &out};
  run_live_walk(&p, body);
  return out;
}

static int64_t cmp_query(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  const MsLiveQuery *q = (const MsLiveQuery *)(const void *)env;
  const uint32_t ia = *(const uint32_t *)(const void *)a, ib = *(const uint32_t *)(const void *)b;
  return q[ia].at < q[ib].at ? -1 : q[ia].at > q[ib].at;
}

void ms_live_compute_queries(const MsFacts *facts, const MsNames *names, MsStmts body, MsLiveQuery *queries, size_t query_count) {
  if (query_count == 0) return;
  MsArena arena = ms_arena_new();
  uint32_t *order = MS_ARENA_NEW_ARRAY(&arena, uint32_t, query_count);
  for (size_t i = 0; i < query_count; i++) { queries[i].live_after = false; order[i] = (uint32_t)i; }
  ms_sort((uint8_t *)(void *)order, query_count, sizeof *order, cmp_query, (uint8_t *)(void *)queries);
  MsLivePass p = {.facts = facts, .names = names, .queries = queries, .query_order = order, .query_count = query_count, .borrow_mode = true};
  run_live_walk(&p, body);
  ms_arena_free(&arena);
}

void ms_liveness_free(MsLiveness *liveness) { ms_live_map_free(&liveness->uses); }
