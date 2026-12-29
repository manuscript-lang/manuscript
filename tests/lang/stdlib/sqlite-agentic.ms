// conform: tags=stdlib-sqlite,testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	PromiseOptions, promise from "@std/concurrency/promise.ms",
	JsonValue, parse as parse_json from "@std/data/json.ms",
	CheckpointMode, PoolOptions, SqlPolicy, decode_vector, encode_vector, open_memory,
	open_pool from "@std/db/sqlite.ms",
	Cidr, IpAddress, parse_cidr, parse_ip from "@std/net/ip.ms",
	temporary from "@std/os/fs.ms",
	expect_equal, expect_true from "@std/test/test.ms",
	milliseconds, sleep, timestamp from "@std/time.ms",
)

type ToolMeta {
	model String
	tokens Int
}

enum AgentStep {
	Think(note String)
	CallTool(name String, retries Int)
}

type AgentEvent {
	id Int
	meta ToolMeta
	tags List[String]
	counts Map[String, Int]
	subnet Cidr
	step AgentStep
	raw_payload JsonValue
	peer IpAddress
	extra ToolMeta?
}

type RankedDoc {
	id Int
	title String
	score Float
}

fn approx(a, b Float, eps Float = 0.0001) Bool {
	diff := if a >= b { a - b } else { b - a }
	return diff <= eps
}

test "automatic JSON encoding and decoding of nested Data columns" {
	db := open_memory()?
	db.execute(
		"CREATE TABLE events (id INTEGER PRIMARY KEY, meta TEXT NOT NULL, tags TEXT NOT NULL, counts TEXT NOT NULL, subnet TEXT NOT NULL, step TEXT NOT NULL, raw_payload TEXT NOT NULL, peer TEXT NOT NULL, extra TEXT)"
	)?

	ev1 := AgentEvent(
		id: 1, meta: ToolMeta(model: "gemini-pro", tokens: 412),
		tags: ["search", "rag"], counts: {"hits": 3, "misses": 1},
		subnet: parse_cidr("10.0.0.0/24")?,
		step: AgentStep.CallTool(name: "lookup", retries: 2),
		raw_payload: parse_json("{\"ok\":true,\"nested\":[1,2]}")?,
		peer: parse_ip("10.0.0.42")?, extra: ToolMeta(model: "flash", tokens: 64)
	)
	ev2 := AgentEvent(
		id: 2, meta: ToolMeta(model: "flash", tokens: 80), tags: [], counts: {},
		subnet: parse_cidr("::/64")?, step: AgentStep.Think(note: "done"),
		raw_payload: JsonValue.Null, peer: parse_ip("::1")?, extra: null
	)
	ins := "INSERT INTO events (id, meta, tags, counts, subnet, step, raw_payload, peer, extra) VALUES (:id, :meta, :tags, :counts, :subnet, :step, :raw_payload, :peer, :extra)"
	db.execute(ins, ev1)?
	db.execute(ins, ev2)?

	// Verify SQLite json_extract works directly on stored JSON columns.
	model := db.query_one_as[String](
		"SELECT json_extract(meta, '$.model') FROM events WHERE id = ?", 1
	)?
	expect_equal(model, "gemini-pro")?

	hits := db.query_one_as[Int](
		"SELECT json_extract(counts, '$.hits') FROM events WHERE id = ?", 1
	)?
	expect_equal(hits, 3)?

	// Write-only JSON_FORM types like Timestamp bind cleanly via to_json().
	ts_json := db.query_one_as[String]("SELECT ?", timestamp(1700000000, 0)?)?
	expect_equal(ts_json, "\"2023-11-14T22:13:20Z\"")?

	// Round-trip via query_as and query_stream_as.
	rows := db.query_as[AgentEvent](
		"SELECT id, meta, tags, counts, subnet, step, raw_payload, peer, extra FROM events ORDER BY id"
	)?
	expect_equal(rows.length(), 2)?
	expect_equal(rows[0].meta.model, "gemini-pro")?
	expect_equal(rows[0].meta.tokens, 412)?
	expect_equal(rows[0].tags.length(), 2)?
	expect_equal(rows[0].tags[1], "rag")?
	expect_equal(rows[0].counts["hits"], 3)?
	expect_equal(rows[0].subnet.to_string(), "10.0.0.0/24")?
	expect_equal(rows[0].peer.to_string(), "10.0.0.42")?

	extra0 := rows[0].extra
	expect_true(extra0 != null)?

	if extra0 != null {
		expect_equal(extra0.model, "flash")?
		expect_equal(extra0.tokens, 64)?
	}

	step0_ok := match rows[0].step {
		AgentStep.CallTool(name, retries) => name == "lookup" and retries == 2
		_ => false
	}

	expect_true(step0_ok)?
	expect_equal(rows[1].tags.length(), 0)?
	expect_equal(rows[1].subnet.to_string(), "::/64")?
	expect_equal(rows[1].peer.to_string(), "::1")?
	expect_true(rows[1].extra == null)?

	step1_ok := match rows[1].step {
		AgentStep.Think(note) => note == "done"
		_ => false
	}

	expect_true(step1_ok)?

	// Streaming typed decode of nested JSON columns.
	var stream = db.query_stream_as[AgentEvent](
		"SELECT id, meta, tags, counts, subnet, step, raw_payload, peer, extra FROM events ORDER BY id"
	)?
	first := stream.next()?
	expect_true(first != null)?
	if first != null { expect_equal(first.meta.model, "gemini-pro")? }
	stream.close()?
}

