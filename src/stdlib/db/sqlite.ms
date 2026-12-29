// ms: allow_effect ffi
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	Data, PathLike from "@std/core.ms",
	ReadStream from "@std/io/io.ms",
	Duration from "@std/time.ms",

	count_of from "@std/internal/abi/c.ms",
	* as sq from "@std/internal/abi/sqlite.ms",
	SQLITE_OPEN_READONLY, SQLITE_OPEN_READWRITE, SQLITE_OPEN_READWRITE_CREATE,
	SQLITE_TYPE_BLOB, SQLITE_TYPE_FLOAT, SQLITE_TYPE_INTEGER, SQLITE_TYPE_TEXT,
	SqliteDb, SqlitePool, SqliteStmt from "@std/internal/abi/types.ms",
	* as dbi from "@std/internal/db/sqlite.ms",
)

/*
Embedded SQLite 3 database support backed by the vendored SQLite amalgamation.

`open` configures turnkey defaults for application databases: WAL journaling with
`synchronous = NORMAL` on writable file databases, foreign-key enforcement on, and a
5-second busy timeout. Override any setting through `OpenOptions`, use `open_memory`
or `open_snapshot` for in-memory databases with no filesystem effects, or use
`open_pool` for concurrent WAL readers paired with a serialized writer.

Nested `Data` fields (records, lists, maps, payload enums, `JsonValue`, `IpAddress`,
`Cidr`, `BigInt`, `Decimal`) automatically encode to and decode from UTF-8 JSON
columns, and every connection registers `vec_dims`, `vec_norm`, `vec_dot`, `vec_cosine`,
`vec_distance_cosine`, and `vec_distance_l2` over packed little-endian float32 BLOBs
(`encode_vector` / `decode_vector`).

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import open_memory from "@std/db/sqlite.ms"

type User {
    id Int
    name String
}

db := open_memory()?
db.execute("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT NOT NULL)")?
db.execute("INSERT INTO users (name) VALUES (?)", ["Ada"])?
users := db.query_as[User]("SELECT id, name FROM users")?
print(users[0].name)  // Ada
```
*/

// How `open` opens or creates the database file.
export enum OpenMode {
	// Open an existing database for reading only.
	ReadOnly
	// Open an existing database for reading and writing; fail if it does not exist.
	ReadWrite
	// Open the database for reading and writing, creating it if it does not exist.
	ReadWriteCreate
}

// Settings for `open` and `open_memory`. Defaults give a turnkey application setup:
// read-write-create, WAL journal mode (on file databases), foreign keys enabled, and a
// 5-second busy timeout.
export type OpenOptions {
	// Whether to open read-only, existing read-write, or create if absent.
	mode OpenMode = OpenMode.ReadWriteCreate
	// Enable WAL journal mode with `synchronous = NORMAL` on writable file databases.
	// Ignored for in-memory and read-only connections.
	wal Bool = true
	// Run `PRAGMA foreign_keys = ON` after opening.
	foreign_keys Bool = true
	// How long SQLite waits on a locked database before returning `EBUSY`; zero
	// disables waiting.
	busy_timeout Duration = Duration(nanos: 5000000000)
	// Interpret the path as a SQLite URI (`file:...`) when true.
	uri Bool = false
}

// Settings for `open_pool`: one dedicated writer paired with a fixed pool of read-only
// WAL connections for concurrent reads.
export type PoolOptions {
	// Number of concurrent read-only connections to open (1..64; defaults to 4).
	max_readers UInt = 4
	// Enable WAL journal mode with `synchronous = NORMAL` on the writer connection.
	wal Bool = true
	// Run `PRAGMA foreign_keys = ON` on every pooled connection.
	foreign_keys Bool = true
	// How long each connection waits on a lock before returning `EBUSY`.
	busy_timeout Duration = Duration(nanos: 5000000000)
	// Interpret the path as a SQLite URI (`file:...`) when true.
	uri Bool = false
}

// Declarative SQLite authorizer policy installed by `Database.set_policy` or
// `Pool.set_read_policy` to sandbox untrusted or LLM-generated SQL. Defaults permit
// read-only `SELECT` queries only and deny writes, DDL, `PRAGMA`, `ATTACH`, and
// temporary objects.
export type SqlPolicy {
	// When true, denies `INSERT`, `UPDATE`, `DELETE`, DDL, and write transactions.
	read_only Bool = true
	// Case-insensitive table allowlist; an empty list allows reading any table.
	allowed_tables List[String] = []
	// Permit `PRAGMA` statements when true.
	allow_pragma Bool = false
	// Permit `ATTACH` and `DETACH` statements when true.
	allow_attach Bool = false
	// Permit reading or creating temporary tables, views, indexes, and triggers.
	allow_temp Bool = false
	// Permit `CREATE`, `DROP`, `ALTER`, `REINDEX`, and `ANALYZE` (requires
	// `read_only: false`).
	allow_ddl Bool = false
	// Case-insensitive SQL function allowlist; an empty list allows all registered
	// functions.
	allowed_functions List[String] = []
}

// Locking behavior when starting a transaction with `Database.transaction`.
export enum TransactionMode {
	// Acquire a lock lazily on the first read or write (`BEGIN DEFERRED`).
	Deferred
	// Acquire a write lock immediately (`BEGIN IMMEDIATE`), recommended for write
	// transactions under WAL.
	Immediate
	// Prevent other connections from reading or writing (`BEGIN EXCLUSIVE`).
	Exclusive
}

