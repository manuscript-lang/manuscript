[Wiki](../index.md) › [Compiler and build](index.md)

# Runtime fast paths: pruned in favor of LLVM and stdlib

Decision (2026-12-13; see [mir-optimizer.md](mir-optimizer.md)): MIR-generated runtime fast paths (`opt_strfast`, `opt_probe`, `opt_bytesfast`, `opt_pushreserve`) were deleted so optimization stays in LLVM and stdlib `.ms` rather than custom MIR codegen.

- Only `src/compiler/opt/opt_strfuse.c` (string concat fusion / `opt_bytetake` dying-receiver takes) remains in `src/compiler/opt/`.
- Historical lessons still relevant if optimizing string/map runtime code in C or stdlib:
  - Test the ASCII case with the flag or inline bits, never by scanning a short string; build a substring searcher only for text of 128 bytes or more.
  - Keep selects-for-everything out of hot hash/compare paths: branching on the common case beat branchless multi-case hashing by ~40 instructions per lookup.
  - Judge small-object allocator paths by whole-program instruction counts (`valgrind --tool=callgrind`), not one row.
