# A generic call reads lambda arguments after the other arguments

`infer_generic_fn_call` binds type parameters from non-lambda arguments, then from the expected result, then from each lambda in order (`bind_from_lambda`). A lambda is checked with the callee's parameter type under the bindings so far; an unbound parameter stays an error type. Reading lambdas first (as arguments with default `Int` parameters) bound the wrong types by luck.

- A lambda parameter with no context is `MS3080` at the parameter's name. The parser appends each short-lambda parameter's start offset after the `var` flags; `check_lambda` reads it.
- A context whose parameter is already an error type is not reported again; `has_error_ty` covers function types so it does not cascade.
- An optional function context (`(fn(T) U)?`) types the lambda from the function inside; an expression-bodied lambda checks its body against the expected result.
- A `Never` initializer fits any declared type.

- `recv.generic[Int]` parses as an index when no `(` or `.` follows; `generic_method_value` reads an index that names a type as the method's type argument.
- A free-function call that leaves a type parameter unbound while a lambda parameter waited on it reports `MS3080` "cannot infer type arguments" and each waiting lambda parameter; such a lambda binds nothing. Other unbound parameters still default to `Int`, because generic enum arguments bind nothing yet.

- A built-in collection's method as a value with type arguments (`xs.map[String]`) takes the receiver's type arguments first, then the written ones (`method_value_with_targs`); the parser reads `[T]` after a member as type arguments when the line or argument ends there.

- `Set(items)` and `Set[T](items)` call the stdlib's `List.to_set` (`set_from_list`); a bound method value the builtin table does not list, and which does not change its receiver, is the stdlib declaration specialised to the receiver (`builtin_method_instance`), with a list receiver copied.

- A method whose receiver names a pattern (`fn Box[fn(Int) T].apply`) keeps the written type nodes (`Ast.receiver_args`); `instantiate_struct` matches them against the instance's arguments (`match_receiver_patterns`) and the names left open become the method's type parameters. A name that is already a known type binds nothing, but only for such methods: a plain `T` may resolve in the caller's scope.

- A generic enum applied to arguments is one `HirEnum` per argument list (`instantiate_enum`, `generic_base`/`type_args`, `mono_enums`), so `Opt[Int]` and `Opt[String]` differ. A case takes its instance from the expected type (`cx.expected_enum`), else from its payloads (`enum_case_instance`); a case that fixes nothing keeps the base enum's type until a list literal or `match` settles on a sibling's instance (`settle_enum_ty`, `retype_unfixed_case`) or `coerce_expr` retypes it. Proposal: `design/proposals/ms1-generic-enum-instances.md`.

- A case still of the base enum's type at the end of its function reports MS3080 `cannot infer the type arguments of Opt for this case` (`report_unfixed_cases`); the speculative argument read in `infer_generic_fn_call` drops the cases it recorded. An unbound type parameter of a call is left unresolved (`TY_ERROR`) rather than defaulting to `Int`, and `infer_type_bindings` reads enum instances like struct instances.

- A pattern written `Choice[String].Found(v)` parses its type arguments (`parse_single_pattern`) and, when they name an instance other than the matched one, reports MS3000 `pattern belongs to a different alternative` (`pattern_names_other_instance`).

- `Opt[Int].None` and `Opt[Int].Has(1)` name the instance through `cx.expected_enum` (`written_enum_ty`), and an `if` whose branches are an unfixed case and an instance takes the instance (`retype_unfixed_case`).