test "vector helpers, built-in vec_* SQL functions, and hybrid FTS5 + vector search" {
	vec_a := encode_vector([3.0, 4.0])
	expect_equal(vec_a.length(), 8)?

	decoded := decode_vector(vec_a)?
	expect_equal(decoded.length(), 2)?
	expect_true(approx(decoded[0], 3.0))?
	expect_true(approx(decoded[1], 4.0))?

	bad_vec := decode_vector(Bytes([1, 2, 3]))
	expect_true(bad_vec.is_error())?
	expect_equal(bad_vec.err().kind, "EBADMSG")?

	db := open_memory()?
	db.exec_script(
		"CREATE TABLE docs (id INTEGER PRIMARY KEY, title TEXT NOT NULL, body TEXT NOT NULL, emb BLOB NOT NULL); CREATE VIRTUAL TABLE docs_fts USING fts5(title, body, content='docs', content_rowid='id');"
	)?

	e_sql := encode_vector([1.0, 0.0, 0.0])
	e_mix := encode_vector([0.8, 0.6, 0.0])
	e_vec := encode_vector([0.0, 1.0, 0.0])
	e_zero := encode_vector([0.0, 0.0, 0.0])

	// Verify scalar vector math.
	dims := db.query_one_as[Int]("SELECT vec_dims(?)", [e_sql])?
	expect_equal(dims, 3)?

	norm := db.query_one_as[Float]("SELECT vec_norm(?)", [vec_a])?
	expect_true(norm != null and approx(norm, 5.0))?

	dot := db.query_one_as[Float]("SELECT vec_dot(?, ?)", [e_sql, e_mix])?
	expect_true(dot != null and approx(dot, 0.8))?

	cosv := db.query_one_as[Float]("SELECT vec_cosine(?, ?)", [e_sql, e_mix])?
	expect_true(cosv != null and approx(cosv, 0.8))?

	dcos := db.query_one_as[Float]("SELECT vec_distance_cosine(?, ?)", [e_sql, e_mix])?
	expect_true(dcos != null and approx(dcos, 0.2))?

	dl2 := db.query_one_as[Float]("SELECT vec_distance_l2(?, ?)", [e_sql, e_vec])?
	expect_true(dl2 != null and approx(dl2, 1.41421356))?

	// Zero-norm cosine returns 0.0 (distance 1.0) so ORDER BY ASC never ranks zero
	// vectors first; SQL NULL propagates.
	zero_cos := db.query_one_as[Float]("SELECT vec_cosine(?, ?)", [e_sql, e_zero])?
	expect_true(zero_cos != null and approx(zero_cos, 0.0))?

	zero_dist := db.query_one_as[Float](
		"SELECT vec_distance_cosine(?, ?)", [e_sql, e_zero]
	)?
	expect_true(zero_dist != null and approx(zero_dist, 1.0))?

	null_cos := db.query_as[Float?]("SELECT vec_cosine(?, NULL)", [e_sql])?
	expect_equal(null_cos.length(), 1)?
	expect_true(null_cos[0] == null)?

	// Mismatched dimensions fail cleanly.
	mm := db.query_one_as[Float]("SELECT vec_cosine(?, ?)", [vec_a, e_sql])
	expect_true(mm.is_error())?

	// Hybrid FTS5 + vector ranking query.
	db.execute(
		"INSERT INTO docs (id, title, body, emb) VALUES (1, 'SQLite WAL', 'sqlite concurrency pool', ?)",
		[e_sql],
	)?
	db.execute(
		"INSERT INTO docs (id, title, body, emb) VALUES (2, 'SQLite Vectors', 'sqlite cosine embeddings', ?)",
		[e_mix],
	)?
	db.execute(
		"INSERT INTO docs (id, title, body, emb) VALUES (3, 'Graph Search', 'embeddings only', ?)",
		[e_vec],
	)?
	db.execute("INSERT INTO docs_fts (docs_fts) VALUES ('rebuild')")?

	q_emb := encode_vector([0.7, 0.7, 0.0])
	ranked := db.query_as[RankedDoc](
		"SELECT d.id, d.title, vec_cosine(d.emb, ?) AS score FROM docs d JOIN docs_fts f ON d.id = f.rowid WHERE docs_fts MATCH 'sqlite' ORDER BY score DESC",
		[q_emb],
	)?
	expect_equal(ranked.length(), 2)?
	expect_equal(ranked[0].id, 2)?
	expect_equal(ranked[1].id, 1)?
	expect_true(ranked[0].score > ranked[1].score)?
}