// How `Database.checkpoint` transfers WAL frames back into the main database file.
export enum CheckpointMode {
	// Checkpoint as many frames as possible without waiting for readers or writers.
	Passive
	// Wait for writers to finish, then checkpoint all frames up to active readers.
	Full
	// Like `Full`, and also wait for readers so the next writer restarts the WAL.
	Restart
	// Like `Restart`, and truncate the WAL file to zero bytes.
	Truncate
}

// Outcome of a WAL checkpoint returned by `Database.checkpoint`.
export type CheckpointResult {
	// Total frames in the WAL file after the checkpoint.
	log_frames UInt
	// Total frames checkpointed into the main database file.
	checkpointed_frames UInt
	// True when the checkpoint could not complete because another connection held a
	// lock.
	busy Bool
}

// Settings for `Database.backup_to`.
export type BackupOptions {
	// Pages copied per step; a non-positive value copies the entire database in one
	// step.
	pages_per_step Int = 100
	// Pause between steps when copying incrementally, letting writers proceed.
	sleep Duration = Duration(nanos: 10000000)
	// Attached schema name in the source database to back up.
	source_schema String = "main"
	// Attached schema name in the destination database to write into.
	dest_schema String = "main"
}

// Per-connection runtime limits inspected or lowered with `Database.limit` and
// `Database.set_limit`.
export enum Limit {
	// Maximum size of any string or BLOB in bytes (`SQLITE_LIMIT_LENGTH`).
	Length
	// Maximum length of an SQL statement in bytes (`SQLITE_LIMIT_SQL_LENGTH`).
	SqlLength
	// Maximum number of columns in a table, index, or result set.
	Column
	// Maximum parse tree depth of an expression.
	ExprDepth
	// Maximum number of terms in a compound SELECT statement.
	CompoundSelect
	// Maximum number of virtual machine instructions in one prepared statement.
	VdbeOp
	// Maximum number of arguments to a SQL function.
	FunctionArg
	// Maximum number of attached databases.
	Attached
	// Maximum length of a LIKE or GLOB pattern.
	LikePatternLength
	// Maximum bind parameter index (`?NNN`).
	VariableNumber
	// Maximum depth of recursive triggers.
	TriggerDepth
	// Maximum auxiliary worker threads per prepared statement.
	WorkerThreads
	// Maximum number of common table expressions in one query.
	Ctes
}

// Storage class of a SQLite column returned by `Statement.column_type`.
export enum ColumnType {
	// Column holds SQL `NULL` with no stored value.
	Null
	// Column holds a 64-bit signed integer value (`SQLITE_INTEGER`).
	Integer
	// Column holds a 64-bit IEEE floating-point number (`SQLITE_FLOAT`).
	Float
	// Column holds a UTF-8 encoded text string (`SQLITE_TEXT`).
	Text
	// Column holds an uninterpreted binary byte sequence (`SQLITE_BLOB`).
	Blob
}

// Dynamic SQLite value matching SQLite's five storage classes. Use it in mixed
// positional parameter lists (`[SqlValue.Integer(1), SqlValue.Text("Ada")]`), dynamic
// maps, or when reading untyped rows.
export enum SqlValue {
	// Represents SQL `NULL`, binding as `SQLITE_NULL` and decoding from null columns.
	Null
	// A 64-bit signed integer value (`SQLITE_INTEGER`).
	Integer(
		// Signed 64-bit integer stored in or bound to a SQLite column.
		value Int
	)
	// A 64-bit IEEE floating-point value (`SQLITE_FLOAT`).
	Real(
		// IEEE 754 floating-point number stored in or bound to a SQLite column.
		value Float
	)
	// A UTF-8 text value (`SQLITE_TEXT`).
	Text(
		// UTF-8 string stored in or bound to a SQLite column; empty text stays
		// non-null.
		value String
	)
	// A binary BLOB value (`SQLITE_BLOB`).
	Blob(
		// Raw bytes stored in or bound to a SQLite column; empty blobs stay non-null.
		value Bytes
	)
}

// Returns true when this value is `SqlValue.Null`.
fn SqlValue.is_null() Bool => match self {
	SqlValue.Null => true
	_ => false
}

// Returns the integer payload, or `null` for any other storage class.
fn SqlValue.as_int() Int? => match self {
	SqlValue.Integer(v) => v
	_ => null
}

// Returns the numeric payload as a `Float` (accepting `Real` or `Integer`), or `null`
// for any other storage class.
fn SqlValue.as_float() Float? => match self {
	SqlValue.Real(v) => v
	SqlValue.Integer(v) => v.to_float()
	_ => null
}

// Returns an integer `SqlValue` as a `Bool` (`0` is false, nonzero is true), or `null`
// for any other storage class.
fn SqlValue.as_bool() Bool? => match self {
	SqlValue.Integer(v) => v != 0
	_ => null
}

// Borrows the text payload, or returns `null` for any other storage class.
fn hold SqlValue.as_text() &String? => match self {
	SqlValue.Text(v) => v
	_ => null
}

// Borrows the BLOB payload, or returns `null` for any other storage class.
fn hold SqlValue.as_blob() &Bytes? => match self {
	SqlValue.Blob(v) => v
	_ => null
}

// One dynamic result row with its column names and values in query order.
export type Row {
	// Column names in the order returned by the query.
	columns List[String]
	// Column values aligned one-to-one with `columns`.
	values List[SqlValue]
}

// Returns the number of columns in this row.
fn Row.length() UInt => self.values.length()

