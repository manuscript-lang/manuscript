/* compiler/own/callable.h: shared classification of bound method values (`obj.m`, `obj.m[T]`) across ownership passes. */
#ifndef MS_COMPILER_OWN_CALLABLE_H
#define MS_COMPILER_OWN_CALLABLE_H

#include "compiler/check/program.h"
#include "compiler/syntax/ast.h"

/* Unwraps a type-application node (`obj.m[T]`) to its underlying callable expression. */
const MsExpr *ms_own_unwrap_callable(const MsExpr *expr);

/* True when `expr` (after unwrapping `MS_E_APPLY`) is a bound method, native method, or interface operation value. */
bool ms_own_is_method_value(const MsFacts *facts, const MsExpr *expr);

/* True when a bound method value mutates (or, when `include_consuming` is true, consumes) its receiver. */
bool ms_own_method_mutates(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr, bool include_consuming);

#endif
