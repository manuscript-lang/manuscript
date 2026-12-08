/* compiler/own/live.c: backward liveness of local bindings and live-place set operations. */
#include "compiler/own/own_internal.h"

#include "base/sort.h"
#include "compiler/syntax/parse.h"

#define MS_LIVE_STORE ((MsName)UINT32_MAX)

typedef struct MsLivePath {
  const MsName *names;
  uint32_t len;
} MsLivePath;

typedef struct MsLiveEntry {
  uint32_t key;
  MsLivePath path;
  MsNode node;
} MsLiveEntry;

MS_LIST_DEFINE(MsLiveSet, ms_live_set, MsLiveEntry)
MS_LIST_DEFINE(MsLiveStack, ms_live_stack, MsLiveSet)

typedef struct MsLivePass {
  const MsFacts *facts;
  MsArena *arena;
  const MsNames *names;
  MsLiveness *out;
  MsLiveQuery *queries;
  const uint32_t *query_order;
  size_t query_count;
  bool borrow_mode;
  MsLiveStack breaks;
  MsLiveStack continues;
  MsLiveSet exit;
} MsLivePass;

static const MsLivePath no_path = {0};

static MsLiveSet live_clone(const MsLiveSet *set) {
  MsLiveSet copy = {0};
  if (set->len != 0) {
    MsLiveEntry *room = ms_live_set_extend(&copy, set->len);
    for (size_t i = 0; i < set->len; i++) {
      room[i] = set->ptr[i];
    }
  }
  return copy;
}

static size_t group_start(const MsLiveSet *set, uint32_t key) {
  size_t low = 0;
  size_t high = set->len;
  while (low < high) {
    const size_t mid = low + (high - low) / 2;
    if (set->ptr[mid].key < key) {
      low = mid + 1;
    } else {
      high = mid;
    }
  }
  return low;
}

static size_t group_end(const MsLiveSet *set, uint32_t key, size_t start) {
  size_t end = start;
  while (end < set->len && set->ptr[end].key == key) {
    end++;
  }
  return end;
}

static bool same_path(MsLivePath a, MsLivePath b) {
  if (a.len != b.len) {
    return false;
  }
  for (uint32_t i = 0; i < a.len; i++) {
    if (a.names[i] != b.names[i]) {
      return false;
    }
  }
  return true;
}

static bool related(MsLivePath a, MsLivePath b) {
  const uint32_t shared = a.len < b.len ? a.len : b.len;
  for (uint32_t i = 0; i < shared; i++) {
    if (a.names[i] != b.names[i]) {
      return false;
    }
  }
  return true;
}

static bool find_entry(const MsLiveSet *set, uint32_t key, MsLivePath path, size_t *at) {
  const size_t start = group_start(set, key);
  const size_t end = group_end(set, key, start);
  for (size_t i = start; i < end; i++) {
    if (same_path(set->ptr[i].path, path)) {
      *at = i;
      return true;
    }
  }
  *at = end;
  return false;
}

static MsLiveEntry *open_slot(MsLiveSet *set, size_t at) {
  (void)ms_live_set_extend(set, 1);
  for (size_t i = set->len - 1; i > at; i--) {
    set->ptr[i] = set->ptr[i - 1];
  }
  return &set->ptr[at];
}

static void live_insert(MsLiveSet *set, uint32_t key, MsLivePath path, MsNode node) {
  size_t at = 0;
  if (find_entry(set, key, path, &at)) {
    set->ptr[at].node = node;
    return;
  }
  *open_slot(set, at) = (MsLiveEntry){.key = key, .path = path, .node = node};
}

static void live_join(MsLiveSet *into, const MsLiveSet *from) {
  if (into->len == 0) {
    MsLiveSet copy = live_clone(from);
    ms_live_set_free(into);
    *into = copy;
    return;
  }
  for (size_t i = 0; i < from->len; i++) {
    const MsLiveEntry *entry = &from->ptr[i];
    size_t at = 0;
    if (!find_entry(into, entry->key, entry->path, &at)) {
      *open_slot(into, at) = *entry;
    } else if (entry->node < into->ptr[at].node) {
      into->ptr[at].node = entry->node;
    }
  }
}

