// conform: tags=testing,tier-core
// conform: phase=test
import expect_equal, expect_fault from "@std/test/test.ms"

type Pair {
	name String
	n Int
}

fn joined(a Array[String, 3]) String {
	var out = ""
	for s in a {
		out = out + s
	}
	return out
}

test "an array of Strings is read, replaced and walked in place" {
	var a Array[String, 3] = ["a" + "1", "b" + "2", "c" + "3"]
	a[1] = "x" + "y"
	expect_equal(a[1], "xy")?
	expect_equal(a.length(), 3)?
	expect_equal(joined(a), "a1xyc3")?
}

test "an array of records replaces an element and drops the old one" {
	var ps Array[Pair, 2] = [Pair(name: "p" + "1", n: 1), Pair(name: "q" + "2", n: 2)]
	ps[0] = Pair(name: "r" + "3", n: 9)
	expect_equal(ps[0].name, "r3")?
	expect_equal(ps[1].n, 2)?
}

fn make(n Int) Array[String, 2] {
	return [n.to_string() + "a", n.to_string() + "b"]
}

fn pass_on(n Int) Array[String, 2] {
	a := make(n)
	return a
}

fn pairs() Array[Pair, 2] => [Pair(name: "p" + "1", n: 1), Pair(name: "q" + "2", n: 2)]

test "a function returns an array into the caller's storage" {
	m := pass_on(7)
	expect_equal(m[0], "7a")?
	expect_equal(m[1], "7b")?
	expect_equal(pairs()[1].name, "q2")?
}

test "an index past the length faults" {
	a Array[String, 2] := ["a" + "1", "b" + "2"]
	i := 2
	message := expect_fault(() => print(a[i]))?
	expect_equal(message.contains("out of range"), true)?
}

test "clone copies every element and the copies are independent" {
	a Array[String, 2] := ["a" + "1", "b" + "2"]
	var b = a.clone()
	b[0] = "z" + "z"
	expect_equal(a[0], "a1")?
	expect_equal(b[0], "zz")?
	expect_equal(b[1], "b2")?
}

test "a closure borrows an array" {
	a Array[String, 2] := ["a" + "1", "b" + "2"]
	f := () => a.length()
	expect_equal(f(), 2)?
}
