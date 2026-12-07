// conform: tags=testing,tier-io
// conform: phase=test
import (
	ReadStream from "@std/io/io.ms",
	collect from "@std/io/streams.ms",
	DirectoryEntry,
	FileKind,
	OpenMode,
	Seek,
	append_file,
	create_directory,
	open,
	open_directory,
	read_file,
	stat,
	temporary,
	write_atomic,
	write_file from "@std/os/fs.ms",
	expect_equal, expect_error, expect_ok from "@std/test/test.ms",
)

test "whole-file writes take text or bytes and complete through promises" {
	dir := expect_ok(temporary("manuscript-writable-"))?
	root := dir.path()
	expect_ok(write_file(f"{root}/a.txt", "hello").wait())?
	expect_ok(append_file(f"{root}/a.txt", " world".to_bytes()).wait())?
	expect_ok(write_atomic(f"{root}/b.txt", "x").wait())?

	data := expect_ok(read_file(f"{root}/a.txt").wait())?
	expect_equal(data.decode_utf8() or "", "hello world")?
}

test "stat reports one closed kind and follows links by default" {
	dir := expect_ok(temporary("manuscript-kinds-"))?
	root := dir.path()
	expect_ok(write_file(f"{root}/a.txt", "abc").wait())?
	expect_ok(create_directory(f"{root}/sub", recursive: false))?

	file := expect_ok(stat(f"{root}/a.txt"))?
	expect_equal(file.kind, FileKind.File)?
	expect_equal(file.is_file(), true)?
	expect_equal(file.size, 3)?

	sub := expect_ok(stat(f"{root}/sub"))?
	expect_equal(sub.kind, FileKind.Directory)?
	expect_equal(sub.is_directory(), true)?
}

test "a directory is a stream source of entries and seek takes an origin" {
	dir := expect_ok(temporary("manuscript-source-"))?
	root := dir.path()
	expect_ok(write_file(f"{root}/a.txt", "hello world").wait())?
	expect_ok(write_file(f"{root}/b.txt", "").wait())?

	handle := expect_ok(open(f"{root}/a.txt", OpenMode.Read))?
	expect_equal(handle.seek(6, Seek.Start)?, 6)?
	expect_equal(handle.seek(-1, Seek.End)?, 10)?

	entries := expect_ok(open_directory(root))?
	all := (expect_ok(collect(ReadStream[DirectoryEntry](entries), null))?)
	expect_equal(all.length(), 2)?
}

test "opening a directory classifies invalid and missing paths" {
	dir := expect_ok(temporary("manuscript-directory-errors-"))?
	root := dir.path()
	file := f"{root}/file.txt"
	expect_ok(write_file(file, "hello").wait())?

	invalid := expect_error(open_directory(file))?
	expect_equal(invalid.kind, "EINVAL")?
	expect_equal(invalid.message.contains(file), true)?

	missing := expect_error(open_directory(f"{root}/missing"))?
	expect_equal(missing.kind, "ENOENT")?

	child := f"{file}/child"
	nested := expect_error(open_directory(child))?
	host_error := expect_error(stat(child))?
	expect_equal(nested.kind, host_error.kind)?

	valid := expect_ok(open_directory(root))?
	expect_equal(valid.path(), root)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
