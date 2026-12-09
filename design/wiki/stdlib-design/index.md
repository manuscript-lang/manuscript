[Wiki](../index.md) › Standard-library design

# Standard-library design

Stdlib API shape, failure modes, naming, and ownership.

- [Strings grow in place, so there is no StringBuilder](strings-grow-in-place-so-there-is-no-string-builder.md): `+=` on a `var String` grows in place; `BytesBuilder` stays.
- [Stdlib effects are tagged by logical capability](stdlib-effects-are-tagged-by-logical-capability.md): tags follow logical capability rather than extern implementation.
- [Buffering, pipes and virtual file trees reuse existing primitives](buffering-pipes-and-virtual-file-trees-reuse-existing-primitives.md): `Pipe` streams, `section`, `FileTree`/`MemoryTree`/`walk`, and `[embed]`.
- [Calls that fail only on a programmer's constant return plain values; fixed-width codecs are methods](calls-that-fail-only-on-a-programmer-s-constant-return-plain.md): `String.pad_start/pad_end` and `Float.to_fixed/to_precision/to_exponential` return `String`.
- [Every public module needs a fixture, a guide comment, and a doc comment with an example](every-public-module-needs-a-fixture-a-guide-comment-and-a-do.md): `.ms` declarations own public signatures and prose (`make docs`).
- [Errors are plain values with a fixed shape](../language/errors-are-plain-values-with-a-fixed-shape.md): stdlib failures use `Error` (`kind` errno string, `details` map).
- [Host operations are module functions, not getter handles](host-operations-are-module-functions-not-getter-handles.md): ambient host operations are module functions (`read_file(path)`).
- [Identifiers, config text and tokens are written in Manuscript, and a verifier pins its algorithm](identifiers-and-tokens-pin-the-algorithm-and-keep-formats-in-manuscript.md): uuid, ulid, token, dotenv/INI, and JWT live in `.ms`.
- [List operations that need an element bound are written in Manuscript](list-operations-that-need-an-element-bound-are-written-in-ma.md): `sum`, `min`, `max`, and `sorted()`/`sort()` live in `src/stdlib/collections/collections.ms`.
- [List structure ops: `entries()` already is `indexed`; piece lists come from one runtime call](list-structure-ops-entries-already-is-indexed-piece-lists-co.md): `List.entries()` (`ListEntry`) covers indexed iteration.
- [Go collections parity: existing ops, small in-place ones, no lazy iterator adapters](go-parity-collections-map-to-existing-ops-or-small-in-place-ones.md): `retain`, `compact`, `rotate`, `sorted_by_key`, `is_sorted`, `repeated`, and `Deque.rotate`.
- [Each logger owns its transport; there is no lock](log-transports-own-their-locking-the-logger-has-none.md): `child` duplicates the transport via `Transport.duplicate()`.
- [One spelling per operation; consolidate by domain](one-spelling-per-operation-consolidate-by-domain.md): consolidated domain modules and `to_string()` text conversion.
- [Net is split by seam; duplex ends and promise captures still need a shared handle](net-is-split-by-seam-and-duplex-ends-need-a-shared-handle.md): `ip`, `url`, `tls`, `websocket`, `net`; no `*Args` records remain.
- [Options `type`s as plain defaults; fetch helpers are methods](options-records-as-plain-defaults-fetch-helpers-are-methods.md): >3 params use defaulted `<Thing>Options`; optional values use `T?`.
- [Pick the failure mode by cause, then the shape](pick-the-failure-mode-by-cause-then-the-shape.md): absence is `T?`, invalid external data is `Result`, bugs fault.
- [Text formats and templates are pure Manuscript over JsonValue](text-formats-are-pure-manuscript-data-in-data-out.md): templates, XML, PEM, MIME, and mail live in `.ms`.
- [Text in, bytes by explicit sibling](text-in-bytes-by-explicit-sibling.md): concrete writes take `String` (or `Writable`) with `_bytes` siblings for raw interface writes.
- [fs completion rule, closed enums and the owned-promise pattern](fs-completion-rule-closed-enums-and-owned-tasks.md): whole-file ops return `Promise`; modes/kinds use `enum`.
- [Glob relative results use path components](glob-relative-results-use-path-components.md): component-based relative glob paths across platforms.
- [Path text is Manuscript; only the glob matcher stays native](path-text-is-manuscript-and-only-the-glob-matcher-stays-native.md): `os/path.ms` holds lexical path rules.
- [Python shapes are adopted where they remove unwrapping or index arithmetic](python-shapes-adopted-where-they-remove-unwrapping-or-index-math.md): `split_once`, `counts`, `pow_int`, `divmod`, `gcd`/`lcm`/`isqrt`, `stem`/`with_extension`, `fs.exists`.
- [`mean` and `Closeable.close` keep their current shape](mean-and-close-keep-their-current-shape.md): keep `mean` and `Closeable.close() Void!`.
- [Sorted collection key and value lists are look records, not `List[&T]`](sorted-collection-lists-are-look-records-not-list-of-ref.md): `keys`, `values`, and `range` return `List[SortedItem[T]]`.
- [Multipart names are read as browsers write them](multipart-names-are-read-as-browsers-write-them.md): literal backslash and `%22` quote handling.
- [Lengths, counts and indexes are `UInt`; a missing position is `UInt?`, never `-1`](lengths-counts-and-indexes-are-uint-and-sentinels-are-not-minus-one.md): `NO_POS` and underflow hazards of the migration.
- [Splitting a stateful module uses free functions and driver requests](splitting-a-stateful-module-uses-free-functions-and-driver-requests.md): HTML parser split pattern and how to prove it.
- [Collections move to Manuscript over raw slots, one plain MIR op each](collections-move-to-manuscript-over-raw-slots.md): `raw.ms` primitives, `StdList` stand-in, `slot` for in-place changes, measured prerequisites.
