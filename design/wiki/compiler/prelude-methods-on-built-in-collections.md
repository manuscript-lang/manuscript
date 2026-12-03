# Prelude methods on built-in collections

`List`, `Map` and `Set` methods that the prelude writes in Manuscript (`List.to_set`, `Map.get_or`) resolve like C's.

- Every program loads `@std/core.ms` and `@std/collections/collections.ms` besides `core/string.ms`, as C's prelude does.
- The prelude declares `List`, `Map` and `Set` as extern types, but a value of one is the built-in collection. `mangle_project_fn` names such a method `List__name`, and `lookup_method_fn` looks it up by that prefix.
- `infer_generic_fn_call` reads the receiver's own type parameters from the receiver (`fn List[T].to_set` takes `T` from the list); `builtin_type_args` gives them.
- Methods ms1 inlines (`emit_list_method` and the like) are tried first.
- A test that counts a graph's modules counts the non-stdlib ones: the prelude's come with every program.