test "declarative SqlPolicy sandbox enforces read-only, table and function allowlists, and clears statement cache" {
	db := open_memory()?
	db.exec_script(
		"CREATE TABLE public_docs (id INTEGER PRIMARY KEY, title TEXT); CREATE TABLE secrets (id INTEGER PRIMARY KEY, token TEXT); INSERT INTO public_docs VALUES (1, 'hello'); INSERT INTO secrets VALUES (1, 'top-secret');"
	)?

	// Populate the statement cache with an INSERT before installing the policy.
	db.execute("INSERT INTO public_docs (title) VALUES (?)", ["cached-before"])?

	// Default SqlPolicy: read-only, no PRAGMA/ATTACH/DDL/temp.
	db.set_policy(SqlPolicy(
		allowed_tables: ["PUBLIC_DOCS"], allowed_functions: ["LOWER", "vec_dims"]
	))?

	// Cached INSERT must NOT bypass the newly installed policy.
	ins_err := db.execute("INSERT INTO public_docs (title) VALUES (?)", ["blocked"])
	expect_true(ins_err.is_error())?
	expect_equal(ins_err.err().kind, "EACCES")?

	// Allowed table + allowed function work (case-insensitive).
	t := db.query_one_as[String]("SELECT lower(title) FROM public_docs WHERE id = 1")?
	expect_equal(t, "hello")?

	// Disallowed table, disallowed function, PRAGMA, ATTACH, and DDL all fail with
	// EACCES.
	sec_err := db.query("SELECT token FROM secrets")
	expect_true(sec_err.is_error())?
	expect_equal(sec_err.err().kind, "EACCES")?

	fn_err := db.query("SELECT upper(title) FROM public_docs")
	expect_true(fn_err.is_error())?
	expect_equal(fn_err.err().kind, "EACCES")?

	pragma_err := db.query("PRAGMA user_version")
	expect_true(pragma_err.is_error())?
	expect_equal(pragma_err.err().kind, "EACCES")?

	attach_err := db.exec_script("ATTACH DATABASE ':memory:' AS other")
	expect_true(attach_err.is_error())?
	expect_equal(attach_err.err().kind, "EACCES")?

	ddl_err := db.execute("DROP TABLE public_docs")
	expect_true(ddl_err.is_error())?
	expect_equal(ddl_err.err().kind, "EACCES")?

	// Writable DML policy on allowed table still blocks DDL when allow_ddl is false.
	db.set_policy(
		SqlPolicy(
			read_only: false, allowed_tables: ["public_docs"], allow_ddl: false
		)
	)?
	db.execute("INSERT INTO public_docs (title) VALUES (?)", ["allowed-write"])?

	still_no_ddl := db.execute("DROP TABLE public_docs")
	expect_true(still_no_ddl.is_error())?
	expect_equal(still_no_ddl.err().kind, "EACCES")?

	// clear_policy restores full access.
	db.clear_policy()?

	sec := db.query_one_as[String]("SELECT token FROM secrets WHERE id = 1")?
	expect_equal(sec, "top-secret")?
}

