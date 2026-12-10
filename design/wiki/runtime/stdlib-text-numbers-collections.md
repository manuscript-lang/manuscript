[Wiki](../index.md) › [Runtime](index.md)

# Stdlib text, numbers, time and collections

- Whole-string helpers (`fields_by`, `equal_fold`, `count`, `trim_chars`, `replace_each`, ...) are plain `.ms` methods in `src/stdlib/core/string.ms`; `@std/text.ms` holds `parse_bool`, `quote`, `unquote`; `Float.to_fixed`/`to_exponential`/`to_precision` replace `FormatFloat`; check `ms search` first. `@std/string.ms` cannot import `@std/unicode.ms` (cycle): use `@std/internal/text/unicode.ms`. Tests: `string-text.ms`, `text.ms`, `unicode-categories.ms`.
- Plain `"..."` text never interpolates and rejects `\{`; `quote` must leave braces alone and escape forbidden bidi controls, and its output must parse as source. Unicode escapes take 1-6 ASCII hex digits (the signed parser accepts invalid `+41`).
- `replace_each(Map)`: first key in map order wins at each position, replacements are not rescanned; keep the explicit clone for an empty map.
- `var x = param` inside a stdlib function aliases the parameter and consumes the caller's String; derive with `drop`/`take` or `.clone()` and call twice to check.
- Regex template caps check each borrowed piece before appending (a zero cap copied 128 MiB, #3289); duplicated-flag errors report the later annotation's column.
- Time zones come from one bundled TZif database (`src/runtime/std/tzdata.bin`, rebuilt with `tools/tzdata/pack.c`) read by `src/stdlib/internal/time/zone.ms`, identical on every OS; built `-b fat` because slim dropped Gaza rules after 2072. `from_calendar` takes the offset before a transition.
- A BigInt compares by value inside collections: its value-object class gets record-style descriptor glue (`lower_types.c`; fixture `bigint-equal-inside-collections`). BigInt power: the `e * (k - 1) + 1` bit bound only rejects early; always check the computed magnitude (`2.pow(16777216)` and `(2^5592406-1)^3` are `LimitExceeded`; `tests/lang/stdlib/bigint-power-limits.ms`).
- **Decision:** Map and Set iterate in insertion order with `Hashable` + `Equal`. Failure mode by cause: absence `nullable`, invalid external data `Result`, violated precondition faults. Mutators use verbs and return the receiver; do not reintroduce removed aliases (#358). Collections build from lists (`Set[Int]([3, 1, 2])`); add no second spelling without a new decision.
- Combination traversal must not use a call frame per chosen item (#3223): advance a position vector. Zero-size permutations have one empty result for any input length (#3276); keep invalid-size faults.
