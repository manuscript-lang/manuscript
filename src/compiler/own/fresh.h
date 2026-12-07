/* compiler/own/fresh.h: whether an expression makes a value of its own, which the name or loop it feeds then owns. */
#ifndef MS_COMPILER_OWN_FRESH_H
#define MS_COMPILER_OWN_FRESH_H

#include "compiler/check/facts.h"
#include "compiler/syntax/ast.h"

/* A call, a literal, `null` or a unit case, a call's result unwrapped, or a `match` or `if` whose arms all do. */
bool ms_own_fresh_value(const MsFacts *facts, const MsExpr *value);

#endif
