# Wiki protocol

The wiki holds what an agent should remember across tasks: user decisions, non-obvious constraints, and failure mechanisms that code and docs do not make obvious. Source code, tests, and canonical docs keep their authority; a wiki page gives the reason and links to them.

## Read

1. Jump straight to the surface checklist ([compiler](compiler/compiler-change-checklist.md), [runtime & stdlib](runtime/runtime-and-stdlib-change-checklist.md), or [tooling & docs](tooling-and-docs/tooling-change-checklist.md)) when editing that area; open [index.md](index.md) or [index.yml](index.yml) only when you need deeper domain lessons.
2. The user's latest explicit direction and current source/tests override any wiki page. If a page disagrees with current code, verify against source and fix or delete the stale note.

## Update

Update the wiki in the same change only when you learn something future sessions would otherwise get wrong: a user decision, a non-obvious failure mechanism, a rejected approach worth not retrying, or a stale page.

1. Edit the closest existing page first. Delete superseded advice or obsolete pages.
2. Otherwise add one page in the domain folder and link it from that folder's `index.md` (`make repo-check` enforces this).
3. Keep entries short and concrete: state the rule or failure mechanism, why it matters, and link to the code, test, or check that proves it. Prefer a regression test or lint rule over prose whenever enforceable.
4. Do not record task status, logs, counts, obvious code descriptions, or text that canonical docs own.
