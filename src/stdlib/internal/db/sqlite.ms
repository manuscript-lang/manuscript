// ms: allow_effect ffi

// Internal helpers for `@std/db/sqlite.ms`: transaction/savepoint rollback guards,
// code mappings, and shared parameter/error utilities.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	Data from "@std/core.ms",
	Duration from "@std/time.ms",

	count_of from "@std/internal/abi/c.ms",
	* as sq from "@std/internal/abi/sqlite.ms",
	SQLITE_CKPT_FULL, SQLITE_CKPT_PASSIVE, SQLITE_CKPT_RESTART, SQLITE_CKPT_TRUNCATE,
	SQLITE_LIMIT_ATTACHED, SQLITE_LIMIT_COLUMN, SQLITE_LIMIT_COMPOUND_SELECT,
	SQLITE_LIMIT_CTES, SQLITE_LIMIT_EXPR_DEPTH, SQLITE_LIMIT_FUNCTION_ARG,
	SQLITE_LIMIT_LENGTH, SQLITE_LIMIT_LIKE_PATTERN_LENGTH, SQLITE_LIMIT_SQL_LENGTH,
	SQLITE_LIMIT_TRIGGER_DEPTH, SQLITE_LIMIT_VARIABLE_NUMBER, SQLITE_LIMIT_VDBE_OP,
	SQLITE_LIMIT_WORKER_THREADS, SQLITE_OPEN_READWRITE_CREATE, SqliteDb, SqlitePool,
	SqliteStmt from "@std/internal/abi/types.ms",
	json_read_register from "@std/internal/json/stream.ms",
	json_write_register from "@std/internal/json/write.ms",
)

type TxGuard {
	raw Ptr[SqliteDb]?
	active Bool = true
}

fn move TxGuard.close() Void! {
	if self.active {
		void sq.msstd_sqlite_exec_script(self.raw, "ROLLBACK")
	}
}

type SavepointGuard {
	quoted String
	raw Ptr[SqliteDb]?
	active Bool = true
}

fn move SavepointGuard.close() Void! {
	if self.active {
		void sq.msstd_sqlite_exec_script(
			self.raw,
			f"ROLLBACK TO SAVEPOINT {self.quoted}; RELEASE SAVEPOINT {self.quoted}"
		)
	}
}

fn index_arg(index UInt) Int => index.to_int() or -1

export fn duration_ms(d &Duration) Int! {
	if d.nanos < 0 {
		return error(Error("sqlite: duration must not be negative", kind: "EINVAL"))
	}
	if d.nanos == 0 { return ok(0) }

	ms := d.nanos / 1000000
	if ms == 0 { return ok(1) }

	return ok(ms)
}

fn quote_identifier(name &String) String {
	escaped := name.replace("\"", "\"\"")
	return f"\"{escaped}\""
}

export fn register_json_hooks() Void {
	json_write_register()
	json_read_register()
}

export fn bind_null(raw Ptr[SqliteStmt]?, idx UInt) Void! => sq.msstd_sqlite_bind_null(
	raw, index_arg(idx)
)

export fn bind_int(
	raw Ptr[SqliteStmt]?, idx UInt, v Int
) Void! => sq.msstd_sqlite_bind_int(raw, index_arg(idx), v)

export fn bind_float(
	raw Ptr[SqliteStmt]?, idx UInt, v Float
) Void! => sq.msstd_sqlite_bind_float(raw, index_arg(idx), v)

export fn bind_text(
	raw Ptr[SqliteStmt]?, idx UInt, v &String
) Void! => sq.msstd_sqlite_bind_text(raw, index_arg(idx), v)

export fn bind_blob(
	raw Ptr[SqliteStmt]?, idx UInt, v &Bytes
) Void! => sq.msstd_sqlite_bind_blob(raw, index_arg(idx), v)

export fn param_name(raw Ptr[SqliteStmt]?, idx UInt) String? => sq.ms_sqlite_bind_name(
	raw, index_arg(idx)
)

export fn col_name(raw Ptr[SqliteStmt]?, idx UInt) String! => sq.msstd_sqlite_col_name(
	raw, index_arg(idx)
)

export fn col_type(raw Ptr[SqliteStmt]?, idx UInt) Int! => sq.msstd_sqlite_col_type(
	raw, index_arg(idx)
)

export fn col_int(raw Ptr[SqliteStmt]?, idx UInt) Int! => sq.msstd_sqlite_col_int(
	raw, index_arg(idx)
)

export fn col_float(raw Ptr[SqliteStmt]?, idx UInt) Float! => sq.msstd_sqlite_col_float(
	raw, index_arg(idx)
)

export fn col_text(raw Ptr[SqliteStmt]?, idx UInt) String! => sq.msstd_sqlite_col_text(
	raw, index_arg(idx)
)

export fn col_blob(raw Ptr[SqliteStmt]?, idx UInt) Bytes! => sq.msstd_sqlite_col_blob(
	raw, index_arg(idx)
)

