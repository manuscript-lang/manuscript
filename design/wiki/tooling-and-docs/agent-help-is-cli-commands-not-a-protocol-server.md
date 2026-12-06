[Wiki](../index.md) › [Tooling and docs](index.md)

# Agent help is CLI commands, not a protocol server

Decision: the user evaluated an MCP server (PR #528), judged the CLI better for coding agents, and removed it. Agents use compact CLI commands (`check`, `fmt`, `test`, `search`, `map`, `help <code>`) and track names better than positions (`mn search` covers workspace symbols, definitions, and references).

- Supplemental standard-library matches share the CLI's result budget (`--limit`) with project matches rather than overflowing it.
- The agent skill (`extensions/agent-skill/`) ships separately as `manuscript-skill.tar.gz` (built by `cmake/toolchain/package-skill.sh`, stamped with `.msversion`, installed via `install-skill.sh`/`install-skill.ps1`), rather than via removed `mn guide`/`ms skill`/`ms search_symbol` commands.
- Keep `extensions/agent-skill/` in sync when language, ownership, Optional/Result, or CLI rules change (`tools/example-check.mn` checks its `.mn` fences).

Apply when: adding agent-facing commands, changing `mn search` ranking, or touching `extensions/agent-skill/`.
Evidence: `src/cli/`, `src/tooling/`, `extensions/agent-skill/`, `cmake/toolchain/package-skill.sh`, [agent commands](../../../documentation/developer-tooling/implementation.md#commands-for-agents).
Verify: `ctest --preset ci`, `make docs-check`.
