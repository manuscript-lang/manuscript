+++
title = "Working with an agent"
weight = 9
+++

# Working with an agent

Install the standalone skill, let the agent iterate on `mn check --test`, and review its diff with `mn map`.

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

The agent writes `{totl}` in `invoice.mn` where it meant `{total}`. `mn check` names the problem, and applies the repair when it is mechanical:

```sh
mn check --only types invoice.mn --fix
```

```text
ms: applied 1 fix in 1 file
Checked invoice.mn
```

Every diagnostic reads `<cause>; <fix>`, so it says what is wrong and what to write instead. When a repair needs a decision about meaning, the message explains it and leaves the edit to the agent. `--json` returns the same diagnostics as data.

Three commands cover the rest:

- `mn search read file` finds a project or standard-library API and prints its signature, so the agent never needs the whole manual in context.
- `mn check --test` runs the checker, the formatter check, lint and tests, and returns one exit code. The agent loops until it is zero.
- `mn test --json` returns a failed test as data: kind, values, position and trace.

## You review the change

Instead of reading the diff top to bottom, start from what changed:

```sh
mn map mn.toml --format html -o code-map.html
git diff main | mn map --view review mn.toml --diff -
```

The code map is one offline file with source, types, calls and ownership side by side. `mn map --view review --diff` compares the checked program before and after the diff and ranks what to look at first: changed contracts, error flow and resource scopes.

![A change review in the code map: place_order can now print, with its edited lines inline, the callers that gain the effect, and the review queue on the left](/images/code-map-review.png "Start from the first change in Look here first; J and K move between changes.")

![The code map's Overview of run_command: run calls it, and it calls arity, place_order, quantity, report and valid_sku, with changed functions outlined](/images/code-map-calls.png "Overview of a function: who calls it and what it calls, with changed functions outlined.")

See [the interactive code map](../developer-tooling/implementation.md#interactive-code-map).

**Next:** [Cookbook](../cookbook/_index.md). **Exact rules:** [Commands for agents](../developer-tooling/implementation.md#commands-for-agents), [Diagnostics](../developer-tooling/source/diagnostics.md).
