# Primitive methods on their types

* Status: **Proposed** (2026-12-11, checked at `907bc529`); implemented in the PR that carries this file
* Authors: [chinmaymk](https://github.com/chinmaymk)
* Implementation: this PR. It builds on #8845, which declared each primitive (`extern type String` and the rest) so editors can jump to it
* Direction: Chinmay, 2026-12-11: "we need to have proper ms types and their methods, what is PathOperations?!"

## Summary

- Problem: the methods of `String`, `Int`, `Float` and the sized numbers sit in eleven `<Name>Operations` interfaces that no one writes or implements, not on the types.
- Change: write them as `fn String.length() UInt { ... }` right after each type in `intrinsics.ms`, like `Bytes`. Delete the eleven interfaces.
- Decision requested: approve, with the four shared interfaces left as they are.

## Motivation

After #8845 the type name `String` jumps to its declaration, but its methods still live in `StringOperations`, a name users never write. Generated docs and `ms search` fold them back by matching that name (`guide.c`, `operations_of`), and the checker finds them by it (`implements.c`, `ms_check_find_native`). `Bytes` has none of this: `extern type Bytes` with `fn Bytes.length() UInt { ... }` beside it.

## Proposed solution

Before (`intrinsics.ms`):

```
interface StringOperations {
	fn length() UInt
}
```

After:

```
extern type String

// The UTF-8 byte length, in constant time.
fn String.length() UInt { ... }
```

Nothing changes for user code. Hover, definition and `ms search String.length` land on a real method.

## Detailed design

### Checker

- Already in #8845: `ms_check_declare` registers an `extern type` of intrinsics.ms whose name is a primitive as a symbol whose type is that primitive. The name still resolves to the primitive, never to a type of its own.
- The bodiless methods are ordinary source methods. `ms_check_find_source_method` finds them by receiver id, so the `<Name>Operations` branch of `ms_check_find_native` is unused for these types and is deleted with `ms_check_native_names`' own-interface lookup.
- Shared interfaces stay: `IntegerOperations[T IntegerTypes]`, `SignedIntegerOperations[T SignedIntegerTypes]`, `ValueOperations`, `CloneOperations[T]`. They give operations to a type variable bounded by a type set, which a per-type method cannot (`add_variable_operations`, used by `range[T RangeInteger]`).
- A bodiless duplicate of a method with a body in another file is now ambiguous. Six interface entries were dead for that reason and are deleted: `String.normalize` (`string.ms`), `String.pad_start` and `String.pad_end` (`core.ms`), `Int.milliseconds`, `Int.seconds` and `Int.minutes` (`time.ms`). The other 68 moved with signature and comment unchanged (compared by script).
- `ensure_shared_sets` caches by symbol count, so a call made before a module's signatures resolve cached an empty list. `ms_check_signatures` now resets the stamp when it finishes.

### Lowering

No change. A call to a bodiless method on a standard type reaches `fn_native_call` (`lower_native.c`), which keys on the owner type and the method name. Checked: `s.is_empty()` lowers to the same `str.bytes` and `icmp.eq` MIR before and after.

### Tooling

- `guide.c` documents a primitive from its declaration and folds its methods the way it folds `Bytes`. The pseudo symbol and the C doc table are gone.
- Generated pages show `Native type` and `fn length() UInt { ... }`, as `Bytes` does.
- `ms search` shows `String.split` with `{ ... }`, as `Bytes.length` does.

### Alternatives

- Keep the interfaces and only add declarations: the names stay, and `PathOperations`-style confusion remains.
- A new `builtin type` keyword: a language change with no benefit over `extern type`.
- Move the shared interfaces too: needs eight copies of each integer method.

## Compatibility

No user program changes. Fixtures that print signatures change: `tests/commands/search/primitive-hold-operation` and `tests/lsp/primitive_definition`.

## Testing

`ctest` 87/87, `ms search` command fixtures 173/173, `docs-check` (2031 members, unchanged), the LSP sweep (0 wrong jumps, 0 without hover).

## Alternatives: do nothing

The interfaces work. The cost is a name-keyed lookup in the checker, a pseudo symbol table and a C doc table in `guide.c`, and docs that name an interface nobody writes. The owner asked for real types with their own methods.

## Risks

- A method with the same name in two files is now an error, not a silent shadow.
- Docs pages for primitives change shape.
- `tools/ms1` tests embed `interface IntOperations`; ms1 is not changed.
