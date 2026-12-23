import (
	Bytes from "@std/bytes.ms",
	Placement, PromiseOptions, promise from "@std/concurrency/promise.ms",
	expect_equal, expect_error, expect_false, expect_true from "@std/test/test.ms",

	msrt_test_edge_string from "@std/internal/abi/process.ms",
	msrt_group_free, msrt_group_join, msrt_group_new, msrt_group_next, msrt_group_poll,
	msrt_promise_drop, msrt_promise_sleep,
	msrt_promise_wait_any from "@std/internal/abi/runtime.ms",
	COMPRESS_DEFLATE, zlib_compress, zlib_ws_deflate,
	zlib_ws_inflate from "@std/internal/archive/compress.ms",
	GlobPatternSpec, compile_glob_pattern_for,
	pattern_base_for from "@std/internal/fs/tree.ms",
	parse_resolv_conf from "@std/internal/net/dns_wire.ms",
	bytes_basename, bytes_clean, bytes_dirname from "@std/internal/path/core.ms",
	match_glob_raw from "@std/internal/path/glob.ms",
)

test "float parse retains invalid overflow and special value behavior" {
	for text in ["", "bad", "1x", "1e9999", "-1e9999"] {
		expect_equal(text.parse_float(), null)?
	}
	for text in ["0", "-0", "1.25", "1e-9999", "NaN", "Infinity", "-Infinity"] {
		expect_true(text.parse_float() != null)?
	}
}

fn clean_temporary() Bytes {
	return bytes_clean(false, Bytes([47, 255, 47, 46, 47, 254, 47, 46, 46, 47, 253]))
}

test "path ranges preserve non UTF8 bytes and owned results" {
	raw := Bytes([47, 255, 47, 46, 47, 254, 47, 46, 46, 47, 253])
	expect_equal(bytes_basename(false, raw), Bytes([253]))?
	expect_equal(bytes_dirname(false, raw), Bytes([47, 255]))?
	expect_equal(clean_temporary(), Bytes([47, 255, 47, 253]))?
}

test "path ranges retain UNC mixed separators and parent folding" {
	expect_equal(
		bytes_clean(true, "\\\\server\\share/a/../b".view_bytes()),
		"//server/share/b".to_bytes()
	)?
	expect_equal(bytes_clean(true, "C:a/./b/../c".view_bytes()), "C:a/c".to_bytes())?
	expect_equal(bytes_clean(false, "../../a/../b".view_bytes()), "../../b".to_bytes())?
}

// A fault the promise runtime raises returns through the frames of the work: the waiter
// reads it as EIO with the report, and the thread goes on. The work runs on this
// thread, so a promise made by the test is the work's own too.
fn report_of(work fn() Int!) String! {
	here := PromiseOptions(placement: Placement.Here)
	reason := expect_error(promise[Int](() => work(), options: here).wait())?
	expect_equal(reason.kind, "EIO")?
	return ok(reason.details["report"].clone())
}

fn next_of_no_group() Int! {
	return ok(msrt_group_next(999))
}

fn poll_of_no_group() Int! {
	return ok(msrt_group_poll(999))
}

fn join_of_no_group() Int! {
	return ok(msrt_group_join(999, [], 0))
}

fn free_of_no_group() Int! {
	msrt_group_free(999)
	return ok(0)
}

fn wait_twice_on(id Int) Int! {
	return ok(msrt_promise_wait_any([id, id], -1))
}

test "a call on a wait group that does not exist faults the work" {
	expect_true(report_of(next_of_no_group)?.contains("no such wait group"))?
	expect_true(report_of(poll_of_no_group)?.contains("no such wait group"))?
	expect_true(report_of(join_of_no_group)?.contains("no such wait group"))?
	expect_true(report_of(free_of_no_group)?.contains("no such wait group"))?
}

test "a second waiter on one promise faults and leaves the promise waitable" {
	id := msrt_promise_sleep(60000000000)
	report := report_of(() => wait_twice_on(id))?
	expect_true(report.contains("another task is already waiting on this promise"))?

	// The wait token the failed call had set is taken back: a wait works and times out.
	expect_equal(msrt_promise_wait_any([id], 1000000), -1)?
	msrt_promise_drop(id)
}

test "groups and promises work after the faults" {
	group := msrt_group_new()
	id := msrt_promise_sleep(1000000)
	expect_equal(msrt_group_join(group, [id], 0), 1)?
	expect_equal(msrt_group_next(group), 0)?
	expect_equal(msrt_group_next(group), -1)?
	msrt_group_free(group)
	expect_equal(msrt_promise_wait_any([id], -1), 0)?
	msrt_promise_drop(id)
	expect_equal(promise[Int](() => ok(3)).wait()?, 3)?
}

// Guard-page tests: string operations read nothing past the end of a string. They need
// `msrt_test_edge_string`, so they live in the library's own tree (run by the `std_selftest` ctest).

// Whether `[a, b)` lies inside the text on scalar boundaries, so `view` accepts it and
// equals `slice`.
fn whole_range(text &String, a, b UInt) Bool {
	n := text.length()
	if b < a or b > n { return false }

	return (
		(a == n or text.scalar_at(a, -1) != -1)
		and (b == n or text.scalar_at(b, -1) != -1)
	)
}

