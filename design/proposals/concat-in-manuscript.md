# Bytes concat written in Manuscript

* Status: **Proposed** (2026-12-08, checked at `62422fe5`); skeptical review: reject as written, changes applied below (bytes only, prototype gate, explicit aliasing and view cases)
* Authors: [Claude](https://claude.ai/code)
* Implementation: not yet implemented
* Direction: "now that we have c abi we can do most of these in ms directly actually" (Chinmay, 2026-12-07); a pass must not match function names (coordinator, 2026-12-08)

## Summary

- Problem: `Bytes.concat`, string `+` and f-string joins are C functions, and the compiler fuses `s = s.concat(x)` into an in-place grow by matching their runtime role.
- Change: write `Bytes.concat` in Manuscript on `BytesBuilder`; the existing clone-then-drop-to-move rule gives the in-place grow, not a name. Bytes only; strings are a separate proposal.
- Decision requested: approve a prototype gate (below) before the change, and say whether Debug builds may be slower.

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

**Prototype gate.** The review found the rule may not fire for the loop shape: `cpe_move_dead_sources` needs the next use of `s` after the clone to be a `drop` in the same block, and the faulting builder calls split blocks (`cpe_move_across` refuses a loop-header block parameter). Before any stdlib change, a prototype must show MIR where `s = s.concat(piece)` in a loop has no `clone`. If it does not, the proposal is withdrawn or reworked, not patched with a name.

**Body, in full.** `adopt` copies the header out of an owned `Bytes` when `cap != 0`; for a view or literal (`cap == 0`) it copies the bytes first. The body of `concat` snapshots `other` before the grow when its pointer lies inside the receiver's block (the `inside` test of `msrt_bytes_concat_grow`), so `s = s.concat(s)` is safe. An empty `other` returns a copy for a view receiver and the same block for an owned one, as today. Length overflow keeps `post_bytes_overflow`.

**Debug builds.** Cranelift Debug does not inline, so the pair stays in separate functions and the rule cannot fire: the loop is quadratic there, where `strfuse` is linear today. Open question for the owner: accept that, or keep a native grow path for Debug.

**Strings.** Out of scope. There is no `StringBuilder`, and `+` and f-strings lower straight to runtime calls with inline join expansion (`lower_text.c`, `mir_expand.c`, `opt_appendfast.c`); that needs its own proposal.

**Edge cases.** Empty `other` returns the receiver's block unchanged (no copy). Overflow of the length faults as today. A view receiver is copied once, then grows.

**Tooling.** The `tests/lsp/stdlib_bodies` anchors for `bytes.ms` move with the declaration lines.

## Fit with the language

No new syntax or type. `adopt` is internal. Behavior is unchanged: both operands stay unchanged for the caller, who never sees the reuse.

## Alternatives considered

- Keep the native roles and the table (about four entries in `lower_extern.c`): works and is linear, but it is a name-keyed special case. This is the do-nothing case; the change is justified only if the prototype shows the rule firing.
- A `_take` twin by naming convention for Manuscript functions: matches names, not behavior.
- A user-visible `fn move` concat (`s.append_to(x)`): new API and a second way to do one thing.

## Risks and open questions

- If the move rule misses a shape, `s = s.concat(x)` becomes quadratic with no error. Mitigation: the loop fixture and a benchmark in `bench/perf/`.
- `Bytes` header layout (data, length, capacity at offsets 0, 8, 16) is read from Manuscript; the layout test must guard it.
