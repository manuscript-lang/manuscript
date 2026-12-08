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
| twins, ifconv, opt_thread | 0 of 23 | removed in Stage 3; see below |
| opt_copyelim_takes | 0 of 23 | kept in Stage 3: fails `count-check` (`field_via_clone`: allocs 22 -> 42) |

So the shape-named passes are not dead weight: they buy up to 10x. Four passes change no binary on this suite. A wider check across the C compiler corpus (`bench/perf/suite`, `bench/perf/guards`, extended `bench/perf`, `tests/format`, and `count-check` with `MS_CACHE=off`) showed `opt_copyelim_takes` is required (`field_via_clone` fails `count-check` without it, and `suite/dedupe` changes `1.000001x`), as is `cpe_move_dead_sources` (`suite/strings` rises `+0.147%` when off). By contrast, `twins`, `ifconv`, `opt_thread`, `cpe_unbox_dead_options`, `sm_dropped_somes`, and `sm_alts_drop_dead` had no positive performance or ownership-count effect across the measured C benchmarks (`twins`: 0/85 diff on suite+guards+extended+format; `ifconv`: all 8 changed Release binaries faster or within `+0.001%` under callgrind `--branch-sim=yes`, including `csv` `1.000011x`, `datastructures` `0.999862x` Ir / `-515` mispredicts, and `csv-streams` `0.999999x` Ir / `-14,192` mispredicts; `opt_thread`: `suite/graph` `0.999813x`, `competence` `1.000000x`, `guard-image` `0.999996x`, `json-failure` `0.998306x`, `element-types` `1.000037x` with one unboxed `opt<Job>` join and 0 heap allocations, `datastructures` identical). Those zero-effect passes and sub-passes were removed in Stage 3. Not measured: compile time per pass (the 6 s optimize cost), and the runtime and optimizer budget rows are estimates until stages 1 and 2 land with numbers. `MS_OPT_OFF=all` is a measuring aid, not a supported mode: it also skips steps that later passes may rely on.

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

0. **Gate (done).** `MS_OPT_OFF=<step,...|all>` skips named steps (`opt_pipeline.c`, `opt_util.c`; function passes `simplify copyelim range`; inside steps `sortgen strfuse appendfast viewfast bytesfast strfast`). `MS_OPT_VERIFY=1` verifies the module after every module step (not yet after per-function rounds) and names the step that broke it. Regeneration of the table above: build each suite program with each switch, compare callgrind totals.
1. **One driver.** Walk the call graph bottom-up once so a function is optimized after its callees are final (`two-pass-optimizer.md`). One direct-call graph updated in place replaces the 11 rebuilds the caching thread measured. Gate: no suite program above +0.5% instructions; optimize time down. Measured 2026-12-07 on ms1 (Debug, `MS_CACHE=off`): the optimizer is 4.3 s of a 16.7 s build. Callgrind (57G instructions): `opt_simplify_func` 28%, `range` 11%, `copyelim` 7%, the inliner 6%. Running one round of the per-function passes instead of three changes nothing (4.2 s vs 4.3 s, equal output size), so the cost is code volume times visits, as `two-pass-optimizer.md` found. The only real saving is fused forward and backward walks, a rewrite that changes output; the owner chose not to start it. Closed, not scheduled.
2. **Fast paths stay generated MIR** (owner direction, `design/wiki/compiler/runtime-fast-paths-are-generated-mir-with-a-runtime-twin.md`: no raw memory or byte primitives in Manuscript). Only the scaffolding the seven passes repeat (role lookup, `inline(always)` function creation, call-site rewrite) moves into `opt_build`. Measured 2026-12-07: the one repeated piece is the driver loop (find the `callrt`, build one helper per key, rewrite the call) in `strfast`, `viewfast` and `bytesfast`. A shared `opt_fastpaths` driver gave byte-identical MIR on 64 programs including ms1, but saved no lines (+6 net with its own file), so it was not shipped. The rest of the 2.5k lines is the generated MIR itself, which the owner direction keeps. Stage 2 is closed with no reduction. Gate for any stage: instruction counts equal on every row above, and `make count-check` (allocation counts), which catches what instruction counts miss.
3. **Measure and prune zero-effect passes (done for C corpus; Stage 4a extended).** Measured `twins`, `ifconv`, `opt_thread`, `opt_copyelim_takes`, and dormant sub-passes across the full C benchmark/guard/count-check corpus. Kept `opt_copyelim_takes` and `cpe_move_dead_sources`; removed `opt_twins.c`, `opt_ifconv.c`, `opt_thread.c`, `cpe_unbox_dead_options`, `sm_dropped_somes`, and `sm_alts_drop_dead`. Stage 4a ablated 26 remaining passes/sub-passes across all 23 `suite` programs, 16 extended `bench/perf/` targets, `bench/perf/guards`, and `count-check`: kept `cpe_alias_stable` (required by `get_via_clone` under `count-check`), `cpe_unbox_dead_sources` (`csv-streams` +4.5%, `csv plain-write` +10.2%), `opt_entry_ranges` (`workers` +46.5%, `graph` +2.3%), `opt_inline_specialize_iface_args` (`iface` +42.3%), and `opt_simplify_map_probes` (`element-types` +1.97%); removed 9 zero-effect passes (`opt_optparam.c`, `opt_simplify_fuse_contains`, `sm_known_ifaces`, `sm_known_lists`, `opt_simplify_roundtrips`, `cpe_borrow_local_copies` / `opt_copyelim_local.c`, `cpe_literal_copies`, `cpe_unbox_across`, `rg_alias_loop_lists`).
4. **Core MIR, backend consolidation, and one builder interface** for both backends; **one ownership-facts pass**. Core MIR ops + backend consolidation (`core-mir-ops.md`, Stage 4b) cut 10 ops, expanded `NarrowChk`/`SDivChk`/`SRemChk`/`ClosureNew` post-opt, severed `MirGlue` from backends, and consolidated `emit/` (`36->14`) + `emit_cl/` (`26->13`, `emit` `7.7k`, `emit_cl` `4.7k`).
5. **Tools and runtime pieces to Manuscript**, last, each with `bench/perf` parity.

Safety net for every stage: pass-off oracle (corpus output identical with `MS_OPT_OFF=all`, both backends); `MS_OPT_VERIFY=1` in CI; `MS_CACHE=verify` for any cache change.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/opt/opt_pipeline.c`, `opt_util.*`, `opt_inline.c` | named steps, `MS_OPT_OFF`, `MS_OPT_VERIFY` | `--emit mir --opt` with verify; suite builds identical with no switch |
| `cmake/targets/compiler.cmake`, `src/compiler/opt/opt_{pass.h,twins.c,ifconv.c,thread.c,optparam.c,copyelim*,simplify*,range*}` | delete verified zero-effect Stage 3 & Stage 4a passes and sub-passes | `ctest`, `make conform`, `make count-check`, `make perf-counts`, `MS_OPT_VERIFY=1` |

## Alternatives considered

- Do nothing: no way to tell which of 22k optimizer lines earn their place.
- Delete the shape-named passes: measured above, loses up to 10x.
- C as a seed for the Manuscript compiler (about 24k C): the only 10x route, but reverses "C is THE compiler". Left to Chinmay.

## Open questions

- Whether stage 5 (runtime to Manuscript) is worth its startup and speed risk; recommend deciding after stage 3 with numbers.
