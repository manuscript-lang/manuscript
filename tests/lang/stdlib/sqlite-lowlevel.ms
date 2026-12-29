// conform: tags=stdlib-sqlite,testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	PromiseOptions, promise from "@std/concurrency/promise.ms",
	BackupOptions, CheckpointMode, ColumnType, Limit, OpenMode, OpenOptions, open,
	open_memory, open_snapshot from "@std/db/sqlite.ms",
	remove, temporary_directory from "@std/os/fs.ms",
	expect_equal, expect_true from "@std/test/test.ms",
	Duration, milliseconds, monotonic from "@std/time.ms",
)

test "prepared statements, manual bind/step/columns, and statement metadata" {
	db := open_memory()?
	db.execute(
		"CREATE TABLE logs (id INTEGER PRIMARY KEY, label TEXT UNIQUE, val REAL, raw BLOB)"
	)?

	stmt := db.prepare(
		"INSERT INTO logs (label, val, raw) VALUES (:label, :val, :raw)"
	)?
	expect_equal(stmt.parameter_count(), 3)?
	expect_equal(stmt.parameter_index("label"), 1)?
	expect_equal(stmt.parameter_index(":val"), 2)?
	expect_equal(stmt.parameter_name(1), ":label")?
	expect_true(not stmt.is_readonly())?
	expect_true(stmt.sql().contains("INSERT INTO logs"))?
	stmt.bind_named_text("label", "first")?
	stmt.bind_named_float("val", 1.5)?
	stmt.bind_named_blob("raw", Bytes([10, 20]))?

	expanded := stmt.expanded_sql()
	expect_true(expanded != null)?
	if expanded != null { expect_true(expanded.contains("'first'"))? }
	stmt.execute()?
	expect_equal(db.changes(), 1)?
	expect_equal(db.last_insert_rowid(), 1)?
	stmt.clear_bindings()?
	stmt.bind_text(1, "second")?
	stmt.bind_float(2, 2.5)?
	stmt.bind_null(3)?
	stmt.execute()?
	expect_equal(db.changes(), 1)?
	expect_equal(db.total_changes(), 2)?
	expect_equal(db.last_insert_rowid(), 2)?

	// Unique constraint maps to EEXIST.
	stmt.bind_text(1, "first")?
	stmt.bind_float(2, 3.0)?
	stmt.bind_null(3)?

	dup := stmt.execute()
	expect_true(dup.is_error())?
	expect_equal(dup.err().kind, "EEXIST")?

	sel := db.prepare("SELECT id, label, val, raw FROM logs ORDER BY id")?
	expect_true(sel.is_readonly())?
	expect_equal(sel.column_count(), 4)?
	expect_equal(sel.column_name(1)?, "label")?
	expect_true(sel.step()?)?
	expect_true(sel.column_type(0)? == ColumnType.Integer)?
	expect_true(sel.column_type(1)? == ColumnType.Text)?
	expect_true(sel.column_type(2)? == ColumnType.Float)?
	expect_true(sel.column_type(3)? == ColumnType.Blob)?
	expect_equal(sel.column_int(0)?, 1)?
	expect_equal(sel.column_text(1)?, "first")?
	expect_equal(sel.column_float(2)?, 1.5)?
	expect_equal(sel.column_blob(3)?, Bytes([10, 20]))?
	expect_true(sel.step()?)?
	expect_true(sel.column_is_null(3)?)?
	expect_true(sel.column_value(3)?.is_null())?
	expect_true(not sel.step()?)?
	sel.reset()?
	expect_true(sel.step()?)?

	// Reject empty and multi-statement SQL in prepare.
	expect_true(db.prepare("   -- comment only").is_error())?

	multi := db.prepare("SELECT 1; SELECT 2")
	expect_true(multi.is_error())?
	expect_equal(multi.err().kind, "EINVAL")?
}

test "early database close safely invalidates open statements without leaking" {
	db := open_memory()?
	stmt := db.prepare("SELECT 42")?
	db.close()?

	after := stmt.step()
	expect_true(after.is_error())?
	expect_equal(after.err().kind, "EBADF")?
	stmt.close()?
}

