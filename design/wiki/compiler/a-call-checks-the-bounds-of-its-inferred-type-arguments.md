# A call checks the bounds of its inferred type arguments

After `infer_generic_fn_call` fixes the type arguments of a free-function call, `report_unmet_type_bounds` (`check_bounds.mn`) tests each against the bounds its parameter declares and reports the first miss as MS3000 at the call's start, with "pass a type that already implements it". The call is then left uninstantiated, so the generic body is not checked again for the same type ("reported once").

- Builtin bounds go through `satisfies`; an interface bound (`T Named`) needs every interface method among `member_names` of the type, for structs, enums and primitives only. Other types count as met, because their operation lists are not complete here.
- A written type argument and a default argument (`[T Named = Int]`) are not checked yet (stage 2 of the [proposal](../../proposals/self-hosted-bound-checking.md)).
