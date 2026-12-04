[Wiki](../index.md) › Repository maintenance

# Repository maintenance

Cleanup, CI, releases, Pages, and Windows targets.

- [Pages deployment and Pages administration have different permissions](pages-deployment-and-pages-administration-have-different-per.md): Pages deploy token permissions vs site build-type administration.
- [Repository cleanup must remove duplicated work and layers](repository-cleanup-must-remove-duplicated-work-and-layers.md): keep clear layer boundaries and one implementation per shared behavior.
- [PRs run Linux only; Windows and macOS run on main](pr-checks-skip-windows-so-dispatch-the-full-matrix.md): host-sensitive changes dispatch `.github/workflows/ci.yml` (`platforms: all`) on the branch.
- [Standing project rules from the owner](standing-project-rules-from-the-owner.md): PR auto-merge, platform parity, workarounds, Manuscript first, dependencies, memory model, glibc floor, minimal cross-thread state.
- [Pull request CI has a ten-minute budget](pull-request-ci-has-a-ten-minute-budget.md): two Linux jobs per PR under 600 s (`ctest`, `lint`, `repo-check`, `docs-check`, `conform`, `count-check`), no sharding.
- [Fixes address the root cause, not a name or shape](fixes-address-the-root-cause-not-a-name-or-shape.md): no special case keyed on a name, op shape, or benchmark; fix the general layer.
