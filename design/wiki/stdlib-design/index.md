[Wiki](../index.md) › Standard-library design

# Standard-library design

Stdlib API shape, failure modes, naming, and ownership.

- [one-spelling-per-operation-consolidate-by-domain.md](one-spelling-per-operation-consolidate-by-domain.md): one route per operation, naming vocabulary, module structure.
- [failure-modes-and-numbers.md](failure-modes-and-numbers.md): `T?`/`Result`/fault by cause, options records, `UInt` lengths, text-in-bytes siblings.
- [collections-and-strings.md](collections-and-strings.md): stdlib-written collections over raw slots, list operations, sorted look records, no `StringBuilder`.
- [host-os-and-network.md](host-os-and-network.md): host functions, fs/net/log/path/glob rules, effect tagging, multipart.
- [codecs-formats-and-module-structure.md](codecs-formats-and-module-structure.md): text formats, ids and tokens, fixtures and docs, splitting stateful modules.
