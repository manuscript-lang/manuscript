// conform: tags=stdlib-sqlite,testing,tier-stdlib
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	OpenOptions, Row, SqlValue, TransactionMode, open_memory,
	sqlite_version from "@std/db/sqlite.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

enum Role {
	Admin
	Member
}

type User {
	id Int
	name String
	score Float
	active Bool
	role Role
	note String?
	tag String = "default-tag"
}

type NewUser {
	name String
	score Float
	active Bool
	role Role
	note String?
	ignored_extra Int = 99
}

type DynamicCell {
	k String
	v SqlValue
}

test "sqlite version and basic CRUD with dynamic rows" {
	expect_true(sqlite_version().starts_with("3.55"))?

	db := open_memory()?
	db.execute(
		"CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT NOT NULL, qty INTEGER NOT NULL, price REAL, data BLOB, note TEXT)"
	)?

	raw_bytes := Bytes([0, 1, 2, 255])
	db.execute(
		"INSERT INTO items (name, qty, price, data, note) VALUES (?, ?, ?, ?, ?)",
		[
			SqlValue.Text("widget"), SqlValue.Integer(7), SqlValue.Real(12.5),
			SqlValue.Blob(raw_bytes.clone()), SqlValue.Null
		],
	)?
	expect_equal(db.changes(), 1)?
	expect_equal(db.last_insert_rowid(), 1)?

	// Empty text and empty blob stay non-NULL.
	db.execute(
		"INSERT INTO items (name, qty, price, data, note) VALUES (?, ?, ?, ?, ?)",
		[
			SqlValue.Text(""), SqlValue.Integer(0), SqlValue.Real(0.0),
			SqlValue.Blob(Bytes()), SqlValue.Text("empty-check")
		],
	)?
	expect_equal(db.last_insert_rowid(), 2)?

	rows := db.query("SELECT id, name, qty, price, data, note FROM items ORDER BY id")?
	expect_equal(rows.length(), 2)?

	first := rows[0]
	expect_equal(first.length(), 6)?
	expect_equal(first.int("id")?, 1)?
	expect_equal(first.text("name")?, "widget")?
	expect_equal(first.int_at(2)?, 7)?
	expect_equal(first.float("price")?, 12.5)?
	expect_equal(first.blob("data")?, raw_bytes)?
	expect_true(first.is_null("note"))?
	expect_true((first.text_or_null("note")?) == null)?

	second := rows[1]
	expect_true(not second.is_null("name"))?
	expect_equal(second.text("name")?, "")?
	expect_true(not second.is_null("data"))?
	expect_equal(second.blob("data")?, Bytes())?
	expect_equal(second.text_or_null("note")?, "empty-check")?

	as_map := first.as_map()
	expect_equal(as_map["name"].as_text() or "", "widget")?

	one := db.query_one("SELECT name FROM items WHERE id = ?", 1)?
	expect_true(one != null)?
	if one != null { expect_equal(one.text("name")?, "widget")? }

	missing := db.query_one("SELECT name FROM items WHERE id = ?", 999)?
	expect_true(missing == null)?
}