static void remove_group(MsLiveSet *set, uint32_t key, const MsLivePath *prefix) {
  const size_t start = group_start(set, key);
  const size_t end = group_end(set, key, start);
  size_t kept = start;
  for (size_t i = start; i < end; i++) {
    if (prefix != NULL && !(set->ptr[i].path.len >= prefix->len && related(set->ptr[i].path, *prefix))) {
      set->ptr[kept++] = set->ptr[i];
    }
  }
  for (size_t i = end; i < set->len; i++) {
    set->ptr[kept++] = set->ptr[i];
  }
  set->len = kept;
}

static bool live_stored_later(const MsLiveSet *set, uint32_t key) {
  const size_t start = group_start(set, key);
  const size_t end = group_end(set, key, start);
  for (size_t i = start; i < end; i++) {
    const MsLivePath path = set->ptr[i].path;
    if (path.len > 0 && path.names[path.len - 1] == MS_LIVE_STORE) {
      return true;
    }
  }
  return false;
}

static MsNode live_next_use(const MsLiveSet *set, uint32_t key, MsLivePath path) {
  const size_t start = group_start(set, key);
  const size_t end = group_end(set, key, start);
  MsNode best = MS_NO_NODE;
  for (size_t i = start; i < end; i++) {
    const MsLiveEntry *entry = &set->ptr[i];
    if (!related(entry->path, path) ||
        (entry->path.len > 0 && entry->path.names[entry->path.len - 1] == MS_LIVE_STORE)) {
      continue;
    }
    if (entry->node < best) {
      best = entry->node;
    }
  }
  return best;
}

static void live_record(MsLivePass *pass, MsNode node, uint32_t binding, MsLivePath path, MsLiveSet *live) {
  if (pass->out != NULL) {
    const MsNode next = live_next_use(live, binding, no_path);
    ms_live_map_put(&pass->out->uses, ms_live_key(node, binding),
                    (MsUseLive){.next = next, .last = next == MS_NO_NODE, .stored = live_stored_later(live, binding)});
  }
  live_insert(live, binding, path, node);
}

static void live_answer(MsLivePass *pass, MsNode at, const MsLiveSet *live) {
  if (pass->query_count == 0) {
    return;
  }
  size_t lo = 0;
  size_t hi = pass->query_count;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (pass->queries[pass->query_order[mid]].at < at) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  for (size_t idx = lo; idx < pass->query_count && pass->queries[pass->query_order[idx]].at == at; idx++) {
    MsLiveQuery *q = &pass->queries[pass->query_order[idx]];
    if (!q->live_after && live_next_use(live, q->binding, no_path) != MS_NO_NODE) {
      q->live_after = true;
    }
  }
}

static bool field_chain(const MsFacts *facts, MsArena *arena, const MsExpr *expr, bool append_store,
                        const MsExpr **root, uint32_t *binding, MsLivePath *path) {
  uint32_t depth = 0;
  const MsExpr *at = expr;
  while (at->kind == MS_E_MEMBER) {
    depth++;
    at = at->u.member.left;
  }
  if (depth == 0 || at->kind != MS_E_NAME || !ms_bind_of(facts, at->id, binding)) {
    return false;
  }
  const uint32_t len = depth + (append_store ? 1u : 0u);
  MsName *names = MS_ARENA_NEW_ARRAY(arena, MsName, len);
  at = expr;
  for (uint32_t i = depth; i > 0; i--) {
    names[i - 1] = at->u.member.name;
    at = at->u.member.left;
  }
  if (append_store) {
    names[depth] = MS_LIVE_STORE;
  }
  *root = at;
  *path = (MsLivePath){.names = names, .len = len};
  return true;
}

static MsLiveSet live_block(MsLivePass *pass, MsStmts body, MsLiveSet live);

