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
	append_file(self.log, f"{self.id},").wait()?
}

fn first[T](hold rows &List[List[T]]) &List[T] {
	return rows[0]
}

fn logged(path &String) String {
	if bytes := read_file(path).wait() { return bytes.decode_utf8() or "" }
	return ""
}

fn break_borrowed(log &String) Void! {
	rows := [[Door(1, log.clone()), Door(2, log.clone())]]

	for door in first(rows) {
		expect_equal(door.id, 1)?
		break
	}

	expect_equal(logged(log.clone()), "")?
	expect_equal(rows[0][1].id, 2)?
}

fn return_borrowed(rows &List[List[Door]]) Int {
	for door in first(rows) {
		return door.id
	}
	return -1
}

fn use_after_return(log &String) Void! {
	rows := [[Door(1, log.clone()), Door(2, log.clone())]]
	expect_equal(return_borrowed(rows), 1)?
	expect_equal(logged(log.clone()), "")?
	expect_equal(rows[0][1].id, 2)?
}

test "break from a borrowed helper loop leaves resources with their owner" {
	tmp := expect_ok(temporary("ms-borrow-loop-"))?
	log := f"{tmp.path()}/log"
	break_borrowed(log.clone())?
	expect_equal(logged(log.clone()), "2,1,")?
}

test "return from a borrowed helper loop leaves resources with their owner" {
	tmp := expect_ok(temporary("ms-borrow-loop-"))?
	log := f"{tmp.path()}/log"
	use_after_return(log.clone())?
	expect_equal(logged(log.clone()), "2,1,")?
}

test "a helper called with a temporary owner keeps its result alive" {
	var total = 0
	for number in first([[1, 2], [3, 4]]) {
		total += number
	}
	expect_equal(total, 3)?
}

fn fail() Void! {
	return error(Error("stop"))
}

fn try_borrowed(rows &List[List[Door]]) Void! {
	for door in first(rows) {
		expect_equal(door.id, 1)?
		fail()?
	}
}

fn use_after_try(log &String) Void! {
	rows := [[Door(1, log.clone()), Door(2, log.clone())]]
	expect_equal(try_borrowed(rows).is_error(), true)?
	expect_equal(logged(log.clone()), "")?
	expect_equal(rows[0][1].id, 2)?
}

test "try out of a borrowed helper loop leaves resources with their owner" {
	tmp := expect_ok(temporary("ms-borrow-loop-"))?
	log := f"{tmp.path()}/log"
	use_after_try(log.clone())?
	expect_equal(logged(log.clone()), "2,1,")?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