test "typed record binding and decoding with defaults, optionals, enums, and SqlValue" {
	db := open_memory()?
	db.execute(
		"CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT NOT NULL, score REAL NOT NULL, active INTEGER NOT NULL, role TEXT NOT NULL, note TEXT)"
	)?
	db.execute(
		"INSERT INTO users (name, score, active, role, note) VALUES (:name, :score, :active, :role, :note)",
		NewUser(
			name: "Ada", score: 98.5, active: true, role: Role.Admin, note: "founder"
		),
	)?
	db.execute(
		"INSERT INTO users (name, score, active, role, note) VALUES (@name, @score, @active, @role, @note)",
		NewUser(
			name: "Grace", score: 100.0, active: false, role: Role.Member, note: null
		),
	)?

	users := db.query_as[User](
		"SELECT id, name, score, active, role, note FROM users ORDER BY id"
	)?
	expect_equal(users.length(), 2)?
	expect_equal(users[0].name, "Ada")?
	expect_equal(users[0].score, 98.5)?
	expect_true(users[0].active)?
	expect_true(users[0].role == Role.Admin)?
	expect_equal(users[0].note, "founder")?
	expect_equal(users[0].tag, "default-tag")?
	expect_equal(users[1].name, "Grace")?
	expect_true(not users[1].active)?
	expect_true(users[1].role == Role.Member)?
	expect_true(users[1].note == null)?

	// Map named parameters and scalar query_one_as.
	named Map[String, SqlValue] := {
		"name": SqlValue.Text("Ada"), "min_score": SqlValue.Real(90.0)
	}
	count := db.query_one_as[Int](
		"SELECT COUNT(*) FROM users WHERE name = :name AND score >= :min_score", named
	)?
	expect_equal(count, 1)?

	// Homogeneous list parameter binding.
	found := db.query_as[String](
		"SELECT name FROM users WHERE name IN (?, ?) ORDER BY name", ["Ada", "Grace"]
	)?
	expect_equal(found, ["Ada", "Grace"])?

	// SqlValue field inside a typed struct.
	db.execute("CREATE TABLE kv (k TEXT PRIMARY KEY, v)")?
	db.execute(
		"INSERT INTO kv (k, v) VALUES (?, ?)",
		[SqlValue.Text("a"), SqlValue.Integer(42)]
	)?
	db.execute(
		"INSERT INTO kv (k, v) VALUES (?, ?)", [SqlValue.Text("b"), SqlValue.Text("hi")]
	)?
	db.execute(
		"INSERT INTO kv (k, v) VALUES (?, ?)", [SqlValue.Text("c"), SqlValue.Null]
	)?

	cells := db.query_as[DynamicCell]("SELECT k, v FROM kv ORDER BY k")?
	expect_equal(cells.length(), 3)?
	expect_equal(cells[0].v.as_int(), 42)?
	expect_equal(cells[1].v.as_text() or "", "hi")?
	expect_true(cells[2].v.is_null())?
}

test "foreign keys default on, transactions, savepoints, and migrations" {
	db := open_memory()?
	migrations := [
		"CREATE TABLE orgs (id INTEGER PRIMARY KEY, name TEXT UNIQUE NOT NULL);",
		"CREATE TABLE members (id INTEGER PRIMARY KEY, org_id INTEGER NOT NULL REFERENCES orgs(id), name TEXT NOT NULL);",
	]
	expect_equal(db.migrate(migrations)?, 2)?
	expect_equal(db.user_version()?, 2)?

	// Idempotent second run.
	expect_equal(db.migrate(migrations)?, 0)?

	// Foreign keys enforced by default.
	bad_fk := db.execute(
		"INSERT INTO members (org_id, name) VALUES (?, ?)",
		[SqlValue.Integer(999), SqlValue.Text("x")]
	)
	expect_true(bad_fk.is_error())?
	expect_equal(bad_fk.err().kind, "EINVAL")?

	// Foreign keys can be disabled via OpenOptions.
	db_nofk := open_memory(OpenOptions(foreign_keys: false))?
	db_nofk.exec_script(
		"CREATE TABLE p (id INTEGER PRIMARY KEY); CREATE TABLE c (pid INTEGER REFERENCES p(id));"
	)?
	db_nofk.execute("INSERT INTO c (pid) VALUES (?)", 999)?

	// Transaction commit + rollback on error.
	expect_true(not db.is_in_transaction())?

	org_id := db.transaction(
		tx => {
			expect_true(tx.is_in_transaction())?
			tx.execute("INSERT INTO orgs (name) VALUES (?)", ["Acme"])?
			return ok(tx.last_insert_rowid())
		},
		mode: TransactionMode.Immediate,
	)?

	expect_equal(org_id, 1)?
	expect_true(not db.is_in_transaction())?

	aborted := db.transaction[Void](
		tx => {
			tx.execute("INSERT INTO orgs (name) VALUES (?)", ["RolledBack"])?
			return error(Error("abort tx", kind: "EAPP"))
		}
	)

	expect_true(aborted.is_error())?
	expect_true(not db.is_in_transaction())?
	expect_equal(db.query_one_as[Int]("SELECT COUNT(*) FROM orgs")?, 1)?

	// Nested savepoint partial rollback.
	db.transaction[Void](
		tx => {
			tx.execute(
				"INSERT INTO members (org_id, name) VALUES (?, ?)",
				[SqlValue.Integer(org_id), SqlValue.Text("kept")]
			)?

			inner := tx.savepoint[Void](
				"sp \"quoted\"",
				sp => {
					sp.execute(
						"INSERT INTO members (org_id, name) VALUES (?, ?)",
						[SqlValue.Integer(org_id), SqlValue.Text("dropped")]
					)?
					return error(Error("rollback savepoint"))
				}
			)

			expect_true(inner.is_error())?
			return ok()
		}
	)?

	names := db.query_as[String]("SELECT name FROM members")?
	expect_equal(names, ["kept"])?

	// Failed migration rolls back atomically and preserves user_version.
	bad_mig := db.migrate(
		[
			migrations[0].clone(), migrations[1].clone(),
			"CREATE TABLE ok_before_fail (x INT); SELECT * FROM nonexistent_table;"
		]
	)
	expect_true(bad_mig.is_error())?
	expect_equal(db.user_version()?, 2)?

	tbl := db.query_one_as[String](
		"SELECT name FROM sqlite_master WHERE type='table' AND name='ok_before_fail'"
	)?
	expect_true(tbl == null)?
}

