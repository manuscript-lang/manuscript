// conform: tags=testing,tier-io
// conform: phase=test
import (
	CloneMode,
	CopyOptions,
	copy,
	open_directory,
	read_file,
	stat,
	temporary,
	write_file from "@std/os/fs.ms",
	expect_equal, expect_false, expect_ok, expect_true from "@std/test/test.ms",
)

// `Directory` and `TemporaryDirectory` are nominal types with `impl Closeable`, so a binding owns them.
fn leaves_a_temporary() String! {
	temporary := temporary("manuscript-owned-")?
	path := temporary.path()
	write_file(f"{path}/a.txt", "x", true).wait()?
	return ok(path)
}

test "a temporary directory binding is removed when its scope ends" {
	path := expect_ok(leaves_a_temporary())?
	expect_false(stat(path).is_ok())?
}

// ms: allow_effect std.fs.write
fn closes_explicitly() String! {
	dir := temporary("manuscript-close-effect-")?
	path := dir.path()
	write_file(f"{path}/item.txt", "x", true).wait()?
	dir.close()?
	return ok(path)
}

test "explicit temporary directory close requires only std.fs.write and removes tree" {
	path := expect_ok(closes_explicitly())?
	expect_false(stat(path).is_ok())?
}

test "copy honors CloneMode.Prefer and cleans up failed CloneMode.Require" {
	directory := expect_ok(temporary("manuscript-clone-mode-"))?
	root := directory.path()
	source := f"{root}/source.txt"
	auto_dst := f"{root}/auto.txt"
	req_dst := f"{root}/require.txt"
	expect_ok(write_file(source, "clone-payload", true).wait())?
	expect_ok(copy(source, auto_dst, CopyOptions(clone: CloneMode.Prefer)))?
	expect_equal(
		expect_ok(read_file(auto_dst).wait())?.decode_utf8() or "",
		"clone-payload",
	)?

	req := copy(source, req_dst, CopyOptions(clone: CloneMode.Require))

	if req.is_ok() {
		expect_equal(
			expect_ok(read_file(req_dst).wait())?.decode_utf8() or "",
			"clone-payload",
		)?
	} else {
		expect_false(stat(req_dst).is_ok())?
	}
}

fn counts_entries(path &String) Int! {
	var cursor = open_directory(path)?
	var seen = 0

	while true {
		next := cursor.next()?
		if next == null { break }

		seen += 1
	}

	return ok(seen)
}

test "a directory cursor reads its children and closes at scope end" {
	temporary := expect_ok(temporary("manuscript-owned-"))?
	path := temporary.path()
	expect_true(write_file(f"{path}/a.txt", "x", true).wait().is_ok())?
	expect_true(write_file(f"{path}/b.txt", "y", true).wait().is_ok())?
	(expect_equal(expect_ok(counts_entries(path))?, 2)?)
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
