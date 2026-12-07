# Tooling demo

This project exercises typed completions, source navigation/refactoring and lint fixes. Build `ms`, install the [VS Code extension](../../extensions/vscode/README.md), and open this folder in a trusted workspace. Set `manuscript.serverPath` in VS Code if `ms` is not on PATH.

```sh
ms check ms.toml
ms test ms.toml
ms run ms.toml
```

Use completion and hover on `package` in `src/main.ms`, follow `total` or `compute` to `src/math.ms`, and rename local declarations. `src/lint.ms` deliberately contains an unreachable statement, and `src/math.ms` a hand-counted loop, for `ms check --only lint` diagnostics and quick fixes. (A local that is never read is a checker error, so the demo keeps none and `ms check` passes.) Add trailing spaces or remove its final newline to demonstrate the two source-hygiene findings and formatting.
