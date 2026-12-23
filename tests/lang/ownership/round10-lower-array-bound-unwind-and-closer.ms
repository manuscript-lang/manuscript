// conform: tags=ownership,testing
// conform: phase=run
// Regression tests for Round 10 compiler lowering fixes:
// 1. Array[Res, N] and records containing Array[Res, N] close all resource elements and sibling fields
// 2. Bound interface method values with defaulted owned params (none, some, and unwinding default)
// 3. Call-free functions with slot-backed owned locals drop them on statement/terminator unwind
// 4. Closeable.close() borrowing self.field before faulting still drops self on unwind
import (
	panic from "@std/core.ms",
	expect_fault from "@std/test/test.ms",
)

type Token {
	id Int
	label String
}

fn move Token.close() Void! {
	print(f"closed {self.id}")
	return ok()
}

type ArrayHolder {
	items Array[Token, 2]
	extra Token
}

fn make_heap(tag &String) String => "heap_payload_longer_than_inline_cap_" + tag

fn check_array_close() Void {
	a Array[Token, 2] := [
		Token(id: 1, label: make_heap("a1")), Token(id: 2, label: make_heap("a2"))
	]
	print(a[0].id)

	h := ArrayHolder(
		items: [
			Token(id: 3, label: make_heap("a3")), Token(id: 4, label: make_heap("a4"))
		],
		extra: Token(id: 5, label: make_heap("a5")),
	)
	print(h.extra.id)
}

fn make_default_str() String => "hello_heap_default_string_" + "payload!"

fn panic_default_str() String {
	panic("second default boom")
}

interface Sink {
	fn take(s String = make_default_str()) UInt
	move fn take_two(a String = make_default_str(), b String = panic_default_str()) UInt
}

type Holder {
	n UInt
	tag String
}

fn Holder.take(s String = make_default_str()) UInt => s.length() + self.n

fn move Holder.take_two(
	a String = make_default_str(), b String = panic_default_str()
) UInt => a.length() + b.length() + self.n

fn check_iface_bound_defaults() Void! {
	h Sink := Holder(n: 1, tag: make_heap("holder"))
	f := h.take
	print(f())
	print(f(make_heap("given")))

	g := h.take_two
	void expect_fault(() => { void g() })?
}

fn leak_map(i Int) Map[String, Int] {
	return {"a_heap_key_longer_than_inline_cap_123": 1, "b": 10 / i}
}

type Box {
	x Int
	s String
}

fn leak_box(b Box, i Int) Int {
	var local = b
	local.x = 1
	return 10 / i
}

fn check_call_free_unwind() Void! {
	void expect_fault(() => { void leak_map(0) })?
	void expect_fault(() => { void leak_box(Box(x: 0, s: make_heap("box")), 0) })?
}

fn read_str(s &String) UInt => s.length()

type FaultingDoor {
	log String
}

fn move FaultingDoor.close() Void! {
	void read_str(self.log)
	panic("door close boom")
}

fn check_closer_borrow_unwind() Void! {
	void expect_fault(
		() => {
			_d := FaultingDoor(log: make_heap("door"))
		}
	)?
}

fn main() Void! {
	check_array_close()
	check_iface_bound_defaults()?
	check_call_free_unwind()?
	check_closer_borrow_unwind()?
	print("ok")
}