// Returns the zero-based index of the first column named `name`, or `null` if absent.
fn Row.column_index(name &String) UInt? => dbi.find_column(self.columns, name)

// Borrows the value at zero-based column `index`, or `null` when out of range.
fn hold Row.get(index UInt) &SqlValue? => if index < self.values.length() {
	self.values[index]
} else {
	null
}

// Borrows the value of the first column named `name`, or `null` when absent.
fn hold Row.get_named(name &String) &SqlValue? {
	idx := self.column_index(name)
	if idx == null { return null }

	return self.values[idx]
}

// Reports whether column `name` is `SQL NULL` (returns true when absent).
fn Row.is_null(name &String) Bool {
	v := self.get_named(name)
	return v == null or v.is_null()
}

// Reports whether column `index` is `SQL NULL` (returns true when out of range).
fn Row.is_null_at(index UInt) Bool {
	v := self.get(index)
	return v == null or v.is_null()
}

// Reads column `name` as an `Int`, returning `EBADMSG` when missing, null, or another
// type.
fn Row.int(name &String) Int! => self.int_at(dbi.require_col(self.columns, name)?)

// Reads column `name` as an optional `Int`, returning `null` for `SQL NULL` and
// `EBADMSG` for missing columns or type mismatches.
fn Row.int_or_null(name &String) Int?! => col_or_null(
	self, name, idx => self.int_at(idx)
)

// Reads column `name` as a `Float` (accepting integer or real), returning `EBADMSG`
// when missing, null, or another type.
fn Row.float(name &String) Float! => self.float_at(dbi.require_col(self.columns, name)?)

// Reads column `name` as an optional `Float`, returning `null` for `SQL NULL`.
fn Row.float_or_null(name &String) Float?! => col_or_null(
	self, name, idx => self.float_at(idx)
)

// Reads column `name` as a `Bool` (integer `0` or nonzero), returning `EBADMSG` when
// missing, null, or another type.
fn Row.bool(name &String) Bool! => self.bool_at(dbi.require_col(self.columns, name)?)

// Reads column `name` as a `String`, returning `EBADMSG` when missing, null, or another
// type.
fn Row.text(name &String) String! => self.text_at(dbi.require_col(self.columns, name)?)

// Reads column `name` as an optional `String`, returning `null` for `SQL NULL`.
fn Row.text_or_null(name &String) String?! => col_or_null(
	self, name, idx => self.text_at(idx)
)

// Reads column `name` as `Bytes`, returning `EBADMSG` when missing, null, or another
// type.
fn Row.blob(name &String) Bytes! => self.blob_at(dbi.require_col(self.columns, name)?)

// Reads column `name` as optional `Bytes`, returning `null` for `SQL NULL`.
fn Row.blob_or_null(name &String) Bytes?! => col_or_null(
	self, name, idx => self.blob_at(idx)
)

// Reads column at zero-based `index` as an `Int`.
fn Row.int_at(index UInt) Int! {
	if index >= self.values.length() { return error(dbi.missing_index(index)) }
	return dbi.expect_at(self.values[index].as_int(), index, "integer")
}

// Reads column at zero-based `index` as a `Float`.
fn Row.float_at(index UInt) Float! {
	if index >= self.values.length() { return error(dbi.missing_index(index)) }
	return dbi.expect_at(self.values[index].as_float(), index, "float")
}

// Reads column at zero-based `index` as a `Bool`.
fn Row.bool_at(index UInt) Bool! {
	if index >= self.values.length() { return error(dbi.missing_index(index)) }
	return dbi.expect_at(self.values[index].as_bool(), index, "boolean")
}

// Reads column at zero-based `index` as a `String`.
fn Row.text_at(index UInt) String! {
	if index >= self.values.length() { return error(dbi.missing_index(index)) }

	return match self.values[index] {
		SqlValue.Text(s) => ok(s.clone())
		_ => error(dbi.bad_index(index, "text"))
	}
}

// Reads column at zero-based `index` as `Bytes`.
fn Row.blob_at(index UInt) Bytes! {
	if index >= self.values.length() { return error(dbi.missing_index(index)) }

	return match self.values[index] {
		SqlValue.Blob(b) => ok(b.clone())
		_ => error(dbi.bad_index(index, "blob"))
	}
}

// Copies this row's columns into a `Map[String, SqlValue]` keyed by column name. When
// two columns share a name, the later column wins.
fn Row.as_map() Map[String, SqlValue] {
	var out = Map[String, SqlValue]()
	out.reserve(self.columns.length())
	for i in 0..self.columns.length() {
		out[self.columns[i].clone()] = self.values[i].clone()
	}
	return out
}

// A compiled SQL statement ready to bind parameters and step through rows. It owns
// its prepared handle: close it explicitly or let its binding go out of scope.
export opaque type Statement {
	raw Ptr[SqliteStmt]?
}

// Finalizes the prepared statement and releases its resources. Safe to call when the
// parent database is already closed.
fn move Statement.close() Void! {
	res := sq.msstd_sqlite_stmt_close(self.raw)
	sq.ms_sqlite_stmt_free(self.raw)
	return res
}

