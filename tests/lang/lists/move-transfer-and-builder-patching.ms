// conform: tags=lists,stdlib-testing,testing,strings,tier-stdlib
// conform: phase=test,parse
import (
	BytesBuilder from "@std/bytes.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

type Node {
	name String
}

test "append_all moves elements that are not clonable" {
	var nodes = [Node(name: "a")]
	nodes.append_all([Node(name: "b"), Node(name: "c")])
	expect_equal(nodes.length(), 3)?
	expect_equal(nodes[2].name, "c")?
}

test "drain moves a range out and closes the gap" {
	var xs = [1, 2, 3, 4, 5]
	taken := xs.drain(1, 3)
	expect_equal(taken, [2, 3])?
	expect_equal(xs, [1, 4, 5])?

	empty := xs.drain(1, 1)
	expect_true(empty.is_empty())?

	rest := xs.drain(0, 3)
	expect_equal(rest, [1, 4, 5])?
	expect_true(xs.is_empty())?
}

test "bytes and strings change owner" {
	text := "hello, ownership transfer across the inline limit"
	bytes := text.to_bytes().decode_utf8() or ""
	expect_equal(bytes, text)?

	round := bytes.to_bytes().decode_utf8() or ""
	expect_equal(round, text)?
	expect_equal("hi".to_string().to_bytes().length(), 2)?

	var bad = BytesBuilder()
	bad.append(255)
	expect_null_text(bad.build().decode_utf8())?
}

test "builder length, clear, reserve, get, set and view" {
	var out = BytesBuilder()
	out.reserve(32)
	out.append_uint32_le(0)
	out.append(104)
	out.append(105)
	out.set(0, 2)
	expect_equal(out.length(), 6)?
	expect_equal(out.get(0), 2)?
	expect_equal(out.get(out.length() - 1), 105)?
	expect_equal(out.view(4, 6).decode_utf8() or "", "hi")?
	out.clear()
	expect_equal(out.length(), 0)?
	for ignored in 0..40 { out.append(97) }

	text := out.drain().decode_utf8() or ""
	expect_equal(text.length(), 40)?
	expect_equal(out.length(), 0)?
}

test "append_all and full splice steal owned buffers cleanly" {
	var empty = List[Node]()
	empty.append_all([Node(name: "x"), Node(name: "y")])
	expect_equal(empty.length(), 2)?
	expect_equal(empty[0].name, "x")?
	expect_equal(empty[1].name, "y")?

	// Replacing all elements with a larger list takes the replacement buffer and
	// releases the old elements and backing storage without leaking.
	empty.splice(
		0,
		empty.length(),
		[
			Node(name: "a"), Node(name: "b"), Node(name: "c"), Node(name: "d"),
			Node(name: "e")
		],
	)
	expect_equal(empty.length(), 5)?
	expect_equal(empty[0].name, "a")?
	expect_equal(empty[4].name, "e")?

	// Replacing all elements when reserved capacity already fits still works cleanly.
	var reserved = List[Node](reserve: 16)
	reserved.append(Node(name: "old"))
	reserved.splice(0, 1, [Node(name: "new")])
	expect_equal(reserved.length(), 1)?
	expect_equal(reserved[0].name, "new")?

	// Inserting into an empty list allocates once and stores the value.
	var inserted = List[Node]()
	inserted.insert(0, Node(name: "first"))
	inserted.insert(0, Node(name: "zero"))
	expect_equal(inserted.length(), 2)?
	expect_equal(inserted[0].name, "zero")?
	expect_equal(inserted[1].name, "first")?
}

fn expect_null_text(value &String?) Void! {
	expect_true(value == null)?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
