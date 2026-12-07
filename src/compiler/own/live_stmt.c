/* compiler/own/live_stmt.c: the statement half of the liveness walk, with loops and the entry point. */
#include "compiler/own/own_internal.h"

#include <stdlib.h>

#include "base/arena.h"

static const MsLivePath no_path = {0};

void ms_live_answer(MsLivePass *pass, MsNode at, const MsLiveSet *live) {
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
    if (!q->live_after && ms_live_next_use(live, q->binding, no_path) != MS_NO_NODE) {
      q->live_after = true;
    }
  }
}

/* Marks every binding in `pattern` live at the end of a scope (used for `if var` writebacks in borrow_mode). */
static void keep_pattern(MsLivePass *pass, const MsPattern *pattern, MsLiveSet *live) {
  uint32_t binding = 0;
  switch ((MsPatternKind)pattern->kind) {
  case MS_P_NAME:
    if (ms_bind_of(pass->facts, pattern->id, &binding)) {
      ms_live_insert(live, binding, no_path, pattern->id);
    }
    return;
  case MS_P_LIST:
    for (uint32_t index = 0; index < pattern->u.list.len; index++) {
      keep_pattern(pass, pattern->u.list.ptr[index], live);
    }
    return;
  case MS_P_TYPE:
    for (uint32_t index = 0; index < pattern->u.fields.len; index++) {
      keep_pattern(pass, pattern->u.fields.ptr[index].pattern, live);
    }
    return;
  }
}

/* A pattern defines its bindings: the old value's life, and anything before the definition, ends. */
static void define_pattern(MsLivePass *pass, const MsPattern *pattern, MsLiveSet *live) {
  uint32_t binding = 0;
  switch ((MsPatternKind)pattern->kind) {
  case MS_P_NAME:
    if (ms_bind_of(pass->facts, pattern->id, &binding)) {
      ms_live_kill(live, binding);
    }
    return;
  case MS_P_LIST:
    for (uint32_t index = 0; index < pattern->u.list.len; index++) {
      define_pattern(pass, pattern->u.list.ptr[index], live);
    }
    return;
  case MS_P_TYPE:
    for (uint32_t index = 0; index < pattern->u.fields.len; index++) {
      define_pattern(pass, pattern->u.fields.ptr[index].pattern, live);
    }
    return;
  }
}

/* The store to a binding ends the old value's life, and marks it assigned again for closures made before. */
static void store_name(MsLivePass *pass, const MsStmt *stmt, MsLiveSet *live) {
  uint32_t binding = 0;
  if (!ms_bind_of(pass->facts, stmt->id, &binding)) {
    return;
  }
  if (pass->borrow_mode) {
    /* Assigning to a `var` borrow (`if var v = xs[0]?; v = 999`) writes through the borrow, keeping it live. */
    ms_live_insert(live, binding, no_path, stmt->id);
    return;
  }
  ms_live_kill(live, binding);
  ms_live_kill(live, binding | MS_LIVE_STORED_BIT);
  ms_live_insert(live, binding | MS_LIVE_STORED_BIT, no_path, stmt->u.assign.value->id);
}

static void walk_assign(MsLivePass *pass, const MsStmt *stmt, MsLiveSet *live) {
  ms_live_answer(pass, stmt->id, live);
  const MsExpr *target = stmt->u.assign.target;
  const MsExpr *root = NULL;
  uint32_t binding = 0;
  MsLivePath path = {0};
  if (!stmt->u.assign.member_target) {
    store_name(pass, stmt, live);
  } else if (ms_bind_field_chain(pass->facts, pass->arena, target, &root, &binding, &path)) {
    /* The store ends the life of what the place held and of the parts below it; the binding is used. */
    ms_live_remove_prefix(live, binding, path);
    MsName *names = MS_ARENA_NEW_ARRAY(pass->arena, MsName, (size_t)path.len + 1);
    for (uint32_t index = 0; index < path.len; index++) {
      names[index] = path.names[index];
    }
    names[path.len] = MS_LIVE_STORE;
    ms_live_record(pass, root->id, target->id, binding, (MsLivePath){.names = names, .len = path.len + 1}, live);
  } else {
    ms_live_expr(pass, target, live);
  }
  ms_live_expr(pass, stmt->u.assign.value, live);
}

