[Wiki](../index.md) › Repository maintenance

# Repository maintenance

Cleanup, CI, releases, Pages, and Windows targets.

- [Documentation and site inputs keep their own homes](documentation-and-site-inputs-keep-their-own-homes.md): authored guides live in `documentation/`, site inputs in `website/`, and Pages output builds into `.artifacts/book/`.
- [Pages deployment and Pages administration have different permissions](pages-deployment-and-pages-administration-have-different-per.md): Pages deploy token permissions vs site build-type administration.
- [Repository cleanup must remove duplicated work and layers](repository-cleanup-must-remove-duplicated-work-and-layers.md): keep clear layer boundaries and one implementation per shared behavior.
- [Repository tools are Manuscript programs](repository-tools-are-manuscript-programs.md): runners and checks live in `tools/*.ms`; pre-`ms` bootstrap stays in `cmake/`.
- [PRs run Linux only; Windows and macOS run on main](pr-checks-skip-windows-so-dispatch-the-full-matrix.md): host-sensitive changes dispatch `.github/workflows/ci.yml` (`platforms: all`) on the branch.
- [Standing project rules from the owner](standing-project-rules-from-the-owner.md): PR auto-merge, platform parity, workarounds, Manuscript first, dependencies, memory model, glibc floor, minimal cross-thread state.
- [Pull request CI has a ten-minute budget](pull-request-ci-has-a-ten-minute-budget.md): two Linux jobs per PR under 600 s (`ctest`, `lint`, `repo-check`, `docs-check`, `conform`, `count-check`), no sharding.
- [Fixes address the root cause, not a name or shape](fixes-address-the-root-cause-not-a-name-or-shape.md): no special case keyed on a name, op shape, or benchmark; fix the general layer.
- [C line counts are one statement per line](c-line-counts-are-one-statement-per-line.md): C is written and counted one statement per line within 120 columns (`src/.clang-format`, `format-check`).
- [Runtime natives are declared once, in the stdlib](runtime-natives-are-declared-once-in-the-stdlib.md): no C prototype for a Manuscript-only native; lint `native-entry` replaces `-Wmissing-prototypes` in `src/runtime`.
