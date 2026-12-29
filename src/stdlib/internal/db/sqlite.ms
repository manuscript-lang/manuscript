// ms: allow_effect ffi

// Internal helpers for `@std/db/sqlite.ms`: transaction/savepoint rollback guards,
// code mappings, and shared parameter/error utilities.

import (
	Ptr from "@std/c.ms",
	Duration from "@std/time.ms",

	count_of from "@std/internal/abi/c.ms",
	* as sq from "@std/internal/abi/sqlite.ms",
	SQLITE_CKPT_FULL, SQLITE_CKPT_PASSIVE, SQLITE_CKPT_RESTART, SQLITE_CKPT_TRUNCATE,
	SQLITE_LIMIT_ATTACHED, SQLITE_LIMIT_COLUMN, SQLITE_LIMIT_COMPOUND_SELECT,
	SQLITE_LIMIT_CTES, SQLITE_LIMIT_EXPR_DEPTH, SQLITE_LIMIT_FUNCTION_ARG,
	SQLITE_LIMIT_LENGTH, SQLITE_LIMIT_LIKE_PATTERN_LENGTH, SQLITE_LIMIT_SQL_LENGTH,
	SQLITE_LIMIT_TRIGGER_DEPTH, SQLITE_LIMIT_VARIABLE_NUMBER, SQLITE_LIMIT_VDBE_OP,
	SQLITE_LIMIT_WORKER_THREADS, SqliteDb, SqliteStmt from "@std/internal/abi/types.ms",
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

export fn index_arg(index UInt) Int => index.to_int() or -1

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

export fn read_columns(raw Ptr[SqliteStmt]?) List[String]! {
	count := count_of(sq.ms_sqlite_col_count(raw))
	var cols = List[String](reserve: count)
	for i in 0..count {
		cols.append(sq.msstd_sqlite_col_name(raw, index_arg(i))?)
	}
	return ok(cols)
}

export fn missing_col(name &String) Error {
	return Error(f"sqlite: missing column '{name}'", kind: "EBADMSG")
}

export fn missing_index(index UInt) Error {
	return Error(f"sqlite: column index {index} out of range", kind: "ERANGE")
}

export fn bad_index(index UInt, expected &String) Error {
	return Error(f"sqlite: column {index} is not {expected}", kind: "EBADMSG")
}

export fn unknown_param(name &String) Error {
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

export fn check_limit_value(value Int) Int! {
	if value < 0 {
		return error(
			Error(
				"sqlite set_limit: value must be non-negative", kind: "EINVAL"
			)
		)
	}
	return ok(value)
}

export fn limit_code_at(idx UInt) Int {
	if idx < LIMIT_CODES.length() { return LIMIT_CODES[idx] }
	return -1
}
