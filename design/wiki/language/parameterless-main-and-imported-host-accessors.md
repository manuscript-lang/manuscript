[Wiki](../index.md) › [Language](index.md)

# Parameterless main and imported host accessors

Decision: applications export `export fn main() Int` (or `Void` / `Void!`) and import the standard services they use. The owner deferred authority enforcement; `using`, scoped replacement, and manifest permissions are not accepted requirements. Ordinary service parameters remain available for helpers and source fakes.

Apply when: changing entrypoints, host roots, standard imports, tests, or authority documentation.
Evidence: [CLI contract](../../../src/stdlib/os/env.mn), [host accessors fixture](../../../tests/lang/match/host-accessors.mn).
Verify: a parameterless entry runs; parameterized entries fail; imported accessors share roots across derived executions and imported helpers.