// Binds parameters from any `Data` value: a `List` binds positionally (`?1`, `?2`,
// ...), a record or `Map[String, _]` binds named parameters (`:name`, `@name`,
// `$name`), a scalar binds `?1`, and `null` / `Void` binds nothing. Nested `Data`
// values (records, lists, maps, payload enums, `JsonValue`, `IpAddress`, `Cidr`,
// `BigInt`, `Decimal`, or any `to_json()` type) encode as UTF-8 JSON text.
fn Statement.bind[P Data](params &P) Void! {
	register_shape_hooks()
	return sq.msstd_sqlite_stmt_bind[P](self.raw, params)
}

// Binds `SQL NULL` to one-based parameter `index`.
fn Statement.bind_null(index UInt) Void! => dbi.bind_null(self.raw, index)

// Binds an integer to one-based parameter `index`.
fn Statement.bind_int(
	index UInt, value Int
) Void! => dbi.bind_int(self.raw, index, value)

// Binds a floating-point number to one-based parameter `index`.
fn Statement.bind_float(
	index UInt, value Float
) Void! => dbi.bind_float(self.raw, index, value)

// Binds UTF-8 text to one-based parameter `index`.
fn Statement.bind_text(
	index UInt, value &String
) Void! => dbi.bind_text(self.raw, index, value)

// Binds binary bytes to one-based parameter `index`.
fn Statement.bind_blob(
	index UInt, value &Bytes
) Void! => dbi.bind_blob(self.raw, index, value)

// Binds a dynamic `SqlValue` to one-based parameter `index`.
fn Statement.bind_value(index UInt, value &SqlValue) Void! => match value {
	SqlValue.Null => self.bind_null(index)
	SqlValue.Integer(v) => self.bind_int(index, v)
	SqlValue.Real(v) => self.bind_float(index, v)
	SqlValue.Text(v) => self.bind_text(index, v)
	SqlValue.Blob(v) => self.bind_blob(index, v)
}

// Binds `SQL NULL` to named parameter `name` (with or without leading `:`, `@`, or
// `$`).
fn Statement.bind_named_null(
	name &String
) Void! => self.bind_null(dbi.require_param(self.raw, name)?)

// Binds an integer to named parameter `name`.
fn Statement.bind_named_int(name &String, value Int) Void! => self.bind_int(
	dbi.require_param(self.raw, name)?, value
)

// Binds a floating-point number to named parameter `name`.
fn Statement.bind_named_float(name &String, value Float) Void! => self.bind_float(
	dbi.require_param(self.raw, name)?, value
)

// Binds UTF-8 text to named parameter `name`.
fn Statement.bind_named_text(name, value &String) Void! => self.bind_text(
	dbi.require_param(self.raw, name)?, value
)

// Binds binary bytes to named parameter `name`.
fn Statement.bind_named_blob(name &String, value &Bytes) Void! => self.bind_blob(
	dbi.require_param(self.raw, name)?, value
)

// Binds a dynamic `SqlValue` to named parameter `name`.
fn Statement.bind_named_value(name &String, value &SqlValue) Void! => self.bind_value(
	dbi.require_param(self.raw, name)?, value
)

// Returns the number of bind parameters in this statement.
fn Statement.parameter_count() UInt => count_of(sq.ms_sqlite_bind_count(self.raw))

// Returns the one-based index of named parameter `name` (accepting `name`, `:name`,
// `@name`, or `$name`), or `null` if absent.
fn Statement.parameter_index(name &String) UInt? => dbi.param_index(self.raw, name)

// Returns the name of one-based parameter `index`, or `null` for an unnamed parameter
// or out-of-range index.
fn Statement.parameter_name(index UInt) String? => dbi.param_name(self.raw, index)

// Resets all bound parameters back to `SQL NULL`.
fn Statement.clear_bindings() Void! => sq.msstd_sqlite_stmt_clear_bindings(self.raw)

// Advances the statement by one row. Returns `true` when a row is ready to read, or
// `false` when execution finished.
fn Statement.step() Bool! => sq.msstd_sqlite_stmt_step(self.raw)

// Resets the statement to its initial state so it can be executed again; bound
// parameters stay intact until overwritten or cleared with `clear_bindings`.
fn Statement.reset() Void! => sq.msstd_sqlite_stmt_reset(self.raw)

// Runs the statement to completion and resets it. Inspect `Database.changes()` or
// `Database.last_insert_rowid()` afterwards if needed.
fn Statement.execute() Void! => sq.msstd_sqlite_stmt_exec(self.raw)

// Steps through all remaining rows, collects them as dynamic `Row` values, and resets
// the statement.
fn Statement.query() List[Row]! {
	cols := dbi.read_columns(self.raw)?
	var rows List[Row] = []
	while self.step()? { rows.append(read_row_with_columns(self.raw, cols)?) }
	self.reset()?
	return ok(rows)
}

// Steps through all remaining rows, decodes each into `T` (a `Data` record matched by
// column name, or a scalar/optional from column 0), and resets the statement. Nested
// `Data` fields decode automatically from UTF-8 JSON text.
fn Statement.query_as[T Data]() List[T]! {
	register_shape_hooks()
	return dbi.query_all_typed[T](self.raw)
}

// Steps once and returns the first row as a dynamic `Row`, or `null` when the query
// produced no rows, then resets the statement.
fn Statement.query_one() Row?! {
	if not self.step()? {
		self.reset()?
		return ok(null)
	}

	row := self.row()?
	self.reset()?
	return ok(row)
}

// Steps once and decodes the first row into `T`, or returns `null` when the query
// produced no rows, then resets the statement.
fn Statement.query_one_as[T Data]() T?! {
	register_shape_hooks()
	return dbi.query_first_typed[T](self.raw)
}

