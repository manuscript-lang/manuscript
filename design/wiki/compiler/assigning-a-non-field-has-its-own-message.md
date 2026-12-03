# Assigning to a non-field has its own message

C reports `assignment requires a type field; only fields of a type value can be assigned with 'x.field = ...'` at the member name whenever an `x.name = ...` target is not a field: the base is unknown, or the name is a method, a case or nothing. It follows the error that explains why (unknown binding, unknown member). ms1 reports it from the assignment, not from the lvalue walk, so a nested `a.b.c = 1` gets one message.

Interface methods report unknown parameter and return types like functions do (not for generic interfaces or methods). A method of an interface has `self` before its parameters, so a default is checked against `param_types[slot]` with that offset.

## Constants and unknown calls

A constant's value is checked against the type written for it (`check_const_values`). A constant being checked is recorded in `const_active`, so a cycle (reported where declared) is not followed. A call to an unknown name is not a call node: it is an error-typed value, so the fallthrough check treats it as returning, as C does, and still reports the function's missing `return`.

## Constructor arguments nothing fixes

`List()`, `Set()` and `Map()` with no type arguments take them from the expected type; with none, each variable gets `cannot infer constructor type argument T` (`T` and `U` for a map). `x := ok(..)` and `x := error(..)` with no annotation report `E` and `T` respectively. A call that merely falls back to the function's result type elsewhere is left alone until expected types reach every context.
