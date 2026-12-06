+++
title = "Run your first program"
weight = 2
aliases = ["/getting-started/"]
+++

# Run your first program

Create a project, run it, change it, and build a native executable. `ms` includes the compiler, standard library, formatter, and test runner.

## 1. Get the compiler and run

Install the latest release. On Linux and macOS:

```sh
curl -fsSL https://manuscript-lang.github.io/manuscript/install.sh | sh
```

On Windows, in PowerShell:

```powershell
irm https://manuscript-lang.github.io/manuscript/install.ps1 | iex
```

The script downloads the archive for your system, checks its SHA-256, and puts `ms` in `~/.local/bin` and the files it links programs with in `~/.local/lib/ms` (`%USERPROFILE%\.mn\bin` and `%USERPROFILE%\.mn\lib\ms` on Windows, which it adds to your user PATH). `MS_VERSION=2026.11.0` picks a release and `MS_INSTALL_DIR` picks the prefix that holds `bin` and `lib`. You can also extract a [release archive](https://github.com/manuscript-lang/manuscript/releases) yourself, or [build from source](../contributing/development.md) with `make build` for the latest development version.

If `ms` is not found afterwards, add its directory to your `PATH`. For a manual archive that is the extracted `bin` directory; for a source build it is the checkout's `.artifacts/build/ci/src/cli` after `make build` (the release preset writes `.artifacts/build/release/src/cli`). Use the full path so it works from any directory. On Windows, the compiler is `ms.exe`. Open a new terminal if your `PATH` change needs it, then confirm:

```sh
ms --version
```

From the directory where you want to keep your project, run:

```sh
mn init my-app
cd my-app
mn run mn.toml -- first second
```

`mn run` compiles `src/main.mn` and prints:

```text
Arguments: 2
```

Values after `--` are the program's arguments. `init` creates `mn.toml`, `src/main.mn`, a test file, a `.gitignore` and a `.gitattributes`. Run the remaining commands from `my-app`; there, `mn run -- first second`, `mn check` and `mn test` default to `mn.toml`.

## 2. Read the code {#read-the-program}

Open `src/main.mn`:

<!-- manuscript-example: {"mode":"run","args":["first","second"],"stdout":"Arguments: 2\n"} -->
```manuscript {filename="src/main.mn"}
import arguments from "@std/os/env.mn"

fn main() Void {
    print(f"Arguments: {arguments().length()}")
}
```

- `import … from "…"` selects the APIs the file uses.
- `main` starts the program. It returns `Void`, `Void!` (an error prints `error: <message>` and exits 1), `Int?!` (also an exit status), or `Int`; `export` is optional.
- `print` writes a line and needs no import; `f"...{value}..."` interpolates into text; plain `"..."` text never does.
- Statements need no semicolons.

`print` never fails. See [print a line](../cookbook/command-line.md#print-a-line) for output and error handling.

## 3. Make it yours

Replace the `print` line with:

<!-- manuscript-example: {"mode":"fragment","context":"import arguments from \"@std/os/env.mn\"","given":[]} -->
```manuscript
print(f"Hello! You passed {arguments().length()} arguments.")
```

Save the file and run the same command again:

```sh
mn run mn.toml -- first second
```

```text
Hello! You passed 2 arguments.
```

## 4. Build something you can share {#build-and-test}

```sh
mn build mn.toml -o hello
./hello first second
```

```text
Hello! You passed 2 arguments.
```

On Windows, use `mn build mn.toml -o hello.exe`, then `.\hello.exe first second`. It prints the same greeting and runs without `ms` installed. `mn build` emits an optimized Release executable via LLVM; `mn run` and `mn test` use fast Cranelift Debug builds (see [build levels](../developer-tooling/builds/build-levels.md)).

## 5. Check and test your project {#create-your-own-project}

Run the generated test and check your changes:

```sh
mn check mn.toml
mn fmt mn.toml
mn test mn.toml
```

For this generated project, the commands report:

```text
types  passed
fmt    passed
lint   passed
1 tests, 0 failed
```

`fmt` succeeds silently. `check` finds type errors, unformatted source and lint findings without running, `fmt` formats, and `test` runs the generated test block. `mn check --test mn.toml` checks source, checks formatting without rewriting files, lints, and runs tests; `ms --help` lists all commands. See [project configuration](../developer-tooling/builds/project-configuration.md) when you need to change the entry point or add dependencies.

## 6. Explore your program

```sh
mn map mn.toml --format html -o code-map.html
```

The command succeeds silently and writes `code-map.html`. Open it in a browser to follow calls, read the source, and inspect checked types offline. Re-run `mn map` after edits to refresh it, or pass `--diff` for a change overlay (see [interactive code map](../developer-tooling/implementation.md#interactive-code-map)).

## Compiler versions and setup

Manuscript is in beta (`2026.11.0`, [core language frozen](../core-language/stability.md)). These guides follow `main`; [build from source](../contributing/development.md) to try the latest development version, or see [build tools and local setup](../developer-tooling/how-it-works.md#build-tools-and-local-setup) for custom tool paths.
