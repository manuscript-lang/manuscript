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
	SqliteDb, SqliteStmt from "@std/internal/abi/types.ms",
	bad_index, begin_savepoint, begin_tx, check_limit_value, ckpt_code, duration_ms,
	index_arg, limit_code_at, missing_col, missing_index, read_columns, run_migrations,
	unknown_param from "@std/internal/db/sqlite.ms",
)

/*
Embedded SQLite 3 database support backed by the vendored SQLite amalgamation.

`open` configures turnkey defaults for application databases: WAL journaling with
`synchronous = NORMAL` on writable file databases, foreign-key enforcement on, and a
5-second busy timeout. Override any setting through `OpenOptions`, or use `open_memory`
for an in-memory database that requires no filesystem effects.

Use `execute`, `query`, `query_as[T]`, `query_one`, `query_one_as[T]`, `transaction`,
and `migrate` for everyday work, and drop down to `prepare` (`Statement`),
`query_stream`, `savepoint`, `checkpoint`, `backup_to`, and `set_limit` when you need
direct control.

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
fn Row.column_index(name &String) UInt? {
	for i in 0..self.columns.length() {
		if self.columns[i] == name { return i }
	}
	return null
}

// Borrows the value at zero-based column `index`, or `null` when out of range.
fn hold Row.get(index UInt) &SqlValue? {
	if index >= self.values.length() { return null }
	return self.values[index]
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
fn Row.int(name &String) Int! => self.int_at(require_col(self, name)?)

// Reads column `name` as an optional `Int`, returning `null` for `SQL NULL` and
// `EBADMSG` for missing columns or type mismatches.
fn Row.int_or_null(name &String) Int?! {
	idx := require_col(self, name)?
	if self.values[idx].is_null() { return ok(null) }

	return ok(self.int_at(idx)?)
}

// Reads column `name` as a `Float` (accepting integer or real), returning `EBADMSG`
// when missing, null, or another type.
fn Row.float(name &String) Float! => self.float_at(require_col(self, name)?)

// Reads column `name` as an optional `Float`, returning `null` for `SQL NULL`.
fn Row.float_or_null(name &String) Float?! {
	idx := require_col(self, name)?
	if self.values[idx].is_null() { return ok(null) }

	return ok(self.float_at(idx)?)
}

// Reads column `name` as a `Bool` (integer `0` or nonzero), returning `EBADMSG` when
// missing, null, or another type.
fn Row.bool(name &String) Bool! => self.bool_at(require_col(self, name)?)

// Reads column `name` as a `String`, returning `EBADMSG` when missing, null, or another
// type.
fn Row.text(name &String) String! => self.text_at(require_col(self, name)?)

// Reads column `name` as an optional `String`, returning `null` for `SQL NULL`.
fn Row.text_or_null(name &String) String?! {
	idx := require_col(self, name)?
	if self.values[idx].is_null() { return ok(null) }

	return ok(self.text_at(idx)?)
}

// Reads column `name` as `Bytes`, returning `EBADMSG` when missing, null, or another
// type.
fn Row.blob(name &String) Bytes! => self.blob_at(require_col(self, name)?)

// Reads column `name` as optional `Bytes`, returning `null` for `SQL NULL`.
fn Row.blob_or_null(name &String) Bytes?! {
	idx := require_col(self, name)?
	if self.values[idx].is_null() { return ok(null) }

	return ok(self.blob_at(idx)?)
}

// Reads column at zero-based `index` as an `Int`.
fn Row.int_at(index UInt) Int! {
	v := self.get(index)
	if v == null { return error(missing_index(index)) }

	n := v.as_int()
	if n == null { return error(bad_index(index, "integer")) }

	return ok(n)
}

// Reads column at zero-based `index` as a `Float`.
fn Row.float_at(index UInt) Float! {
	v := self.get(index)
	if v == null { return error(missing_index(index)) }

	n := v.as_float()
	if n == null { return error(bad_index(index, "float")) }

	return ok(n)
}

// Reads column at zero-based `index` as a `Bool`.
fn Row.bool_at(index UInt) Bool! {
	v := self.get(index)
	if v == null { return error(missing_index(index)) }

	b := v.as_bool()
	if b == null { return error(bad_index(index, "boolean")) }

	return ok(b)
}

// Reads column at zero-based `index` as a `String`.
fn Row.text_at(index UInt) String! {
	v := self.get(index)
	if v == null { return error(missing_index(index)) }

	s := v.as_text()
	if s == null { return error(bad_index(index, "text")) }

	return ok(s.clone())
}

// Reads column at zero-based `index` as `Bytes`.
fn Row.blob_at(index UInt) Bytes! {
	v := self.get(index)
	if v == null { return error(missing_index(index)) }

	b := v.as_blob()
	if b == null { return error(bad_index(index, "blob")) }

	return ok(b.clone())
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
// `$name`), a scalar binds `?1`, and `null` / `Void` binds nothing.
fn Statement.bind[P Data](params &P) Void! {
	sq.msstd_sqlite_register_value[SqlValue]()
	return sq.msstd_sqlite_stmt_bind[P](self.raw, params)
}

// Binds `SQL NULL` to one-based parameter `index`.
fn Statement.bind_null(index UInt) Void! => sq.msstd_sqlite_bind_null(
	self.raw, index_arg(index)
)

// Binds an integer to one-based parameter `index`.
fn Statement.bind_int(index UInt, value Int) Void! => sq.msstd_sqlite_bind_int(
	self.raw, index_arg(index), value
)

// Binds a floating-point number to one-based parameter `index`.
fn Statement.bind_float(index UInt, value Float) Void! => sq.msstd_sqlite_bind_float(
	self.raw, index_arg(index), value
)

// Binds UTF-8 text to one-based parameter `index`.
fn Statement.bind_text(index UInt, value &String) Void! => sq.msstd_sqlite_bind_text(
	self.raw, index_arg(index), value
)

// Binds binary bytes to one-based parameter `index`.
fn Statement.bind_blob(index UInt, value &Bytes) Void! => sq.msstd_sqlite_bind_blob(
	self.raw, index_arg(index), value
)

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
fn Statement.bind_named_null(name &String) Void! => self.bind_null(
	require_param(self, name)?
)

// Binds an integer to named parameter `name`.
fn Statement.bind_named_int(name &String, value Int) Void! => self.bind_int(
	require_param(self, name)?, value
)

// Binds a floating-point number to named parameter `name`.
fn Statement.bind_named_float(name &String, value Float) Void! => self.bind_float(
	require_param(self, name)?, value
)

// Binds UTF-8 text to named parameter `name`.
fn Statement.bind_named_text(name, value &String) Void! => self.bind_text(
	require_param(self, name)?, value
)

// Binds binary bytes to named parameter `name`.
fn Statement.bind_named_blob(name &String, value &Bytes) Void! => self.bind_blob(
	require_param(self, name)?, value
)

// Binds a dynamic `SqlValue` to named parameter `name`.
fn Statement.bind_named_value(name &String, value &SqlValue) Void! => self.bind_value(
	require_param(self, name)?, value
)

// Returns the number of bind parameters in this statement.
fn Statement.parameter_count() UInt => count_of(sq.ms_sqlite_bind_count(self.raw))

// Returns the one-based index of named parameter `name` (accepting `name`, `:name`,
// `@name`, or `$name`), or `null` if absent.
fn Statement.parameter_index(name &String) UInt? {
	idx := sq.ms_sqlite_bind_index(self.raw, name)
	if idx <= 0 { return null }

	return count_of(idx)
}

// Returns the name of one-based parameter `index`, or `null` for an unnamed parameter
// or out-of-range index.
fn Statement.parameter_name(index UInt) String? => sq.ms_sqlite_bind_name(
	self.raw, index_arg(index)
)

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
	cols := read_columns(self.raw)?
	var rows List[Row] = []
	while self.step()? { rows.append(read_row_with_columns(self.raw, cols)?) }
	self.reset()?
	return ok(rows)
}

// Steps through all remaining rows, decodes each into `T` (a `Data` record matched by
// column name, or a scalar/optional from column 0), and resets the statement.
fn Statement.query_as[T Data]() List[T]! {
	sq.msstd_sqlite_register_value[SqlValue]()

	var rows List[T] = []
	while self.step()? { rows.append(sq.msstd_sqlite_stmt_row[T](self.raw)?) }
	self.reset()?
	return ok(rows)
}

// Steps once and returns the first row as a dynamic `Row`, or `null` when the query
// produced no rows, then resets the statement.
fn Statement.query_one() Row?! {
	if not self.step()? {
		self.reset()?
		return ok(null)
	}

	cols := read_columns(self.raw)?
	row := read_row_with_columns(self.raw, cols)?
	self.reset()?
	return ok(row)
}

// Steps once and decodes the first row into `T`, or returns `null` when the query
// produced no rows, then resets the statement.
fn Statement.query_one_as[T Data]() T?! {
	sq.msstd_sqlite_register_value[SqlValue]()

	if not self.step()? {
		self.reset()?
		return ok(null)
	}

	item := sq.msstd_sqlite_stmt_row[T](self.raw)?
	self.reset()?
	return ok(item)
}

// Reads the active row (after `step()` returned `true`) as a dynamic `Row`.
fn Statement.row() Row! => read_row_with_columns(self.raw, read_columns(self.raw)?)

// Decodes the active row (after `step()` returned `true`) into `T`.
fn Statement.row_as[T Data]() T! {
	sq.msstd_sqlite_register_value[SqlValue]()
	return sq.msstd_sqlite_stmt_row[T](self.raw)
}

// Returns the number of result columns produced by this statement.
fn Statement.column_count() UInt => count_of(sq.ms_sqlite_col_count(self.raw))

// Returns the name of zero-based column `index`.
fn Statement.column_name(index UInt) String! => sq.msstd_sqlite_col_name(
	self.raw, index_arg(index)
)

// Returns the SQLite storage class of zero-based column `index` in the active row.
fn Statement.column_type(index UInt) ColumnType! => ok(
	column_type_of(sq.msstd_sqlite_col_type(self.raw, index_arg(index))?)
)

// Reports whether zero-based column `index` in the active row is `SQL NULL`.
fn Statement.column_is_null(index UInt) Bool! => ok(
	column_type_of(
		sq.msstd_sqlite_col_type(self.raw, index_arg(index))?
	) == ColumnType.Null
)

// Reads zero-based column `index` in the active row as an `Int`.
fn Statement.column_int(index UInt) Int! => sq.msstd_sqlite_col_int(
	self.raw, index_arg(index)
)

// Reads zero-based column `index` in the active row as a `Float`.
fn Statement.column_float(index UInt) Float! => sq.msstd_sqlite_col_float(
	self.raw, index_arg(index)
)

// Reads zero-based column `index` in the active row as UTF-8 text.
fn Statement.column_text(index UInt) String! => sq.msstd_sqlite_col_text(
	self.raw, index_arg(index)
)

// Reads zero-based column `index` in the active row as binary bytes.
fn Statement.column_blob(index UInt) Bytes! => sq.msstd_sqlite_col_blob(
	self.raw, index_arg(index)
)

// Reads zero-based column `index` in the active row as a dynamic `SqlValue`.
fn Statement.column_value(index UInt) SqlValue! => read_col_value(
	self.raw, index_arg(index)
)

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
}

// Closes the database connection, finalizing any remaining open statements. Safe to
// call more than once; later operations return `EBADF`.
fn move Database.close() Void! {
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
	cols := read_columns(stmt.raw)?
	return ok(ReadStream[Row](RowSource(stmt: stmt, columns: cols)))
}

// Executes a query and streams rows lazily decoded into `T` as a `ReadStream[T]`.
fn Database.query_stream_as[T Data, P Data = Void](
	sql &String, params &P?
) ReadStream[T]! {
	sq.msstd_sqlite_register_value[SqlValue]()
	return ok(ReadStream[T](TypedRowSource[T](stmt: prepare_bound(self, sql, params)?)))
}

// Runs `body` inside a SQL transaction (`BEGIN` / `COMMIT`). Any error, fault, or
// cancellation rolls the transaction back automatically before returning.
fn Database.transaction[T = Void](
	body fn(&Database) T!,
	mode TransactionMode = TransactionMode.Deferred
) T! {
	mode_idx := match mode {
		TransactionMode.Deferred => 0
		TransactionMode.Immediate => 1
		TransactionMode.Exclusive => 2
	}

	var guard = begin_tx(self.raw, mode_idx)?
	result := body(self)?
	sq.msstd_sqlite_exec_script(self.raw, "COMMIT")?
	guard.active = false
	return ok(result)
}

// Runs `body` inside a named SQLite `SAVEPOINT` so nested transactions can roll back
// independently. Releases the savepoint on `ok`, or rolls back to it and releases it
// on error, fault, or cancellation.
fn Database.savepoint[T = Void](name &String, body fn(&Database) T!) T! {
	var guard = begin_savepoint(self.raw, name)?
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
fn Database.migrate(migrations &List[String]) UInt! => run_migrations(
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
fn Database.set_busy_timeout(timeout &Duration) Void! => sq.msstd_sqlite_busy_timeout(
	self.raw, duration_ms(timeout)?
)

// Interrupts a long-running query on this connection.
fn Database.interrupt() Void => sq.ms_sqlite_interrupt(self.raw)

// Runs a WAL checkpoint on `schema` (defaults to `"main"`) using `mode` and returns
// the frame counts and busy status.
fn Database.checkpoint(
	mode CheckpointMode = CheckpointMode.Passive, schema &String = "main"
) CheckpointResult! {
	code := ckpt_code(
		match mode {
			CheckpointMode.Passive => 0
			CheckpointMode.Full => 1
			CheckpointMode.Restart => 2
			CheckpointMode.Truncate => 3
		}
	)
	raw := sq.msstd_sqlite_checkpoint(self.raw, schema, code)?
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
	options.pages_per_step, duration_ms(options.sleep)?
)

// Returns the current value of per-connection runtime `limit`.
fn Database.limit(limit Limit) Int! => sq.msstd_sqlite_limit(
	self.raw, limit_code_at(limit_index(limit)), -1
)

// Sets per-connection runtime `limit` to `value` and returns its previous value.
fn Database.set_limit(limit Limit, value Int) Int! => sq.msstd_sqlite_limit(
	self.raw, limit_code_at(limit_index(limit)), check_limit_value(value)?
)

// Serializes `schema` (defaults to `"main"`) into a self-contained SQLite database
// image in memory. Pass the bytes to `open_snapshot` to fork or replay the state.
fn Database.snapshot(schema &String = "main") Bytes! => sq.msstd_sqlite_snapshot(
	self.raw, schema
)

// Opens a SQLite database at `path` (or `":memory:"`), applying `options`. Defaults
// enable WAL mode with `synchronous = NORMAL` on writable file databases, foreign keys,
// and a 5-second busy timeout.
// ms: effect std.fs.read
// ms: effect std.fs.write
export fn open(path &PathLike, options &OpenOptions = OpenOptions()) Database! {
	mode := open_mode_code(options.mode)
	raw := sq.msstd_sqlite_open(
		path.path_text(), mode, options.uri, options.wal, options.foreign_keys,
		duration_ms(options.busy_timeout)?
	)?
	return ok(Database(raw: raw))
}

// Opens a fresh in-memory SQLite database with no filesystem effects. Foreign keys and
// busy timeout follow `options`; WAL mode is skipped because in-memory databases have
// no journal file.
export fn open_memory(options &OpenOptions = OpenOptions()) Database! {
	raw := sq.msstd_sqlite_open(
		":memory:", SQLITE_OPEN_READWRITE_CREATE, false, false, options.foreign_keys,
		duration_ms(options.busy_timeout)?
	)?
	return ok(Database(raw: raw))
}

// Opens an in-memory SQLite database hydrated from serialized database `data` (for
// example from `Database.snapshot`) with no filesystem effects. Respects `options.mode`
// (`ReadOnly` opens an immutable snapshot), `options.foreign_keys`, and
// `options.busy_timeout`.
export fn open_snapshot(data &Bytes, options &OpenOptions = OpenOptions()) Database! {
	raw := sq.msstd_sqlite_open_snapshot(
		data, open_mode_code(options.mode), options.foreign_keys,
		duration_ms(options.busy_timeout)?
	)?
	return ok(Database(raw: raw))
}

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

type TypedRowSource[T Data] {
	stmt Statement
	done Bool = false
}

fn var TypedRowSource[T].next() T?! {
	if self.done { return ok(null) }

	if not self.stmt.step()? {
		self.done = true
		return ok(null)
	}

	return ok(sq.msstd_sqlite_stmt_row[T](self.stmt.raw)?)
}

fn move TypedRowSource[T].close() Void! => self.stmt.close()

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

fn limit_index(limit Limit) UInt {
	return match limit {
		Limit.Length => 0
		Limit.SqlLength => 1
		Limit.Column => 2
		Limit.ExprDepth => 3
		Limit.CompoundSelect => 4
		Limit.VdbeOp => 5
		Limit.FunctionArg => 6
		_ => limit_index_hi(limit)
	}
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

fn read_col_value(raw Ptr[SqliteStmt]?, idx Int) SqlValue! {
	code := sq.msstd_sqlite_col_type(raw, idx)?
	if code == SQLITE_TYPE_INTEGER {
		return ok(SqlValue.Integer(sq.msstd_sqlite_col_int(raw, idx)?))
	}
	if code == SQLITE_TYPE_FLOAT {
		return ok(SqlValue.Real(sq.msstd_sqlite_col_float(raw, idx)?))
	}
	if code == SQLITE_TYPE_TEXT {
		return ok(SqlValue.Text(sq.msstd_sqlite_col_text(raw, idx)?))
	}
	if code == SQLITE_TYPE_BLOB {
		return ok(SqlValue.Blob(sq.msstd_sqlite_col_blob(raw, idx)?))
	}

	return ok(SqlValue.Null)
}

fn read_row_with_columns(raw Ptr[SqliteStmt]?, cols &List[String]) Row! {
	var vals = List[SqlValue](reserve: cols.length())
	for i in 0..cols.length() {
		vals.append(read_col_value(raw, index_arg(i))?)
	}
	return ok(Row(columns: cols.clone(), values: vals))
}

fn require_col(row &Row, name &String) UInt! {
	idx := row.column_index(name)
	if idx == null { return error(missing_col(name)) }

	return ok(idx)
}

fn require_param(stmt &Statement, name &String) UInt! {
	idx := stmt.parameter_index(name)
	if idx == null { return error(unknown_param(name)) }

	return ok(idx)
}
