# Vendored SQLite 3 and `@std/db/sqlite.ms`

* Status: **Implemented** (2026-12-29, 6e6a1e8f)
* Authors: Chinmay Kulkarni
* Implementation: current branch
* Direction: owner approved `@std/db/sqlite.ms`, turnkey defaults on `open` (WAL + `synchronous=NORMAL` for file databases, `foreign_keys=ON`, 5s `busy_timeout`, all overridable via `OpenOptions`), and safe low-level API only (no raw `Ptr[Sqlite3]` escape hatch), 2026-12-29.

## Summary

- Problem: Manuscript has no embedded relational database in its batteries-included standard library, forcing applications to shell out or hand-write FFI bindings.
- Change: Vendor the public-domain SQLite 3.55.0 amalgamation under `src/third_party/sqlite/` and ship `@std/db/sqlite.ms` offering turnkey queries, typed `Data` binding/decoding, transactions, migrations, and safe low-level `Statement` / WAL / backup controls.
- Decision requested: Approved by owner direction (2026-12-29).

## Motivation

Applications, CLI tools, and servers routinely need durable transactional storage without deploying a separate database server. Manuscript's existing stdlib covers structured text (`@std/data/json.ms`, `csv.ms`, `toml.ms`) and filesystem I/O (`@std/os/fs.ms`), but provides no embedded SQL engine.

## Proposed solution

Turnkey usage opens a database with safe application defaults, executes parameterized statements, and decodes rows directly into Manuscript `Data` types (or dynamic `Row` values):

```manuscript
import open, open_memory, SqlValue from "@std/db/sqlite.ms"

type User {
	id Int
	name String
	email String?
}

db := open_memory()?
db.execute("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT NOT NULL, email TEXT)")?
db.execute("INSERT INTO users (name, email) VALUES (?, ?)", [SqlValue.Text("Ada"), SqlValue.Null])?
users := db.query_as[User]("SELECT id, name, email FROM users")?
```

When an application needs to lift the hood, `db.prepare(sql)?` returns a reusable `Closeable` `Statement` with explicit typed `bind_*` / `bind_named_*`, `step()`, `reset()`, column accessors, `query_stream` / `query_stream_as` (`ReadStream[T]`), `savepoint`, `checkpoint`, `backup_to`, and `set_limit`.

## Detailed design

### Vendoring and build

- Pin SQLite 3.55.0 (`https://www.sqlite.org/2026/sqlite-autoconf-3550000.tar.gz`) in `src/third_party/c-libs.lock` and vendor `sqlite3.c`, `sqlite3.h`, `sqlite3ext.h`, `VERSION` under `src/third_party/sqlite/`.
- Build as static library `sqlite3_static` (`ALIAS sqlite3`) with `SQLITE_THREADSAFE=1`, `SQLITE_DQS=0`, `SQLITE_DEFAULT_MEMSTATUS=0`, `SQLITE_OMIT_LOAD_EXTENSION=1`, `SQLITE_ENABLE_FTS5=1`, `SQLITE_ENABLE_RTREE=1`, `SQLITE_ENABLE_MATH_FUNCTIONS=1`, `SQLITE_ENABLE_DBSTAT_VTAB=1`, and `SQLITE_ENABLE_COLUMN_METADATA=1`.
- Omitting runtime loadable extensions (`SQLITE_OMIT_LOAD_EXTENSION=1`) eliminates `-ldl` so Linux binaries stay on the glibc 2.28 floor and `--static` musl links cleanly.

### API (`@std/db/sqlite.ms`)

- **Opening:** `open(path &PathLike, options &OpenOptions = OpenOptions()) Database!` (`std.fs.read`, `std.fs.write`) and `open_memory(options &OpenOptions = OpenOptions()) Database!` (no filesystem effects). `sqlite_version() String` returns the vendored library version.
- **Turnkey defaults (`OpenOptions`):** `mode = OpenMode.ReadWriteCreate`, `wal = true` (sets `PRAGMA journal_mode = WAL` and `PRAGMA synchronous = NORMAL` on writable file DBs), `foreign_keys = true` (`PRAGMA foreign_keys = ON`), `busy_timeout = Duration(nanos: 5000000000)` (5s), `uri = false`.
- **Execution & queries:**
  - `Database.execute[P Data = Void](sql &String, params &P?) Void!`
  - `Database.exec_script(sql &String) Void!`
  - `Database.query[P Data = Void](sql &String, params &P?) List[Row]!`
  - `Database.query_as[T Data, P Data = Void](sql &String, params &P?) List[T]!`
  - `Database.query_one[P Data = Void](sql &String, params &P?) Row?!`
  - `Database.query_one_as[T Data, P Data = Void](sql &String, params &P?) T?!`
  - `Database.query_stream[P Data = Void](sql &String, params &P?) ReadStream[Row]!`
  - `Database.query_stream_as[T Data, P Data = Void](sql &String, params &P?) ReadStream[T]!`
