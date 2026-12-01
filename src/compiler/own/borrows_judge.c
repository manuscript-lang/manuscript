/* compiler/own/borrows_judge.c: decides which changes a borrow outlives, and reports them (see borrows.h). */
#include "compiler/own/borrows_internal.h"

#include "compiler/check/methods.h"
#include "compiler/own/live.h"
#include "compiler/own/look_fields.h"

/* Whether the changed place belongs to a resource: a promise that captured one at its last use owns it. */
static bool changes_resource(const Borrows *pass, const Change *change) {
  const MsExpr *at = change->place;
  for (;;) {
    MsExpr *left = NULL;
    MsExpr *index = NULL;
    if (at != NULL && at->kind == MS_E_MEMBER) {
      at = at->u.member.left;
    } else if (at != NULL && ms_expr_index(at, &left, &index)) {
      at = left;
    } else {
      break;
    }
  }
  return at != NULL && ms_check_holds_resource(pass->program, ms_facts_type(pass->facts, at->id));
}

static void append_name(const Borrows *pass, MsStrBuild *text, MsName name) {
  ms_strbuild_append(text, ms_names_span(pass->program->names, name));
}

static MsSpan source_text(const Borrows *pass, const MsExpr *expr) {
  const MsPos start = ms_expr_start(expr);
  return (MsSpan){pass->source.ptr + start.offset, expr->end.offset - start.offset};
}

/* The name a call is written with. */
static MsName call_name(const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  return callee->kind == MS_E_MEMBER ? callee->u.member.name : callee->u.sym;
}