test "write_transaction and WAL Pool concurrent readers, writer rollback, cancellation, and read policy" {
	dir := temporary("ms-sqlite-pool-")?
	db_path := f"{dir.path()}/pool.db"
	backup_path := f"{dir.path()}/backup.db"

	// Reject in-memory pools and invalid max_readers.
	mem_err := open_pool(":memory:")
	expect_true(mem_err.is_error())?
	expect_equal(mem_err.err().kind, "EINVAL")?

	zero_err := open_pool(db_path, PoolOptions(max_readers: 0))
	expect_true(zero_err.is_error())?
	expect_equal(zero_err.err().kind, "EINVAL")?

	pool := open_pool(db_path, PoolOptions(max_readers: 2))?
	applied := pool.migrate(
		[
			"CREATE TABLE items (id INTEGER PRIMARY KEY, n INTEGER NOT NULL); CREATE TABLE private_notes (body TEXT);"
		]
	)?
	expect_equal(applied, 1)?
	pool.execute("INSERT INTO private_notes (body) VALUES (?)", ["hidden"])?

	// Pool.write commits on ok and rolls back on error.
	total := pool.write(
		db => {
			db.execute("INSERT INTO items (n) VALUES (?)", [10])?
			db.execute("INSERT INTO items (n) VALUES (?)", [20])?
			return ok(30)
		}
	)?

	expect_equal(total, 30)?

	failed_tx := pool.write[Void](
		db => {
			db.execute("INSERT INTO items (n) VALUES (?)", [999])?
			return error(Error("abort tx", kind: "EINVAL"))
		}
	)

	expect_true(failed_tx.is_error())?
	expect_equal(pool.query_one_as[Int]("SELECT count(*) FROM items")?, 2)?

	// Concurrent tasks: 6 readers queued across 2 reader connections while writer
	// commits.
	r1 := promise(
		() => pool.read(
			db => ok(
				(db.query_one_as[Int]("SELECT sum(n) FROM items")?) or 0
			)
		)
	)
	r2 := promise(
		() => pool.read(
			db => ok(
				(db.query_one_as[Int]("SELECT sum(n) FROM items")?) or 0
			)
		)
	)
	r3 := promise(
		() => pool.read(
			db => ok(
				(db.query_one_as[Int]("SELECT sum(n) FROM items")?) or 0
			)
		)
	)
	r4 := promise(
		() => pool.read(
			db => ok(
				(db.query_one_as[Int]("SELECT sum(n) FROM items")?) or 0
			)
		)
	)
	r5 := promise(
		() => pool.read(
			db => ok(
				(db.query_one_as[Int]("SELECT sum(n) FROM items")?) or 0
			)
		)
	)
	r6 := promise(
		() => pool.read(
			db => ok(
				(db.query_one_as[Int]("SELECT sum(n) FROM items")?) or 0
			)
		)
	)
	writer := promise(
		() => pool.write(
			db => {
				for k in 1..6 {
					db.execute("INSERT INTO items (n) VALUES (?)", [k])?
				} return ok(5)
			}
		)
	)
	expect_equal(writer.wait()?, 5)?
	for v in [r1.wait()?, r2.wait()?, r3.wait()?, r4.wait()?, r5.wait()?, r6.wait()?] {
		expect_true(v == 30 or v == 45)?
	}
	expect_equal(pool.query_one_as[Int]("SELECT sum(n) FROM items")?, 45)?

	// Cooperative waiting & cancellation when all readers are occupied.
	h1 := promise(
		() => pool.read(
			db => {
				sleep(milliseconds(120)).wait()?
				return db.query_one_as[Int]("SELECT count(*) FROM items")
			}
		)
	)
	h2 := promise(
		() => pool.read(
			db => {
				sleep(milliseconds(120)).wait()?
				return db.query_one_as[Int]("SELECT count(*) FROM items")
			}
		)
	)
	sleep(milliseconds(20)).wait()?

	timed_out := promise(
		() => pool.query_one_as[Int]("SELECT 1"),
		PromiseOptions(timeout: milliseconds(30))
	).wait()
	expect_true(timed_out.is_error())?
	expect_equal(timed_out.err().kind, "ETIMEDOUT")?
	expect_equal(h1.wait()?, 7)?
	expect_equal(h2.wait()?, 7)?

	// Pool remains healthy after waiter cancellation, and supports read policy,
	// checkpoint, backup, snapshot.
	pool.set_read_policy(SqlPolicy(allowed_tables: ["items"]))?
	expect_equal(pool.query_one_as[Int]("SELECT count(*) FROM items")?, 7)?

	priv_err := pool.query("SELECT body FROM private_notes")
	expect_true(priv_err.is_error())?
	expect_equal(priv_err.err().kind, "EACCES")?
	pool.clear_read_policy()?
	expect_equal(pool.query_one_as[String]("SELECT body FROM private_notes")?, "hidden")?

	ckpt := pool.checkpoint(CheckpointMode.Truncate)?
	expect_true(not ckpt.busy)?
	pool.backup_to(backup_path)?

	snap := pool.snapshot()?
	expect_true(snap.length() > 0)?

	// Database.write_transaction directly on an in-memory DB.
	mem := open_memory()?
	mem.execute("CREATE TABLE t (x INT)")?

	mem.write_transaction(
		db => {
			expect_true(db.is_in_transaction())?
			return db.execute("INSERT INTO t VALUES (7)")
		}
	)?

	expect_equal(mem.query_one_as[Int]("SELECT x FROM t")?, 7)?
	pool.close()?
}
