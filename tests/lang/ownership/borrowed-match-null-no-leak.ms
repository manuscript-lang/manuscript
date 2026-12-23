// conform: tags=ownership,tier-stdlib
// conform: phase=test
import (
	promise from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	JsonValue, parse from "@std/data/json.ms",
	expect_equal, expect_error from "@std/test/test.ms",
)

enum Payload {
	Empty
	First(text String)
	Second(text String)
}

fn hold Payload.borrowed_text() &String? {
	return match self {
		First(t) => t
		Second(t) => t
		Empty => null
	}
}

fn hold Payload.borrowed_or_lit() &String {
	return match self {
		First(t) => t
		Second(t) => t
		Empty => "fallback-static-literal"
	}
}

fn owned_text(p &Payload) String? {
	res String? := match p {
		First(t) => t
		Second(t) => t
		Empty => null
	}
	return res.clone()
}

type JsonRec {
	name String
	tag String
}

enum RecNode {
	Leaf(name String)
	Link(name String, next RecNode?)
}

fn hold RecNode.next_node() &RecNode? {
	return match self {
		Link(_, n) => n
		Leaf(_) => null
	}
}

test "borrowed match returning null or literal does not clone-leak heap payloads" {
	for i in 0..4 {
		a := Payload.First(text: f"first-heap-string-payload-{i}")
		b := Payload.Second(text: f"second-heap-string-payload-{i}")
		c := Payload.Empty
		expect_equal(a.borrowed_text() or "", f"first-heap-string-payload-{i}")?
		expect_equal(b.borrowed_text() or "", f"second-heap-string-payload-{i}")?
		expect_equal(c.borrowed_text() == null, true)?
		expect_equal(a.borrowed_or_lit(), f"first-heap-string-payload-{i}")?
		expect_equal(c.borrowed_or_lit(), "fallback-static-literal")?
	}
}

test "owned match returning borrowed arm clones safely after source drops" {
	var saved String? = null
	if true {
		p := Payload.First(text: "owned-copy-heap-string-1234567890")
		saved = owned_text(p)
	}
	expect_equal(saved or "", "owned-copy-heap-string-1234567890")?
}

test "JsonValue.as_string and json.parse[Map[String, Rec]] do not leak strings" {
	raw := "{\"a\": {\"name\": \"ok1-1234567890123456\", \"tag\": \"t1-1234567890123456\"}}"
	doc := parse[JsonValue](raw)?
	a_obj := doc.get("a")
	expect_equal(a_obj != null, true)?
	if a_obj != null {
		nm := a_obj.get("name")
		expect_equal(nm != null, true)?
		if nm != null {
			expect_equal(nm.as_string() or "", "ok1-1234567890123456")?
		}
	}

	parsed := parse[Map[String, JsonRec]](raw)?
	expect_equal(parsed["a"].name, "ok1-1234567890123456")?
	expect_equal(parsed["a"].tag, "t1-1234567890123456")?
}

fn boom_default() String {
	panic("boom-default")
}

test "borrowed match returning boxed recursive optional stays leak-free" {
	n := RecNode.Link(
		name: "outer-heap-node-1234567890",
		next: RecNode.Leaf(name: "inner-heap-node-1234567890"),
	)
	child := n.next_node()
	expect_equal(child != null, true)?
	leaf := RecNode.Leaf(name: "leaf-heap-node-1234567890")
	expect_equal(leaf.next_node() == null, true)?
}

test "closure with panicking default for borrowed drop parameter builds and unwinds cleanly" {
	r := promise(
		() => {
			f := fn(x String, s &String = boom_default()) Int => (
				(x.length().to_int() or 0) + (s.length().to_int() or 0)
			)
			return ok(f("owned-arg-".repeat(8)))
		}
	).wait()
	_ := expect_error(r)?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
