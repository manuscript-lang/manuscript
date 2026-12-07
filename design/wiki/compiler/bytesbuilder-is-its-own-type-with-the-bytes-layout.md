# BytesBuilder is its own type with the Bytes layout

ms1 types `BytesBuilder()` as `TY_BYTES_BUILDER` (MIR `MIR_TY_BYTES_BUILDER`), not `TY_BYTES`, so
hover, diagnostics and method lookup (`BytesBuilder__append` found by name) show the builder.
Both are the same runtime byte list: code that depends on the layout asks `is_bytes_repr`
(HIR) or `mir_is_bytes` (MIR, emit, emit_cl), never `== TY_BYTES`. Code about `Bytes` values
only (slice, equality, indexing) keeps the exact test. A builder is not assignable to `Bytes`;
`build()` gives the `Bytes`.
