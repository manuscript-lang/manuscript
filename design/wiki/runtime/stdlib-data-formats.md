[Wiki](../index.md) › [Runtime](index.md)

# Stdlib data formats: YAML, XML, CSV, JSON, images

## YAML (`src/stdlib/data/yaml.ms`, `tests/lang/stdlib/yaml-regressions.ms`)

- **Split parser:** `yaml.ms` keeps `YamlValue`, `parse` and `stringify`; the parser in `internal/yaml_*.ms` is generic (`[V Clonable, B Build[V]]`) because modules have no re-exports and an enum alias has no cases. Pitfalls: iterating a `Map`/`List` parameter copies entries (match and loop in the arm); a `var` parameter of an interface method does not write back through a generic bound; a generic type alias crashed lowering; cross-module calls are not inlined, so keep per-byte helpers beside their loop.
- A plain colon separates only before whitespace, end of input or flow punctuation (`{a:1}` is one key `a:1`); flow punctuation separates only inside a flow collection.
- An implicit flow key must stay on one physical source line: validate the raw span, not decoded text.
- Diagnostics need source origins: a flow cursor is relative to its gathered value. Capture the origin before gathering, keep virtual row/column shifts in separate metadata, and track positions only on the error path.
- Folding keeps physical blank lines until decoding; block-scalar indentation is relative to the containing collection (zero at root); leading empty lines may not exceed the first content line only for implicit indentation (#2977, #2982, #2985). Column-zero `---`/`...` before space, tab or line end are boundaries even inside open quotes.
- Comments terminate plain scalar continuation: keep raw source (scalar offsets) through compact-mapping rewrites and flow gathering; only nonempty plain scalars stop at a comment.

## XML (`src/stdlib/data/xml.ms`, `tests/lang/stdlib/xml.ms`)

- Comments are validated at every site (no `--`, no trailing `-`); keep `take_until` generic since CDATA/PIs may hold them. The XML 1.0 `Char` production applies to the whole literal input via `is_xml_char` (#2950); raw `]]>` is rejected (#2951); names use exact Fifth Edition ranges, colon legal (#2952).
- `parse` normalizes `\r\n`/`\r` once on the whole input; attribute tab/newline become spaces before reference decoding; `escape_*` writes `\r` as `&#13;` (#3124).
- PIs: Name target, whitespace before data, no case variant of `xml`; the XML declaration only at document start. DOCTYPE public identifiers use the restricted `PubidChar` set, validated separately.
- Serialization must not call `text()` just to choose indentation (allocates); delimiter scans prepare the stop's scalar list once per scan. Guard: `tests/checks/ownership-counts/xml_stringify.ms`. Assert forbidden-character fixtures have one scalar (#3419).

## CSV, JSON templates, images

- A naive CSV writer emits identical output for zero fields and one empty field while the reader skips blank lines: quote the sole empty field and count the quotes in the output budget (`tests/lang/stdlib/csv.ms`). Quote detection uses byte searches after validating an ASCII delimiter.
- Template numbers keep exact decimal text (`JsonValue.NumberValue`); Float conversion makes `1e-400` false and merges big neighbors. Compare sign, decimal order, then coefficient (trailing zeros insignificant), normalize lazily, never expand powers of ten; truth, equality, ordering, `default` and `contains` must agree.
- Image codecs (`@std/image/*`) are pure Manuscript. Decoders compare header-implied size with the input before allocating, reject oversized dimensions at the header, and return `EBADMSG`/`ENOTSUP`/`EOVERFLOW`. JPEG matches libjpeg only with triangle chroma upsampling. Codecs import only `codec.ms`, never `image.ms` (no cycles or re-exports); name exports by format (`decode_image`, since `decode` leaked imports into diagnostics); pass the input to methods rather than storing `Bytes` in a reader struct. Tests: `tests/lang/stdlib/image.ms`, `image-fuzz.ms`.
