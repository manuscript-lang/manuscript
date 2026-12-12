---
name: documentation
description: Write, tighten or revamp Manuscript docs, README and landing page so they are correct, runnable, short and compelling. Use for any docs, README, website or onboarding work.
---

# Documentation

Chinmay's words: "docs are way too verbose... keep them focused and remove unnecessary internal details"; "the audience is programmers who have never seen Manuscript... compelling and engaging, not a reiteration of all features"; "this repo is only focused on Manuscript": no Node, JavaScript, Go or other-language parity docs; "show me a few options first" for hero copy.

1. **Know what ships.** Compare with current `main`; use source, tests, `ms search` and `extensions/agent-skill` as evidence (a vision is not proof). After a language or perf change, trace it through the README, tutorials, rules, stdlib comments, CLI help and the agent cheat sheet; searching the old spelling misses stale explanations.
2. **Write for the reader's task.** One concept at a time, plain short sentences, a small example that uses only concepts already taught. Cut contrived domain models, helper layers and internal detail. Unique strengths over generic features; state current status, not a list of limits.
3. **Runnable and exact.** Every complete example runs: use `manuscript-example` annotations, run displayed commands in a disposable directory, mark fragments. Give each exact rule one canonical home and link to it; tutorials teach, references define contracts. Only verifiable perf numbers.
4. **Manuscript only.** No comparison tables, parity inventories or coverage maps in docs, READMEs, wiki or proposals. Idiom guidance is plain prose. Show a program and its output instead of slogans.
5. **Homepage and README.** The headline "Simple, Safe, Fast programming language for agents" with the subline "A compiled language for code written by agents." Positioning follows [VISION.md](../../VISION.md): fast and safe first. A focused hero (headline, short description, primary action, tour link, a compact program with its real output). Offer copy options before a rewrite.
6. **Generated output.** Edit declarations and generators, never generated HTML or catalogs. Stdlib guides live in `src/stdlib/*.ms` doc comments; language and contributor guides in `documentation/`; Hugo inputs in `website/`; `make docs` generates into `.artifacts/`.
7. **Check.** `make docs-check`, `make repo-check`, `make book-check` (`make book` for production). Inspect desktop and mobile renders in light and dark; a successful build is not visual quality. Search rendered output for retired terms after removals. When publishing, verify the deployed site separately from the merge.
8. **Report** the obstacles removed with evidence, never claimed conversion gains, and say whether it is local, merged or deployed.

Follow [standing project rules](../../design/wiki/repository/standing-project-rules-from-the-owner.md) and [create-pr](../create-pr/SKILL.md).
