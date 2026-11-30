/* compiler/own/entry.h: shared classification of in-place entry reads and `if var` entry probes for own and lower. */
#ifndef MS_COMPILER_OWN_ENTRY_H
#define MS_COMPILER_OWN_ENTRY_H

#include "compiler/check/program.h"
#include "compiler/syntax/ast.h"

/* The type of `expr` after any `MS_CONV_NARROW` narrowing conversion. */
MsTy ms_own_read_type(const MsFacts *facts, const MsExpr *expr);

/* Whether `expr` is a call whose own declared result type is `Never` (does not return). */
bool ms_own_call_never(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr);

/* The container and key of an entry read (`m[k]`, `xs[i]`, `m.get(k) or <never>`, `m.get(k).get()`, `xs.get(i)`). */
bool ms_own_entry_read_parts(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *place, MsExpr **container, MsExpr **key);

/* The container and key of an `if` entry probe (`if [var] v = place[key]?` or `if var v = container.native(key)`). */
bool ms_own_probe_parts(const MsCheckProgram *program, const MsFacts *facts, const MsStmt *stmt, MsExpr **container, MsExpr **key);

#endif
