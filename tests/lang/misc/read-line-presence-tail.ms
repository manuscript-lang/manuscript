// conform: tags=testing,tier-io
// conform: phase=test
import (
	ReadStream from "@std/io/io.ms",
	lines from "@std/io/steps.ms",
	from_bytes from "@std/io/streams.ms",
	OpenMode, OpenOptions, open, temporary, write_file from "@std/os/fs.ms",
	expect_equal, expect_false, expect_ok, expect_true from "@std/test/test.ms",
)

// A line read answers `String?`: an empty line is present, and only the end of the
// stream is none.
fn present(var input ReadStream[String]) Bool! {
	line := input.next()?
	return ok(line != null)
}

test "presence keeps empty CRLF lines and following text" {
	var input = lines(from_bytes("\r\nλ\nlast".to_bytes(), 2))
	expect_true(expect_ok(present(input))?)?
	expect_equal(input.next()?, "λ")?
	expect_true(expect_ok(present(input))?)?
	(expect_false(expect_ok(present(input))?)?)
	(expect_false(expect_ok(present(input))?)?)
}

test "presence retains limits" {
	var input = lines(from_bytes("abc\nx\n".to_bytes(), 2), 2)
	expect_true(present(input).is_error())?
}

test "presence and text reads share buffered consumption" {
	temporary := expect_ok(temporary("manuscript-presence-"))?
	path := f"{temporary.path()}/lines"
	_written := expect_ok(write_file(path, "\nλ\r\nlast").wait())?
	handle := expect_ok(open(path, OpenMode.Read, OpenOptions(permissions: 384)))?
	var input = lines(handle.reader()?)
	expect_true(expect_ok(present(input))?)?
	expect_equal(input.next()?, "λ")?
	expect_true(expect_ok(present(input))?)?
	(expect_false(expect_ok(present(input))?)?)
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