// Reads the active row (after `step()` returned `true`) as a dynamic `Row`.
fn Statement.row() Row! => read_row_with_columns(self.raw, dbi.read_columns(self.raw)?)

// Decodes the active row (after `step()` returned `true`) into `T`.
fn Statement.row_as[T Data]() T! {
	register_shape_hooks()
	return sq.msstd_sqlite_stmt_row[T](self.raw)
}

// Returns the number of result columns produced by this statement.
fn Statement.column_count() UInt => count_of(sq.ms_sqlite_col_count(self.raw))

// Returns the name of zero-based column `index`.
fn Statement.column_name(index UInt) String! => dbi.col_name(self.raw, index)

// Returns the SQLite storage class of zero-based column `index` in the active row.
fn Statement.column_type(index UInt) ColumnType! => ok(
	column_type_of(dbi.col_type(self.raw, index)?)
)

// Reports whether zero-based column `index` in the active row is `SQL NULL`.
fn Statement.column_is_null(index UInt) Bool! => ok(
	self.column_type(index)? == ColumnType.Null
)

// Reads zero-based column `index` in the active row as an `Int`.
fn Statement.column_int(index UInt) Int! => dbi.col_int(self.raw, index)

// Reads zero-based column `index` in the active row as a `Float`.
fn Statement.column_float(index UInt) Float! => dbi.col_float(self.raw, index)

// Reads zero-based column `index` in the active row as UTF-8 text.
fn Statement.column_text(index UInt) String! => dbi.col_text(self.raw, index)

// Reads zero-based column `index` in the active row as binary bytes.
fn Statement.column_blob(index UInt) Bytes! => dbi.col_blob(self.raw, index)

// Reads zero-based column `index` in the active row as a dynamic `SqlValue`.
fn Statement.column_value(index UInt) SqlValue! => read_col_value(self.raw, index)

// Returns the original SQL text used to prepare this statement.
fn Statement.sql() String => sq.ms_sqlite_stmt_sql(self.raw)

// Returns the SQL text with bound parameters expanded, or `null` if unavailable.
fn Statement.expanded_sql() String? => sq.ms_sqlite_stmt_expanded_sql(self.raw)

// Reports whether this statement makes no direct writes to the database.
fn Statement.is_readonly() Bool => sq.ms_sqlite_stmt_readonly(self.raw)

// An open SQLite 3 database connection. It owns its connection handle and any
// statements still open when it closes: close it explicitly or let its binding go out
// of scope.
export opaque type Database {
	raw Ptr[SqliteDb]?
	pooled Bool = false
}

// Closes the database connection, finalizing any remaining open statements. Safe to
// call more than once; later operations return `EBADF`.
fn move Database.close() Void! {
	if self.pooled { return ok() }

	res := sq.msstd_sqlite_close(self.raw)
	sq.ms_sqlite_db_free(self.raw)
	return res
}

// Prepares a single SQL statement for repeated execution, manual parameter binding, or
// row-by-row stepping. Rejects empty or multi-statement SQL; use `exec_script` for
// multi-statement scripts.
fn Database.prepare(sql &String) Statement! => ok(
	Statement(raw: sq.msstd_sqlite_prepare(self.raw, sql)?)
)

// Prepares, binds `params` (if provided), and executes a single SQL statement. Inspect
// `changes()` or `last_insert_rowid()` afterwards if needed, or use `query_one_as`
// with `RETURNING`.
fn Database.execute[P Data = Void](sql &String, params &P?) Void! => prepare_bound(
	self, sql, params
)?.execute()

// Executes one or more semicolon-separated SQL statements (such as a schema script or
// multiple `PRAGMA` statements), discarding any result rows.
fn Database.exec_script(sql &String) Void! => sq.msstd_sqlite_exec_script(self.raw, sql)

// Executes a query and collects all rows as dynamic `Row` values.
fn Database.query[P Data = Void](sql &String, params &P?) List[Row]! => prepare_bound(
	self, sql, params
)?.query()

// Executes a query and decodes every row into `T` (a `Data` record matched by column
// name, or a scalar/optional from column 0).
fn Database.query_as[T Data, P Data = Void](
	sql &String, params &P?
) List[T]! => prepare_bound(self, sql, params)?.query_as[T]()

// Executes a query and returns the first row as a dynamic `Row`, or `null` when no
// rows match.
fn Database.query_one[P Data = Void](sql &String, params &P?) Row?! => prepare_bound(
	self, sql, params
)?.query_one()

// Executes a query and decodes the first row into `T`, or returns `null` when no rows
// match.
fn Database.query_one_as[T Data, P Data = Void](
	sql &String, params &P?
) T?! => prepare_bound(self, sql, params)?.query_one_as[T]()

// Executes a query and streams dynamic `Row` values lazily as a `ReadStream[Row]`,
// stepping one row at a time without buffering the full result set.
fn Database.query_stream[P Data = Void](sql &String, params &P?) ReadStream[Row]! {
	stmt := prepare_bound(self, sql, params)?
	cols := dbi.read_columns(stmt.raw)?
	return ok(ReadStream[Row](RowSource(stmt: stmt, columns: cols)))
}

// Executes a query and streams rows lazily decoded into `T` as a `ReadStream[T]`.
fn Database.query_stream_as[T Data, P Data = Void](
	sql &String, params &P?
) ReadStream[T]! {
	register_shape_hooks()
	return ok(ReadStream[T](dbi.prepare_typed_stream[T, P](self.raw, sql, params)?))
}

