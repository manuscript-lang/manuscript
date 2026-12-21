// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	Bytes from "@std/bytes.ms",
	PathLike, Writable from "@std/core.ms",
	env from "@std/os/env.ms",
	create_directory, read_file, write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	caller_site, fail from "@std/test/test.ms",
)

/*
Golden files: expected output kept in a file next to the test and compared by `expect_golden`.
Run the tests with `MS_UPDATE_GOLDEN=1` to write the actual output to the files instead of comparing,
review the changes in version control, then run again without it.
A missing golden file fails with a hint to update; it is created only when updating.
*/
fn updating() Bool {
	value := env("MS_UPDATE_GOLDEN")
	if value != null { return value != "" and value != "0" }

	return false
}

fn first_difference(expected, actual &String) String {
	want := expected.split("\n")
	got := actual.split("\n")
	var line UInt = 0

	while line < want.length() and line < got.length() {
		if want[line] != got[line] {
			return f"""
                line {line + 1}:
                  golden: {want[line]}
                  actual: {got[line]}
                """
		}

		line += 1
	}

	return f"line {line + 1}: golden has {want.length()} lines, actual has {got.length()}"
}

// Compares `actual`, text or bytes, with the golden file at `path`. Under
// `MS_UPDATE_GOLDEN=1` it rewrites the file instead. A mismatch names the file and the
// first differing line, or the first differing byte when either side is not UTF-8.
// ms: effect std.env.read
// ms: effect std.fs.read
// ms: effect std.fs.write
export fn expect_golden(
	path &PathLike, actual &Writable, site &String = caller_site()
) Void! {
	if updating() {
		create_directory(lexical_path(path.path_text()).dirname().text, true)?
		write_file(path, actual, replace: true).wait()?
		return ok()
	}

	stored := read_file(path).wait()
	if stored.is_error() {
		return fail(
			f"golden file {path.path_text()} is missing or unreadable; run with MS_UPDATE_GOLDEN=1 to create it",
			site,
		)
	}

	expected := stored.get()
	got := actual.view_bytes()
	if expected == got { return ok() }

	return fail(
		f"{path.path_text()} differs from the output at {difference(expected, got)}\nrun with MS_UPDATE_GOLDEN=1 to accept the output",
		site,
	)
}

// Where two contents first differ: the line, with both sides, when both are UTF-8 text;
// otherwise the byte offset.
fn difference(expected, actual &Bytes) String {
	want := expected.decode_utf8()
	got := actual.decode_utf8()
	if want != null and got != null { return first_difference(want, got) }

	var offset UInt = 0
	shared := expected.length().min(actual.length())
	while offset < shared and expected.get(offset) == actual.get(offset) {
		offset += 1
	}
	return f"byte {offset} (golden {expected.length()} bytes, actual {actual.length()})"
}