test "streaming rows, built-in extensions, and decode error handling" {
	db := open_memory()?
	db.exec_script(
		"CREATE TABLE nums (n INTEGER NOT NULL); INSERT INTO nums VALUES (1), (2), (3), (4), (5);"
	)?

	var s1 = db.query_stream("SELECT n FROM nums ORDER BY n")?
	var sum = 0
	for row in s1 {
		sum += row.int("n")?
	}
	expect_equal(sum, 15)?

	var s2 = db.query_stream_as[Int]("SELECT n FROM nums ORDER BY n")?
	var taken List[Int] = []

	while true {
		v := s2.next()?
		if v == null { break }

		taken.append(v)
		if taken.length() == 2 { break }
	}

	expect_equal(taken, [1, 2])?

	// FTS5, JSON1, math functions, RTree built in.
	db.exec_script(
		"CREATE VIRTUAL TABLE docs USING fts5(body); INSERT INTO docs VALUES ('fast safe manuscript compiler'), ('embedded sqlite engine');"
	)?

	hits := db.query_as[String]("SELECT body FROM docs WHERE docs MATCH 'manuscript'")?
	expect_equal(hits, ["fast safe manuscript compiler"])?

	jval := db.query_one_as[String](
		"SELECT json_extract('{\"lang\":\"ms\"}', '$.lang')"
	)?
	expect_equal(jval, "ms")?

	root_val := db.query_one_as[Float]("SELECT sqrt(16)")?
	expect_equal(root_val, 4.0)?
	db.exec_script(
		"CREATE VIRTUAL TABLE boxes USING rtree(id, minX, maxX, minY, maxY); INSERT INTO boxes VALUES (1, 0, 10, 0, 10);"
	)?

	box_id := db.query_one_as[Int]("SELECT id FROM boxes WHERE minX <= 5 AND maxX >= 5")?
	expect_equal(box_id, 1)?

	// Error cases: parameter count mismatch, missing column, type mismatch, invalid
	// UTF-8.
	bad_arity := db.query("SELECT ? + ?", [1])
	expect_true(bad_arity.is_error())?
	expect_equal(bad_arity.err().kind, "EINVAL")?

	missing_col := db.query_as[User]("SELECT 1 AS id")
	expect_true(missing_col.is_error())?
	expect_equal(missing_col.err().kind, "EBADMSG")?

	bad_type := db.query_one_as[Int]("SELECT 'not-an-int'")
	expect_true(bad_type.is_error())?
	expect_equal(bad_type.err().kind, "EBADMSG")?

	bad_utf8 := db.query_one_as[String]("SELECT CAST(X'FFFE' AS TEXT)")
	expect_true(bad_utf8.is_error())?
	expect_equal(bad_utf8.err().kind, "EBADMSG")?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
