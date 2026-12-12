/* compiler/own/borrows_internal.h: the borrow pass's records (borrows.c), shared with its read tracking (reads.c). */
#ifndef MS_OWN_BORROWS_INTERNAL_H
#define MS_OWN_BORROWS_INTERNAL_H

#include "compiler/own/own_internal.h"

typedef struct Borrow {
  uint32_t binding, root, parts;
  MsName name;
  MsPos at;
  bool mutable_, alias, loop, captured, method_value, stored; /* `stored`: a holder took the borrow at `at`, after it was declared */
  bool exclusive; /* a `var` binding that names the place itself (`var xs = b.items`, `var c = s.edit()`): no other use reads it */
  const MsExpr *place;
} Borrow;

typedef struct Change {
  uint32_t root, end, via_binding, node_end; /* `node_end`: for a read, where its whole expression ends */
  MsPos pos, at;
  MsNode node, via_node, stmt; /* `stmt`: for a read, the statement it is part of */
  bool moved, assign, value_write, read; /* `read`: a use that only reads; it conflicts with a `var` borrow alone */
  const MsExpr *place, *lambda, *through; /* `through`: the stored borrow the change reaches through, if any */
} Change;

typedef struct Source { uint32_t root, parts; const MsExpr *place, *call; } Source;
typedef struct Keep { const MsExpr *kept; Source source; bool returned; } Keep;
typedef struct Local { uint32_t binding; const MsExpr *lambda; } Local;
typedef struct Candidate { size_t borrow_idx, change_idx; } Candidate;

MS_LIST_DEFINE(SourceList, source_list, Source)
MS_LIST_DEFINE(KeepList, keep_list, Keep)
MS_LIST_DEFINE(BorrowList, borrow_list, Borrow)
MS_LIST_DEFINE(ChangeList, change_list, Change)
MS_LIST_DEFINE(LocalList, local_list, Local)
MS_LIST_DEFINE(CandidateList, candidate_list, Candidate)
MS_LIST_DEFINE(LiveQueryList, live_query_list, MsLiveQuery)

typedef struct Borrows {
  MsCheckProgram *program;
  MsClassifier *classes;
  uint32_t module, lambdas;
  MsFacts *facts;
  MsSpan source;
  BorrowList borrows;
  ChangeList changes;
  MsBindIdList view_vars;
  MsExprPtrList view_calls; /* per `view_vars` entry: the call whose borrowed result the `var` was bound to */
  LocalList closures;
  MsExprPtrList kept;
  KeepList keeps;
  SourceList extra;
  MsBindIdList vars; /* the bindings declared `var`: a change may reach one through a stored borrow */
  bool ref_result;
  const MsExpr *outer;
  MsNode stmt; /* the statement the walk is in */
  const MsExpr *returned_match; /* the `match` a `return` yields: each arm is a returned value, not a kept one */
} Borrows;

/* The closure being walked when `name` is one of its captures, else NULL. */
const MsExpr *ms_borrows_open_closure(const Borrows *pass, const MsExpr *name);
void ms_borrows_note_read(Borrows *pass, const MsExpr *expr);
bool ms_borrows_used_in_statement(const Borrows *pass, const Change *read, uint32_t binding);

#endif