// Runs `body` inside a SQL transaction (`BEGIN` / `COMMIT`). Any error, fault, or
// cancellation rolls the transaction back automatically before returning.
fn Database.transaction[T = Void](
	body fn(&Database) T!,
	mode TransactionMode = TransactionMode.Deferred
) T! {
	idx := match mode {
		TransactionMode.Deferred => 0
		TransactionMode.Immediate => 1
		TransactionMode.Exclusive => 2
	}

	var guard = dbi.begin_tx(self.raw, idx)?
	result := body(self)?
	sq.msstd_sqlite_exec_script(self.raw, "COMMIT")?
	guard.active = false
	return ok(result)
}

// Runs `body` inside a `BEGIN IMMEDIATE` write transaction, acquiring the write lock up
// front so concurrent WAL writers honor `busy_timeout` instead of failing
// mid-transaction.
fn Database.write_transaction[T = Void](body fn(&Database) T!) T! => self.transaction(
	body, mode: TransactionMode.Immediate
)

// Runs `body` inside a named SQLite `SAVEPOINT` so nested transactions can roll back
// independently. Releases the savepoint on `ok`, or rolls back to it and releases it
// on error, fault, or cancellation.
fn Database.savepoint[T = Void](name &String, body fn(&Database) T!) T! {
	var guard = dbi.begin_savepoint(self.raw, name)?
	result := body(self)?
	sq.msstd_sqlite_exec_script(self.raw, f"RELEASE SAVEPOINT {guard.quoted}")?
	guard.active = false
	return ok(result)
}

// Returns SQLite's `PRAGMA user_version` integer, commonly used to track schema
// migration versions.
fn Database.user_version() Int! => ok(
	(self.query_one_as[Int]("PRAGMA user_version")?) or 0
)

// Sets SQLite's `PRAGMA user_version` integer.
fn Database.set_user_version(version Int) Void! {
	// ms: allow MSL174 PRAGMA user_version only accepts an integer literal, and version is typed Int
	return self.exec_script(f"PRAGMA user_version = {version}")
}

// Applies each SQL migration script in `migrations` whose 1-based version exceeds
// `PRAGMA user_version`. Each pending migration runs atomically inside an `Immediate`
// transaction together with updating `user_version`. Returns the number of migrations
// applied.
fn Database.migrate(migrations &List[String]) UInt! => dbi.run_migrations(
	self.raw, self.user_version()?, migrations
)

// Returns the number of rows modified by the most recent `INSERT`, `UPDATE`, or
// `DELETE` on this connection.
fn Database.changes() UInt => count_of(sq.ms_sqlite_changes(self.raw))

// Returns the total number of rows modified since this connection was opened.
fn Database.total_changes() UInt => count_of(sq.ms_sqlite_total_changes(self.raw))

// Returns the rowid of the most recent successful `INSERT` on this connection, or 0.
fn Database.last_insert_rowid() Int => sq.ms_sqlite_last_insert_rowid(self.raw)

// Reports whether this connection currently has an open explicit transaction.
fn Database.is_in_transaction() Bool => sq.ms_sqlite_in_transaction(self.raw)

// Reports whether `schema` (defaults to `"main"`) is opened read-only.
fn Database.is_readonly(schema &String = "main") Bool => sq.ms_sqlite_is_readonly(
	self.raw, schema
)

// Updates how long SQLite waits on a locked database before returning `EBUSY`. Zero
// disables busy waiting.
fn Database.set_busy_timeout(
	timeout &Duration
) Void! => dbi.set_timeout(self.raw, timeout)

// Interrupts a long-running query on this connection.
fn Database.interrupt() Void => sq.ms_sqlite_interrupt(self.raw)

// Runs a WAL checkpoint on `schema` (defaults to `"main"`) using `mode` and returns
// the frame counts and busy status.
fn Database.checkpoint(
	mode CheckpointMode = CheckpointMode.Passive, schema &String = "main"
) CheckpointResult! {
	idx := match mode {
		CheckpointMode.Passive => 0
		CheckpointMode.Full => 1
		CheckpointMode.Restart => 2
		CheckpointMode.Truncate => 3
	}

	raw := sq.msstd_sqlite_checkpoint(self.raw, schema, dbi.ckpt_code(idx))?
	return ok(CheckpointResult(
		log_frames: raw.log_frames, checkpointed_frames: raw.checkpointed_frames,
		busy: raw.busy != 0
	))
}

// Copies this database online into `dest_path` using SQLite's backup API.
// ms: effect std.fs.read
// ms: effect std.fs.write
fn Database.backup_to(
	dest_path &PathLike, options &BackupOptions = BackupOptions()
) Void! => sq.msstd_sqlite_backup(
	self.raw, dest_path.path_text(), options.source_schema, options.dest_schema,
	options.pages_per_step, dbi.duration_ms(options.sleep)?
)

// Returns the current value of per-connection runtime `limit`.
fn Database.limit(limit Limit) Int! => dbi.get_limit(self.raw, limit_index(limit))

// Sets per-connection runtime `limit` to `value` and returns its previous value.
fn Database.set_limit(limit Limit, value Int) Int! => dbi.set_limit(
	self.raw, limit_index(limit), value
)

// Installs declarative authorizer `policy` on this connection and clears cached
// statements so later queries obey the sandbox (`EACCES` on disallowed actions).
fn Database.set_policy(policy &SqlPolicy) Void! => sq.msstd_sqlite_set_policy(
	self.raw, policy.read_only, policy.allowed_tables, policy.allow_pragma,
	policy.allow_attach, policy.allow_temp, policy.allow_ddl, policy.allowed_functions
)

