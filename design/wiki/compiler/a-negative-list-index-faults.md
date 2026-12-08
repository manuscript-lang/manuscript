[Wiki](../index.md) › [Compiler and build](index.md)

# A negative list index faults: the check is one unsigned compare

- `xs[i]`, `xs[i] = v`, element addresses and the `List`/`Bytes` runtime natives accept `0 <= i < len` only. A negative index is out of range, as for `CMemory`. Write `xs[xs.length() - 1]` or `xs.last()` for the last element. A slice needs `0 <= start <= end <= len`.
- The check is `(uint64)i < (uint64)len` (`MOP_ICmp` `MCC_ULT`): one compare, so ReleaseFast and the range-proof passes drop it, and no `i + len` wrap block exists in `mir_expand.c`, `checked_index` in `lower_native_list.c`, or `base/index.h`. An earlier select-based wrap made `matmul_200` 2.3x slower.
- `String.slice` and `String.view` still take negative bounds; they clamp or fault on their own rules.
- Test: `tests/lang/lists/negative-index-faults.ms`.
