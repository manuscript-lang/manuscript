# Harden and shrink the linter

* Status: **Proposed** (2026-12-09, main at `claude/project-thread-s68pwh` base; skeptical review: done, changes applied)
* Authors: [Chinmay](https://github.com/chinmaymk)
* Implementation: not yet implemented
* Direction: "harden the linter, bring the best lint from other languages; configurable in ms.toml; size limits on files and functions and measures of complexity we should keep low"; "drastically reduce the code required to perform lint" (2026-12-08)

## Summary

- Problem: lint has 31 rules in 3,116 lines of C (`src/tooling/lint*.c`, headers excluded), no configuration, no size or complexity limits, no performance rules, and a hand-rolled tree walk in most rule files.
- Change: `[lint]` in `ms.toml`; size, complexity and performance rules; and a rewrite that makes rules small data plus one shared walk, targeting at most half today's C.
- Decision requested: the rule picks (Detailed design 3), the defaults (2), and the declarative rewrite table (4).

## Motivation

- Nothing limits a `.ms` file or function: `src/stdlib/data/html.ms` is 5,657 lines (measured, `wc -l`).
- Severity and thresholds cannot change per project. `ms.toml` rejects every table but seven (`manifest.c` `classify_table`).
- Four rules never fire (MSL110, MSL120, MSL122, MSL129; the type error stops the check first, see the tooling checklist) yet still carry code.
- `lint_recursion.c` hand-writes its walk (`visit_always`) though `walk.h` has `MsVisitor`; the other files use the visitor but each has its own scan struct and expression/statement `switch`.
- `ms_lint_modules` skips `@std`, and runs semantic rules only when the program has no diagnostics, so the editor loses semantic lint on any type error.
- Each new rule today costs 50 to 150 lines of C plus a table row and a doc row.

## Proposed solution

```toml
[lint]
deny_warnings = true

[lint.rules]            # off | warning | error
MSL124 = "off"
MSL141 = "error"

[lint.limits]           # suggested values; each limit is off until set
project_lines = 50000
file_lines = 600
function_lines = 60
parameters = 5
nesting_depth = 4
cyclomatic = 10
cognitive = 15
```

One site is allowed with a mandatory reason, on the line above: `// ms: allow MSL138 state machine, split in #123`. A directive with no reason is an error. There is no file-wide or project-wide suppression and no baseline file, which would freeze existing hits.

## Detailed design

### 1. Configuration

- `MsManifest` gains `MsLintConfig {deny_warnings, severity[rule], limit[6]}`; `classify_table` accepts `lint` and `lint.rules`/`lint.limits`. An unknown rule code or limit is a manifest error naming the valid ones.
- `ms_lint_modules(arena, program, findings)` takes the config. Severity comes from `config.severity` or the rule's default; `off` drops findings before they are stored. Config applies to project files. `ms check --only lint --std` is new: it lints `@std` with the default config, and `deny_warnings` never fails it, so stage 6 can see stdlib hits.
- Callers of `ms_lint_modules` (`check_command.c` twice, `lsp_analysis.c`, `lsp_actions.c`) pass the config from the project root. `// ms: allow CODE reason` shares MSL136's directive parser.
- `ms check --only lint` on a file target uses the nearest `ms.toml`, as for imports. `ms help MSL141` prints the active value.

### 2. Size and complexity rules (new, warnings by default)

| Code | Finding | Default |
| --- | --- | --- |
| MSL137 | file lines of code | 600 |
| MSL154 | project lines (checked `.ms` modules; lines of code) | 50,000 |
| MSL138 | function lines of code (signature to closing brace) | 60 |
| MSL139 | parameters | 5 |
| MSL140 | nesting depth of blocks, loops, matches | 4 |
| MSL141 | cyclomatic: 1 + `if`, `else if`, `for`, `while`, match arm, `and`, `or`, `?` | 10 |
| MSL142 | cognitive: each branch +1, plus its nesting depth; `else` +1; a sequence of the same `and`/`or` counts once | 15 |

All six come from one `MsVisitor` pass per function, computing counters together. The message names the measure and the worst contributor, for example `cognitive 21 > 15; deepest at line 88: if inside for inside match`.

### 3. Rules borrowed from other languages (new)

Each is skipped if the checker already reports it.

| Code | Finding (source) | Example |
| --- | --- | --- |
| MSL143 | redundant clone (clippy `redundant_clone`) | `out.append(name.clone())` when `name` is not used again |
| MSL144 | owned parameter only read (clippy `needless_pass_by_value`) | `fn size(path: String)` that only calls `path.length()` |
| MSL145 | identical branches or operands (staticcheck SA4000, clippy `if_same_then_else`) | `if a { x = 1 } else { x = 1 }` |
| MSL146 | `else` after a branch that returns (ruff RET505) | `if bad { return err(e) } else { work() }` |
| MSL148 | wildcard arm on a variant type (clippy `wildcard_enum_match_arm`) | `_ => 0` hides new cases |
| MSL149 | Result statement discarded (errcheck, `must_use`) | `save(file)`; write `save(file)?` or `void save(file)` |
| MSL150 | blanket effect allow | `// ms: allow_effect *` |
| MSL151 | boolean flag parameter (ruff FBT) | `draw(x, true)`; use a named type |
| MSL152 | single-use binding (clippy `let_and_return`, general form) | `t := f(x); return g(t)` |
| MSL153 | long boolean chain (more than 4 operands) | `a and b or c and not d and e` |

Performance rules, each shipped only with a `bench/perf` case showing the flagged shape is slower than the fix:

| Code | Finding | Fix |
| --- | --- | --- |
| MSL160 | clone inside a loop whose result is only read | borrow |
| MSL161 | `m.has(k)` then `m[k]` | one `m.get(k)` |
| MSL162 | `s += piece` on text in a loop | collect, then `join` |
| MSL163 | `xs.contains(x)` in a loop over another list | use a Set |
| MSL164 | `xs.sorted()[0]` or `.last()` of a sorted copy | `xs.min()`, `xs.max()` |

Each message states the cost, for example `xs.contains is O(n) inside a loop over ys: O(n*m)`. A perf rule with no real hit in `src/stdlib` and `tools/ms1` is dropped.

### 4. Shrinking the code

1. **Delete what never fires**: MSL110, MSL120, MSL122, MSL129 (`lint_calls.c:24`, `lint_terse.c:161,283`, `lint_terse_stmts.c:434`) with tests, docs and rows. A test first proves each cannot fire after the type error.
2. **One shared walk**: a single `ms_walk_decl` pass per function replaces the hand-rolled switches in `lint_recursion.c`, `lint_unreachable.c` and `lint_imports.c`. Rule files register hooks on one `LintScan`; the `TerseScan` and `Scan` structs merge into it.
3. **Declarative rewrites**: the pure-rewrite rules (MSL118, 130, 131, 132, 134, 135 and the one-expression forms of 125 and 126) become rows in one embedded table, parsed by the existing Manuscript parser:

   ```text
   MSL118  $x.length() == 0   =>  $x.is_empty()      where $x: String | List | Map | Set
   MSL127  $m[$k.clone()] = $m.get($k).get() - $v  =>  $m[$k] -= $v
   ```

   One matcher (about 300 lines) binds `$name` to subtrees, checks the `where` types from the checker's `MsCheckProgram`, and emits the finding plus the `--fix` edit from the replacement. The matcher states: `$x` repeated means equal subtrees; patterns match an expression or one statement; `where` is a type guard. Rules that need use counts, siblings, source spans or control flow stay in C: MSL121, 123, 124, 127 (multi-statement), 128, 112, 103, 111, 114, 116, 143, 145, 146. Edits keep today's CRLF handling; each ported rule gets a CRLF fixture and an apply-twice test.
4. **Measure, no promise**: report `lint*.c` lines after stage 1 and stage 4. The matcher PR lands only if the port shows a net drop. Expect 400 to 600 lines of `lint_terse_stmts.c` to stay. Files stay under 1,000 lines.

### Status of the limits

The suggested values flag thousands of existing functions in `tools/`, `tools/ms1` and the stdlib (measured: `make repo-check` with the limits on). So limits are opt-in: unset means off. A tree turns them on once it is clean, stdlib first (stage 6). Nothing is frozen or skipped.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/project/manifest.c/.h` | `[lint]` tables, `MsLintConfig` | `tests/commands/check` manifest accept and reject cases |
| `src/tooling/lint*.c` | shared walk, metrics, rewrite matcher, new rules | per-rule fixtures in `tests/commands/check` |
| `src/tooling/lint_rules.c` | table rows, config severity | `ms help MSL1xx` output |
| `documentation/developer-tooling/`, `project-configuration.md` | rules, `[lint]` | `docs-check` |
| `design/wiki/tooling-and-docs/` | lint design lessons | `repo-check` |
| `src/stdlib/**` | split hits at the root (separate PRs) | `ms check --only lint --std` |

## Alternatives considered

- **Split**: config and limits (stages 2, 3) and the borrowed rules (stage 5) are separate PRs; the rewrite table (stage 4) is separate and optional.
- **Do nothing**: the stdlib keeps 5,000-line files and no project can tune lint.
- **Baseline file of existing hits**: rejected; it freezes violations, which the project rules forbid. Hits are fixed in the stdlib or reported.
- **Rules written in Manuscript** (as in `tools/ms1/tooling`): rejected for now; the shipping linter is C, and the table keeps the dependency-free build. The table format could move to `.ms` later.
- **Config by rule name** (`function-too-long`): codes are already what `ms help` and `--json` use; one name per rule can be added later.

## Stages

1. Delete never-firing rules; shared walk (no behavior change; existing lint fixtures pass).
2. `[lint]` config and `// ms: allow` directive.
3. Size and complexity rules (MSL137 to MSL142).
4. Rewrite table and matcher; port the pure-rewrite rules (same findings and fixes).
5. New rules MSL143 to MSL153, then performance rules with benchmarks.
6. Stdlib fixes, one PR per area. Limits move from warning to error only when the stdlib is clean.

## Open questions

- Warnings or errors for MSL137 to MSL142 at first? Recommend warnings, then errors after stage 6.
- Which of MSL143 to MSL153 and MSL160 to MSL164 ship? Recommend 143, 144, 145, 146, 148, 149, 150, 152, and 161 to 164.
