# Tooling demo

This project exercises typed completions, source navigation/refactoring, native debugging, and profiling. Build `ms`, install the [VS Code extension](../../../../../extensions/vscode/README.md), install Delve, and open this folder in a trusted workspace. Set executable paths in VS Code if `ms` and `dlv` are not on PATH.

```sh
mn check mn.toml
mn test mn.toml
mn run mn.toml
mn run --profile mn.toml --out-dir captures --trace
mn run --profile src/work.mn --out-dir work-captures
ms pprof -tags work-captures/cpu.pprof
ms pprof -http=127.0.0.1:8080 captures/program captures/cpu.pprof
ms trace captures/trace.out
```

Set a breakpoint on the workload call in `src/main.mn` and press F5. Inspect the record, list, variant, queue, and execution scopes; add `package.count` as a watch. `src/lint.mn` contains semantic lint findings. Add trailing spaces and remove its final newline to also demonstrate the two source-hygiene findings; use it for diagnostics, quick fixes, and formatting. Profile destinations must be new.