static void live_expr(MsLivePass *pass, const MsExpr *expr, MsLiveSet *live) {
  live_answer(pass, expr->id, live);
  uint32_t binding = 0;
  switch ((MsExprKind)expr->kind) {
  case MS_E_NUMBER:
  case MS_E_BOOL:
  case MS_E_VOID:
    return;
  case MS_E_TEXT:
    for (uint32_t i = expr->u.text.len; i > 0; i--) {
      if (expr->u.text.ptr[i - 1].expr != NULL) {
        live_expr(pass, expr->u.text.ptr[i - 1].expr, live);
      }
    }
    return;
  case MS_E_NAME:
    if (ms_bind_of(pass->facts, expr->id, &binding)) {
      live_record(pass, expr->id, binding, no_path, live);
    }
    return;
  case MS_E_MEMBER: {
    const MsExpr *root = NULL;
    MsLivePath path = {0};
    if (field_chain(pass->facts, pass->arena, expr, false, &root, &binding, &path)) {
      live_record(pass, root->id, binding, path, live);
      return;
    }
    live_expr(pass, expr->u.member.left, live);
    return;
  }
  case MS_E_APPLY:
    if (expr->u.apply.value != NULL) {
      live_expr(pass, expr->u.apply.value, live);
    }
    live_expr(pass, expr->u.apply.left, live);
    return;
  case MS_E_INDEX:
    live_expr(pass, expr->u.bin.right, live);
    live_expr(pass, expr->u.bin.left, live);
    return;
  case MS_E_PROBE:
  case MS_E_UNARY:
    live_expr(pass, expr->u.bin.left, live);
    return;
  case MS_E_LIST:
    for (uint32_t i = expr->u.list.len; i > 0; i--) {
      live_expr(pass, expr->u.list.ptr[i - 1], live);
    }
    return;
  case MS_E_MAP:
    for (uint32_t i = expr->u.map.len; i > 0; i--) {
      live_expr(pass, expr->u.map.ptr[i - 1].value, live);
      live_expr(pass, expr->u.map.ptr[i - 1].key, live);
    }
    return;
  case MS_E_BINARY:
    if (expr->op == MS_B_AND || expr->op == MS_B_OR) {
      MsLiveSet skipped = live_clone(live);
      live_expr(pass, expr->u.bin.right, live);
      live_join(live, &skipped);
      ms_live_set_free(&skipped);
    } else {
      live_expr(pass, expr->u.bin.right, live);
    }
    live_expr(pass, expr->u.bin.left, live);
    return;
  case MS_E_LAMBDA: {
    MsBindIdList captures = ms_bind_captures(pass->facts, expr);
    MsLiveSet captured = pass->borrow_mode ? live_clone(live) : (MsLiveSet){0};
    for (size_t i = 0; i < captures.len; i++) {
      live_insert(&captured, captures.ptr[i], no_path, expr->id);
    }
    const MsLiveSet saved_exit = pass->exit;
    const MsLiveStack saved_breaks = pass->breaks;
    const MsLiveStack saved_continues = pass->continues;
    pass->exit = live_clone(&captured);
    pass->breaks = (MsLiveStack){0};
    pass->continues = (MsLiveStack){0};
    MsLiveSet inner = live_block(pass, expr->u.lambda.body, captured);
    ms_live_set_free(&inner);
    ms_live_set_free(&pass->exit);
    pass->exit = saved_exit;
    pass->breaks = saved_breaks;
    pass->continues = saved_continues;
    for (size_t i = 0; i < captures.len; i++) {
      live_record(pass, expr->id, captures.ptr[i], no_path, live);
    }
    ms_bind_id_list_free(&captures);
    return;
  }
  case MS_E_CALL: {
    if (pass->borrow_mode && expr->u.call.callee->kind == MS_E_NAME &&
        ms_bind_of(pass->facts, expr->u.call.callee->id, &binding)) {
      live_insert(live, binding, no_path, expr->id);
    }
    const MsExpr *callee = expr->u.call.callee;
    const uint32_t count = expr->u.call.args.len;
    const bool store = count == 2 && callee->kind == MS_E_MEMBER &&
                       ms_span_is_text(ms_names_span(pass->names, callee->u.member.name), MS_INDEX_SET) &&
                       ms_own_member_root(expr->u.call.args.ptr[0].value)->kind == MS_E_NAME;
    for (uint32_t i = 0; i < count; i++) {
      live_expr(pass, expr->u.call.args.ptr[store ? i : count - 1 - i].value, live);
    }
    live_expr(pass, callee, live);
    return;
  }
  case MS_E_MATCH: {
    MsLiveSet after = live_clone(live);
    MsLiveSet joined = {0};
    for (uint32_t i = expr->u.match.arms.len; i > 0; i--) {
      const MsArm *arm = expr->u.match.arms.ptr[i - 1];
      MsLiveSet arm_live = live_clone(&after);
      if (arm->value != NULL) {
        live_expr(pass, arm->value, &arm_live);
      }
      arm_live = live_block(pass, arm->body, arm_live);
      for (uint32_t at = 0; at < arm->bindings.len; at++) {
        remove_group(&arm_live, arm->bindings.ptr[at].id, NULL);
      }
      live_join(&joined, &arm_live);
      ms_live_set_free(&arm_live);
    }
    ms_live_set_free(&after);
    ms_live_set_free(live);
    *live = joined;
    live_expr(pass, expr->u.match.scrutinee, live);
    return;
  }
  }
}

