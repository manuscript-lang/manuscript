// conform: tags=testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	open, temporary, write_file from "@std/os/fs.ms",
	expect_equal, expect_error, expect_ok from "@std/test/test.ms",
)

test "owned file lines preserve CR LF empty Unicode and NUL semantics" {
	dir := expect_ok(temporary("line-terminators-"))?
	inputs := ["", "\n", "\n\n", "\r", "a\r\r\nb\r", "é\u{0}\n🙂\r"]
	expected List[List[String]] := [
		[], [""], ["", ""], ["\r"], ["a\r", "b\r"], ["é\u{0}", "🙂\r"]
	]

	for i in 0..inputs.length() {
		path := f"{dir.path()}/input-{i}"
		expect_ok(write_file(path, inputs[i]).wait())?

		file := expect_ok(open(path))?
		expect_equal(expect_ok(file.read_lines())?, expected[i])?

		limited := expect_ok(open(path))?
		expect_equal(
			expect_ok(limited.read_lines(null, expected[i].length()))?, expected[i]
		)?

		zero := expect_ok(open(path))?

		if inputs[i].is_empty() {
			expect_equal(expect_ok(zero.read_lines(null, 0))?, [])?
		} else {
			expect_equal(expect_error(zero.read_lines(null, 0))?.kind, "EOVERFLOW")?
		}
	}
}

test "invalid UTF8 precedes line limit rejection" {
	dir := expect_ok(temporary("line-invalid-"))?
	path := f"{dir.path()}/input"
	expect_ok(write_file(path, Bytes([255, 10])).wait())?

	file := expect_ok(open(path))?
	expect_equal(expect_error(file.read_lines(null, 0))?.kind, "EBADMSG")?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
