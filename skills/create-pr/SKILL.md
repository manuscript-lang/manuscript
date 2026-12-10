---
name: create-pr
description: Open or update a Manuscript pull request (four-section body, auto-merge), and file or fix GitHub issues.
---

# Create a pull request

Use when opening a PR or rewriting a PR body. Run the checks from [development checks](../../documentation/contributing/development.md) first; [manuscript-change](../manuscript-change/SKILL.md) covers tracing the change.

## Body

Use these four sections, in this order, then Documentation and Compatibility lines only where they apply. A harness-required attribution block or footer goes around the sections (marker lines first, footer last) and never replaces them: a Summary-only body does not satisfy this skill.

1. **Problem**: what is wrong or missing, who hits it, and a concrete trigger (input, command, or diagnostic). Not a restatement of the diff.
2. **Proposed change**: what the PR does and why that fixes the problem. Name the behavior that changes, not every file touched.
3. **Alternatives considered**: other approaches, including doing nothing, and why each was rejected. If none were viable, say why. Do not invent strawmen.
4. **Testing**: list each new or changed test by name and what it verifies (the behavior or regression it pins). Then the commands run with results. State what was not run and why. If no tests were added, say why none apply.

## Rules

- One problem per PR. Split unrelated fixes.
- Title: imperative, specific, under about 70 characters.
- Claims need evidence: link source, tests, or output. Say when something is inferred.
- Flag public API, diagnostic, manifest, or artifact changes and any migration.
- Keep skills, `design/wiki/` pages, and discovery links in sync when the change touches them (see [manuscript-change](../manuscript-change/SKILL.md#record-durable-lessons)).
- Self-review before opening: read the whole diff (an independent reviewer subagent that has not seen your reasoning is best) for guessed limits, special cases, duplicated backend logic, raw `malloc`/`free`, frozen or skipped tests, leaks, and files over 1000 lines. Put what it found, and what you changed because of it, in the Testing section ([rule](../../design/wiki/repository/standing-project-rules-from-the-owner.md)).
- Do not merge with failing checks. Fix the cause; never skip or disable a test.

## Merging

- Open every PR ready for review, not as a draft, and enable squash auto-merge in the same step so it lands when required checks pass; do not merge by hand while checks are pending. The owner does not review PRs; an independent reviewer subagent challenges a structural proposal before implementation (see [AGENTS.md](../../AGENTS.md#shared-guidance-and-checks)).
- Auto-merge only waits for green CI, so keep the PR green: watch it, merge or rebase `main` on conflicts, and fix failures from the cause rather than re-running.
- PRs run the Linux legs only; the other platform legs run on `main` after merge. For a host-specific change, dispatch `.github/workflows/ci.yml` on the branch with `platforms: all` ([why](../../design/wiki/repository/pr-checks-skip-windows-so-dispatch-the-full-matrix.md)).
- If the user holds a PR, turn off its auto-merge and say so.
- Stacked PRs: auto-merge cannot be enabled on a PR whose base is another PR's branch. When the lower PR squash-merges, rebase the next one onto `main` dropping the old commits (`git rebase --onto origin/main <old base>`), retarget it to `main`, then enable auto-merge. Check every open PR for conflicts after each merge.

## Issues

- **Filing:** search issues and PRs first and link duplicates. One problem per issue, a title under about 70 characters naming the symptom. Body: Problem with the smallest repro that runs as written, Expected vs actual with exact output, Proposed direction (say so if the fix is unknown), Alternatives. Keep facts apart from hypotheses.
- **Fixing:** add the `in progress` label, reproduce on current `main`, fix the root cause in the general layer (no special case; a workaround needs its own issue naming its removal condition), test at the layer that fails for the right reason, and open the PR with `Fixes #N` and auto-merge. Close an irreproducible bug with the evidence; a PR needing another design round is closed, not merged. After it merges, remove the label, close and verify every fixed issue, and delete workarounds the fix made obsolete.
