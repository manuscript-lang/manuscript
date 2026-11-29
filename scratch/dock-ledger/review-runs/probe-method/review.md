# Manuscript review report (format 2)

- input: diff (1 files, 1 source, +3 -0)
- result: 2 need attention, 8 internal

## 1. SUMMARY

- changed entities      10
- contract              0
- effect                2
- error flow            0
- resource              0
- internal only         8

## 2. LOOK HERE FIRST

| # | TIER | ENTITY | CHANGE | REACH | WHERE | SCORE |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | EFFECT+ | run_total | reaches: + std.net.connect | 1 | src/main.ms:41 | 8 |
| 2 | EFFECT+ | main | reaches: + std.net.connect | 0 | src/main.ms:61 | 6 |

## 3. EVIDENCE

| # | DETAIL |
| --- | --- |
| 1 | id: src/main.ms#fn#run_total \| path: run_total -> @std/core.ms#fn#print \| score: effect_reach +6, reach(1) +2 |
| 2 | id: src/main.ms#fn#main \| path: main -> run_total -> @std/core.ms#fn#print \| score: effect_reach +6 |

## 4. EFFECTS

- none

## 5. ERROR FLOW

- none

## 6. RESOURCES

- none

## 7. DEPENDENCIES

- + src/ledger.ms imports @std/net/fetch.ms

## 8. INTERNAL

- Ledger (body changed)
- Ledger (body changed)
- Ledger (body changed)
- Ledger (body changed)
- Ledger (body changed)
- +3 more (use --all)

## 9. READING THIS REPORT

- Static analysis of checked source; tests are not run.
- INTERNAL means no tracked contract, effect, error-flow, or resource change; runtime behavior can still change.
- Use --explain <number|id> with --diff for evidence and a focused diagram.

digest sha256:e5dfdd31c582cadb7691e8d152326aca9e8c800222300e0bc987f88bb2690b4c
