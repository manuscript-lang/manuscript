[Wiki](../index.md) › [Repository maintenance](index.md)

# Repository cleanup must remove duplicated work and layers

Decision: codebase cleanup should make the implementation easy to follow, with clear layer boundaries (`src/layers.txt`) and one implementation of each shared behavior. Reorganizing files alone does not satisfy it: remove duplicated behavior and avoidable work before adding abstractions. Use [simplify](../../../skills/simplify/SKILL.md) while preserving behavior unless a change is requested.

Apply when: reorganizing layers, extracting helpers, or adding another frontend/tooling pass.
Evidence: shared traversal, `ms_lint`, [architecture](../../../documentation/contributing/architecture.md).
Verify: identify the duplicate traversal, query, serialization, or forwarding path that disappears; preserve checking, default evaluation, module identity, and conformance.

Shared helpers to reuse, not rewrite: `ms_span_take_u64` reads a decimal number, `ms_path_list_next` steps through a `PATH`-style list. A cache stamp is checked by building its text again and comparing, not by parsing the stored one. The object round in `driver/objects.c` keeps its own threads: `ms_parallel_for` threads have the host's default stack, and on Windows an explicit stack size is committed memory, so giving every loop 8 MiB was dropped.
