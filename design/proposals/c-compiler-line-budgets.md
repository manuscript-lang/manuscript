# C compiler line budgets and a perf gate

* Status: **Proposed** (2026-12-07, checked against `7226245a` plus the `MS_OPT_OFF` and `MS_OPT_VERIFY` switches in this PR)
* Authors: [Chinmay](https://github.com/chinmaymk)
* Implementation: stage 0 in this PR; later stages not yet implemented
* Direction: "we shouldnt lose functionality", "we need to ensure we dont lose perf as part of this" (Chinmay, 2026-12-07)

## Summary

- Problem: the C compiler and tools are about 241k lines (compiler proper 117k). Nobody can say which optimizer passes earn their lines.
- Change: rebuild layer by layer to line budgets, gated by exact instruction counts. Stage 0 (this PR) adds the switches that make a pass removable or replaceable safely.
- Decision requested: approve the budgets and stage order. No feature and no benchmark may regress at any stage.

## Motivation

Lines per layer (C only, no `third_party/`, no tests): runtime 68.5k, opt 22.1k, check 22.1k, lower 18.3k, mir 18.4k, cli+tooling+lsp 35.5k, syntax 14.6k, own 9.6k, emit 8.3k, emit_cl 4.5k. Measured on ms1 (197k lines, `ci` preset, 4 cores): check 1.8 s, lower +0.8 s, optimize +6.0 s (11 s CPU), LLVM IR text +5.2 s (5.8M lines).

Pass ablation (`MS_OPT_OFF=<name>` with the step names as spelled in `opt_pipeline.c`; an unknown name is a silent no-op, and every row below was checked to change at least one binary or to be a real zero by rebuilding with the right name; 23 programs in `bench/perf/suite`, exact instruction counts under callgrind, deterministic builds). Instructions with the pass off over full pipeline:

| Pass | Programs changed | Worst case when off |
| --- | --- | --- |
| inline (all) | 23 | `report`, `jsonrt`, `regex` do not finish in 30 s (over 1000x) |
| strfuse | 3 | regex 10.9x, strings 2.9x, exprparse 1.7x |
| strfast | 15 | wordfreq 4.4x, sortrecords 1.3x |
| opt_splitview | 6 | pargroup 1.78x, logstats 1.64x |
| sortgen | 6 | sortrecords 1.73x |
| probe_step | 5 | wordfreq 1.30x |
| viewfast | 5 | csvgroup 1.21x |
| range, opt_exit_drops, appendfast, opt_bytetake, opt_fuse_step | 4 to 15 | 1.08 to 1.15x |
| twins, ifconv, opt_thread, opt_copyelim_takes | 0 of 23 | 1.000x on the suite; removed in stage 3 (below) |

So most shape-named passes are not dead weight: they buy up to 10x. Four did not earn their place. A wider check (all of `bench/perf`, `tests/format`, and ms1) found that `ifconv` changes 10 binaries, `opt_thread` 4, `opt_copyelim_takes` 1, and `twins` changes the ms1 MIR. Exact instruction counts on every changed program, with the pass off, moved by under 1.2% in both directions (`datastructures` ran 1.1% fewer without `opt_copyelim_takes`, `csv-streams/probe` 0.4% more). Building ms1 itself with each pass off and running it under callgrind gave 0.1% to 0.4% fewer instructions. The merge-sort shape that motivated `twins` and `ifconv` builds the same binary with them off, and wall time is equal. The four passes (about 1.4k lines) were removed in stage 3. Not measured: compile time per pass. `MS_OPT_OFF=all` is a measuring aid, not a supported mode: it also skips steps that later passes may rely on.

## Detailed design

Budgets (hand-written C lines, estimates). No row drops a command, a backend, the LSP or a stdlib module.

| Layer | Today | Budget | How |
| --- | --- | --- | --- |
| syntax | 14.6k | 4k | one grammar table drives parser, formatter, LSP |
| check + own | 31.7k | 12k | ownership computed once as facts on the typed tree (`unified-own-facts.md`) |
| lower + mir | 36.7k | 10k | about 40 core instruction kinds instead of 149; records, options, strings, lists lower in one place |
| opt | 22.1k | 4k | keep what LLVM cannot know; fast paths stay generated MIR on one shared scaffold |
| backends | 12.8k | 5k | one builder interface of about 40 primitives; op semantics written once |
| link, project, base, cli | 38k | 12k | one cache store and serializer |
| tooling, lsp, lint | 21.6k | 2k C | compiler exposes tree and facts as data; tools in Manuscript |
| runtime | 68.5k | 15k | C keeps scheduler, allocator, strings, lists, maps, libuv/openssl glue; json, ws, archive, regex, decimal, bignum text move to stdlib |

Stages, each lands green with the perf gate:

0. **Gate (this PR).** `MS_OPT_OFF=<step,...|all>` skips named steps (`opt_pipeline.c`, `opt_util.c`; function passes `optparam simplify copyelim range`; inside steps `sortgen strfuse appendfast viewfast bytesfast strfast`). `MS_OPT_VERIFY=1` verifies the module after every module step (not yet after per-function rounds) and names the step that broke it. Regeneration of the table above: build each suite program with each switch, compare callgrind totals.
1. **One driver.** Walk the call graph bottom-up once so a function is optimized after its callees are final (`two-pass-optimizer.md`). One direct-call graph updated in place replaces the 11 rebuilds the caching thread measured. Gate: no suite program above +0.5% instructions; ms1 optimize time down.
2. **Fast paths stay generated MIR** (owner direction, `design/wiki/compiler/runtime-fast-paths-are-generated-mir-with-a-runtime-twin.md`: no raw memory or byte primitives in Manuscript). Only the scaffolding the seven passes repeat (role lookup, `inline(always)` function creation, call-site rewrite) moves into `opt_build`. Expect about 20% of those 2.5k lines, not the 3 to 5k first estimated. Gate: instruction counts equal on every row above.
3. **Measure the four passes the suite does not exercise** (`twins`, `ifconv`, `opt_thread`, `opt_copyelim_takes`) on the programs where they change the binary; delete one only if its instruction count does not rise. Done, 2026-12-07: all four deleted (evidence in the pass-ablation paragraph above).
4. **Core MIR and one builder interface** for both backends; **one ownership-facts pass**.
5. **Tools and runtime pieces to Manuscript**, last, each with `bench/perf` parity.

Safety net for every stage: pass-off oracle (corpus output identical with `MS_OPT_OFF=all`, both backends); `MS_OPT_VERIFY=1` in CI; `MS_CACHE=verify` for any cache change.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/opt/opt_pipeline.c`, `opt_util.*`, `opt_inline.c` | named steps, `MS_OPT_OFF`, `MS_OPT_VERIFY` | ms1 `--emit mir --opt` with verify; suite builds identical with no switch |

## Alternatives considered

- Do nothing: no way to tell which of 22k optimizer lines earn their place.
- Delete the shape-named passes: measured above, loses up to 10x.
- C as a seed for the Manuscript compiler (about 24k C): the only 10x route, but reverses "C is THE compiler". Left to Chinmay.

## Open questions

- Whether stage 5 (runtime to Manuscript) is worth its startup and speed risk; recommend deciding after stage 3 with numbers.
