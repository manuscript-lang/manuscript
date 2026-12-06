[Wiki](../index.md) › [Compiler and build](index.md)

# Compiler passes use the right algorithm and data structure for their input size

Decision: parsing, checking, lowering, MIR optimization, and emission must stay linear (or n log n) in source size with no ad-hoc special cases. Any pass that re-walks a shared graph per root, scans a list per lookup, or allocates per-byte tables is a defect.

- **Index instead of scanning:** Keep ordered/membership tracking (`compiler/project`), `def_site` value-definition lookup (`FuncBuilder`), single-pass `slot_aliases` (`compiler/emit`), precomputed lexer string-end tables, and query-local memo tables (`intern`/`shape` and type-DAG checks) rather than rescanning functions or modules.
- **Keep generated functions bounded:** Build long list literals (>512 elements) in 256-element chunks (`msrt_list_concat`) rather than one huge function, and emit `i1` branch/select conditions directly so LLVM `InstCombine`/`SimplifyCFG` stay fast.
- **Check N/2N/4N scaling:** Measure both `mn check` and `mn build` (Debug and Release) on generated long inputs (`tools/scaling-check.mn` checks `map_adds` and `release_map_adds`), and inspect `opt -time-passes` / `llc -time-passes` before blaming the frontend.

Apply when: adding or changing a lexer, parser, checker, lowering, MIR, or emit pass or shared lookup table.
Evidence: `tools/scaling-check.mn`, `src/compiler/emit/`, `src/compiler/mir/`.
Verify: `mn run tools/scaling-check.mn`; doubling input size does not grow runtime or memory faster than ~2x.
