---
name: create-pr
description: Open or update a Manuscript pull request (four-section body, batched, auto-merge, self-reviewed), and file or fix GitHub issues.
---

# Pull requests and issues

Chinmay's standing asks: each PR "describes the problem it's solving, the proposed change, alternatives considered"; "get the PRs merged on green CI"; fewer, larger PRs; explain it simply, with code examples; find the root cause, no patch fixes.

## The PR

1. **Batch.** One problem per PR, but combine related and tightly coupled changes into one larger PR. Search open PRs and issues first so work is not duplicated. Stack an independent follow-up on the open branch instead of waiting on CI.
2. **Self-review in the same thread before opening.** Read your full `git diff` directly in the current thread — do not spin up a separate review subagent. Check for: guessed limits or depth caps, special cases, logic duplicated across LLVM and Cranelift, raw `malloc`/`free`, skipped or frozen tests, leaks, files over 1000 lines. Fix what you find and note findings in Testing.
3. **Body, four sections, in plain short sentences with code examples** (attribution lines the harness requires go around them): **Problem** (what is wrong, who hits it, a concrete trigger); **Proposed change** (the behavior that changes and why it fixes the problem); **Alternatives considered** (including doing nothing, and why each lost); **Testing** (each new test by name and what it pins, commands run with results, what was not run).
4. **Prove claims.** Link source, tests or output. Perf claims carry before/after numbers; behavior claims carry a repro. Mark inference as inference. Flag API, diagnostic or artifact changes and migration. Keep wiki pages and skills in sync when the change touches them.
5. **Open ready for review, never a draft, and enable squash auto-merge in the same step.** The owner does not review PRs. Title: imperative, specific, under about 70 characters.
6. **Keep it green.** Watch CI, merge `main` on conflicts, fix failures from the cause and never skip or disable a test. PRs run Linux only; for platform-sensitive changes dispatch `.github/workflows/ci.yml` with `platforms: all` ([why](../../design/wiki/repository/pr-checks-skip-windows-so-dispatch-the-full-matrix.md)). If Chinmay holds a PR, turn auto-merge off and say so.
7. **Stacked PRs:** auto-merge cannot be enabled on a PR based on another PR's branch. After the lower PR squash-merges, rebase onto `main` dropping old commits (`git rebase --onto origin/main <old base>`), retarget, then enable auto-merge.
8. **Report back simply:** the result first, then the problem, fix and choice in short sentences.

## Issues

- **Filing:** search first and link duplicates. One problem per issue; a title under about 70 characters naming the symptom. Body: Problem with the smallest repro that runs as written, Expected vs actual with exact output, Proposed direction, Alternatives. Keep facts apart from hypotheses.
- **Fixing:** confirm it is a real bug (an issue that does not make sense is closed, not built); add the `in progress` label; reproduce on `main`; fix the root cause in the general layer; a workaround needs its own issue naming its removal condition; test at the layer that fails; open the PR with `Fixes #N`. After merge, remove the label, close and verify every fixed issue, and delete obsolete workarounds.

Follow [standing project rules](../../design/wiki/repository/standing-project-rules-from-the-owner.md).
