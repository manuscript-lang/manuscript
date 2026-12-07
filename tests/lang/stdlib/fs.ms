// conform: tags=testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	panic from "@std/core.ms",
	read_all from "@std/io/streams.ms",
	GlobOptions,
	OpenMode,
	OpenOptions,
	PathEntry,
	Seek,
	copy,
	create_directory,
	glob,
	list,
	open,
	read_file,
	remove,
	rename,
	stat,
	temporary,
	write_file from "@std/os/fs.ms",
	expect_equal, expect_false, expect_ok, fail from "@std/test/test.ms",
)

fn expect_fs_error[T](outcome T!, expected Error) Void! {
	match outcome {
		ok(_) => return error(Error("filesystem misuse succeeded"))
		error(cause) => {
			// A failure names the path after the status words: "filesystem: <failure>:
			// <path>".
			named := cause.message.starts_with(f"{expected.message}: ")
			if (
				cause.kind != expected.kind
				or (cause.message != expected.message and not named)
			) { return error(Error(f"wrong filesystem error: {cause}")) }
		}
	}
}

test "glob queries reuse patterns without changing hidden paths limits or callbacks" {
	temporary := expect_ok(temporary("manuscript-glob-"))?
	root := temporary.path()
	expect_ok(create_directory(path: f"{root}/sub", recursive: false))?
	for name in ["a.txt", "b.md", ".hidden.txt", "sub/c.txt"] {
		expect_ok(write_file(path: f"{root}/{name}", data: "", replace: false).wait())?
	}

	all := GlobOptions(patterns: ["**/*.{txt,md}"])
	matches := expect_ok(glob(path: root, options: all.clone()))?
	expect_equal(matches.map(e => e.path.clone()), ["a.txt", "b.md", "sub/c.txt"])?
	(
		expect_fs_error(
			glob(
				path: root,
				options: GlobOptions(
					patterns: ["**/*.{txt,md}"],
					max_results: 2,
				),
			),
			Error("filesystem: limit exceeded", kind: "EOVERFLOW"),
		)?
	)
	(
		expect_fs_error(
			glob(path: root, options: GlobOptions(patterns: ["{a.txt,[}"])),
			Error("filesystem: invalid input", kind: "EINVAL"),
		)?
	)

	options := GlobOptions(patterns: ["*.txt"], exclude: ["sub/**"])
	entries := (
		expect_ok(
			glob(
				path: root,
				options: options.clone(),
				exclude: fn(
					entry PathEntry
				) Bool => entry.path == "missing.txt"
			)
		)?
	)
	expect_equal(entries.length(), 1)?
	expect_equal(entries[0].path, "a.txt")?
	expect_equal(options.patterns, ["*.txt"])?
}

test "ordinary filesystem misuse retains typed cases" {
	temporary := expect_ok(temporary("manuscript-errors-"))?
	directory := f"{temporary.path()}/directory"
	file := f"{temporary.path()}/file"
	_created := expect_ok(create_directory(path: directory, recursive: false))?
	_child := (
		expect_ok(
			write_file(
				path: f"{directory}/child",
				data: "x",
				replace: false,
			).wait()
		)?
	)
	_written := expect_ok(write_file(path: file, data: "abc", replace: false).wait())?
	(
		expect_fs_error(
			remove(path: directory, recursive: false),
			Error("filesystem: directory not empty", kind: "ENOTEMPTY"),
		)?
	)
	(
		expect_fs_error(
			list(path: file),
			Error("filesystem: invalid input", kind: "EINVAL"),
		)?
	)
	(
		expect_fs_error(
			read_file(path: directory).wait(),
			Error("filesystem: invalid input", kind: "EINVAL"),
		)?
	)
	(
		expect_fs_error(
			create_directory(path: file, recursive: false),
			Error("filesystem: already exists", kind: "EEXIST"),
		)?
	)

	var reader = expect_ok(open(file, OpenMode.Read, OpenOptions(permissions: 384)))?
	expect_fs_error(reader.write("x"), Error("I/O: invalid input", kind: "EINVAL"))?
	(
		expect_fs_error(
			reader.seek(offset: -1, origin: Seek.Start),
			Error("filesystem: invalid input", kind: "EINVAL"),
		)?
	)
	reader.close()?

	writer := expect_ok(open(file, OpenMode.Append, OpenOptions(permissions: 384)))?
	expect_fs_error(writer.read(1), Error("I/O: invalid input", kind: "EINVAL"))?
	(
		expect_fs_error(
			writer.read_file(),
			Error("filesystem: invalid input", kind: "EINVAL"),
		)?
	)
}