export fn read_columns(raw Ptr[SqliteStmt]?) List[String]! {
	count := count_of(sq.ms_sqlite_col_count(raw))
	var cols = List[String](reserve: count)
	for i in 0..count {
		cols.append(sq.msstd_sqlite_col_name(raw, index_arg(i))?)
	}
	return ok(cols)
}

export fn query_all_typed[T Data](raw Ptr[SqliteStmt]?) List[T]! {
	var rows List[T] = []
	while sq.msstd_sqlite_stmt_step(raw)? {
		rows.append(sq.msstd_sqlite_stmt_row[T](raw)?)
	}
	sq.msstd_sqlite_stmt_reset(raw)?
	return ok(rows)
}

export fn query_first_typed[T Data](raw Ptr[SqliteStmt]?) T?! {
	if not sq.msstd_sqlite_stmt_step(raw)? {
		sq.msstd_sqlite_stmt_reset(raw)?
		return ok(null)
	}

	item := sq.msstd_sqlite_stmt_row[T](raw)?
	sq.msstd_sqlite_stmt_reset(raw)?
	return ok(item)
}

fn missing_col(name &String) Error {
	return Error(f"sqlite: missing column '{name}'", kind: "EBADMSG")
}

export fn missing_index(index UInt) Error {
	return Error(f"sqlite: column index {index} out of range", kind: "ERANGE")
}

export fn bad_index(index UInt, expected &String) Error {
	return Error(f"sqlite: column {index} is not {expected}", kind: "EBADMSG")
}

fn unknown_param(name &String) Error {
	return Error(f"sqlite: unknown named parameter '{name}'", kind: "EINVAL")
}

export fn ckpt_code(idx Int) Int {
	if idx == 1 { return SQLITE_CKPT_FULL }
	if idx == 2 { return SQLITE_CKPT_RESTART }
	if idx == 3 { return SQLITE_CKPT_TRUNCATE }

	return SQLITE_CKPT_PASSIVE
}

LIMIT_CODES List[Int] := [
	SQLITE_LIMIT_LENGTH, SQLITE_LIMIT_SQL_LENGTH, SQLITE_LIMIT_COLUMN,
	SQLITE_LIMIT_EXPR_DEPTH, SQLITE_LIMIT_COMPOUND_SELECT, SQLITE_LIMIT_VDBE_OP,
	SQLITE_LIMIT_FUNCTION_ARG, SQLITE_LIMIT_ATTACHED, SQLITE_LIMIT_LIKE_PATTERN_LENGTH,
	SQLITE_LIMIT_VARIABLE_NUMBER, SQLITE_LIMIT_TRIGGER_DEPTH,
	SQLITE_LIMIT_WORKER_THREADS, SQLITE_LIMIT_CTES
]

export fn begin_tx(raw Ptr[SqliteDb]?, mode_idx Int) TxGuard! {
	sql := if mode_idx == 1 {
		"BEGIN IMMEDIATE"
	} else if mode_idx == 2 {
		"BEGIN EXCLUSIVE"
	} else {
		"BEGIN DEFERRED"
	}
	sq.msstd_sqlite_exec_script(raw, sql)?
	return ok(TxGuard(raw: raw))
}

export fn begin_savepoint(raw Ptr[SqliteDb]?, name &String) SavepointGuard! {
	if name.is_empty() {
		return error(Error("sqlite savepoint: name must not be empty", kind: "EINVAL"))
	}

	quoted := quote_identifier(name)
	sq.msstd_sqlite_exec_script(raw, f"SAVEPOINT {quoted}")?
	return ok(SavepointGuard(quoted: quoted, raw: raw))
}

export fn run_migrations(
	raw Ptr[SqliteDb]?, current Int, migrations &List[String]
) UInt! {
	if current < 0 {
		return error(Error("sqlite migrate: negative user_version", kind: "EINVAL"))
	}

	var applied UInt = 0
	start := current.to_uint64() or 0
	if start >= migrations.length() { return ok(0) }

	for i in start..migrations.length() {
		next_ver := (i + 1).to_int() or 0
		var guard = begin_tx(raw, 1)?
		sq.msstd_sqlite_exec_script(raw, migrations[i])?
		sq.msstd_sqlite_exec_script(raw, f"PRAGMA user_version = {next_ver}")?
		sq.msstd_sqlite_exec_script(raw, "COMMIT")?
		guard.active = false
		applied += 1
	}

	return ok(applied)
}

fn check_limit_value(value Int) Int! {
	if value < 0 {
		return error(
			Error(
				"sqlite set_limit: value must be non-negative", kind: "EINVAL"
			)
		)
	}
	return ok(value)
}

fn limit_code_at(idx UInt) Int {
	if idx < LIMIT_CODES.length() { return LIMIT_CODES[idx] }
	return -1
}

export fn get_limit(raw Ptr[SqliteDb]?, idx UInt) Int! => sq.msstd_sqlite_limit(
	raw, limit_code_at(idx), -1
)

export fn set_limit(
	raw Ptr[SqliteDb]?, idx UInt, value Int
) Int! => sq.msstd_sqlite_limit(raw, limit_code_at(idx), check_limit_value(value)?)

