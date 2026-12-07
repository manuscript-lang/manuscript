[Wiki](../index.md) › [Testing and conformance](index.md)

# The C `ms` replays the command fixtures; ms1 is checked by `selfhost-check`

Decision (Chinmay, 2026-12): the cut-over to ms1 waits until the C `ms` has ms1's features and speed. `conform` replays the corpus and `tests/commands` with the C `ms` and no longer builds ms1 (about 145 s less in the pull request job). CI no longer runs ms1 at all (2026-12-07); `ms run tools/selfhost-check.ms` is a by-hand check.

- The fixtures are the CLI contract. The C `ms` has no `map`, `review`, `inspect`, `help <code>`, `--watch` or `--profile` (see [keep the toolchain lean](../tooling-and-docs/keep-the-toolchain-lean-no-map-review-profile-watch.md)); its help pages are the fixtures' text.
- A fixture that the C `ms` and ms1 render differently is a real difference. Find which is right; do not record over the other. Example: `lint-effects-view-body` needed the C effects scan to follow a `for` loop's `next` into the standard library, as ms1's HIR already does.
- `ms search` with no words sizes its columns by the total size of the listing, so a change to which modules are listed re-records `search/no-args`.
