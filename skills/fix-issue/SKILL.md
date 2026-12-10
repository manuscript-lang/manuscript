---
name: fix-issue
description: File a Manuscript issue with evidence, or fix one end to end: label it, find the root cause, test, open the PR with auto-merge, and close it after merge.
---

# Fix an issue

1. **Claim.** Search open PRs and issues for duplicates, then add the `in progress` label to the issue.
2. **Reproduce** with the smallest program on current `main`. Read [manuscript-change](../manuscript-change/SKILL.md) and the wiki checklists for the surfaces it touches.
3. **Find the root cause.** Fix it where the wrong behavior starts, in the general layer. No special case keyed on a name, an op shape or one benchmark or test; if only a hack fits, say so on the issue instead of shipping it. A temporary workaround needs its own issue naming the removal condition.
4. **Test** at the layer that fails for the right reason, within the [CI budget](../repository-maintenance/SKILL.md#ci-time). Never skip a platform; dispatch the Windows or macOS CI for platform-sensitive changes.
5. **Open the PR** with [create-pr](../create-pr/SKILL.md): ready for review, squash auto-merge on, `Fixes #N` in the body. Start the next slice on a stacked branch instead of waiting on CI.
6. **Close what cannot be fixed.** An irreproducible bug is closed with the evidence. A PR that needs another design round is closed, not merged; the design goes back through [author-proposal](../author-proposal/SKILL.md).
7. **After it merges**, remove the `in progress` label, close every issue the PR fixes and check each is closed, and delete any workaround the fix made obsolete.

## Filing an issue

Search issues and PRs first and link duplicates. One problem per issue; a title under about 70 characters that names the symptom, not a guess at the cause. Body (or `.github/ISSUE_TEMPLATE/` form): **Problem** with the smallest repro that runs as written and the checkout; **Expected vs actual** with exact output and the guide or test that defines expected; **Proposed direction** and the surfaces it reaches (say so if the fix is unknown); **Alternatives** and why they were set aside. Keep observed facts apart from hypotheses.
