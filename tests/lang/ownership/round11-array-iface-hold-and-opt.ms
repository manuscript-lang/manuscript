// conform: tags=ownership,optional,interfaces,tier-core
// conform: phase=run
// Regression tests for Round 11 compiler fixes:
// 1. Array[T, N] .length() does not move/leak the array or skip resource closers
// 2. Array[T, N] a[i] = v closes the overwritten resource element
// 3. Consuming MK_IFACE method clears res_live so a subsequent unwind does not double-close
// 4. hold parameter returning a const does not forget/leak a temporary argument
// 5. Partial move out of boxed opt<T> and borrowed opt<T>/opt<Interface> wrap do not leak
import (
	panic from "@std/core.ms",
	expect_equal, expect_fault from "@std/test/test.ms",
)

type Token {
	id Int
	label String
}

fn move Token.close() Void! {
	print(f"closed {self.id}")
	return ok()
}

interface Closer {
	move fn close() Void!
}

interface Shape {
	fn area() Int
}

type Sq {
	n Int
}

fn Sq.area() Int => self.n * self.n

DEFAULT_LIST := ["const_default_box_longer_than_inline_cap_123"]

fn pick(hold b &List[String], use_default Bool) &List[String] {
	if use_default { return DEFAULT_LIST }
	return b
}

type Node {
	v Int
	next Node?
}

fn take_shape(s &Shape?) Int {
	if s == null { return 0 }
	return s.area()
}

fn take_node(n &Node?) Int {
	if n == null { return 0 }
	return n.v
}

fn check_array_len_and_overwrite() Void! {
	a Array[Token, 2] := [
		Token(id: 1, label: "a_long_heap_string_for_leak_check"),
		Token(id: 2, label: "b_long_heap_string_for_leak_check"),
	]
	expect_equal(a.length(), 2)?

	var b Array[Token, 2] = [
		Token(id: 10, label: "c_long_heap_string_for_leak_check"),
		Token(id: 20, label: "d_long_heap_string_for_leak_check"),
	]
	b[0] = Token(id: 30, label: "e_long_heap_string_for_leak_check")
	expect_equal(b[0].id, 30)?

	var opt_arr Array[Token?, 2] = [
		Token(id: 40, label: "f_long_heap_string_for_leak_check"),
		null,
	]
	opt_arr[0] = null
}

fn close_then_panic() Void {
	c Closer := Token(id: 99, label: "iface_heap_payload_longer_than_inline_cap")
	void c.close()
	panic("after close")
}

fn check_iface_consume_unwind() Void! {
	void expect_fault(() => { close_then_panic() })?
}

fn check_hold_const_no_leak() Void! {
	x := pick(["temp_heap_box_longer_than_inline_cap_123" + "!"], true)
	expect_equal(x[0], DEFAULT_LIST[0])?
	y := pick(["temp_heap_box_second_longer_than_inline" + "!"], false)
	expect_equal(y[0].length(), 40)?
}

fn check_opt_boxed_and_iface_no_leak() Void! {
	head Node? := Node(v: 7, next: Node(v: 8, next: null))
	if head != null {
		rest := head.next
		expect_equal(take_node(rest), 8)?
	}
	expect_equal(take_node(Node(v: 5, next: null)), 5)?
	expect_equal(take_shape(Sq(n: 4)), 16)?
}

fn main() Void! {
	check_array_len_and_overwrite()?
	check_iface_consume_unwind()?
	check_hold_const_no_leak()?
	check_opt_boxed_and_iface_no_leak()?
	print("ok")
}
