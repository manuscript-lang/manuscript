+++
title = "Pipeline and passes"
weight = 0
+++

# Pipeline and passes

Use this map to locate the stage responsible for a compiler bug. A rejected valid program starts in parsing or checking; a wrong result after successful checking needs its MIR and native execution compared. The checker exposes typed HIR as a query view over syntax and per-module facts, shared by lowering and tooling.

## Passes

| Pass | Layer | Decides | Writes |
| --- | --- | --- | --- |
| Resolve modules | `compiler/project` | Module identity, cycles, overlays | Module graph in dependency order |
| Parse | `compiler/syntax` | Layout, structure, positions | Syntax tree, strict or recovered |
| Native signatures | `compiler/natives` | Embedded `@borrows`/`@keeps`/`@leaf`/`@checks` native metadata | Native roles and signatures |
| Check | `compiler/check` | Symbols, types, bounds, implementations, flow, captures, cleanup, effects | Typed HIR and diagnostics |
| Ownership | `compiler/own` | Moves, borrows, `var` modes, drops | Facts lowering reads |
| Lower | `compiler/lower` | Evaluation order, exit cleanup, defaults, call shape | MIR |
| Optimize and verify | `compiler/mir`, `compiler/opt` | Inlining, copy elimination, range facts, verification | Optimized MIR |
| Generate code | `compiler/emit`, `compiler/emit_cl` | LLVM IR (Release) or Cranelift (Debug), line tables | Object file |
| Link | `compiler/link` | Runtime archive and C library stubs | Native executable |

Consumers go through the checker's public API (the HIR and its ownership facts), so storage can change freely. The [architecture guide](../architecture.md) records the layers and their order.

## Checking each module once

Each module is checked once and shared by whatever needs it. Native standard declarations resolve when the registry loads from `src/stdlib/*.ms`.

## Adding a pass

A pass reads facts and writes new ones; it does not rewrite the syntax tree. Put it in its own file beside the stage it follows and give its output a field on the existing facts. Tooling that needs source as written must not depend on a pass that rewrites syntax.
