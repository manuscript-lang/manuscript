# Bytes and string concat written in Manuscript

* Status: **Proposed** (2026-12-08, checked at `62422fe5`)
* Authors: [Claude](https://claude.ai/code)
* Implementation: not yet implemented
* Direction: "now that we have c abi we can do most of these in ms directly actually" (Chinmay, 2026-12-07); a pass must not match function names (coordinator, 2026-12-08)

## Summary

- Problem: `Bytes.concat`, string `+` and f-string joins are C functions, and the compiler fuses `s = s.concat(x)` into an in-place grow by matching their runtime role.
- Change: write concat in Manuscript on `BytesBuilder`, and let a general pass turn "copy a value, then drop the original" into a move, so the grow comes from the rule, not from a name.
- Decision requested: approve one internal constructor, `BytesBuilder.adopt(bytes)`, and the staging (bytes first, strings second).

## Motivation

`opt_strfuse.c` rewrites a call by its role (`MR_BYTES_CONCAT` to `msrt_bytes_concat_grow`) when the left side dies. That works only for the functions the table names. A Manuscript `concat` has no role, so the fusion would silently stop and `s = s.concat(piece)` in a loop would turn quadratic.

Measurement to repeat before and after (`/tmp/cg.ms`, 100000 appends of 8 bytes to one `Bytes`):

```
var s = Bytes()
for i in 0..100000 { s = s.concat(piece) }
```

## Proposed solution

`concat` copies its receiver into a builder and appends:

```
fn Bytes.concat(other Bytes) Bytes {
	var out = BytesBuilder.adopt(self.clone())
	out.append_bytes(other)
	return out.build()
}
```

After inlining into `s = s.concat(piece)` the MIR holds `clone s`, the builder calls, and `drop s` with no use of `s` between. `cpe_move_dead_sources` (`opt_copyelim_move.c`) already turns `c = clone v; ...; drop v` into a move when `v` is untouched in between. So no new pass is needed. The same rule covers every function written this way, `List`, `Map` and user code included, and names nothing.

## Detailed design

**Constructor.** `fn BytesBuilder.adopt(bytes Bytes) BytesBuilder` in `src/stdlib/internal/bytes.ms`, not exported to users. It takes the buffer of an owned `Bytes` as the builder's storage. An owned block has `cap != 0`; a view or a static literal has `cap == 0` and is copied first. This is the test `msrt_bytes_concat_grow` makes today (`bytes.c:161`), moved into Manuscript with `Ptr[Void]` access to the header.

**General rule (exists).** `cpe_move_dead_sources` makes `clone x` plus a later `drop x` with no touch of `x` between into a move. The work here is to check that it fires after `concat` is inlined (the clone must be in the same function as the drop) and to extend it if a shape misses, never to match `concat`.

**Aliasing.** `s = s.concat(s)` reads `other` after the builder may reallocate. The Manuscript body appends `other` through `append_bytes`, which copies by length first when `other` shares the block, as `msrt_bytes_concat_grow` does (`inside`). A test covers it.

**Amortized growth.** Appending to an adopted block doubles capacity, so `s = s.concat(x)` in a loop is linear. The fixture asserts the MIR has no `clone` in the loop.

**Strings.** `lower_text.c` calls `msrt_string_concat` and `msrt_string_join` for `+` and f-strings. Stage two gives `String` the same pair, `StringBuilder.adopt` and a Manuscript body for concat and join; the lowering then calls those functions. `MR_STRING_CONCAT`, `MR_STRING_JOIN` and the `*_GROW` roles go away with `strfuse`'s role matching.

**Edge cases.** Empty `other` returns the receiver's block unchanged (no copy). Overflow of the length faults as today. A view receiver is copied once, then grows.

**Tooling.** The `tests/lsp/stdlib_bodies` anchors for `bytes.ms` move with the declaration lines.

## Fit with the language

No new syntax or type. `adopt` is internal. Behavior is unchanged: both operands stay unchanged for the caller, who never sees the reuse.

## Alternatives considered

- Keep the native roles and the table: simplest, but it is the special case this work removes.
- A `_take` twin by naming convention for Manuscript functions: matches names, not behavior.
- A user-visible `fn move` concat (`s.append_to(x)`): new API and a second way to do one thing.

## Risks and open questions

- If the move rule misses a shape, `s = s.concat(x)` becomes quadratic with no error. Mitigation: the loop fixture and a benchmark in `bench/perf/`.
- `Bytes` header layout (data, length, capacity at offsets 0, 8, 16) is read from Manuscript; the layout test must guard it.