test "file-backed WAL defaults, readonly mode, checkpoint, backup, limits, and concurrent tasks" {
	dir := temporary_directory("ms-sqlite-")?
	db_path := f"{dir}/app.db"
	backup_path := f"{dir}/backup.db"
	plain_path := f"{dir}/plain.db"
	missing_path := f"{dir}/does-not-exist.db"

	// Missing file fails with ReadWrite (no create).
	no_file := open(missing_path, OpenOptions(mode: OpenMode.ReadWrite))
	expect_true(no_file.is_error())?
	expect_equal(no_file.err().kind, "ENOENT")?

	// Default open enables WAL + synchronous=NORMAL + foreign_keys=ON.
	db := open(db_path)?
	expect_equal(db.query_one_as[String]("PRAGMA journal_mode")?, "wal")?
	expect_equal(db.query_one_as[Int]("PRAGMA synchronous")?, 1)?
	expect_equal(db.query_one_as[Int]("PRAGMA foreign_keys")?, 1)?
	expect_true(not db.is_readonly())?
	db.execute("CREATE TABLE notes (id INTEGER PRIMARY KEY, body TEXT NOT NULL)")?
	db.execute("INSERT INTO notes (body) VALUES (?)", ["hello wal"])?

	// Limit inspection and lowering.
	prev_ctes := db.set_limit(Limit.Ctes, 10)?
	expect_true(prev_ctes >= 10)?
	expect_equal(db.limit(Limit.Ctes)?, 10)?
	db.set_busy_timeout(Duration(nanos: 2000000000))?

	// Checkpoint WAL frames back to main file.
	ckpt := db.checkpoint(CheckpointMode.Truncate)?
	expect_true(not ckpt.busy)?

	// Interrupting a connection latches until the next statement notices it.
	db.interrupt()

	// Online backup produces an independent readable database.
	db.backup_to(
		backup_path, BackupOptions(pages_per_step: 10, sleep: Duration(nanos: 0))
	)?

	bk := open(backup_path, OpenOptions(mode: OpenMode.ReadOnly))?
	expect_true(bk.is_readonly())?
	expect_equal(
		bk.query_one_as[String]("SELECT body FROM notes WHERE id = 1")?, "hello wal"
	)?

	// Read-only connection rejects writes with EROFS.
	ro_write := bk.execute("INSERT INTO notes (body) VALUES (?)", ["nope"])
	expect_true(ro_write.is_error())?
	expect_equal(ro_write.err().kind, "EROFS")?
	bk.close()?

	// Explicit override disables WAL.
	plain := open(plain_path, OpenOptions(wal: false, foreign_keys: false))?
	expect_equal(plain.query_one_as[String]("PRAGMA journal_mode")?, "delete")?
	expect_equal(plain.query_one_as[Int]("PRAGMA foreign_keys")?, 0)?
	plain.close()?

	// Concurrent tasks on file-backed WAL database exercise blocking pool path.
	p1 := promise(
		() => {
			r := open(db_path, OpenOptions(mode: OpenMode.ReadOnly))?
			return r.query_one_as[String]("SELECT body FROM notes WHERE id = 1")
		}
	)

	p2 := promise(
		() => {
			r := open(db_path, OpenOptions(mode: OpenMode.ReadOnly))?
			return r.query_one_as[Int]("SELECT COUNT(*) FROM notes")
		}
	)

	expect_equal(p1.wait()?, "hello wal")?
	expect_equal(p2.wait()?, 1)?
	db.close()?
	remove(dir, recursive: true)?
}

test "snapshots fork and replay in memory, error offsets pinpoint SQL, and cache handles nesting" {
	db := open_memory()?
	db.execute("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT NOT NULL)")?
	db.execute("INSERT INTO items (name) VALUES (?)", ["alpha"])?
	db.execute("INSERT INTO items (name) VALUES (?)", ["beta"])?

	// Fork two independent in-memory DBs from one snapshot.
	snap := db.snapshot()?
	expect_true(snap.length() > 0)?

	fork_a := open_snapshot(snap)?
	fork_b := open_snapshot(snap)?
	fork_a.execute("INSERT INTO items (name) VALUES (?)", ["only-a"])?
	expect_equal(fork_a.query_one_as[Int]("SELECT COUNT(*) FROM items")?, 3)?
	expect_equal(fork_b.query_one_as[Int]("SELECT COUNT(*) FROM items")?, 2)?
	expect_equal(db.query_one_as[Int]("SELECT COUNT(*) FROM items")?, 2)?

	// Read-only snapshot rejects writes with EROFS.
	ro := open_snapshot(snap, OpenOptions(mode: OpenMode.ReadOnly))?
	expect_equal(ro.query_one_as[Int]("SELECT COUNT(*) FROM items")?, 2)?

	ro_err := ro.execute("INSERT INTO items (name) VALUES (?)", ["nope"])
	expect_true(ro_err.is_error())?
	expect_equal(ro_err.err().kind, "EROFS")?

	// Corrupt snapshot bytes fail immediately with EBADMSG.
	bad_snap := open_snapshot(Bytes([1, 2, 3, 4, 5, 6, 7, 8, 9, 10]))
	expect_true(bad_snap.is_error())?
	expect_equal(bad_snap.err().kind, "EBADMSG")?

	// Prepare error includes exact byte offset and SQL snippet.
	syn_err := db.query("SELECT * FORM items")
	expect_true(syn_err.is_error())?
	expect_true(syn_err.err().message.contains("at offset 9"))?
	expect_true(syn_err.err().message.contains("near \"FORM"))?

	// Reentrant cached statement: run the same SQL while streaming it.
	var outer = db.query_stream_as[String]("SELECT name FROM items WHERE id >= ?", [1])?
	first := outer.next()?
	expect_equal(first, "alpha")?

	nested := db.query_as[String]("SELECT name FROM items WHERE id >= ?", [2])?
	expect_equal(nested, ["beta"])?

	second := outer.next()?
	expect_equal(second, "beta")?
	outer.close()?
}

test "cancelling a promise interrupts a long-running SQLite query promptly" {
	started := monotonic()

	work := promise(
		() => {
			db := open_memory()?

			// Recursive CTE that would run for many seconds unless sqlite3_interrupt
			// fires.
			return db.query_one_as[Int](
				"WITH RECURSIVE cnt(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM cnt WHERE x < 200000000) SELECT sum(x) FROM cnt"
			)
		},
		options: PromiseOptions(timeout: milliseconds(50))
	)

	outcome := work.wait()
	elapsed_ms := monotonic().difference(started).nanos / 1000000
	expect_true(outcome.is_error())?
	expect_equal(outcome.err().kind, "ETIMEDOUT")?
	expect_true(elapsed_ms < 2000)?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