typedef struct PatternLive {
  MsLivePass *pass;
  MsLiveSet *live;
  bool keep;
} PatternLive;

static void on_pattern_name(void *ctx, const MsPattern *name) {
  PatternLive *pl = ctx;
  uint32_t binding = 0;
  if (!ms_bind_of(pl->pass->facts, name->id, &binding)) {
    return;
  }
  if (pl->keep) {
    live_insert(pl->live, binding, no_path, name->id);
  } else {
    remove_group(pl->live, binding, NULL);
  }
}

static void walk_pattern_live(MsLivePass *pass, const MsPattern *pattern, MsLiveSet *live, bool keep) {
  PatternLive pl = {.pass = pass, .live = live, .keep = keep};
  ms_walk_pattern(pattern, on_pattern_name, &pl);
}

static MsLiveSet looping(MsLivePass *pass, const MsExpr *cond, const MsExpr *iter, const MsStmt *each,
                         MsStmts body, MsLiveSet after) {
  MsLiveSet head = live_clone(&after);
  uint32_t variable = 0;
  const bool has_var = each != NULL && ms_bind_of(pass->facts, each->id, &variable);
  for (;;) {
    ms_live_stack_push(&pass->breaks, live_clone(&after));
    MsLiveSet body_end = live_clone(&head);
    if (pass->borrow_mode && has_var) {
      live_insert(&body_end, variable, no_path, each->id);
    }
    ms_live_stack_push(&pass->continues, live_clone(&body_end));
    MsLiveSet entry = live_block(pass, body, body_end);
    MsLiveSet popped = {0};
    if (ms_live_stack_pop(&pass->continues, &popped)) {
      ms_live_set_free(&popped);
    }
    if (ms_live_stack_pop(&pass->breaks, &popped)) {
      ms_live_set_free(&popped);
    }
    if (has_var) {
      remove_group(&entry, variable, NULL);
    }
    live_join(&entry, &after);
    if (cond != NULL) {
      live_expr(pass, cond, &entry);
    }
    const size_t before = head.len;
    live_join(&head, &entry);
    ms_live_set_free(&entry);
    if (head.len == before) {
      break;
    }
  }
  ms_live_set_free(&after);
  if (iter != NULL) {
    live_expr(pass, iter, &head);
  }
  return head;
}