// A string owes nothing after its last byte: these texts end where the next page is
// unreadable, so a fast path that reads the byte after the end (to find a scalar
// boundary) faults on every run.
test "slice and view to the end of a string read no byte past it" {
	var text = ""
	var i = 0

	while i < 24 {
		text = f"{text}é"

		edge := msrt_test_edge_string(text)
		n := edge.length()
		var from UInt = 0

		while from <= n {
			expect_equal(edge.slice(from, n).length(), n - (from + from % 2))?
			expect_equal(edge.slice(from, n), text.slice(from, n))?
			from += 1
		}

		var at UInt = 0

		while at <= n {
			if whole_range(edge, at, n) {
				expect_equal(edge.view(at, n).clone(), text.slice(at, n))?
			}
			at += 1
		}

		i += 1
	}
}

// The same texts through the other string operations that have a fast path: each result
// must equal the one from an ordinary copy, and none may read past the end.
test "string operations read no byte past the end of a string" {
	var text = ""
	var i = 0

	while i < 40 {
		text = f"{text}{if i % 3 == 0 { "é" } else { "a" }}"

		edge := msrt_test_edge_string(text)
		same := text.clone()
		expect_equal(edge == same, true)?
		expect_equal(edge < same, false)?
		expect_equal(edge.contains("a"), same.contains("a"))?
		expect_equal(edge.starts_with("é"), same.starts_with("é"))?
		expect_equal(edge.ends_with("a"), same.ends_with("a"))?
		expect_equal(edge.index_of("é"), same.index_of("é"))?
		expect_equal(edge.trim(), same.trim())?
		expect_equal(edge.upper(), same.upper())?
		expect_equal(edge.replace("a", "b"), same.replace("a", "b"))?
		expect_equal(edge.split("é").length(), same.split("é").length())?
		expect_equal(f"{edge}{edge}", f"{same}{same}")?
		expect_equal(edge.chars().map(c => c.length()).sum(), same.length())?
		i += 1
	}
}

test "parse_resolv_conf strips inline # and ; comments" {
	conf := (
		"nameserver 1.1.1.1#primary\n" + "nameserver 8.8.8.8;secondary\n"
		+ "search corp.local # inline comment\n" + "options ndots:3;trailing\n"
	)
	parsed := parse_resolv_conf(conf.to_bytes())
	expect_equal(parsed.servers, ["1.1.1.1:53", "8.8.8.8:53"])?
	expect_equal(parsed.search, ["corp.local"])?
	expect_equal(parsed.ndots, 3)?
}

test "parse_resolv_conf clamps ndots values above 15" {
	expect_equal(parse_resolv_conf("options ndots:14\n".to_bytes()).ndots, 14)?
	expect_equal(parse_resolv_conf("options ndots:15\n".to_bytes()).ndots, 15)?
	expect_equal(parse_resolv_conf("options ndots:16\n".to_bytes()).ndots, 15)?
	expect_equal(parse_resolv_conf("options ndots:20\n".to_bytes()).ndots, 15)?
	expect_equal(
		parse_resolv_conf("options ndots:99999999999999999999\n".to_bytes()).ndots, 15
	)?
}

test "zlib_ws_inflate handles sync-flush, BFINAL=1 streams, and rejects trailing junk" {
	payload := "hello permessage-deflate world!".to_bytes()
	sync_wire := zlib_ws_deflate(payload)
	expect_equal(zlib_ws_inflate(sync_wire, null)?, payload)?

	final_wire := zlib_compress(payload, COMPRESS_DEFLATE, 6, null)?
	expect_equal(zlib_ws_inflate(final_wire, null)?, payload)?

	// RFC 7692 BFINAL=1 empty stored block with 00 00 ff ff stripped leaves [0x01].
	expect_equal(zlib_ws_inflate(Bytes([1]), null)?, Bytes())?

	// Trailing garbage after a BFINAL=1 block in the message itself must still fail.
	junk := final_wire.concat(Bytes([1, 2, 3]))
	expect_true(zlib_ws_inflate(junk, null).is_error())?
}

test "fs.glob pattern compilation and base extraction handle Windows paths" {
	drive GlobPatternSpec := compile_glob_pattern_for("C:\\work\\sub\\*.ms", true)?
	expect_true(drive.absolute)?
	expect_false(drive.directories_only)?
	expect_true(match_glob_raw(drive.glob, "C:/work/sub/a.ms")?)?
	expect_equal(
		pattern_base_for("D:\\other".view_bytes(), "C:\\work\\sub\\*.ms", true),
		"C:/work/sub".to_bytes()
	)?

	unc := compile_glob_pattern_for("\\\\server\\share\\dir\\*.txt", true)?
	expect_true(unc.absolute)?
	expect_true(match_glob_raw(unc.glob, "//server/share/dir/a.txt")?)?

	dir_only := compile_glob_pattern_for("sub\\dir\\", true)?
	expect_false(dir_only.absolute)?
	expect_true(dir_only.directories_only)?
	expect_true(match_glob_raw(dir_only.glob, "sub/dir")?)?
	expect_equal(
		pattern_base_for("C:\\root".view_bytes(), "sub\\dir\\*.ms", true),
		"C:/root/sub/dir".to_bytes()
	)?
}
