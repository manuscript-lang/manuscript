# Tooling demo

This project exercises typed completions, source navigation/refactoring, lint fixes, and native profiling. Build `ms`, install the [VS Code extension](../../extensions/vscode/README.md), and open this folder in a trusted workspace. Set `manuscript.serverPath` in VS Code if `ms` is not on PATH.

```sh
mn check mn.toml
mn test mn.toml
mn run mn.toml
mn run --profile mn.toml --out-dir captures --top 10
mn run --profile src/work.mn --out-dir work-captures --top 10
```

Profile destinations must be new. Each bundle contains `program`, `profile.folded`, `profile.pb`, `top.txt`, and `manifest.json`. Read `captures/top.txt` for the text report or open `captures/profile.pb` with an external pprof viewer. See [profiling and native debugging](../../documentation/developer-tooling/debugging/debugger-integration.md) for the bundle format and debugger support.

Use completion and hover on `package` in `src/main.mn`, follow `total` or `compute` to `src/math.mn`, and rename local declarations. `src/lint.mn` deliberately contains an unreachable statement, and `src/math.mn` a hand-counted loop, for `mn check --only lint` diagnostics and quick fixes. (A local that is never read is a checker error, so the demo keeps none and `mn check` passes.) Add trailing spaces or remove its final newline to demonstrate the two source-hygiene findings and formatting.