static MsLiveSet walk_stmt(MsLivePass *pass, const MsStmt *stmt, MsLiveSet live) {
  uint32_t binding = 0;
  switch ((MsStmtKind)stmt->kind) {
  case MS_S_BIND:
    walk_pattern_live(pass, stmt->u.bind.pattern, &live, false);
    live_expr(pass, stmt->u.bind.value, &live);
    return live;
  case MS_S_ASSIGN: {
    live_answer(pass, stmt->id, &live);
    const MsExpr *target = stmt->u.assign.target;
    const MsExpr *root = NULL;
    MsLivePath path = {0};
    if (!stmt->u.assign.member_target) {
      if (ms_bind_of(pass->facts, stmt->id, &binding)) {
        if (pass->borrow_mode) {
          live_insert(&live, binding, no_path, stmt->id);
        } else {
          remove_group(&live, binding, NULL);
        }
      }
    } else if (field_chain(pass->facts, pass->arena, target, true, &root, &binding, &path)) {
      const MsLivePath prefix = {.names = path.names, .len = path.len - 1};
      remove_group(&live, binding, &prefix);
      live_record(pass, root->id, binding, path, &live);
    } else {
      live_expr(pass, target, &live);
    }
    live_expr(pass, stmt->u.assign.value, &live);
    return live;
  }
  case MS_S_CALL:
    live_expr(pass, stmt->u.expr, &live);
    return live;
  case MS_S_RETURN:
    ms_live_set_free(&live);
    live = live_clone(&pass->exit);
    if (stmt->u.expr != NULL) {
      live_expr(pass, stmt->u.expr, &live);
    }
    return live;
  case MS_S_BREAK:
    ms_live_set_free(&live);
    return pass->breaks.len == 0 ? (MsLiveSet){0} : live_clone(&pass->breaks.ptr[pass->breaks.len - 1]);
  case MS_S_CONTINUE:
    ms_live_set_free(&live);
    return pass->continues.len == 0 ? (MsLiveSet){0} : live_clone(&pass->continues.ptr[pass->continues.len - 1]);
  case MS_S_IF: {
    MsLiveSet body_live = live_clone(&live);
    if (pass->borrow_mode && stmt->u.branch.is_mutable) {
      walk_pattern_live(pass, stmt->u.branch.binding, &body_live, true);
    }
    MsLiveSet joined = live_block(pass, stmt->u.branch.body, body_live);
    walk_pattern_live(pass, stmt->u.branch.binding, &joined, false);
    MsLiveSet other = live_block(pass, stmt->u.branch.else_body, live);
    live_join(&joined, &other);
    ms_live_set_free(&other);
    live_expr(pass, stmt->u.branch.cond, &joined);
    return joined;
  }
  case MS_S_WHILE:
    return looping(pass, stmt->u.loop.cond, NULL, NULL, stmt->u.loop.body, live);
  case MS_S_FOR:
    return looping(pass, NULL, stmt->u.each.iter, stmt, stmt->u.each.body, live);
  }
  return live;
}

static MsLiveSet live_block(MsLivePass *pass, MsStmts body, MsLiveSet live) {
  for (uint32_t i = body.len; i > 0; i--) {
    live = walk_stmt(pass, body.ptr[i - 1], live);
  }
  return live;
}

static void free_stack(MsLiveStack *stack) {
  for (size_t i = 0; i < stack->len; i++) {
    ms_live_set_free(&stack->ptr[i]);
  }
  ms_live_stack_free(stack);
}

static void run_live_walk(MsLivePass *pass, MsStmts body) {
  MsLiveSet end = live_block(pass, body, (MsLiveSet){0});
  ms_live_set_free(&end);
  free_stack(&pass->breaks);
  free_stack(&pass->continues);
  ms_live_set_free(&pass->exit);
}

MsLiveness ms_live_compute(const MsFacts *facts, const MsNames *names, MsArena *arena, MsStmts body) {
  MsLiveness out = {0};
  MsLivePass pass = {.facts = facts, .arena = arena, .names = names, .out = &out};
  run_live_walk(&pass, body);
  return out;
}

static int64_t cmp_query(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  const MsLiveQuery *queries = (const MsLiveQuery *)(const void *)env;
  const uint32_t ia = *(const uint32_t *)(const void *)a;
  const uint32_t ib = *(const uint32_t *)(const void *)b;
  return queries[ia].at < queries[ib].at ? -1 : queries[ia].at > queries[ib].at;
}

void ms_live_compute_queries(const MsFacts *facts, const MsNames *names, MsStmts body, MsLiveQuery *queries,
                             size_t query_count) {
  if (query_count == 0) {
    return;
  }
  MsArena arena = ms_arena_new();
  uint32_t *order = MS_ARENA_NEW_ARRAY(&arena, uint32_t, query_count);
  for (size_t i = 0; i < query_count; i++) {
    queries[i].live_after = false;
    order[i] = (uint32_t)i;
  }
  ms_sort((uint8_t *)(void *)order, query_count, sizeof *order, cmp_query, (uint8_t *)(void *)queries);
  MsLivePass pass = {.facts = facts, .arena = &arena, .names = names, .queries = queries,
                     .query_order = order, .query_count = query_count, .borrow_mode = true};
  run_live_walk(&pass, body);
  ms_arena_free(&arena);
}

void ms_liveness_free(MsLiveness *liveness) {
  ms_live_map_free(&liveness->uses);
}