/* A loop head fixpoint: the next iteration's reads keep bindings live. */
static MsLiveSet looping(MsLivePass *pass, const MsExpr *cond, const MsExpr *iter, const MsStmt *each,
                         MsStmts body, MsLiveSet after) {
  MsLiveSet head = ms_live_clone(&after);
  uint32_t variable = 0;
  const bool has_var = each != NULL && ms_bind_of(pass->facts, each->id, &variable);
  for (;;) {
    ms_live_stack_push(&pass->breaks, ms_live_clone(&after));
    MsLiveSet body_end = ms_live_clone(&head);
    if (pass->borrow_mode && has_var) {
      /* A `for` loop keeps its iterated collection borrowed for the whole body, even if the item is not read again. */
      ms_live_insert(&body_end, variable, no_path, each->id);
    }
    ms_live_stack_push(&pass->continues, ms_live_clone(&body_end));
    MsLiveSet entry = ms_live_block(pass, body, body_end);
    MsLiveSet popped = {0};
    if (ms_live_stack_pop(&pass->continues, &popped)) {
      ms_live_set_free(&popped);
    }
    if (ms_live_stack_pop(&pass->breaks, &popped)) {
      ms_live_set_free(&popped);
    }
    if (has_var) {
      ms_live_kill(&entry, variable); /* defined per iteration, inside the loop */
    }
    ms_live_join(&entry, &after);
    if (cond != NULL) {
      ms_live_expr(pass, cond, &entry);
    }
    const size_t before = head.len;
    ms_live_join(&head, &entry);
    ms_live_set_free(&entry);
    if (head.len == before) {
      break;
    }
  }
  ms_live_set_free(&after);
  if (iter != NULL) {
    ms_live_expr(pass, iter, &head);
  }
  return head;
}

/* The live set at the innermost loop's top of stack, or empty outside a loop. */
static MsLiveSet from_stack(const MsLiveStack *stack) {
  return stack->len == 0 ? (MsLiveSet){0} : ms_live_clone(&stack->ptr[stack->len - 1]);
}

static MsLiveSet walk_if(MsLivePass *pass, const MsStmt *stmt, MsLiveSet live) {
  MsLiveSet body_live = ms_live_clone(&live);
  if (pass->borrow_mode && stmt->u.branch.binding != NULL && stmt->u.branch.is_mutable) {
    /* `if var` writes the entry back on body exit, so the borrow stays live until the body ends. */
    keep_pattern(pass, stmt->u.branch.binding, &body_live);
  }
  MsLiveSet joined = ms_live_block(pass, stmt->u.branch.body, body_live);
  if (stmt->u.branch.binding != NULL) {
    define_pattern(pass, stmt->u.branch.binding, &joined);
  }
  MsLiveSet other = ms_live_block(pass, stmt->u.branch.else_body, live);
  ms_live_join(&joined, &other);
  ms_live_set_free(&other);
  ms_live_expr(pass, stmt->u.branch.cond, &joined);
  return joined;
}