- **Transactions & migrations:** `Database.transaction[T = Void](body fn(&Database) T!, mode TransactionMode = TransactionMode.Deferred) T!`, `Database.write_transaction[T = Void](body fn(&Database) T!) T!` (`BEGIN IMMEDIATE`), and `Database.savepoint[T = Void](name &String, body fn(&Database) T!) T!` use `Closeable` guards so errors, faults, and cancellation always roll back. `Database.user_version()`, `set_user_version(Int)`, and `migrate(migrations &List[String]) UInt!` apply numbered SQL migrations atomically.
- **Prepared statements, snapshots, sandboxing, vectors, & database control:** `Database.prepare(sql &String) Statement!` (rejects empty or multi-statement SQL), typed positional and named `bind_*`, shape-driven `bind[P]`, `clear_bindings`, `step`, `reset`, `execute`, `query`, `query_as`, `query_one`, `query_one_as`, `row`, `row_as`, `column_*`, `sql`, `expanded_sql`, `is_readonly`, plus `Database.changes`, `total_changes`, `last_insert_rowid`, `is_in_transaction`, `is_readonly`, `set_busy_timeout`, `interrupt`, `checkpoint`, `backup_to`, `limit`, `set_limit`, `set_policy(policy &SqlPolicy)`, `clear_policy()`, `snapshot(schema &String = "main") Bytes!`, `open_snapshot(data &Bytes, options &OpenOptions = OpenOptions()) Database!`, `encode_vector(values &List[Float]) Bytes`, and `decode_vector(blob &Bytes) List[Float]!`.
- **WAL connection pool (`Pool`):** `open_pool(path &PathLike, options &PoolOptions = PoolOptions()) Pool!` opens one dedicated writer paired with `max_readers` (1..64) read-only WAL connections (`PRAGMA query_only = ON`), exposing `read`, `write`, `execute`, `exec_script`, `query`, `query_as`, `query_one`, `query_one_as`, `migrate`, `checkpoint`, `backup_to`, `snapshot`, `set_read_policy`, `clear_read_policy`, and `close`.

### Semantics and runtime

- **Ownership:** `Database`, `Statement`, and `Pool` are `opaque` `Closeable` types (`move fn close() Void!`), never `Clonable`. `MsSqliteDb` tracks its live `MsSqliteStmt` nodes in an intrusive doubly-linked list under a mutex; closing `Database` early finalizes any remaining live statements and drains the prepared-statement cache so there is no reference counting, no use-after-free, and no leaked `sqlite3*` handle. Later operations on a closed handle return `EBADF`.
- **Prepared-statement LRU cache:** High-level `Database` methods (`execute`, `query*`) prepare statements through a 64-entry per-connection LRU cache (`SQLITE_PREPARE_PERSISTENT`) with checkout semantics so repeated queries avoid re-compilation while nested or streaming queries on the same SQL remain reentrant.
- **Shape binding & decoding (`sqlite_shape.c`):** Uses existing `MsShapeTable` (`abi/shape.h`) without compiler changes. `List`/`Array` binds positionally (`?1..N`, rejecting count mismatches with `EINVAL`); records and `Map[String, _]` bind named parameters (`:name`, `@name`, `$name`); scalars bind `?1`; `null`/`Void` binds nothing. Nested `Data` columns (records, lists, maps, payload enums, `JsonValue`, `IpAddress`, `Cidr`, `BigInt`, `Decimal`) automatically serialize to and deserialize from UTF-8 JSON text via the stdlib JSON shape codec (and `to_json()` write-only types like `Timestamp`/`Url` bind cleanly as JSON). `Row` decoding matches record fields by column name (applying defaults and `null` for optional fields, failing with `EBADMSG` on missing required columns or type mismatches and dropping partially initialized fields); scalar/optional/enum roots decode column 0. `SqlValue`'s `MsTypeDesc *` is registered once via `msstd_sqlite_register_value[SqlValue]()` so `SqlValue` binds and decodes accurately anywhere in a shape tree.
- **Built-in vector SQL functions (`sqlite_vec.c`):** Every connection registers deterministic, innocuous scalar functions `vec_dims`, `vec_norm`, `vec_dot`, `vec_cosine`, `vec_distance_cosine`, and `vec_distance_l2` operating directly on packed little-endian float32 BLOBs (`encode_vector` / `decode_vector`), pairing with FTS5 for zero-dependency hybrid lexical + vector retrieval.
- **Declarative SQL authorizer (`sqlite_policy.c`):** `Database.set_policy` and `Pool.set_read_policy` install a `sqlite3_set_authorizer` callback enforcing `read_only`, case-insensitive `allowed_tables` and `allowed_functions` allowlists, and opt-in `allow_pragma`, `allow_attach`, `allow_temp`, and `allow_ddl` flags. Installing or clearing a policy drains the prepared-statement cache so cached statements cannot bypass newly tightened rules, and authorizer denials (including `SQLITE_FUNCTION`) map consistently to `EACCES`.
- **Cooperative WAL pool (`sqlite_pool.c`):** `Pool` routes reads to read-only WAL connections and serializes writes through one writer connection (`Pool.write` runs inside `BEGIN IMMEDIATE`). When all readers or the writer are busy, waiting tasks park cooperatively on `MS_TOKEN_REMOTE` tokens (`ms_token_park` / `ms_token_post_remote`), honoring task cancellation and timeouts, and releasing any lease automatically rolls back uncommitted stray transactions.
- **Empty text/blob preservation:** Empty `String` and `Bytes` pass a non-NULL static byte pointer with length 0 to `sqlite3_bind_text64` / `sqlite3_bind_blob64` so SQLite binds `""` / `X''` rather than `SQL NULL`.
- **UTF-8 safety:** `SQLITE_TEXT` columns are validated with `ms_utf8_is_valid` before constructing a `String` (`EBADMSG` on invalid UTF-8).
- **Concurrency & cancellation:** Blocking operations (`exec_script`, `step`, `execute`, `checkpoint`, `backup`) offload to the libuv blocking pool via `ms_pool_run_interruptible` whenever other tasks or deadlines are active, automatically invoking `sqlite3_interrupt()` on task cancellation or timeout while running inline with zero pool overhead when single-tasked.
- **Errors & lint:** SQLite error codes map to canonical Manuscript `Error.kind` values (`EEXIST` for unique/PK constraints, `EINVAL` for other constraints/misuse, `EBUSY` for busy/locked, `EROFS` for read-only, `EACCES` for permission/auth, `ENOENT` for cantopen, `ENOSPC` for full, `EOVERFLOW` for toobig, `ERANGE` for range, `EBADMSG` for mismatch/corrupt/notadb, `EBADF` for closed handles) with SQLite's diagnostic text and `sqlite3_error_offset` / SQL snippet preserved in `Error.message`. Lint rule `MSL174` warns when an interpolated or concatenated SQL string is passed to `@std/db/sqlite.ms` query/execute/prepare methods.

