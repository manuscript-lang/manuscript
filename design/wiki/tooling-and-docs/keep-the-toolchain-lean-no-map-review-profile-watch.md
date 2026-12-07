[Wiki](../index.md) › [Tooling and docs](index.md)

# Keep the toolchain lean: no map, review, inspect, explain, watch or profile

Decision: Chinmay cut `ms map` (call-graph, ownership, effects, flow, HTML views), `ms map --view review` and `inspect`, `ms help <code>`, `--watch` and `ms run --profile` from the self-hosted compiler and, by the parity work, from the C `ms` (2026-12): `diagram`, `review`, `inspect`, `explain`, `profile` and `watch` code, their tests and `page.html` are deleted. Manuscript's core is a fast language with simple ergonomics; each extra command must be ported, tested and kept up. `ms search` stays: agents use it to find standard-library APIs (the fresh-user run called it about a dozen times). It still reads the project facts in `map_calls.ms`.

Apply when: someone proposes a new view, report, or watch/profile mode. Ask the owner first; do not restore the removed commands.
