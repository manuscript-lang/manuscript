# List methods are hardcoded in check_methods

ms1 does not dispatch generic extension methods on `List`, `Map` or `Set` to their standard-library declarations. Each builtin method is listed in `check_methods.ms` (the predicate near `is_list_ty`, the lowering, and the member list in `resolve_diag.ms`). A stdlib method missing from that list fails as "unknown member ... on <error>" in ms1 while C accepts it.

- When ms1 rejects a method the C compiler accepts, add it to all three places; a runtime-backed method calls `extern_runtime_call` with the `msrt_*` name from `native_sigs.ms`.
- `distinct` was missing and broke the stage 2 self-build (`search_project.ms`).