## Fit with the language

- **Memory model:** Single-owner `Closeable` handles, borrow-by-default methods, explicit `.clone()`, no reference counting.
- **Agent ergonomics:** One obvious module (`@std/db/sqlite.ms`), `query_as[T]` mirrors `json.parse[T]` with automatic nested JSON columns, built-in `vec_*` + FTS5 hybrid search, `SqlPolicy` sandboxing for untrusted/LLM-generated SQL, cooperative WAL `Pool`, `snapshot`/`open_snapshot` for microsecond in-memory DB forks/replays, `MSL174` catching SQL interpolation at check time, and diagnostics pinpointing exact SQLite errors, byte offsets, missing columns, and parameter count mismatches.
- **Names and syntax:** No new syntax, keywords, or compiler special cases.
- **Platforms:** Public-domain C amalgamation compiles identically on Linux (glibc 2.28 floor and static musl), macOS, and Windows via CMake `sqlite3_static`.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/third_party/sqlite/`, `c-libs.lock` | Vendor SQLite 3.55.0 amalgamation | `third_party_lock` ctest |
| `cmake/targets/third_party.cmake`, `runtime.cmake`, `MsRuntimePackage.cmake` | Build `sqlite3_static` and `ms_std_sqlite` for glibc, musl, macOS, Windows | `make build`, `make dist-check` |
| `src/abi/abi.def`, `abi.h`, `internal/abi/types.ms` | SQLite ABI structs, enums, opaque handles | `ms run tools/abi-gen.ms -- --check` |
| `src/runtime/std/sqlite*.{h,c}` | Core SQLite runtime wrapper, shape/JSON binder, `vec_*`, `SqlPolicy`, WAL `Pool` | `std_sqlite` C unit test + conformance |
| `src/stdlib/internal/abi/sqlite.ms`, `internal/db/sqlite.ms`, `db/sqlite.ms` | Public `@std/db/sqlite.ms` API and internal helpers | `tests/lang/stdlib/sqlite-*.ms`, `make docs-check`, `make repo-check` |

## Compatibility

Purely additive stdlib module and vendored public-domain C library; no breaking changes to existing programs, CLI, or syntax.

## Alternatives considered

- **Do nothing / external FFI:** Leaves applications without batteries-included transactional storage and forces unsafe manual pointer handling.
- **Expose raw `Ptr[Sqlite3]` handle:** Rejected by owner direction (2026-12-29) in favor of a safe low-level API (`Statement`, streaming, savepoints, checkpoint, backup, limits).
- **Stock SQLite defaults on `open`:** Rejected because `foreign_keys=OFF`, `DELETE` journal mode, and zero `busy_timeout` are well-known footguns; turnkey defaults remain fully overridable via `OpenOptions`.

## Future directions

- User-defined SQL scalar/aggregate functions and custom collations backed by Manuscript callbacks.