test "filesystem scoped temporary directories and bounded file reads" {
	var directory = ""
	var temporary = expect_ok(temporary("manuscript-stdlib-"))?
	directory = temporary.path()

	path := f"{directory}/data.txt"
	_written := (
		expect_ok(write_file(path: path, data: "hello", replace: false).wait())?
	)
	(
		expect_equal(
			expect_ok(read_file(path: path, max_bytes: 5).wait())?,
			"hello".to_bytes(),
		)?
	)
	(
		expect_fs_error(
			read_file(path: path, max_bytes: 4).wait(),
			Error("filesystem: limit exceeded", kind: "EOVERFLOW"),
		)?
	)
	(
		expect_fs_error(
			write_file(path: path, data: "changed", replace: false).wait(),
			Error("filesystem: already exists", kind: "EEXIST"),
		)?
	)
	expect_equal((expect_ok(stat(path: path))?).size, 5)?
	expect_equal((expect_ok(list(path: directory))?).length(), 1)?

	opened := expect_ok(open(path, OpenMode.Read))?
	var input = expect_ok(opened.reader())?
	(
		expect_equal(
			(expect_ok(input.next())?) or panic("called get() on null"),
			"hello".to_bytes(),
		)?
	)
	temporary.close()?
	(
		expect_fs_error(
			stat(path: directory),
			Error("filesystem: file or directory not found", kind: "ENOENT"),
		)?
	)
}

test "file handles positional I/O stream adapters and closed errors" {
	temporary := expect_ok(temporary("manuscript-handles-"))?
	path := f"{temporary.path()}/data.txt"
	_written := (
		expect_ok(
			write_file(path: path, data: "abcdef", replace: false).wait()
		)?
	)
	var handle = (
		expect_ok(
			open(path, OpenMode.ReadWrite, OpenOptions(permissions: 384))
		)?
	)
	(
		expect_equal(
			expect_ok(handle.read_at(offset: 2, max_bytes: 2))?,
			"cd".to_bytes(),
		)?
	)
	expect_ok(handle.write_at(offset: 1, data: "XY"))?

	_resized := expect_ok(handle.truncate(4))?
	expect_equal((expect_ok(handle.stat())?).size, 4)?

	_sought := expect_ok(handle.seek(offset: 0, origin: Seek.Start))?
	contents := expect_ok(read_all(input: handle.reader()?, max_bytes: null))?
	expect_equal(contents, "aXYd".to_bytes())?
	handle.close()?
}

test "empty paths are rejected instead of resolving to the working directory" {
	invalid Void! := error(cause: Error("filesystem: invalid input", kind: "EINVAL"))
	expect_equal(remove(path: "", recursive: true), invalid)?
	expect_equal(create_directory(path: "", recursive: true), invalid)?
	expect_equal(write_file(path: "", data: "x", replace: true).wait(), invalid)?

	match stat(path: "") {
		ok(_) => return fail("stat empty path")
		error(cause) => {
			expect_equal(cause, Error("filesystem: invalid input", kind: "EINVAL"))?
		}
	}
}

test "rename and copy failures name source and destination" {
	temporary := expect_ok(temporary("manuscript-pair-"))?
	root := temporary.path()
	from := f"{root}/missing"
	to := f"{root}/target"
	expected := f"filesystem: file or directory not found: {from} -> {to}"

	match rename(from, to) {
		ok(_) => return fail("rename of a missing file succeeded")
		error(cause) => expect_equal(cause.message, expected)?
	}

	match copy(from, to) {
		ok(_) => return fail("copy of a missing file succeeded")
		error(cause) => expect_equal(cause.message, expected)?
	}
}
// expect-exit: 0
// expect-tests: passed=6 failed=0
