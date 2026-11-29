+++
title = "Start here"
weight = 2
+++

# Start here

Run a program, learn the language, then build something useful. The same `ms` command helps you write, test, understand and ship your code.

## New to Manuscript?

[Why Manuscript](why-manuscript.md) covers the design: single ownership without lifetimes, color-free promises, Cranelift/LLVM architecture, benchmarks, and review tools.

1. **[Run your first program](getting-started.md).** Install `ms` and build an executable.
2. **[Read the guide](../guide/_index.md).** Small order-processing programs, chapter by chapter: values, data, errors, ownership, cleanup, concurrency, modules, tests, working with an agent.
3. **[Test your code](testing.md).** Write tests and run the cases you want.
4. **[Build a small tool](../cookbook/_index.md).** Start from a complete recipe: arguments, files, JSON, HTTP, text patterns, hashes, images, WebSockets and more.
5. **[Use a package](packages.md).** Depend on another project's source, pinned and checked.

Read in order with **Next**.

## Ready to build?

The [cookbook](../cookbook/_index.md) has complete programs for common jobs: command-line tools, files, JSON and YAML, HTTP and WebSockets, retries, background jobs, logging and deployment. [Developer tools](../developer-tooling/_index.md) cover editor setup, builds, and debugging.

## Need an exact answer?

- [Language reference](../core-language/_index.md): syntax and semantics
- [API reference](../standard-library/reference/_index.md): signatures and behavior
- [Glossary](../glossary.md): unfamiliar terms

## Find an API without leaving the terminal

Run these from your project directory:

```sh
ms search read file
ms search json
ms search PromiseOptions
```

The `PromiseOptions` search starts with:

```text
promise.PromiseOptions  type  std:@std/concurrency/promise.ms
  type PromiseOptions: timeout: Duration? = null cancel: Signal? = null ...
```

It also lists matching fields and related functions. Search covers project symbols and the bundled standard library. A module query such as `json` shows its API page; a specific name narrows the output.

Use the [API reference](../standard-library/reference/_index.md) for browsing, and the [language reference](../core-language/_index.md) for rules such as borrowing and cleanup.

## Working with a coding agent?

Install its writing reference. It needs no compiler.

```sh
curl -fsSL https://manuscript-lang.github.io/manuscript/install-skill.sh | sh
```

On Windows:

```powershell
irm https://manuscript-lang.github.io/manuscript/install-skill.ps1 | iex
```

This creates a self-contained `manuscript` skill with concept references and the language version.

Use `ms check --test` to run type checking, the formatting check, lint and tests together; `ms check --only types --json` gives structured diagnostics for tools (agents should read the plain output), and `ms check --only types --fix` applies available mechanical fixes. See [commands for agents](../developer-tooling/implementation.md#commands-for-agents).
