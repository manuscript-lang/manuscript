# In-Process `ms check` Driver

- Status: **Implemented** (skeptical review incorporated)
- Owner: Chinmay Kulkarni
- Created: 2026-11-29

## Summary

Run `ms check`'s steps (`types`, `fmt`, `lint`, and optional `test`) in-process instead of spawning 3–4 child `ms` CLI processes and serializing/re-reading temporary `.out`/`.err` files, while sharing one `MsGraph` + `MsCheckProgram` load, typecheck, and ownership pass across both `types` and `lint`.

## Motivation

`ms_check_all_command` (`src/cli/check_all_command.c`) currently creates a temporary directory (`manuscript-check-*`) and calls `ms_process_run` up to four times on `self_program` (`check --only types`, `fmt --check`, `check --only lint`, and `test`), writing `--json` documents and stderr to temp files and reading/parsing them back.

Measured baseline on this machine (macOS arm64, release/ci build, 5-run median on `tools/`):
- `ms check tools`: **307.9 ms**
- Breakdown of individual child commands (`--only types` / `fmt --check` / `--only lint`): **169.3 ms** + **38.6 ms** + **157.4 ms**

Beyond process-spawn and temporary-file I/O overhead, `check --only types` and `check --only lint` both call `check_input()` (`ms_project_load`, `ms_check_graph_analysis`, `ms_own_check`), compiling the entire project twice. Running all steps in-process shares one frontend pass across `types` and `lint` and eliminates all 3–4 CLI subprocess spawns.

## Design

### 1. Arena-owned capture buffers (`src/cli/`)

Because `ms_json_parse(MsArena *arena, MsSpan text)` stores `MS_JSON_BOOL` and `MS_JSON_NUMBER` slices pointing directly into `text`, all in-process capture helpers allocate returned `out`/`err` spans in `check_all_command`'s `MsArena` and accept `MsSpan target` directly (no NUL-termination assumptions on `-`-prefixed `./...` spans):

- `src/cli/check_command.{h,c}`:
  Add `MsCheckCaptured` (`int status; int64_t duration_ns; MsSpan out; MsSpan err;`) and:
  ```c
  void ms_check_run_types_and_lint(MsArena *arena, MsSpan target, bool deny_warnings,
                                   MsCheckCaptured *types_out, MsCheckCaptured *lint_out);
  ```
  - Calls `expand_workspaces` (capturing any `ms_project_workspace_members` error into `types_out->err` instead of `stderr` via `%.*s`).
  - Passes `bool std` explicitly instead of mutating the static `check_all_std` global.
  - Runs `ms_project_load`, `ms_check_graph_analysis`, and `ms_own_check` once per input, keeping `types_analysis` and `lint_analysis` separate. Only if `lint_out != NULL`, `types_out->status == 0` across all inputs, and `input` passed without errors does it run `ms_lint_modules` on the checked `MsCheckProgram`s. (Keep an array/list of checked programs or run lint per input only if we know types passed, OR hold `MsCheckProgram`s per input only when `lint_out != NULL` and release cleanly after checking all inputs!)
  -Wait: even simpler — let's check: if a multi-member workspace has 2 projects, keeping an array of checked `MsCheckProgram`s only during the single `ms_check_run_types_and_lint` call lets us check ALL inputs first, see if `types` failed on member 2, and skip `ms_lint_modules` on member 1 too! (Or allocate per-target slots in `arena`, freeing every `MsCheckProgram` before returning.)
  - Renders the exact `--only types --json` and `--only lint --json [--deny-warnings]` documents into `arena` and records separate `duration_ns` timings for types vs lint.

- `src/cli/fmt_command.{h,c}`:
  Add `int ms_fmt_run_check_json(MsArena *arena, MsSpan target, MsSpan *out_json, MsSpan *err_text)` sharing `fmt_resolve_targets`, `format_files`, and `write_report` (`check = true, json = true`), cleaning up on OOM and reporting `"ms fmt: out of memory\n"` into `*err_text`.

- `src/cli/test_document.{h,c}`, `src/cli/test_run.c`, `src/cli/test_command.{h,c}`:
  - Add `test_document_capture(MsStrBuild *into)` and `test_error_capture(MsStrBuild *into)` in `test_document.{h,c}` so both `test_document_finish()` (JSON output) and `test_print(stderr, ...)` (e.g. `ms: testing <member>`) capture cleanly across all workspace members, cleared by the caller after `test_targets()` returns.
  - Fix `run_together()` in `src/cli/test_run.c` to route child stdout via `test_print(stdout, output)` instead of `fwrite(..., stdout)` so raw test output never leaks past capture, and fix early-return cleanup in `test_input()` when `ms_dir_make_temp` fails.
  - Add `int ms_test_run_json(MsArena *arena, MsSpan target, MsSpan *out_json, MsSpan *err_text)` building a JSON test invocation directly over `target` (`test` still compiles and executes test binaries as usual).

### 2. Direct dispatch (`check_all_command.{h,c}`, `main.c`)

- Replace `run_step()` (`ms_dir_make_temp`, `ms_process_run`, `.out`/`.err` reads, `ms_path_remove_tree`) with direct in-process calls populating `Step`.
- Remove `ms_check_all_set_program` from `check_all_command.{h,c}` and `src/cli/main.c`.

## Alternatives Considered

1. **Do nothing**: Simple isolation, ~308 ms on `tools/`, 3–4 subprocesses and duplicate typecheck.
2. **In-process `types`/`fmt`/`lint`, keep subprocess for `test`**: Avoids capture plumbing in `test_*`, but retains `ms_check_all_set_program`, `run_step()`, temp dirs, and a 4th CLI spawn for `--test`. Adding `test_document_capture`/`test_error_capture` deletes all of `run_step()`.

## Verification

1. `cmake --build --preset ci`, `cmake --build --preset ci --target lint` (0 violations, all `.c` files `<= 1000` lines), `ctest --preset ci`.
2. `cmake --build --preset ci --target conform-commands` (all `tests/commands/check/*` pass), plus ad-hoc CLI checks for failing `types` (lint/test skipped), failing `fmt`, failing `test` in `--json` and text modes, `--test --json`, and `-`-prefixed/bad targets.
3. 5-run median timing of `.artifacts/build/ci/src/cli/ms check tools`:
   - Before (verified): **307.9 ms**
   - After (verified): **158.8 ms** (1.94x / 48.4% faster; 5 runs: 162.1, 156.0, 195.1, 158.0, 158.8 ms)
