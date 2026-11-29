[Wiki](../index.md) › [Standard-library design](index.md)

# Text formats and templates are pure Manuscript over JsonValue

Decision (2026-11-02): templates (`@std/text/template.ms`), XML, PEM, MIME/multipart, and mail parsing are written in `.ms` with no native parser and no new C library. Templates read `JsonValue` data (`to_data` converts any `Data` value) and cannot call functions; there is no reflection.

Verified: `String.split(sep)` has no piece limit, `List.get_or(i, fallback)` takes a fallback, `\{`/`\}` escapes braces in `f"..."` strings (plain `"..."` keeps braces literal), `test` is a keyword and cannot name a binding, and an exported `type` may not expose a private `type`.

Apply when: adding a text format, parser or template feature.
Evidence: [template.ms](../../../src/stdlib/text/template.ms), [xml.ms](../../../src/stdlib/data/xml.ms), [mime.ms](../../../src/stdlib/net/mime.ms), fixtures in `tests/lang/stdlib/`.
Verify: `ms test tests/lang/stdlib/template.ms` and `make docs-check`.

YAML flow values spanning physical lines must carry lexical state forward rather than rescan the accumulated source on every line (#3174). Keep quote/property and nesting state, strip comments with scalar offsets, and test cross-line quoting, Unicode comments, and ordinary single-line workloads alongside long flows.

Multipart streaming keeps confirmed part bytes in a builder and searches only a delimiter-overlap suffix plus the new chunk (#3264). A full-prefix concatenation or rescan per transport chunk is quadratic. Preserve exact raw-section budgets, delimiter-prefix bytes, binary bodies, empty chunks, and the held bytes if parsing a completed section fails. Test large fragmented parts beside ordinary single-chunk uploads.