export fn find_column(cols &List[String], name &String) UInt? {
	for i in 0..cols.length() {
		if cols[i] == name { return i }
	}
	return null
}

export fn require_col(cols &List[String], name &String) UInt! {
	idx := find_column(cols, name)
	if idx == null { return error(missing_col(name)) }

	return ok(idx)
}

export fn param_index(raw Ptr[SqliteStmt]?, name &String) UInt? {
	idx := sq.ms_sqlite_bind_index(raw, name)
	if idx <= 0 { return null }

	return count_of(idx)
}

export fn require_param(raw Ptr[SqliteStmt]?, name &String) UInt! {
	idx := param_index(raw, name)
	if idx == null { return error(unknown_param(name)) }

	return ok(idx)
}

export fn set_timeout(
	raw Ptr[SqliteDb]?, timeout &Duration
) Void! => sq.msstd_sqlite_busy_timeout(raw, duration_ms(timeout)?)

export fn expect_at[T](v T?, index UInt, expected &String) T! {
	if v == null { return error(bad_index(index, expected)) }
	return ok(v)
}

export fn pack_open_flags(mode Int, uri, wal, fk Bool) Int {
	var flags = mode
	if uri { flags += 8 }
	if wal { flags += 16 }
	if fk { flags += 32 }
	return flags
}

export fn open_db(path &String, flags Int, timeout &Duration) Ptr[SqliteDb]! {
	mode := flags % 8
	uri := (flags / 8) % 2 != 0
	wal := (flags / 16) % 2 != 0
	fk := (flags / 32) % 2 != 0
	return sq.msstd_sqlite_open(path, mode, uri, wal, fk, duration_ms(timeout)?)
}

export fn open_mem(fk Bool, timeout &Duration) Ptr[SqliteDb]! => sq.msstd_sqlite_open(
	":memory:", SQLITE_OPEN_READWRITE_CREATE, false, false, fk, duration_ms(timeout)?
)

export fn open_snap(
	data &Bytes, mode Int, fk Bool, timeout &Duration
) Ptr[SqliteDb]! => sq.msstd_sqlite_open_snapshot(data, mode, fk, duration_ms(timeout)?)

export fn open_db_pool(
	path &String, max_readers UInt, flags Int, timeout &Duration
) Ptr[SqlitePool]! {
	uri := (flags / 8) % 2 != 0
	wal := (flags / 16) % 2 != 0
	fk := (flags / 32) % 2 != 0
	return sq.msstd_sqlite_pool_open(
		path, index_arg(max_readers), uri, wal, fk, duration_ms(timeout)?
	)
}

export fn encode_vec_bytes(values &List[Float]) Bytes {
	var b = BytesBuilder()
	b.reserve(values.length() * 4)
	for v in values { b.append_float32_le(v.to_float32() or 0.0) }
	return b.build()
}

export fn decode_vec_bytes(blob &Bytes) List[Float]! {
	if blob.length() % 4 != 0 {
		return error(Error(
			"sqlite decode_vector: byte length must be a multiple of 4", kind: "EBADMSG"
		))
	}

	dims := blob.length() / 4
	var out = List[Float](reserve: dims)
	for i in 0..dims { out.append((blob.float32_le(i * 4)?).to_float()) }
	return ok(out)
}

type PoolLease {
	is_writer Bool
	pool Ptr[SqlitePool]?
	db Ptr[SqliteDb]?
}

fn move PoolLease.drop() Void {
	if self.is_writer {
		sq.ms_sqlite_pool_release_writer(self.pool, self.db)
	} else {
		sq.ms_sqlite_pool_release_reader(self.pool, self.db)
	}
}

export fn acquire_reader(pool Ptr[SqlitePool]?) PoolLease! {
	db := sq.msstd_sqlite_pool_acquire_reader(pool)?
	return ok(PoolLease(is_writer: false, pool: pool, db: db))
}

export fn acquire_writer(pool Ptr[SqlitePool]?) PoolLease! {
	db := sq.msstd_sqlite_pool_acquire_writer(pool)?
	return ok(PoolLease(is_writer: true, pool: pool, db: db))
}

type TypedRowSource[T Data] {
	raw Ptr[SqliteStmt]?
	done Bool = false
}

fn var TypedRowSource[T].next() T?! {
	if self.done { return ok(null) }

	if not sq.msstd_sqlite_stmt_step(self.raw)? {
		self.done = true
		return ok(null)
	}

	return ok(sq.msstd_sqlite_stmt_row[T](self.raw)?)
}

fn move TypedRowSource[T].close() Void! {
	res := sq.msstd_sqlite_stmt_close(self.raw)
	sq.ms_sqlite_stmt_free(self.raw)
	return res
}

export fn prepare_typed_stream[T Data, P Data](
	db Ptr[SqliteDb]?, sql &String, params &P?
) TypedRowSource[T]! {
	raw := sq.msstd_sqlite_prepare_cached(db, sql)?
	src := TypedRowSource[T](raw: raw)
	if params != null { sq.msstd_sqlite_stmt_bind[P](src.raw, params)? }
	return ok(src)
}
