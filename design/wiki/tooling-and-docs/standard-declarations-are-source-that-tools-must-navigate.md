[Wiki](../index.md) › [Tooling and docs](index.md)

# Standard declarations are source that tools must navigate

Decision: the user asked to keep standard type definitions in Manuscript so editor tooling can use them. `src/stdlib/*.ms` supplies public schemas and signatures; `extern fn` and `extern type` declarations name the native symbols and types. Generated documentation and navigation consume this source-backed contract.

Verified: doc/API extraction (`src/tooling/guide.c`, `tools/docgen.ms`) reads receiver methods and declarations directly from `src/stdlib/*.ms` and preserves receiver type constraints and overloads alongside `extern fn` / `extern type` declarations.

A primitive's operations live in unexported interfaces of `intrinsics.ms` (`StringOperations`, and `IntegerOperations[T IntegerTypes]` for every type its bound lists); `document_symbol` in `guide.c` folds them into the type's page, with `T` written as the type. Before that, `ms search` and the API reference showed no `String.split`, `upper` or `length` and only four `Int` operations. A comment above a `hold fn` documents it like one above `fn`.

Apply when: adding standard APIs, changing their signatures, or extending hover/navigation/documentation.
Evidence: [declaration ownership](../../../src/stdlib/core/intrinsics.ms); standard checking; documentation generator; [client](../../../extensions/vscode/extension.js); [client tests](../../../extensions/vscode/tests/extension.test.js).
Verify: native calling signatures agree with the declarations, editor definitions reach the declaration and can follow imports and signature types from there, and source documentation and the generated book pass their checks (`make docs-check`).
