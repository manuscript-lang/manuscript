# One walk for every `for` source

## Status

- Approved by the owner (2026-12-03); implemented in the PR that carries this file. Revised after a skeptical review (see "Review changes").
- Issue: #7826 (self-hosted compiler to C parity). Follows #7913 (split views) and #7916 (offset loop for `split`).
- Decision: ms1 replaces its two separate `for` special cases with one walk and adds `lines()` to it. That adds one runtime function, `msrt_string_line_at`.

## Problem

- `for x in <list producer>` builds the whole list first, then walks it. For text this costs one allocation of 24 bytes per piece, before the first line is seen. `grep` over 22 MB peaks at 60 MB in ms1 against 24 MB for C.
- ms1 has two unrelated special cases, each written for one producer:
  - `for c in text.chars()`: `check_for_chars` in `tools/ms1/hir/src/check_expr.ms` rewrites the loop into a `while` over HIR nodes.
  - `for p in text.split(sep)`: `LowerFn.lower_for_split` in `tools/ms1/mir/src/lower.ms` (#7916) does the same job one layer lower, with a different shape (locals, `MOP_STR_SPLIT_AT`).
  - Ranges are a third path (`HK_FOR_RANGE`), lists a fourth (`HK_FOR_LIST`).
- C's `compiler/lower/lower_for.c` has one `ForSource` record with a start, a bound, an element type and an element read, and one loop builder over it. Chars, split, range and list are four fillers of that record.
- Adding a producer to ms1 means copying a special case: `lines()` is next, and it has the same cost today.
- Affected: any program that walks text (log tools, parsers, CSV), and anyone adding a producer.

## Goals and non-goals

- Goals:
  - one description of a walk: how it opens, when it has another piece, how it reads a piece, how far it advances;
  - `chars`, `split` and ranges expressed in it, with the same observable behavior as now;
  - `lines()` added without a new loop builder.
- Non-goals:
  - no user-facing iterator protocol: only the producers the compiler names are walked lazily; every other expression still builds its list;
  - no change to the language, to `split`, `chars` or `lines` results, or to checker rules;
  - no change to lists that are stored or passed.

## Proposed design

### The source table

- One record in `tools/ms1/mir/src/for_source.ms`:

  | field | meaning |
  | --- | --- |
  | `open` | evaluate the receiver and arguments once, before the loop, into locals |
  | `more` | a Bool from the cursor: another piece exists |
  | `piece` | the loop value at the cursor: a view of the text, or an inline scalar |
  | `advance` | the cursor after the piece: past the piece and, for split, its separator |

- Producers, each a small function filling the record:
  - `list`: cursor is an index; `more` is `i < len`; `piece` is `list.get(i)`; `advance` adds one (today's `HK_FOR_LIST`).
  - `range`: cursor is the value; `piece` is the cursor (today's `HK_FOR_RANGE`).
  - `chars`: cursor is a byte offset; `piece` is `msrt_string_scalar_text(text, at)`; `advance` adds the piece length.
  - `split`: as in #7916: `piece` is `msrt_string_split_at(text, sep, at)`; `more` is `at < len`, or `at == len` after a nonempty separator; `advance` adds piece and separator length.
  - `lines` (new): `piece` is `msrt_string_line_at(text, at)`; `advance` adds the line and its terminator; the last line has no empty successor when the text ends with a terminator.
- Recognition is one function: a call to a method of `String` named `chars`, `split` or `lines` written directly as the iterable, with the receiver typed `String`. Anything else is a list walk.

### Where it lives

- The walk is built in MIR, in the loop lowering that handles `HK_FOR_LIST` today, so the checker keeps seeing a call of the producer (ownership rules for views, `hold`, temporaries are unchanged) and `check_for_chars` is deleted.
- `MOP_STR_SPLIT_AT` stays; `lines` adds `MOP_STR_LINE_AT`. Both backends emit them with the same code shape as slices.

## Review changes

- A line has a terminator of one or two bytes, so the advance cannot be piece length plus a constant. `msrt_string_line_at(text, at, out, next)` writes the line and, through `next`, the offset of the following line in one scan. A first version asked the runtime twice per line and was 15% slower than the list; with one call the walk is faster (below).
- Recognition is per producer, not one function: `split` and `lines` are HIR nodes (`HK_STR_SPLIT`, `HK_STR_LINES`); `chars` is a call to `msrt_string_chars`, found by name in MIR (`chars_receiver`).
- `check_for_chars` (HIR) is deleted; a `for` over `chars()` now reaches MIR as a list loop over that call like the others. A fixture keeps the variable past the loop, leaves by `continue` and `break`, and walks a call result and an empty text.
- The 60 MB figure above describes the list `split` built before #7916 and is not a gain of this change.

## Evidence

- `lines()` over 35 MB and 1.2M lines: list 0.069 s, walk 0.061 s, C 0.065 s.
- `chars()` over 17M scalars: 0.050 s before and after (C 0.044 s); the change is a simplification.

## Alternatives considered

- Keep two special cases and add a third for `lines`: the cost of the next producer is a copy of 70 lines each time.
- A general iterator interface (`next` on an interface value, as `for x in iterator` already works for user types): sound and open-ended, but each step is an indirect call and the producers return views whose lifetime the interface cannot express today.
- Do the table in HIR (as `chars` is): HIR desugaring loses the cursor as a value, so `continue` and `break` need patches; MIR has the loop blocks.
- Do nothing: `grep` and `logstats` keep a list per input and `lines()` stays at the old cost.

## Soundness

- A piece views the text; the checker already binds the loop variable to the text it came from, and the walk reads the text only through the receiver local, which it does not change.
- The cursor is a local the body cannot name, so `continue` runs `advance` as before and `break` leaves with nothing to free (no list exists).
- The text is evaluated once, before the loop, as the list would have been.

## Evidence and plan

- Today: `grep` 67 to 49 ms with the `split` walk (C 34). Where the rest of the gap comes from is not yet measured; it is not part of this proposal.
- Tests: the fixtures of #7916 for split, a new chars fixture beside the existing one, a lines fixture (empty text, no final terminator, `\r\n`, only terminators), and an emit test per new op; every fixture compared with C on Release and Debug.
- Measurement: peak memory and time of `grep`, `logstats` and a `lines()` program before and after.
- Rollout: one PR deleting `check_for_chars` and `lower_for_split` and adding the table; it needs the skeptical review before code, as it moves two working paths.

## Risks

- `lines()` semantics must match the list version exactly (terminators `\n` and `\r\n`, no empty last line after a final terminator). The new fixture compares the walk with `text.lines()` stored in a list, for the same inputs.
- A receiver that is a temporary (`read().split(",")`) must live for the whole loop. The walk stores it in a local before the loop, as the list case stores the list.
- Debug builds (Cranelift) emit the new ops separately from Release (LLVM); every fixture runs on both.
- If the owner prefers a user-visible iterator protocol later, this table is the place that would call it; nothing here blocks that.
