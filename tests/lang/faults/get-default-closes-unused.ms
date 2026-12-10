// conform: tags=testing,tier-io
// conform: phase=test
import (
	Closeable from "@std/core.ms",
	append_file, read_file, temporary from "@std/os/fs.ms",
	expect_equal, expect_ok from "@std/test/test.ms",
)

type Door {
	id Int
	log String
}

fn move Door.close() Void! {
	void append_file(self.log, f"{self.id},").wait()
}

fn logged(path &String) String {
	read := read_file(path).wait()
	if bytes := read { return bytes.decode_utf8() or "" }

	return ""
}

fn present(log &String) Int {
	held Door? := Door(1, log.clone())
	door := held or Door(2, log.clone())
	return door.id
}

fn absent(log &String) Int {
	held Door? := null
	door := held or Door(3, log.clone())
	return door.id
}

fn named(log &String) Int {
	held Door? := Door(4, log.clone())
	spare := Door(5, log.clone())
	door := held or spare
	return door.id + 8
}

test "an unused default is never built" {
	tmp := expect_ok(temporary("ms-log-"))?
	log := f"{tmp.path()}/log"
	expect_equal(present(log.clone()), 1)?
	expect_equal(logged(log.clone()), "1,")?
}

test "a used default closes with its binding" {
	tmp := expect_ok(temporary("ms-log-"))?
	log := f"{tmp.path()}/log"
	expect_equal(absent(log.clone()), 3)?
	expect_equal(logged(log.clone()), "3,")?
}

test "a named default stays with its binding and closes with the call" {
	tmp := expect_ok(temporary("ms-log-"))?
	log := f"{tmp.path()}/log"
	expect_equal(named(log.clone()), 12)?
	expect_equal(logged(log.clone()), "4,5,")?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
