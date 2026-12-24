// conform: tags=ownership,tier-core
// conform: phase=test
// ms: allow_effect ffi

import (
	CFn, ConstPtr, Ptr, c_memory, c_size from "@std/c.ms",
	expect_equal, expect_false, expect_fault from "@std/test/test.ms",
)

// Bug 1: partial move of an enum field inside a struct while a sibling field stays
// live.
enum PartialE {
	Pair(a, b String)
	One(x String)
	Empty
}

type WrapE {
	e PartialE
	other String
}

fn take_str(s String) UInt {
	return s.length()
}

fn run_partial_enum(mode Int) String {
	var init = PartialE.Empty

	if mode == 1 {
		init = PartialE.Pair(
			"aaaaaaaaaaaaaaaaaaaa" + "bbbbbbbbbbbbbbbbbbbb",
			"cccccccccccccccccccc" + "dddddddddddddddddddd"
		)
	} else if mode == 2 {
		init = PartialE.One("11111111111111111111" + "22222222222222222222")
	}

	w := WrapE(e: init, other: "eeeeeeeeeeeeeeeeeeee" + "ffffffffffffffffffff")
	var moved UInt = 0

	match w.e {
		Pair(a, _) => { moved = take_str(a) }
		One(x) => { moved = take_str(x) }
		Empty => void
	}

	return f"{moved}:{w.other}"
}

fn run_partial_enum_refill(cond Bool) String {
	var init = PartialE.Empty
	if cond {
		init = PartialE.Pair(
			"aaaaaaaaaaaaaaaaaaaa" + "bbbbbbbbbbbbbbbbbbbb",
			"cccccccccccccccccccc" + "dddddddddddddddddddd"
		)
	}

	var w = WrapE(e: init, other: "gggggggggggggggggggg" + "hhhhhhhhhhhhhhhhhhhh")

	match w.e {
		Pair(a, _) => { void take_str(a) }
		One(x) => { void take_str(x) }
		Empty => void
	}

	w.e = PartialE.Empty
	return w.other
}

test "partial move of enum field inside struct with live sibling" {
	expect_equal(run_partial_enum(1), "40:eeeeeeeeeeeeeeeeeeeeffffffffffffffffffff")?
	expect_equal(run_partial_enum(2), "40:eeeeeeeeeeeeeeeeeeeeffffffffffffffffffff")?
	expect_equal(run_partial_enum(0), "0:eeeeeeeeeeeeeeeeeeeeffffffffffffffffffff")?
	expect_equal(
		run_partial_enum_refill(true), "gggggggggggggggggggghhhhhhhhhhhhhhhhhhhh"
	)?
	expect_equal(
		run_partial_enum_refill(false), "gggggggggggggggggggghhhhhhhhhhhhhhhhhhhh"
	)?
}

// Bug 2: sub-field and var-parameter pointer aliasing in opt_lastuse and opt_copyelim.
type ViewBox {
	view &String
}

type OuterBox {
	box ViewBox
}

fn set_view(var box &ViewBox, hold s &String) Void {
	box = ViewBox(view: s)
}

fn attach_via_var_param(var outer &OuterBox, hold s &String) Void {
	set_view(outer.box, s)
}

test "opt_lastuse and opt_copyelim preserve borrows through sub-fields and var params" {
	empty := ""
	var outer = OuterBox(box: ViewBox(view: empty))
	s := "aaaaaaaaaaaaaaaaaaaa" + "bbbbbbbbbbbbbbbbbbbb"
	set_view(outer.box, s)

	s2 := s.clone()
	clobber := "ZZZZZZZZZZZZZZZZZZZZ" + "YYYYYYYYYYYYYYYYYYYY"
	expect_equal(take_str(s2), 40)?
	expect_equal(outer.box.view, "aaaaaaaaaaaaaaaaaaaabbbbbbbbbbbbbbbbbbbb")?
	expect_equal(clobber.length(), 40)?

	var outer2 = OuterBox(box: ViewBox(view: empty))
	s3 := "11111111111111111111" + "22222222222222222222"
	attach_via_var_param(outer2, s3)

	s4 := s3.clone()
	clobber2 := "XXXXXXXXXXXXXXXXXXXX" + "WWWWWWWWWWWWWWWWWWWW"
	expect_equal(take_str(s4), 40)?
	expect_equal(outer2.box.view, "1111111111111111111122222222222222222222")?
	expect_equal(clobber2.length(), 40)?
}

// Bug 3: opt_loop_checks must not eliminate checked ops in loop header under body-only
// iv <= hi - 1.
test "opt_loop_checks preserves header overflow and bounds checks on exit iteration" {
	void expect_fault(
		() => {
			hi := 9223372036854775807
			var i = hi - 2
			while (i | ((i + 1) & 0)) < hi {
				i += 1
			} }
	)?

	void expect_fault(
		() => {
			xs List[UInt] := [10, 20, 30]
			var i UInt = 0
			var sum UInt = 0

			while (i | (xs[i] & 0)) < 3 {
				sum += xs[i]
				i += 1

			} void sum
		}
	)?
}

// Bug 4: faulting native methods must unwind immediately instead of executing
// subsequent code.
test "faulting native String and Float methods unwind immediately" {
	var ran = false

	void expect_fault(
		() => {
			void "hello".view(0, 99)
			ran = true
		}
	)?

	expect_false(ran)?

	void expect_fault(
		() => {
			void (1.0).to_fixed(-1)
			ran = true
		}
	)?

	expect_false(ran)?

	void expect_fault(
		() => {
			void (1.0).to_precision(0)
			ran = true
		}
	)?

	expect_false(ran)?

	void expect_fault(
		() => {
			void (1.0).to_exponential(-1)
			ran = true
		}
	)?

	expect_false(ran)?

	void expect_fault(
		() => {
			void "abcd".repeat(1000000000000)
			ran = true
		}
	)?

	expect_false(ran)?
}

// Bug 5: Array[Ptr[T]?, N] / Array[ConstPtr[T]?, N] / Array[CFn[...], N] must lower as
// inline C arrays.
extern type PtrArrayHolder {
	ptrs Array[Ptr[Int32]?, 4]
	tag Int32
}

test "Array of C pointers and CFn lowers as inline C array" {
	expect_equal(c_size[Array[Ptr[Int32]?, 4]](), 32)?
	expect_equal(c_size[Array[ConstPtr[Int32]?, 4]](), 32)?
	expect_equal(c_size[Array[CFn[fn(Int32) Int32], 4]](), 32)?
	expect_equal(c_size[PtrArrayHolder](), 40)?

	arr_mem := c_memory[Array[Ptr[Int32]?, 4]](1)?
	expect_equal(arr_mem.length(), 1)?

	var mem = c_memory[PtrArrayHolder](1)?
	h := mem.get(0)
	expect_equal(h.tag, 0)?
	mem[0] = PtrArrayHolder(ptrs: h.ptrs, tag: 77)

	back := mem.get(0)
	expect_equal(back.tag, 77)?
}
