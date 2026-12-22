+++
title = "Working with an agent"
weight = 9
+++

# Working with an agent

Install the standalone skill, let the agent iterate on `ms check --test`.

## Give the agent the skill

The skill is a short guide to writing Manuscript, with the language version it targets. It installs without the compiler, so an agent machine or a CI image can get it on its own:

```sh
curl -fsSL https://manuscript-lang.github.io/manuscript/install-skill.sh | sh
```

On Windows:

```powershell
irm https://manuscript-lang.github.io/manuscript/install-skill.ps1 | iex
```

It writes `manuscript/SKILL.md` and its references into `.claude/skills` and `.agents/skills`, and never overwrites an existing skill. Install it before the agent starts, so the agent loads it on its own. Each release also attaches `manuscript-skill.tar.gz`; set `MS_VERSION` to the release you want to take that version of the skill.

## The agent's loop

The agent writes `{totl}` in `invoice.ms` where it meant `{total}`. `ms check` names the problem, and applies the repair when it is mechanical:

```sh
ms check --only types invoice.ms --fix
```

```text
ms: applied 1 fix in 1 file
Checked invoice.ms
```

Every diagnostic reads `<cause>; <fix>`, so it says what is wrong and what to write instead. When a repair needs a decision about meaning, the message explains it and leaves the edit to the agent. `--json` returns the same diagnostics as data.

Four commands cover the rest:

- `ms search read file` finds a project or standard-library API and prints its signature, so the agent never needs the whole manual in context.
- `ms check --test` runs the checker, the formatter check, lint and tests, and returns one exit code. The agent loops until it is zero.
- `ms check --only verify` proves `verify` blocks, `invariant()`, and `transition(next)` laws in Lean 4 for all symbolic inputs.
- `ms test --json` returns a failed test as data: kind, values, position and trace.

**Next:** [Cookbook](../cookbook/_index.md). **Exact rules:** [Commands for agents](../developer-tooling/implementation.md#commands-for-agents), [Formal verification](../core-language/verification.md), [Diagnostics](../developer-tooling/source/diagnostics.md).
