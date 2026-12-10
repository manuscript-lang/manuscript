// conform: tags=testing,tier-io
// conform: phase=test
import (
	Closeable from "@std/core.ms",
	append_file, read_file, temporary, write_file from "@std/os/fs.ms",
	expect_equal, expect_fault, expect_value from "@std/test/test.ms",
)

type Resource {
	id Int
	path String
}

fn move Resource.close() Void! {
	append_file(self.path, f"{self.id},").wait()?
}

interface Observer {
	fn observe(value &Resource?) Bool
}

type Reader {
	tag Int
}

fn Reader.observe(value &Resource?) Bool => value != null

fn log_text(path &String) String! {
	bytes := read_file(path).wait()?
	return ok(expect_value(bytes.decode_utf8())?)
}

test "interface reader closes intact temporary wrapper" {
	directory := temporary("iface-wrapper-")?
	path := f"{directory.path()}/log"
	write_file(path, "").wait()?

	reader Observer := Reader(1)
	expect_equal(reader.observe(Resource(1, path.clone())), true)?
	expect_equal(log_text(path)?, "1,")?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
