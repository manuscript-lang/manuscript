# Manuscript: The Language for the Agentic Era

**Manuscript is a programming language designed for agents to write and humans to understand. Above all, it must be fast and safe.**

- **Fast** means two things: Manuscript programs compile quickly, and they run quickly. Natural code should already be fast, without hand-tuning.
- **Safe** means the compiler catches mistakes before they run: types, ownership, exhaustive `match`, and `Result`.

Smaller code, better linting, compact syntax and structured diagnostics all serve these two goals. They are not goals of their own.

## Tooling that gets agents there

An agent does not get a program right in one shot. It writes, checks, reads feedback and fixes. Fast compiles make that loop short, so the agent can try more times per task. Safety turns mistakes into compiler diagnostics instead of crashes in production.

Tooling is as deterministic as we can make it: the same input gives the same answer, so agents can trust it and build on it. Agents work in tight loops. They learn by doing, and they learn from the compiler. So the tools let an agent explore the language step by step, instead of loading it all up front:

- `ms check` reports type and ownership errors as `cause; fix`, with machine-applicable repairs the agent can apply instead of guessing.
- Linting shows the right patterns and techniques for Manuscript, such as the Manuscript spelling for a habit from another language, or a faster way to write a loop. The agent learns idiomatic, fast code by hitting the lint, not by reading a manual.
- `ms search` and `ms map` show only the part of the language or program that matters now.
- `--json` output and `ms check --test` give evidence that does not depend on the agent's own claims. Native profiles show where time goes.

Each tool is judged by one question: does it help an agent write correct, fast programs with fewer attempts?
