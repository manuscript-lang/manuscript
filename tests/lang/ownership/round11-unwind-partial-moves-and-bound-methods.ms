// conform: tags=ownership,closures,interfaces,faults,tier-core
// conform: phase=run
// Regression tests for Round 11 unwind partial-move tracking and bound-method lowering:
// 1. Non-resource record partial move + unwind does not double-free or leak unmoved fields
// 2. Closeable.close() moving self.field into list/map literal + unwind closes/drops only unmoved fields
// 3. Nested record (proj_len >= 2) partial move + unwind closes/drops only still-live leaves
// 4. Multi-field enum partial move + unwind closes/drops live fields and frees box once
// 5. Function value / bound method coerced to fn(var &T) -> R works without invalid opt MIR
// 6. Bound method (concrete and interface) coerced to fn(T) -> R drops moved argument
// 7. Consuming bound method whose receiver clone() panics unwinds cleanly releasing moved args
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

type StrPair {
	a String
	b String
}

fn take_str(s String) UInt64 => s.length()

fn check_non_res_partial_unwind() Void {
	p := StrPair(
		a: "non_res_first_heap_string_longer_than_inline_cap" + "!",
		b: "non_res_second_heap_string_longer_than_inline_cap" + "!",
	)
	_ := take_str(p.a)
	panic("3a")
}

type TwoPartRes {
	a Token
	b Token
	note String
}

fn move TwoPartRes.close() Void! {
	xs := [self.a]
	expect_equal(xs.length(), 1)?
	panic("3b_list")
}

type MapMoveRes {
	a Token
	b Token
	note String
}

fn move MapMoveRes.close() Void! {
	m := {"first": self.a}
	expect_equal(m.length(), 1)?
	panic("3b_map")
}

type Inner {
	t1 Token
	t2 Token
}

type Outer {
	inner Inner
	tag String
}

fn take_tok(t Token) Void {
	void t.close()
}

fn check_nested_record_unwind() Void {
	o := Outer(
		inner: Inner(
			t1: Token(id: 31, label: "nested_t1_heap_string_longer_than_inline_cap" + "!"),
			t2: Token(id: 32, label: "nested_t2_heap_string_longer_than_inline_cap" + "!"),
		),
		tag: "nested_outer_tag_heap_string_longer_than_inline_cap" + "!",
	)
	take_tok(o.inner.t1)
	panic("3d_rec")
}

enum Box {
	Pair(a Token, b Token)
	Single(c Token)
	Empty
}

fn check_alt_partial_unwind(fail Bool) Void {
	b Box := Box.Pair(
		Token(id: 41, label: "alt_a_heap_string_longer_than_inline_cap" + "!"),
		Token(id: 42, label: "alt_b_heap_string_longer_than_inline_cap" + "!"),
	)
	match b {
		Pair(a, keep_b) => {
			take_tok(a)
			if fail { panic("3d_alt") }
			take_tok(keep_b)
		}
		Single(c) => take_tok(c)
		Empty => { return }
	}
}

type StrBox {
	prefix String
}

fn StrBox.combined_len(s &String) UInt64 => self.prefix.length() + s.length()

interface Measurer {
	fn combined_len(s &String) UInt64
}

fn read_str(s &String) UInt64 => s.length()

fn check_var_and_move_fn_coercions() Void! {
	f_var fn(var &String) UInt64 := read_str
	var s = "var_coerced_heap_string_longer_than_inline_cap" + "!"
	expect_equal(f_var(s), 47)?

	box := StrBox(prefix: "pfx")
	b_var fn(var &String) UInt64 := box.combined_len
	expect_equal(b_var(s), 50)?

	b_move fn(String) UInt64 := box.combined_len
	expect_equal(b_move("moved_concrete_bound_arg_longer_than_inline_cap" + "!"), 51)?

	m Measurer := StrBox(prefix: "ifx")
	i_move fn(String) UInt64 := m.combined_len
	expect_equal(i_move("moved_iface_bound_arg_longer_than_inline_cap_12" + "!"), 51)?
}

type Bomb {
	payload String
}

fn Bomb.clone() Bomb {
	panic("clone_bomb")
}

fn move Bomb.eat(arg String) UInt64 => take_str(self.payload) + take_str(arg)

interface Eater {
	move fn eat(arg String) UInt64
}

fn trigger_concrete_clone_bomb() Void {
	b := Bomb(payload: "bomb_concrete_heap_string_longer_than_inline_cap" + "!")
	f := b.eat
	_ := f("bomb_arg_concrete_heap_string_longer_than_inline_cap" + "!")
}

fn trigger_iface_clone_bomb() Void {
	e Eater := Bomb(payload: "bomb_iface_heap_string_longer_than_inline_cap" + "!")
	f := e.eat
	_ := f("bomb_arg_iface_heap_string_longer_than_inline_cap" + "!")
}

fn trigger_list_closer() Void {
	r := TwoPartRes(
		a: Token(id: 11, label: "closer_a1_heap_string_longer_than_inline_cap" + "!"),
		b: Token(id: 12, label: "closer_b1_heap_string_longer_than_inline_cap" + "!"),
		note: "closer_note1_heap_string_longer_than_inline_cap" + "!",
	)
	void r.close()
}

fn trigger_map_closer() Void {
	r := MapMoveRes(
		a: Token(id: 21, label: "closer_a2_heap_string_longer_than_inline_cap" + "!"),
		b: Token(id: 22, label: "closer_b2_heap_string_longer_than_inline_cap" + "!"),
		note: "closer_note2_heap_string_longer_than_inline_cap" + "!",
	)
	void r.close()
}

fn main() Void! {
	void expect_fault(() => { check_non_res_partial_unwind() })?
	void expect_fault(() => { trigger_list_closer() })?
	void expect_fault(() => { trigger_map_closer() })?
	void expect_fault(() => { check_nested_record_unwind() })?
	void expect_fault(() => { check_alt_partial_unwind(true) })?
	check_var_and_move_fn_coercions()?
	void expect_fault(() => { trigger_concrete_clone_bomb() })?
	void expect_fault(() => { trigger_iface_clone_bomb() })?
	print("ok")
}
