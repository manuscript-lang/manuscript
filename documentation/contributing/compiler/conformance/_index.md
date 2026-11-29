+++
title = "Compiler conformance"
weight = 3
+++

# Compiler conformance

Conformance tests check language rules through accepted and rejected source and observable runtime behavior.

- [Semantic tests](semantic-tests.md), including cancellation and cleanup

Keep the smallest program that demonstrates a rule. Accepted modules live under `tests/lang/` and rejection diagnostics live under `tests/diagnostics/`; the frozen corpus in `tests/` also records expected command output. Run the focused example first, then the broader checks in the [development workflow](../../development.md). If prose and a fixture disagree, check the canonical language rule and implementation before changing either.
