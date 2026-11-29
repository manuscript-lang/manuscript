// conform: tags=records,closures,interfaces
// conform: phase=test
import (
	parse_cidr, parse_ip from "@std/net/ip.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

type Point {
	x Int
	y String
}

enum Choice {
	Empty
	Tagged(value Int)
}

interface Showable {
	fn show() String
}

type Label {
	text String
}

fn Label.show() String {
	return self.text.clone()
}

fn add_one(n Int) Int {
	return n + 1
}

test "structural hash works on records and enums" {
	p1 := Point(x: 1, y: "a")
	p2 := Point(x: 1, y: "a")
	p3 := Point(x: 2, y: "a")
	expect_equal(p1.hash(), p2.hash())?
	expect_true(p1.hash() != p3.hash())?
	expect_equal(Choice.Empty.hash(), Choice.Empty.hash())?
	expect_equal(Choice.Tagged(7).hash(), Choice.Tagged(7).hash())?
	expect_true(Choice.Empty.hash() != Choice.Tagged(7).hash())?
}

test "clone works on function values, closures, data externs, and interfaces" {
	f := add_one
	f_copy := f.clone()
	expect_equal(f_copy(4), 5)?

	base := 10
	inc := fn(n Int) => n + base
	inc_copy := inc.clone()
	expect_equal(inc_copy(3), 13)?

	ip := parse_ip("127.0.0.1")?
	expect_equal(ip.clone().to_string(), "127.0.0.1")?

	cidr := parse_cidr("10.1.2.3/8")?
	expect_equal(cidr.clone().to_string(), "10.0.0.0/8")?

	s Showable := Label(text: "hi")
	expect_equal(s.clone().show(), "hi")?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