// Removes any installed authorizer policy from this connection.
fn Database.clear_policy() Void! => sq.msstd_sqlite_clear_policy(self.raw)

// Serializes `schema` (defaults to `"main"`) into a self-contained SQLite database
// image in memory. Pass the bytes to `open_snapshot` to fork or replay the state.
fn Database.snapshot(schema &String = "main") Bytes! => sq.msstd_sqlite_snapshot(
	self.raw, schema
)

// A WAL-mode SQLite connection pool pairing one dedicated writer with a fixed set of
// concurrent read-only reader connections. Tasks waiting for a connection park
// cooperatively and respect cancellation.
export opaque type Pool {
	raw Ptr[SqlitePool]?
}

// Closes every pooled reader and writer connection and wakes waiting tasks with
// `EBADF`.
fn move Pool.close() Void! {
	res := sq.msstd_sqlite_pool_close(self.raw)
	sq.ms_sqlite_pool_free(self.raw)
	return res
}

// Checks out a read-only connection, passes it to `body`, and returns it to the pool
// automatically on exit, error, fault, or cancellation.
fn Pool.read[T = Void](body fn(&Database) T!) T! {
	lease := dbi.acquire_reader(self.raw)?
	db := Database(raw: lease.db, pooled: true)
	return body(db)
}

// Checks out the writer connection, runs `body` inside an `Immediate` transaction, and
// returns the writer to the pool automatically on exit, error, fault, or cancellation.
fn Pool.write[T = Void](body fn(&Database) T!) T! => with_writer(
	self, db => db.write_transaction(body)
)

// Executes a single write statement on the pool's writer connection.
fn Pool.execute[P Data = Void](sql &String, params &P?) Void! => with_writer(
	self, db => db.execute(sql, params)
)

// Executes a multi-statement SQL script on the pool's writer connection.
fn Pool.exec_script(sql &String) Void! => with_writer(self, db => db.exec_script(sql))

// Executes a read query on a pooled reader connection and returns all dynamic `Row`s.
fn Pool.query[P Data = Void](sql &String, params &P?) List[Row]! => self.read(
	db => db.query(sql, params)
)

// Executes a read query on a pooled reader connection and decodes every row into `T`.
fn Pool.query_as[T Data, P Data = Void](sql &String, params &P?) List[T]! => self.read(
	db => db.query_as[T](sql, params)
)

// Executes a read query on a pooled reader connection and returns the first `Row`.
fn Pool.query_one[P Data = Void](sql &String, params &P?) Row?! => self.read(
	db => db.query_one(sql, params)
)

// Executes a read query on a pooled reader connection and decodes the first row into
// `T`.
fn Pool.query_one_as[T Data, P Data = Void](sql &String, params &P?) T?! => self.read(
	db => db.query_one_as[T](sql, params)
)

// Applies numbered SQL migrations on the pool's writer connection.
fn Pool.migrate(migrations &List[String]) UInt! => with_writer(
	self, db => db.migrate(migrations)
)

// Runs a WAL checkpoint on the pool's writer connection.
fn Pool.checkpoint(
	mode CheckpointMode = CheckpointMode.Passive, schema &String = "main"
) CheckpointResult! => with_writer(self, db => db.checkpoint(mode, schema))

// Copies the pooled database online into `dest_path` from the writer connection.
// ms: effect std.fs.read
// ms: effect std.fs.write
fn Pool.backup_to(
	dest_path &PathLike, options &BackupOptions = BackupOptions()
) Void! => with_writer(self, db => db.backup_to(dest_path, options))

// Serializes the pooled database into memory from a reader connection.
fn Pool.snapshot(schema &String = "main") Bytes! => self.read(db => db.snapshot(schema))

// Installs authorizer `policy` on every reader connection in this pool to sandbox
// concurrent read queries.
fn Pool.set_read_policy(
	policy &SqlPolicy
) Void! => sq.msstd_sqlite_pool_set_read_policy(
	self.raw, policy.read_only, policy.allowed_tables, policy.allow_pragma,
	policy.allow_attach, policy.allow_temp, policy.allow_ddl, policy.allowed_functions
)

// Clears any installed authorizer policy from every reader connection in this pool.
fn Pool.clear_read_policy() Void! => sq.msstd_sqlite_pool_clear_read_policy(self.raw)

// Opens a SQLite database at `path` (or `":memory:"`), applying `options`. Defaults
// enable WAL mode with `synchronous = NORMAL` on writable file databases, foreign keys,
// and a 5-second busy timeout.
// ms: effect std.fs.read
// ms: effect std.fs.write
export fn open(path &PathLike, options &OpenOptions = OpenOptions()) Database! {
	flags := dbi.pack_open_flags(
		open_mode_code(options.mode), options.uri, options.wal, options.foreign_keys
	)
	raw := dbi.open_db(path.path_text(), flags, options.busy_timeout)?
	return ok(Database(raw: raw))
}

// Opens a fresh in-memory SQLite database with no filesystem effects. Foreign keys and
// busy timeout follow `options`; WAL mode is skipped because in-memory databases have
// no journal file.
export fn open_memory(options &OpenOptions = OpenOptions()) Database! => ok(
	Database(raw: dbi.open_mem(options.foreign_keys, options.busy_timeout)?)
)

