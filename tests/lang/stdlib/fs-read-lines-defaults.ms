// conform: tags=testing,tier-io
// conform: phase=test
import (
	open, temporary, write_file from "@std/os/fs.ms",
	expect_equal, expect_error, expect_ok from "@std/test/test.ms",
)

test "reading lines without limits reads every line, and a limit still applies" {
	temporary := expect_ok(temporary("manuscript-read-lines-"))?
	path := f"{temporary.path()}/lines"
	expect_ok(write_file(path, "a\nb\nc\n").wait())?

	file := expect_ok(open(path))?
	lines := expect_ok(file.read_lines())?
	expect_equal(lines, ["a", "b", "c"])?

	limited := expect_ok(open(path))?
	cause := expect_error(limited.read_lines(null, 2))?
	expect_equal(cause.kind, "EOVERFLOW")?
}
