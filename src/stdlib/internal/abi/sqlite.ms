// ms: allow_effect ffi

// Every native of the SQLite domain that Manuscript code calls: the one place these C
// functions are declared.

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",

	MsSqliteCheckpoint, SqliteDb, SqlitePool,
	SqliteStmt from "@std/internal/abi/types.ms",
)

export extern fn ms_sqlite_version() String

export extern fn msstd_sqlite_open(
	path String, mode Int, uri, wal, foreign_keys Bool, busy_timeout_ms Int
) Ptr[SqliteDb]!

export extern fn msstd_sqlite_close(db Ptr[SqliteDb]?) Void!

export extern fn ms_sqlite_db_free(db Ptr[SqliteDb]?) Void

export extern fn msstd_sqlite_exec_script(db Ptr[SqliteDb]?, sql String) Void!

export extern fn ms_sqlite_changes(db Ptr[SqliteDb]?) Int

export extern fn ms_sqlite_total_changes(db Ptr[SqliteDb]?) Int

export extern fn ms_sqlite_last_insert_rowid(db Ptr[SqliteDb]?) Int

export extern fn ms_sqlite_in_transaction(db Ptr[SqliteDb]?) Bool

export extern fn ms_sqlite_is_readonly(db Ptr[SqliteDb]?, schema String) Bool

export extern fn msstd_sqlite_busy_timeout(db Ptr[SqliteDb]?, ms Int) Void!

export extern fn ms_sqlite_interrupt(db Ptr[SqliteDb]?) Void

export extern fn msstd_sqlite_checkpoint(
	db Ptr[SqliteDb]?, schema String, mode Int
) MsSqliteCheckpoint!

export extern fn msstd_sqlite_backup(
	db Ptr[SqliteDb]?, dest_path, src_schema, dst_schema String, pages_per_step,
	sleep_ms Int
) Void!

export extern fn msstd_sqlite_limit(db Ptr[SqliteDb]?, id, value Int) Int!

export extern fn msstd_sqlite_snapshot(db Ptr[SqliteDb]?, schema String) Bytes!

export extern fn msstd_sqlite_open_snapshot(
	data Bytes, mode Int, foreign_keys Bool, busy_timeout_ms Int
) Ptr[SqliteDb]!

export extern fn msstd_sqlite_prepare(db Ptr[SqliteDb]?, sql String) Ptr[SqliteStmt]!

export extern fn msstd_sqlite_prepare_cached(
	db Ptr[SqliteDb]?, sql String
) Ptr[SqliteStmt]!

export extern fn msstd_sqlite_stmt_close(stmt Ptr[SqliteStmt]?) Void!

export extern fn ms_sqlite_stmt_free(stmt Ptr[SqliteStmt]?) Void

export extern fn msstd_sqlite_stmt_step(stmt Ptr[SqliteStmt]?) Bool!

export extern fn msstd_sqlite_stmt_exec(stmt Ptr[SqliteStmt]?) Void!

export extern fn msstd_sqlite_stmt_reset(stmt Ptr[SqliteStmt]?) Void!

export extern fn msstd_sqlite_stmt_clear_bindings(stmt Ptr[SqliteStmt]?) Void!

export extern fn msstd_sqlite_bind_null(stmt Ptr[SqliteStmt]?, index Int) Void!

export extern fn msstd_sqlite_bind_int(stmt Ptr[SqliteStmt]?, index, value Int) Void!

export extern fn msstd_sqlite_bind_float(
	stmt Ptr[SqliteStmt]?, index Int, value Float
) Void!

export extern fn msstd_sqlite_bind_text(
	stmt Ptr[SqliteStmt]?, index Int, value String
) Void!

export extern fn msstd_sqlite_bind_blob(
	stmt Ptr[SqliteStmt]?, index Int, value Bytes
) Void!

export extern fn ms_sqlite_bind_count(stmt Ptr[SqliteStmt]?) Int

export extern fn ms_sqlite_bind_index(stmt Ptr[SqliteStmt]?, name String) Int

export extern fn ms_sqlite_bind_name(stmt Ptr[SqliteStmt]?, index Int) String?

export extern fn ms_sqlite_col_count(stmt Ptr[SqliteStmt]?) Int

export extern fn msstd_sqlite_col_name(stmt Ptr[SqliteStmt]?, index Int) String!

export extern fn msstd_sqlite_col_type(stmt Ptr[SqliteStmt]?, index Int) Int!

export extern fn msstd_sqlite_col_int(stmt Ptr[SqliteStmt]?, index Int) Int!

export extern fn msstd_sqlite_col_float(stmt Ptr[SqliteStmt]?, index Int) Float!

export extern fn msstd_sqlite_col_text(stmt Ptr[SqliteStmt]?, index Int) String!

export extern fn msstd_sqlite_col_blob(stmt Ptr[SqliteStmt]?, index Int) Bytes!

export extern fn ms_sqlite_stmt_sql(stmt Ptr[SqliteStmt]?) String

export extern fn ms_sqlite_stmt_expanded_sql(stmt Ptr[SqliteStmt]?) String?

export extern fn ms_sqlite_stmt_readonly(stmt Ptr[SqliteStmt]?) Bool

export extern fn msstd_sqlite_register_value[T]() Void

export extern fn msstd_sqlite_stmt_bind[P](stmt Ptr[SqliteStmt]?, value P) Void!

export extern fn msstd_sqlite_stmt_row[T](stmt Ptr[SqliteStmt]?) T!

export extern fn msstd_sqlite_set_policy(
	db Ptr[SqliteDb]?, read_only Bool, allowed_tables List[String], allow_pragma,
	allow_attach, allow_temp, allow_ddl Bool, allowed_functions List[String]
) Void!

export extern fn msstd_sqlite_clear_policy(db Ptr[SqliteDb]?) Void!

export extern fn msstd_sqlite_pool_open(
	path String, max_readers Int, uri, wal, foreign_keys Bool, busy_timeout_ms Int
) Ptr[SqlitePool]!

export extern fn msstd_sqlite_pool_close(pool Ptr[SqlitePool]?) Void!

export extern fn ms_sqlite_pool_free(pool Ptr[SqlitePool]?) Void

export extern fn msstd_sqlite_pool_acquire_reader(pool Ptr[SqlitePool]?) Ptr[SqliteDb]!

export extern fn ms_sqlite_pool_release_reader(
	pool Ptr[SqlitePool]?, db Ptr[SqliteDb]?
) Void

export extern fn msstd_sqlite_pool_acquire_writer(pool Ptr[SqlitePool]?) Ptr[SqliteDb]!

export extern fn ms_sqlite_pool_release_writer(
	pool Ptr[SqlitePool]?, db Ptr[SqliteDb]?
) Void

export extern fn msstd_sqlite_pool_set_read_policy(
	pool Ptr[SqlitePool]?, read_only Bool, allowed_tables List[String], allow_pragma,
	allow_attach, allow_temp, allow_ddl Bool, allowed_functions List[String]
) Void!

export extern fn msstd_sqlite_pool_clear_read_policy(pool Ptr[SqlitePool]?) Void!