// Opens an in-memory SQLite database hydrated from serialized database `data` (for
// example from `Database.snapshot`) with no filesystem effects. Respects `options.mode`
// (`ReadOnly` opens an immutable snapshot), `options.foreign_keys`, and
// `options.busy_timeout`.
export fn open_snapshot(data &Bytes, options &OpenOptions = OpenOptions()) Database! {
	raw := dbi.open_snap(
		data, open_mode_code(options.mode), options.foreign_keys, options.busy_timeout
	)?
	return ok(Database(raw: raw))
}

// Opens a file-backed SQLite connection pool (`Pool`) with one dedicated writer and
// `options.max_readers` concurrent read-only WAL connections.
// ms: effect std.fs.read
// ms: effect std.fs.write
export fn open_pool(path &PathLike, options &PoolOptions = PoolOptions()) Pool! {
	flags := dbi.pack_open_flags(0, options.uri, options.wal, options.foreign_keys)
	raw := dbi.open_db_pool(
		path.path_text(), options.max_readers, flags, options.busy_timeout
	)?
	return ok(Pool(raw: raw))
}

// Encodes `values` as a packed little-endian float32 BLOB for SQLite's built-in
// `vec_cosine`, `vec_distance_cosine`, `vec_distance_l2`, `vec_dot`, `vec_norm`, and
// `vec_dims` SQL functions.
export fn encode_vector(values &List[Float]) Bytes => dbi.encode_vec_bytes(values)

// Decodes a packed little-endian float32 BLOB back into a `List[Float]`, returning
// `EBADMSG` when the byte length is not a multiple of 4.
export fn decode_vector(blob &Bytes) List[Float]! => dbi.decode_vec_bytes(blob)

// Returns the version string of the vendored SQLite library (for example `"3.55.0"`).
export fn sqlite_version() String => sq.ms_sqlite_version()

// ---- private helpers ----

type RowSource {
	stmt Statement
	columns List[String]
	done Bool = false
}

fn var RowSource.next() Row?! {
	if self.done { return ok(null) }

	if not self.stmt.step()? {
		self.done = true
		return ok(null)
	}

	return ok(read_row_with_columns(self.stmt.raw, self.columns)?)
}

fn move RowSource.close() Void! => self.stmt.close()

fn register_shape_hooks() Void {
	sq.msstd_sqlite_register_value[SqlValue]()
	dbi.register_json_hooks()
}

fn with_writer[T = Void](pool &Pool, body fn(&Database) T!) T! {
	lease := dbi.acquire_writer(pool.raw)?
	db := Database(raw: lease.db, pooled: true)
	return body(db)
}

fn col_or_null[T](row &Row, name &String, read fn(UInt) T!) T?! {
	idx := dbi.require_col(row.columns, name)?
	return if row.values[idx].is_null() { ok(null) } else { ok(read(idx)?) }
}

fn open_mode_code(mode OpenMode) Int => match mode {
	OpenMode.ReadOnly => SQLITE_OPEN_READONLY
	OpenMode.ReadWrite => SQLITE_OPEN_READWRITE
	OpenMode.ReadWriteCreate => SQLITE_OPEN_READWRITE_CREATE
}

fn prepare_bound[P Data](db &Database, sql &String, params &P?) Statement! {
	stmt := Statement(raw: sq.msstd_sqlite_prepare_cached(db.raw, sql)?)
	if params != null { stmt.bind[P](params)? }
	return ok(stmt)
}

fn limit_index(limit Limit) UInt => match limit {
	Limit.Length => 0
	Limit.SqlLength => 1
	Limit.Column => 2
	Limit.ExprDepth => 3
	Limit.CompoundSelect => 4
	Limit.VdbeOp => 5
	Limit.FunctionArg => 6
	_ => limit_index_hi(limit)
}

fn limit_index_hi(limit Limit) UInt => match limit {
	Limit.Attached => 7
	Limit.LikePatternLength => 8
	Limit.VariableNumber => 9
	Limit.TriggerDepth => 10
	Limit.WorkerThreads => 11
	_ => 12
}

fn column_type_of(code Int) ColumnType {
	if code == SQLITE_TYPE_INTEGER { return ColumnType.Integer }
	if code == SQLITE_TYPE_FLOAT { return ColumnType.Float }
	if code == SQLITE_TYPE_TEXT { return ColumnType.Text }
	if code == SQLITE_TYPE_BLOB { return ColumnType.Blob }

	return ColumnType.Null
}

fn read_col_value(raw Ptr[SqliteStmt]?, idx UInt) SqlValue! {
	code := dbi.col_type(raw, idx)?
	if code == SQLITE_TYPE_INTEGER {
		return ok(SqlValue.Integer(dbi.col_int(raw, idx)?))
	}
	if code == SQLITE_TYPE_FLOAT {
		return ok(SqlValue.Real(dbi.col_float(raw, idx)?))
	}
	if code == SQLITE_TYPE_TEXT { return ok(SqlValue.Text(dbi.col_text(raw, idx)?)) }
	if code == SQLITE_TYPE_BLOB { return ok(SqlValue.Blob(dbi.col_blob(raw, idx)?)) }

	return ok(SqlValue.Null)
}

fn read_row_with_columns(raw Ptr[SqliteStmt]?, cols &List[String]) Row! {
	var vals = List[SqlValue](reserve: cols.length())
	for i in 0..cols.length() { vals.append(read_col_value(raw, i)?) }
	return ok(Row(columns: cols.clone(), values: vals))
}