static MsLiveSet walk_stmt(MsLivePass *pass, const MsStmt *stmt, MsLiveSet live) {
  switch ((MsStmtKind)stmt->kind) {
  case MS_S_BIND:
    define_pattern(pass, stmt->u.bind.pattern, &live);
    ms_live_expr(pass, stmt->u.bind.value, &live);
    return live;
  case MS_S_ASSIGN:
    walk_assign(pass, stmt, &live);
    return live;
  case MS_S_CALL:
    ms_live_expr(pass, stmt->u.expr, &live);
    return live;
  case MS_S_RETURN:
    ms_live_set_free(&live);
    live = ms_live_clone(&pass->exit);
    if (stmt->u.expr != NULL) {
      ms_live_expr(pass, stmt->u.expr, &live);
    }
    return live;
  case MS_S_BREAK:
    ms_live_set_free(&live);
    return from_stack(&pass->breaks);
  case MS_S_CONTINUE:
    ms_live_set_free(&live);
    return from_stack(&pass->continues);
  case MS_S_IF:
    return walk_if(pass, stmt, live);
  case MS_S_WHILE:
    return looping(pass, stmt->u.loop.cond, NULL, NULL, stmt->u.loop.body, live);
  case MS_S_FOR:
    return looping(pass, NULL, stmt->u.each.iter, stmt, stmt->u.each.body, live);
  }
  return live;
}

MsLiveSet ms_live_block(MsLivePass *pass, MsStmts body, MsLiveSet live) {
  for (uint32_t index = body.len; index > 0; index--) {
    live = walk_stmt(pass, body.ptr[index - 1], live);
  }
  return live;
}

static void free_stack(MsLiveStack *stack) {
  for (size_t index = 0; index < stack->len; index++) {
    ms_live_set_free(&stack->ptr[index]);
  }
  ms_live_stack_free(stack);
}

MsLiveness ms_live_compute(const MsFacts *facts, const MsNames *names, MsArena *arena, MsStmts body) {
  MsLiveness out = {0};
  MsLivePass pass = {.facts = facts, .arena = arena, .names = names, .out = &out};
  MsLiveSet end = ms_live_block(&pass, body, (MsLiveSet){0});
  ms_live_set_free(&end);
  free_stack(&pass.breaks);
  free_stack(&pass.continues);
  ms_live_set_free(&pass.exit);
  return out;
}

static void sort_queries(const MsLiveQuery *queries, uint32_t *order, size_t count) {
  /* Heapsort: O(Q log Q) worst-case with zero extra memory and no global comparator state. */
  for (size_t i = count / 2; i > 0; i--) {
    size_t root = i - 1;
    while (root * 2 + 1 < count) {
      size_t child = root * 2 + 1;
      if (child + 1 < count && queries[order[child]].at < queries[order[child + 1]].at) {
        child++;
      }
      if (queries[order[root]].at >= queries[order[child]].at) {
        break;
      }
      const uint32_t tmp = order[root];
      order[root] = order[child];
      order[child] = tmp;
      root = child;
    }
  }
  for (size_t end = count; end > 1; end--) {
    const uint32_t tmp = order[0];
    order[0] = order[end - 1];
    order[end - 1] = tmp;
    size_t root = 0;
    while (root * 2 + 1 < end - 1) {
      size_t child = root * 2 + 1;
      if (child + 1 < end - 1 && queries[order[child]].at < queries[order[child + 1]].at) {
        child++;
      }
      if (queries[order[root]].at >= queries[order[child]].at) {
        break;
      }
      const uint32_t swap = order[root];
      order[root] = order[child];
      order[child] = swap;
      root = child;
    }
  }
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
  sort_queries(queries, order, query_count);
  MsLivePass pass = {.facts = facts, .arena = &arena, .names = names, .out = NULL,
                     .queries = queries, .query_order = order, .query_count = query_count, .borrow_mode = true};
  MsLiveSet end = ms_live_block(&pass, body, (MsLiveSet){0});
  ms_live_set_free(&end);
  free_stack(&pass.breaks);
  free_stack(&pass.continues);
  ms_live_set_free(&pass.exit);
  ms_arena_free(&arena);
}

void ms_liveness_free(MsLiveness *liveness) {
  ms_live_map_free(&liveness->uses);
  ms_live_map_free(&liveness->places);
  ms_node_map_free(&liveness->assigned_after);
}