/* A `get` that reads an element of its receiver in place: the position would own an element the receiver keeps. */
static void report_kept_read(Borrows *pass, const MsExpr *kept) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "`");
  ms_own_expr_text(&text, pass->program->names, kept);
  ms_strbuild_append_text(&text, "` reads an element that `");
  ms_own_expr_text(&text, pass->program->names, kept->u.call.callee->u.member.left);
  ms_strbuild_append_text(&text, "` keeps, and this position would own it too; store `.clone()` of it, or use it in place");
  ms_check_report(pass->program, pass->module, kept->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

static void report_keep(Borrows *pass, const Keep *keep) {
  if (keep->returned) {
    MsStrBuild text = ms_strbuild_new();
    if (ms_borrows_describe_returned(pass, keep->kept, &text)) {
      ms_check_report(pass->program, pass->module, keep->kept->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
    } else {
      ms_strbuild_free(&text);
    }
    return;
  }
  if (!ms_borrows_lends_collection(pass, keep->source.call) && ms_own_native_get(pass->program, pass->facts, keep->kept) != MS_NATIVE_GET_NONE) {
    report_kept_read(pass, keep->kept);
    return;
  }
  const MsExpr *base = keep->source.call;
  const MsCall *fact = ms_facts_call(pass->facts, base->id);
  const bool native = fact != NULL && fact->callee.kind != MS_REF_METHOD && fact->callee.kind != MS_REF_FUNCTION;
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "`");
  append_name(pass, &text, native ? call_name(base) : call_name(keep->kept));
  ms_strbuild_append_text(&text, native ? "` borrows `" : "` returns a reference into `");
  ms_strbuild_append(&text, source_text(pass, keep->source.place));
  ms_strbuild_append_text(&text, "`, which this position would keep; store `.clone()` of it, or use it in place");
  ms_check_report(pass->program, pass->module, keep->kept->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

static void report(Borrows *pass, const Borrow *borrow, const Change *change, MsPos at) {
  const MsPos start = change->pos;
  if (change->end <= start.offset || change->end > pass->source.len) {
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, change->assign ? "cannot reassign `" : change->moved ? "cannot move `" : "cannot change `");
  ms_strbuild_append(&text, (MsSpan){pass->source.ptr + start.offset, change->end - start.offset});
  if (borrow->loop) {
    ms_strbuild_append_text(&text, "` while the loop at ");
    ms_strbuild_append_u64(&text, borrow->at.line);
    ms_strbuild_append_text(&text, ":");
    ms_strbuild_append_u64(&text, borrow->at.column);
    ms_strbuild_append_text(&text, " iterates it; apply the change after the loop, or loop over a `.clone()` of it");
    ms_check_report(pass->program, pass->module, at, MS_CHECK_TYPE, ms_strbuild_finish(&text));
    return;
  }
  ms_strbuild_append_text(&text, "` while `");
  append_name(pass, &text, borrow->name);
  ms_strbuild_append_text(&text, borrow->captured       ? "` captures it (closure, at "
                                 : borrow->method_value ? "` borrows it (method value, at "
                                 : borrow->mutable_     ? "` borrows it (mutable borrow, at "
                                                        : "` borrows it (binding of a part of it, at ");
  ms_strbuild_append_u64(&text, borrow->at.line);
  ms_strbuild_append_text(&text, ":");
  ms_strbuild_append_u64(&text, borrow->at.column);
  ms_strbuild_append_text(&text, "); finish using `");
  append_name(pass, &text, borrow->name);
  if (borrow->captured) {
    ms_strbuild_append_text(&text, "` before this, or capture a clone: bind `.clone()` of the value first and capture that binding");
  } else if (borrow->method_value) {
    ms_strbuild_append_text(&text, "` before this, or build `");
    append_name(pass, &text, borrow->name);
    ms_strbuild_append_text(&text, "` from a clone: bind `.clone()` of the captured value first and capture that binding");
  } else {
    ms_strbuild_append_text(&text, "` before this, or give `");
    append_name(pass, &text, borrow->name);
    ms_strbuild_append_text(&text, "` its own value by ending its initializer with `.clone()`");
  }
  ms_check_report(pass->program, pass->module, at, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

MS_LIST_DEFINE(ConstExprList, const_expr_list, const MsExpr *)

/* Whether two places of one binding can share storage: unless both are plain field chains, and neither is a prefix of
 * the other (`self.data` and `self.at` are separate fields). */
static bool places_overlap(const MsExpr *a, const MsExpr *b) {
  const MsExpr *both[2] = {a, b};
  ConstExprList chain[2] = {{0}, {0}};
  bool overlap = true;
  for (int side = 0; side < 2; side++) {
    const MsExpr *at = both[side];
    for (;;) {
      MsExpr *left = NULL;
      MsExpr *index = NULL;
      if (at != NULL && ms_expr_index(at, &left, &index)) {
        at = left; /* an element lies inside its collection's place */
        continue;
      }
      if (at == NULL || at->kind != MS_E_MEMBER) {
        break;
      }
      const_expr_list_push(&chain[side], at);
      at = at->u.member.left;
    }
    if (at == NULL || at->kind != MS_E_NAME) {
      const_expr_list_free(&chain[0]);
      const_expr_list_free(&chain[1]);
      return true;
    }
  }
  const size_t shared = chain[0].len < chain[1].len ? chain[0].len : chain[1].len;
  for (size_t at = 0; at < shared; at++) { /* chains run from the leaf to the root, so compare from the root */
    if (chain[0].ptr[chain[0].len - 1 - at]->u.member.name != chain[1].ptr[chain[1].len - 1 - at]->u.member.name) {
      overlap = false;
      break;
    }
  }
  const_expr_list_free(&chain[0]);
  const_expr_list_free(&chain[1]);
  return overlap;
}

typedef struct Candidate {
  size_t borrow_idx;
  size_t change_idx;
} Candidate;

MS_LIST_DEFINE(CandidateList, candidate_list, Candidate)
MS_LIST_DEFINE(LiveQueryList, live_query_list, MsLiveQuery)

/* Each borrow reports its first later change of the source when the borrower is still live after it. */
void ms_borrows_judge(Borrows *pass, MsStmts body) {
  for (size_t at = 0; at < pass->keeps.len; at++) {
    report_keep(pass, &pass->keeps.ptr[at]);
  }
  for (size_t index = 0; index < pass->changes.len; index++) {
    const Change *change = &pass->changes.ptr[index];
    for (size_t at = 0; change->lambda != NULL && at < pass->kept.len; at++) {
      if (pass->kept.ptr[at] == change->lambda && !changes_resource(pass, change) && change->end > change->pos.offset && change->end <= pass->source.len) {
        MsStrBuild text = ms_strbuild_new();
        ms_strbuild_append_text(&text, "this closure is kept by the runtime (a promise), so it only reads what it captures, but it changes `");
        ms_strbuild_append(&text, (MsSpan){pass->source.ptr + change->pos.offset, change->end - change->pos.offset});
        ms_strbuild_append_text(&text, "`; clone the value inside the closure, or send changes through a pipe to one owner");
        ms_check_report(pass->program, pass->module, change->at, MS_CHECK_TYPE, ms_strbuild_finish(&text));
        break;
      }
    }
  }
  CandidateList candidates = {0};
  LiveQueryList queries = {0};
  for (size_t at = 0; at < pass->borrows.len; at++) {
    const Borrow *borrow = &pass->borrows.ptr[at];
    for (size_t index = 0; index < pass->changes.len; index++) {
      const Change *change = &pass->changes.ptr[index];
      if (change->via_binding == borrow->binding && change->via_node != MS_NO_NODE) {
        continue; /* the closure's own call runs its own changes under its own borrow */
      }
      if (borrow->alias && !change->moved) {
        continue;
      }
      if (change->value_write && borrow->parts != 0 && (borrow->parts & 2u) == 0) {
        continue; /* a view of a map's keys: changing a value in place leaves the keys alone */
      }
      if (change->root != borrow->root ||
          (change->place != NULL && borrow->place != NULL && !places_overlap(change->place, borrow->place))) {
        continue;
      }
      const MsNode query_node = change->via_node != MS_NO_NODE ? change->via_node : change->node;
      if (query_node == MS_NO_NODE) {
        continue;
      }
      candidate_list_push(&candidates, (Candidate){at, index});
      live_query_list_push(&queries, (MsLiveQuery){.at = query_node, .binding = borrow->binding});
    }
  }
  if (queries.len != 0 && body.len != 0) {
    ms_live_compute_queries(pass->facts, pass->program->names, body, queries.ptr, queries.len);
  }
  size_t reported_borrow = SIZE_MAX;
  for (size_t i = 0; i < candidates.len; i++) {
    if (!queries.ptr[i].live_after || candidates.ptr[i].borrow_idx == reported_borrow) {
      continue;
    }
    const Borrow *borrow = &pass->borrows.ptr[candidates.ptr[i].borrow_idx];
    const Change *change = &pass->changes.ptr[candidates.ptr[i].change_idx];
    report(pass, borrow, change, change->at);
    if (change->lambda != NULL) { /* the closure that runs the change is itself a change of what it captured */
      report(pass, borrow, change, change->lambda->pos);
    }
    reported_borrow = candidates.ptr[i].borrow_idx;
  }
  candidate_list_free(&candidates);
  live_query_list_free(&queries);
  borrow_list_clear(&pass->borrows);
  change_list_clear(&pass->changes);
  view_var_list_clear(&pass->view_vars);
  lambda_list_clear(&pass->kept);
  keep_list_clear(&pass->keeps);
  local_list_clear(&pass->closures);
}

/* Whether `call` is a native that lends a collection of its receiver (`m.keys()`, `text.split(..)`): a function that
 * returns it would hand out something that only borrows. */
bool ms_borrows_lends_collection(const Borrows *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  const MsExpr *callee = call->u.call.callee;
  if (fact == NULL || callee->kind != MS_E_MEMBER || fact->callee.kind == MS_REF_METHOD || fact->callee.kind == MS_REF_FUNCTION) {
    return false;
  }
  const MsSpan name = ms_names_span(pass->program->names, callee->u.member.name);
  return ms_span_is_text(name, "keys") || ms_span_is_text(name, "values") || ms_span_is_text(name, "slice") ||
         ms_span_is_text(name, "split") || ms_span_is_text(name, "lines") || ms_span_is_text(name, "chars");
}

/* `if var x = value` borrows the entry `place[key]?` or `map.get(key)` finds in place; any other place has no entry to lend. */
void ms_borrows_note_if_var(Borrows *pass, const MsStmt *stmt) {
  const MsExpr *cond = stmt->u.branch.cond;
  MsExpr *left = NULL;
  MsExpr *index = NULL;
  const MsExpr *root = cond;
  while (root->kind == MS_E_MEMBER || ms_expr_index(root, &left, &index)) {
    root = root->kind == MS_E_MEMBER ? root->u.member.left : left;
  }
  const MsRef *ref = root->kind == MS_E_NAME ? ms_facts_ref(pass->facts, root->id) : NULL;
  if (cond->kind == MS_E_PROBE || ref == NULL || (ref->kind != MS_REF_LOCAL && ref->kind != MS_REF_PARAM) ||
      cond->kind == MS_E_NAME) {
    return; /* a name at its last use moves into the binding (checked with the moves) */
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "`if var` borrows an entry written as `place[key]?` or `map.get(key)`, but `");
  ms_own_expr_text(&text, pass->program->names, cond);
  ms_strbuild_append_text(&text, "` is not one; read the payload by testing `if value != null { ... }`, then use `var copy = x.clone()` for an independent "
                                 "mutable copy, or write the changed value back");
  ms_check_report(pass->program, pass->module, stmt->u.branch.binding->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}


