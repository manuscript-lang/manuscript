// conform: tags=testing,scope-cleanup,records,tier-core
// conform: phase=test
// A Closeable cursor returned by `.iterate()` must close on normal completion,
// break, return, fallible next() error, and unwind; a fallible next() error
// must also close outer resources in enclosing scopes.
import (
	Closeable, panic from "@std/core.ms",
	append_file, read_file, temporary from "@std/os/fs.ms",
	expect_contains, expect_equal, expect_error, expect_fault from "@std/test/test.ms",
)

type LogRes {
	tag, log String
}

fn move LogRes.close() Void! {
	append_file(self.log, f"close:{self.tag},").wait()?
}

type Cur {
	n, fail_at Int
	log String
}

fn move Cur.close() Void! {
	append_file(self.log, f"cur:{self.n},").wait()?
}

fn var Cur.next() Int?! {
	self.n += 1
	if self.n == self.fail_at {
		return error(Error(kind: "EIO", message: "next failed"))
	}
	if self.n > 4 { return ok(null) }

	return ok(self.n)
}

type Src {
	fail_at Int
	log String
}

fn Src.iterate() Cur => Cur(n: 0, fail_at: self.fail_at, log: self.log.clone())

fn read_log(log &String) String! {
	bytes := read_file(log).wait()?
	return ok(bytes.decode_utf8() or "")
}

fn case_normal(log &String) Int! {
	s := Src(fail_at: 99, log: log.clone())
	var sum = 0
	for x in s { sum += x }
	return ok(sum)
}

fn case_break(log &String) Int! {
	s := Src(fail_at: 99, log: log.clone())
	var sum = 0

	for x in s {
		sum += x
		if x == 2 { break }
	}

	return ok(sum)
}

fn case_return(log &String) Int! {
	s := Src(fail_at: 99, log: log.clone())
	for x in s {
		if x == 2 { return ok(x) }
	}
	return ok(0)
}

fn case_next_error(log &String) Int! {
	outer := LogRes(tag: "outer", log: log.clone())
	s := Src(fail_at: 3, log: log.clone())
	var sum = 0
	for x in s { sum += x }
	return ok(sum + outer.tag.length().to_int_wrapping())
}

fn case_panic(log &String) Int! {
	outer := LogRes(tag: "outer", log: log.clone())
	s := Src(fail_at: 99, log: log.clone())
	for x in s {
		if x == 2 { panic("loop boom") }
	}
	return ok(outer.tag.length().to_int_wrapping())
}

test "iterate cursor closes on normal, break, return, error, and panic with outer cleanup" {
	temp := temporary("iter-cursor-close-")?
	l1 := f"{temp.path()}/normal"
	expect_equal(case_normal(l1)?, 10)?
	expect_equal(read_log(l1)?, "cur:5,")?

	l2 := f"{temp.path()}/break"
	expect_equal(case_break(l2)?, 3)?
	expect_equal(read_log(l2)?, "cur:2,")?

	l3 := f"{temp.path()}/return"
	expect_equal(case_return(l3)?, 2)?
	expect_equal(read_log(l3)?, "cur:2,")?

	l4 := f"{temp.path()}/error"
	err := expect_error(case_next_error(l4))?
	expect_equal(err.message, "next failed")?
	expect_equal(read_log(l4)?, "cur:3,close:outer,")?

	l5 := f"{temp.path()}/panic"
	fault := expect_fault(() => { void case_panic(l5) })?
	expect_contains(fault, "loop boom")?
	expect_equal(read_log(l5)?, "cur:2,close:outer,")?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
