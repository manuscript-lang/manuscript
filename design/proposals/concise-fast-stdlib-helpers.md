# High-leverage stdlib helpers for concise, fast Manuscript

* Status: **Implemented** (2026-12-26, checked against `dd0065a1`)
* Authors: Antigravity, for [chinmaymk](https://github.com/chinmaymk)
* Implementation: `src/stdlib/collections/{collections,map,pool,intern,union_find,graph}.ms`, `src/stdlib/text/{scanner,writer}.ms`, `src/stdlib/internal/runtime/table.ms`, `tests/lang/stdlib/concise-{collections,text}.ms`
* Direction:
  * "Manuscript is a programming language designed for agents to write and humans to understand. Above all, it must be fast and safe." ([VISION.md](../../VISION.md))
  * "Manuscript first: behavior goes in stdlib `.ms`; C keeps small, general runtime primitives." ([standing-project-rules-from-the-owner.md](../wiki/repository/standing-project-rules-from-the-owner.md))
  * "Data-oriented design: flat arrays, typed indices, structure of arrays before caches." ([perf-work-follows-data-oriented-design-and-removes-caches.md](../wiki/benchmarks-and-performance/perf-work-follows-data-oriented-design-and-removes-caches.md))

## Summary

- Problem: writing fast, data-oriented Manuscript (parsers, serializers, graph passes) repeats manual byte cursors, double-probed map updates, fallible loops, and untyped index arrays.
- Change: add general-purpose Manuscript-first stdlib helpers (`Map.edit`, `Map.take`, `List.try_map`, `List.filter_map`, `List.try_fold`, `Pool`/`Id`, `Interner`, `UnionFind`, `Graph`, `ByteScanner`/`TextScanner`, `TextWriter`) with zero compiler or runtime changes. Compiler-specific helpers (`ScopeMap`, `SourceMap`, `Worklist`) stay in application/compiler code rather than `@std`.
- Decision requested: none (approved by owner on 2026-12-26); Stage 2 (`match` or-patterns and literal range patterns) shipped in PR #9368.

## Motivation

Measured on `dd0065a1` across `src/stdlib/` (74,471 LOC, 197 files), `tools/*.ms` (9,127 LOC), and `tools/ms1/` production code (152,065 LOC):

- **50 files** in `src/stdlib/` and **21 files** in `tools/ms1/` re-implement `pos`/`idx` byte cursors.
- `Map.add_default_from` (`src/stdlib/collections/map.ms:145`) returns `Void` (forcing a second probe), while `Map.update` (`map.ms:393`) eagerly evaluates `initial` and requires returning a new `U` instead of mutating `var &U` in place.
- Postfix `?` leaves the nearest closure, so fallible transforms drop out of `List.map` into manual loops without pre-reservation.
- Flat-array arenas, interners, disjoint-set unification, and iterative graph algorithms are broadly reusable across parsers, solvers, and data-oriented tools.

## Proposed solution

```manuscript
import (
	Interner from "@std/collections/intern.ms",
	TextScanner from "@std/text/scanner.ms",
)

var sc = TextScanner(src: input)
void sc.skip_ascii_ws()
name := sc.take_while(b => (b >= b'a' and b <= b'z') or b == b'_') // borrowed &String view

var intern = Interner[String]()
id := intern.intern(name) // typed Id[String], O(1) dedup
```

```manuscript
groups.edit(key, () => List[Int](), (var xs) => xs.append(value)) // 1 probe, lazy init, 0 clones
parsed := raw_items.try_map(s => parse_item(s))?                   // pre-reserved, short-circuits on error
```

## Detailed design

- **In-place and fallible collection helpers:**
  - `Map.take(key &T) U?` removes and moves a value out without cloning via `Table.take_slot`.
  - `Map.edit(key &T, initial fn() U, change fn(var &U) Void) Void` probes once, runs `initial()` only when absent, and mutates the slot in place.
  - `List.try_map[U]`, `List.filter_map[U]`, `List.try_fold[A]` pre-reserve output where size is known and propagate `Error` or filter `null` in one pass.
- **Data-oriented containers (`@std/collections/`):**
  - `pool.ms`: typed `Id[T]` (`raw UInt32`) and flat `Pool[T]` (`add`, `at`, `at_mut`, `edit`, `set`, `ids`, `values`, `clear`).
  - `intern.ms`: `Interner[T Hashable & Clonable]` mapping `T` to dense `Id[T]` in O(1) average time.
  - `union_find.ms`: path-halving + union-by-rank `UnionFind` over flat `List[UInt32]`/`List[UInt8]`.
  - `graph.ms`: `TopoResult` (`Order` | `Cycle`), `topo_sort` (with cycle extraction), and iterative `strongly_connected` (Tarjan SCC, no call-stack limit).
- **Text scanning and writing (`@std/text/`):**
  - `scanner.ms`: look types `ByteScanner` (`src &Bytes`) and `TextScanner` (`src &String`) returning borrowed views via `hold` and SIMD `Bytes.index_of_byte`.
  - `writer.ms`: `TextWriter` over `var out String` (reusing `opt_strfuse` in-place string growth) with `write`, `line`, `indent`, `block`, `joined`, `finish`.

## Fit with the language

- **Memory model:** one owner, borrow by default, `.clone()` only on explicit copy; `ByteScanner`/`TextScanner` are look types borrowing the input with zero allocation.
- **Names and syntax:** zero new keywords, zero new syntax; follows `tools/stdlib-rules.ms` (no banned stream names, methods adjacent to types, full doc coverage).
- **Platforms:** pure Manuscript; identical across Linux, macOS, and Windows.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/stdlib/internal/runtime/table.ms` | Extract `Table.take_slot` | `tests/lang/stdlib/concise-collections.ms` |
| `src/stdlib/collections/{map,collections}.ms` | Add `Map.take`, `Map.edit`, `List.try_map`, `filter_map`, `try_fold` | `tests/lang/stdlib/concise-collections.ms` |
| `src/stdlib/collections/{pool,intern,union_find,graph}.ms` | New data-oriented stdlib modules | `tests/lang/stdlib/concise-collections.ms` |
| `src/stdlib/text/{scanner,writer}.ms` | New scanning and writing modules | `tests/lang/stdlib/concise-text.ms` |

## Alternatives considered

- **Do nothing:** leaves every parser and data-oriented program hand-rolling cursors, double-probed maps, and untyped index lists.
- **Keep compiler-specific helpers (`ScopeMap`, `SourceMap`, `Worklist`) in `@std`:** too specialized for a general-purpose standard library; they belong in compiler/tooling packages instead.
- **Add a separate `StringBuilder`:** unnecessary because `String += piece` already grows in place via `opt_strfuse`; `TextWriter` wraps `String` directly.
- **Add C runtime natives for these structures:** violates Manuscript-first; pure Manuscript lets LLVM specialize closures (`try_map`, `edit`, `take_while`) and costs zero compile time when unimported via lazy stdlib parsing.
