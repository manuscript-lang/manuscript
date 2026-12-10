// conform: tags=testing,tier-io
// conform: phase=test
import (
	Closeable from "@std/core.ms",
	append_file, read_file, temporary, write_file from "@std/os/fs.ms",
	expect_equal, expect_value from "@std/test/test.ms",
)

type Marker {
	id Int
	path String
}

fn move Marker.close() Void! {
	append_file(self.path, f"{self.id},").wait()?
	self.path = "closed"
}

fn log_text(path &String) String! {
	bytes := read_file(path).wait()?
	return ok(expect_value(bytes.decode_utf8())?)
}

fn default_resource(path &String) Int {
	fallback := Marker(5, path.clone())
	missing Marker? := null
	return (missing or fallback).id
}

test "a resource given as the default of `or` moves into the result and closes once" {
	directory := temporary("optional-argument-")?
	path := f"{directory.path()}/log"
	write_file(path, "").wait()?
	expect_equal(default_resource(path), 5)?
	expect_equal(log_text(path)?, "5,")?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
