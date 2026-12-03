# Self-hosted split views

## Status

- Implemented (2026-12-03) with this proposal in one PR, for #7826 (self-hosted compiler to C parity). Stage 3 is not built.
- Reviewed by an independent skeptical subagent before merging: it found one real hole (a list stored on into another local was not an escape), fixed here, and several places where the first draft of this text said more than the code does.
- Measured on `bench/perf/suite`, release builds, best of three, same input (ms1 before / after this change, C `ms` in brackets): `logstats` 183 / 84 ms (54), `grep` 82 / 62 ms (31), `sortrecords` 425 / 388 ms (208). Outputs are byte-identical to C's.

## Problem

- `text.split(sep)` in ms1 called `msrt_string_split`, which copies every piece longer than the inline limit into a heap string. C's `ms` calls `msrt_string_split_view`, because `split` is declared `hold fn split(...) List[&String]`: the pieces view the text.
- C's `splitview` pass (`src/compiler/opt/opt_splitview.c`) goes further. A list that is only read and dropped gets its pieces in a frame buffer (`split_view_into`, up to eight pieces). C also uses `split_first` for `split(..)[0]`; this change leaves that out.
- ms1 did neither. `callgrind` on `logstats` showed the copying `split_into`, `malloc` and `free` dominating: one list and one string per field of every line.
- Affected: every program that splits lines or fields, which is most batch tools and most agent-written scripts.

## Goals and non-goals

- Goals:
  - ms1 output for `split` matches C's: no piece copies, no list for read-only use.
  - Soundness stays with the checker. The pass changes where the pieces live, not who may keep them.
- Non-goals:
  - no language change and no change to `split`'s declaration;
  - no new runtime function: the twins exist and `native_sigs.ms` declares them;
  - the temporary-list drop leak (`line.split(" ")[0]` leaked its list) is the lead thread's area; this change does not touch it.

## Proposed design

### Stage 1: `split` is a view split

- `MOP_STR_SPLIT` emits `msrt_string_split_view` in LLVM and Cranelift. The own checker binds a split bound to a local to the text it came from (`compiler/own/src/check.ms`, `HK_STR_SPLIT`), so a piece cannot outlive the text there.
- Dropping the list is unchanged: view pieces are flagged strings that own nothing, as in C.
- Known gap, not widened by this change in valid programs: ms1's checker does not reject every use of a split that C rejects (a `split` returned without `hold` or `.clone()`, or appended to a longer-lived list). Such a program is invalid and C refuses it; the checker gap belongs to the checker threads.

### Stage 2: the `splitview` pass

- `compiler/opt/src/splitview.ms`, run per function in `optimize_func_in_place`, before inlining. Inlined copies of a rewritten op keep their form: each gets its own buffer and its list still dies inside the callee body.
- It counts uses over the whole function: reads of a list value (`list.len`, `list.get`), every other use, the stores into each local, the loads from it, and the locals an op can change or let escape (`local.addr`, `list.append`, `list.set` and the like).
- A split `S` is rewritten when none of its uses is "other":
  - `S` is stored nowhere and is read: `S` becomes `MOP_STR_SPLIT_FRAME`.
  - `S` is stored once, to a local that is stored once, not pointer-backed, not pinned, and whose every load is only read: `S` becomes `MOP_STR_SPLIT_FRAME`. A load of that local stored into another local is an alias and counts as an escape.
- `MOP_STR_SPLIT_FRAME` calls `msrt_string_split_view_into` with an eight-piece buffer: an alloca (LLVM hoists it to the entry block) or a static stack slot (Cranelift). The runtime fills it for a short text with at most eight pieces at a one-byte separator (list capacity 0), and builds the heap list otherwise, so the drop stays and is right for both.

### Stage 3 (separate PR): `for x in text.split(sep)`

- Lower by byte offset with `msrt_string_split_at`, as C's `source_split` does, so a loop over a large text builds no list. `logstats` was 1.6x C after stage 2, mostly the outer list over every line (`grep` 2x, with 60 MB peak against C's 24 MB). Built in its own PR: `MOP_STR_SPLIT_AT` and `LowerFn.lower_for_split`.
### Stage 3 (not built): `for x in text.split(sep)`

- Lower by byte offset with `msrt_string_split_at`, as C's `source_split` does, so a loop over a large text builds no list. `logstats` is still 1.5x C after stage 2, mostly the outer list over every line; decide after the re-rank.

## Soundness

- A view of `text` is valid while `text` is alive and unchanged; the checker enforces that for every binding of the pieces. The pass moves no piece out of a list: the list is only read by `len` and `get`, and `get` copies a two-word string (inline or a view of the text, never a pointer into the buffer).
- The frame list is never appended to, set, cleared, sorted, iterated by address or passed on, because any such use is an "other" use or pins the local. Heap fallback lists behave as before.
- Loops: the buffer of an op is reused each time the op runs. A list is read before the loop body ends and is dead (its drop is a no-op for capacity 0) before the op runs again; a list that survives an iteration would be stored on or aliased, which keeps the heap form.

## Alternatives considered

- Stage 1 only: removes the piece copies but keeps one heap list per call; `logstats` 183 to 139 ms, against 84 ms with the pass.
- A runtime list with inline room for a few pieces: changes the list layout every list user depends on.
- A lazy iterator for `split` in HIR: removes the list for `for` loops only; `f[3]` on a stored list still needs it.
- Do nothing: `logstats` stays 3x slower than C.

## Evidence and method

- Inputs: `bench/perf/gen.ms`-style generated files (`access.log`, `records.txt`), the same for C and ms1.
- Each number is the best of three runs of a release build; outputs are compared with `cmp` against the C build's.
- `callgrind` before the change showed ms1 in the copying `split_into` while C's build used `split_view_into` and `split_at`; after it, ms1 calls the same runtime functions as C for the shapes the pass rewrites.
- Peak memory is unchanged by design: pieces were already freed per line; the saving is time.
- What is left in `grep` and `sortrecords` is not splitting: `sortrecords` spends its time in the generated sort comparator (`.sortcmp` and `merge_halves`), where C specializes the closure. That is a separate problem and a separate PR.

## Rollout

- Left out on purpose: `split_first` for `split(..)[0]` (a separate change, after the general temporary-drop fix lands) and stage 3.

- One PR: the two ops, the pass, both backends, the fixture, the emit test, the wiki page and this proposal.
- The pass runs in the same pipeline for Debug (Cranelift) and Release (LLVM); both emit the same runtime calls.
- No flag: a rewrite that is wrong would show as a changed output of the fixture on both build types, which the PR runs.

## Tests

- `compiler/emit/src/emit_test.ms`: the frame form calls `split_view_into` with an `[8 x %MsString]` buffer; it does not call `split_view`.
- `tests/lang/strings/split-read-in-place-needs-no-heap-list.ms`: 0, 1, 2, 8, 9 pieces, a long text, a multi-byte separator, an empty separator over multi-byte text, a kept list, and 300 pieces.
- Wiki: `design/wiki/compiler/a-read-only-split-needs-no-heap-list.md`.
