# Manuscript: The Language for the Agentic Era

**Manuscript is a programming language designed for agents to write and humans to understand. Above all, it must be fast and safe.**

- **Fast** means two things: Manuscript programs compile quickly, and they run quickly. Natural code should already be fast, without hand-tuning.
- **Safe** means the compiler catches mistakes before they run, so errors show up as diagnostics instead of crashes in production.

Smaller code, better linting, compact syntax and structured diagnostics all serve these two goals. They are not goals of their own.

## Tooling that gets agents there

An agent does not get a program right in one shot. It writes, checks, reads feedback and fixes. Fast compiles keep that loop short, so the agent can try more times per task. Safety turns mistakes into feedback it can act on.

Our tooling should be as deterministic as we can make it: the same input gives the same answer, so agents can trust it and build on it. Agents work in tight loops. They learn by doing, and they learn from the compiler. So the tools should let an agent explore the language step by step, instead of loading it all up front:

- Compiler diagnostics say what went wrong and how to fix it, with repairs a tool can apply.
- Linting discloses the right patterns and techniques for Manuscript, so agents learn idiomatic, fast code by meeting the lint, not by reading a manual.
- Discovery tools show only the part of the language or program that matters now.
- Verification gives evidence that does not depend on the agent's own claims, and profiling shows where time goes.

Each tool is judged by one question: does it help an agent write correct, fast programs with fewer attempts?
