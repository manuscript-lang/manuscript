[Wiki](../index.md) › [Tooling and docs](index.md)

# Sell the language through a story and concrete proof

Decision (2026-11-29, Chinmay): unify README.md, the website homepage hero, and `why-manuscript.md` on **"Simple like Go. Safe and fast like Rust."** as the headline, with **"A compiled language for code written by agents."** as the subline. Keep the front page concise and technically dense for skeptical systems audiences (no bloat): explain single ownership without GC/lifetimes, Cranelift/LLVM + MIR passes and reproducible benchmark ratios, color-free fault-isolated promises, no `any`/no reflection with compile-time codecs, comment-based effects, and `ms map` / `ms map --view review`.

Decision (2026-11-05): highlight the simple type system with generics, no `any`, and no reflection rather than static typing alone; connect compiler-visible types to static analysis (`ms map`) and compile-time codecs; describe the shipped standard library as batteries-included. Interface contracts still have checked signatures; do not imply that every dynamic target or runtime outcome is statically determined.

Apply when: revising the README, landing page, `why-manuscript`, or the vision's status section, or when a benchmark result is cited anywhere public.
Evidence: Chinmay's 2026-11-29 PR #7251 direction and alignment choices; [README](../../../README.md), [why Manuscript](../../../documentation/learn/why-manuscript.md), [landing shortcode](../../../website/layouts/_shortcodes/docs-home.html), [perf index](../../../bench/perf/README.md).
Verify: independently ask whether a skeptical engineer can explain how Manuscript avoids GC/lifetimes and function coloring, how fast it compiles and runs, and how its tools help review agent-written code, then check `make docs-check` and `make book-check`.
