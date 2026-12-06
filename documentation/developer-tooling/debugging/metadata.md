+++
title = "Inspect checked source"
weight = 2
+++

# Inspect checked source

Use `mn map --view inspect` when you want a script or agent to work with declarations, types, and call sites from checked code. For reading the same program visually, use an [interactive code map](../implementation.md#interactive-code-map).

## Save a snapshot

With `hello.mn` from [Understanding effects](../source/effects.md), run:

```sh
mn map --view inspect hello.mn -o inspection.json
```

The command succeeds silently and writes a format-2 JSON document. It checks source without running the program or linking an executable. The `entities` array contains this declaration (selected fields shown):

```json
{
  "id": "hello.mn#fn#main",
  "kind": "fn",
  "name": "main",
  "type": "fn() Void",
  "exported": false,
  "effects": ["std.console.write"],
  "reach": ["std.console.write"]
}
```

Use the entity ID to follow `calls`: the call owned by `hello.mn#fn#main` targets `@std/core.mn#fn#print`. The JSON includes user-module entities only; standard-library targets appear as call targets so project snapshots stay focused.

## Read positions and identities

- `sources` lists source paths and SHA-256 hashes; `build_id` identifies the checked source set. Keep the source snapshot with an inspection if you plan to revisit its positions later.
- Entities have deterministic IDs, checked types, visibility, direct `effects`, and transitive `reach`. Local bindings also carry checker identities and types.
- `calls` includes explicit calls and implicit cleanup. `statements` gives statement-header spans for navigation.
- Spans use half-open `start`/`end` byte offsets in the original source, with one-based line and UTF-8 byte column. Statement-header ranges exclude line terminators. These are source positions, not machine-code addresses; CRLF files retain their original byte offsets.

Treat [effect summaries](../source/effects.md) as conservative descriptions of reachable behavior. Inspection does not execute branches, tests, or external operations.

## Follow a running program instead

Build with `--build-type Debug` when you want unoptimized code for stepping. Native builds keep frame pointers and DWARF metadata that map machine addresses back to `.mn` lines. See [profiling and native debugging](debugger-integration.md) to capture a profile or stop at a source line.
