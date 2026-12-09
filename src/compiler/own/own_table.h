/* compiler/own/own_table.h: the per-body ownership table that borrow conflicts and stored looks are judged on. */
#ifndef MS_COMPILER_OWN_OWN_TABLE_H
#define MS_COMPILER_OWN_OWN_TABLE_H

#include "compiler/own/own_internal.h"

/* One origin leaf: a binding that an expression's value may view. `lane` records which rule reads it: the borrow
 * rules read only leaves that own memory and that a call result keeps; the look rules also read leaves behind `or`,
 * `match`, literals and constructor arguments, and name leaves that copy. */
enum { LANE_BORROW = 1, LANE_LOOK = 2 };
typedef struct OwnLeaf {
  uint32_t root, parts;
  const MsExpr *place, *call, *name; /* the place text, the call whose result views it, the root name */
  uint8_t lane;
} OwnLeaf;

typedef struct OwnLoan {
  uint32_t binding, root, parts;
  MsName name;
  MsPos at;
  bool mutable_, alias, loop, captured, method_value;
  const MsExpr *place;
} OwnLoan;

typedef struct OwnWrite {
  uint32_t root, end, via_binding;
  MsPos pos, at;
  MsNode node, via_node;
  bool moved, assign, value_write;
  const MsExpr *place, *lambda;
} OwnWrite;

typedef struct OwnKeep { const MsExpr *kept; OwnLeaf source; bool returned; } OwnKeep;
typedef struct OwnLocal { uint32_t binding; const MsExpr *lambda; } OwnLocal;
typedef struct OwnScope { uint32_t parent, loop_scope, lo, hi, decl_count; } OwnScope;
typedef struct OwnBind { uint32_t scope, decl_index; MsPos at; MsName name; bool is_closeable, is_param; } OwnBind;
typedef struct OwnRead { uint32_t binding, offset; } OwnRead;
typedef struct OwnLink { uint32_t holder, source; } OwnLink;
typedef struct OwnStore { uint32_t holder, source, start, end; bool holder_param; MsPos at; } OwnStore;
MS_LIST_DEFINE(OwnLeafList, own_leaf_list, OwnLeaf)
MS_LIST_DEFINE(OwnLoanList, own_loan_list, OwnLoan)
MS_LIST_DEFINE(OwnWriteList, own_write_list, OwnWrite)
MS_LIST_DEFINE(OwnKeepList, own_keep_list, OwnKeep)
MS_LIST_DEFINE(OwnLocalList, own_local_list, OwnLocal)
MS_LIST_DEFINE(OwnScopeList, own_scope_list, OwnScope)
MS_LIST_DEFINE(OwnBindList, own_bind_list, OwnBind)
MS_LIST_DEFINE(OwnReadList, own_read_list, OwnRead)
MS_LIST_DEFINE(OwnLinkList, own_link_list, OwnLink)
MS_LIST_DEFINE(OwnStoreList, own_store_list, OwnStore)

/* The table of one module's bodies, reset after each callable. Findings go to `held[0]` (borrow rules) and `held[1]`
 * (stored looks) as they are made. */
typedef struct Own {
  MsCheckProgram *program;
  MsClassifier *classes;
  uint32_t module;
  MsFacts *facts;
  MsSpan source;
  MsCheckDiagList *held[2];
  /* scopes, bindings and name reads (look lane) */
  OwnScopeList scopes;
  OwnBindList binds;
  int32_t *bind_at;
  uint32_t bind_cap, scope;
  MsBindIdList bound;
  OwnReadList reads;
  /* loans and writes (borrow lane) */
  OwnLoanList loans;
  OwnWriteList writes;
  MsBindIdList view_vars;
  OwnLocalList closures;
  MsExprPtrList kept;
  OwnKeepList keeps;
  OwnLeafList extra, leaves;
  bool ref_result;
  uint32_t lambdas;
  const MsExpr *outer;
  /* links, aliases and stores (look lane) */
  OwnLinkList links, aliases;
  OwnStoreList stores;
} Own;

enum { OWN_TIER_BORROWS, OWN_TIER_STORES };

/* Reports into the tier's held list; `ms_own_reportf` and `ms_check_report` write to the program's list first. */
#define OWN_REPORT(own, tier, ...) do { const size_t from_ = (own)->program->diagnostics.len; \
  ms_own_reportf((own)->program, (own)->module, __VA_ARGS__); own_hold((own), (tier), from_); } while (0)
void own_hold(Own *own, unsigned tier, size_t from);

/* The one origin walk. The first borrow-lane leaf of `arg` goes to `out` and the rest to `own->extra`. */
bool own_origin(Own *own, const MsExpr *arg, OwnLeaf *out);
void own_note_keeps(Own *own, const MsExpr *expr);       /* borrows.c: views put where an owner is needed */
void own_note_return(Own *own, const MsStmt *stmt);
void own_note_keep(Own *own, const MsExpr *kept);
void own_note_borrowed_temporary(Own *own, const MsStmt *stmt);
void own_report_keeps(Own *own);
void own_kept_closures(const Own *own, const MsExpr *call, MsExprPtrList *out);
bool own_declared_view_call(Own *own, const MsExpr *value, bool written_only);
bool own_declares_view(const Own *own, const MsExpr *value);

#endif
