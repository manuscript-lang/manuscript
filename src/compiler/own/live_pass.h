/* compiler/own/live_pass.h: the state of one backward liveness walk, shared by its statement and expression
 * halves. */
#ifndef MS_COMPILER_OWN_LIVE_PASS_H
#define MS_COMPILER_OWN_LIVE_PASS_H

#include "compiler/own/bind.h"
#include "compiler/own/live.h"

MS_LIST_DEFINE(MsLiveStack, ms_live_stack, MsLiveSet)

typedef struct MsLivePass {
  const MsFacts *facts;
  MsArena *arena;
  const MsNames *names;
  MsLiveness *out;       /* NULL when running query-only mode */
  MsLiveQuery *queries;  /* optional point queries answered during the walk */
  uint32_t *query_order; /* indices into `queries` sorted by `at` */
  size_t query_count;
  bool borrow_mode;      /* keeps `for` and `if var` bindings live through their bodies and outer live sets in lambdas */
  MsLiveStack breaks;    /* owned: what is live after each enclosing loop */
  MsLiveStack continues; /* owned: what is live at the head of each enclosing loop */
  MsLiveSet exit;        /* owned: live at `return`: captured variables inside a lambda */
} MsLivePass;

/* Walks a statement list backwards; takes and returns the live set. */
MsLiveSet ms_live_block(MsLivePass *pass, MsStmts body, MsLiveSet live);

/* Walks an expression backwards, updating the live set in place. */
void ms_live_expr(MsLivePass *pass, const MsExpr *expr, MsLiveSet *live);

/* Records a use of a place below `binding`: `node` keys the binding's own entry and `place_node` the place's. */
void ms_live_record(MsLivePass *pass, MsNode node, MsNode place_node, uint32_t binding, MsLivePath path,
                    MsLiveSet *live);

/* Answers any point queries registered at AST node `at` against the current live set. */
void ms_live_answer(MsLivePass *pass, MsNode at, const MsLiveSet *live);

#endif
