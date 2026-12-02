import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ownership from "./check.ms",
	check_ast from "@hir/check.ms",
	build_line_table from "@syntax/diag.ms",
	parse from "@syntax/parser.ms",
)

test "allows copyable scalars and elaborates exit drop for owned String" {
	src := """
		fn f() String {
			a := 10
			b := a
			c := a + b
			s := "hello"
			return s
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?

	// `s` was moved by `return s`, so exit_drops is empty.
	expect_equal(own.funcs[0].exit_drops.length(), 0)?
}

test "rejects use-after-move of owned String" {
	src := """
		fn eat(move text String) Int {
			return text.length()
		}

		fn bad() String {
			s := "hello"
			n := eat(s)
			return s
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 1)?
}

test "elaborates overwrite drop on var String reassignment" {
	src := """
		fn reassign() String {
			var s = "first"
			s = "second"
			return s
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?
	expect_equal(own.funcs[0].overwrite_drops.length(), 1)?
}

test "detects branch-conditional move and sets drop flag" {
	src := """
		fn eat(move text String) Int {
			return text.length()
		}

		fn branch(cond Bool) Void {
			s := "hello"
			if cond {
				n := eat(s)
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?
	expect_equal(own.funcs[1].exit_drops.length(), 1)?
	expect_true(own.funcs[1].exit_drops[0].conditional)?
}

test "rejects loop-carried move of outer owned String" {
	src := """
		fn eat(move text String) Int {
			return text.length()
		}

		fn bad_loop(n Int) Void {
			s := "hello"
			var i = 0
			while i < n {
				k := eat(s)
				i += 1
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 1)?
}

test "a move parameter takes its argument and rejects a later use" {
	src := """
		fn eat(move text String) Int {
			return text.length()
		}

		fn bad() Int {
			s := "hello"
			n := eat(s)
			print(s)
			return n
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 1)?
}

test "a borrowing parameter leaves its argument usable" {
	src := """
		fn peek(text String) Int {
			return text.length()
		}

		fn ok() Int {
			s := "hello"
			n := peek(s)
			print(s)
			return n
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?
}

test "a use after a move is reported at the move and names the later use" {
	src := "fn eat(move t String) Int {\n\treturn t.length()\n}\n\nfn bad() String {\n\ts := \"a\"\n\tn := eat(s)\n\treturn s\n}\n"
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [build_line_table(src)])
	expect_equal(own.diags.length(), 1)?
	expect_equal(
		own.diags[0].message,
		"`s` is moved here but used again at 8:12; a value has one owner, so move it only at its last use, or pass `s.clone()` if the original is still needed",
	)?
}

test "a binding from a bare name views the value and does not move it" {
	src := """
		fn view() String {
			s := "hello"
			t := s
			print(t)
			return s
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?
	expect_equal(own.funcs[0].exit_drops.length(), 0)?
}

test "moving a value while a binding of it is read later is rejected" {
	src := """
		fn eat(move text String) Int {
			return text.length()
		}

		fn bad() Int {
			var source = "hello"
			view := source
			n := eat(source)
			print(view)
			return n
		}

		fn fine() Int {
			var source = "hello"
			view := source
			print(view)
			return eat(source)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 1)?
	expect_true(
		own.diags[0].message.starts_with(
			"cannot move `source` while `view` borrows it"
		)
	)?
}

test "changing a list while a binding of it is read later is rejected" {
	src := """
		fn bad() Int {
			var xs = ["a"]
			ys := xs
			for i in [1, 2] {
				xs.append("b")
			}
			return ys.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 1)?
	expect_true(
		own.diags[0].message.starts_with(
			"cannot change `xs` while `ys` borrows it"
		)
	)?
}

test "a clone of a record leaves the original usable" {
	src := """
		type Span {
			file, start UInt32
		}

		fn take(move span Span) UInt32 {
			return span.start
		}

		fn go(move span Span) UInt32 {
			a := take(span.clone())
			b := take(span.clone())
			return take(span) + a + b
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?
}

test "a loop variable is a fresh value on every iteration" {
	src := """
		fn eat(move text String) Int {
			return text.length()
		}

		fn each(seeds List[String]) Int {
			var total = 0
			for s in seeds.clone() {
				total += eat(s)
			}
			return total
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?
}

test "a field of a borrowed parameter handed to a new owner needs a clone" {
	src := """
		type Slot {
			value String
		}

		type Box {
			text String
		}

		fn bad(slot Slot) Box {
			return Box(slot.value)
		}

		fn good(slot Slot) Box {
			return Box(slot.value.clone())
		}

		fn named(slot Slot) Int {
			text := slot.value
			return text.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 1)?
	expect_true(own.diags[0].message.starts_with("`slot.value` belongs to `slot`"))?
}

test "an element of a list used after the loop is borrowed" {
	src := """
		type Slot {
			value String
		}

		fn used_after() String {
			taken := [Slot("a")]
			var out = ""
			for s in taken {
				out = s.value
			}
			print(taken.length())
			return out
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 1)?
}

test "a closure must not move a capture nor return a part of one" {
	src := """
		type Job {
			name String
		}

		fn work(move j Job) Int {
			return j.name.length()
		}

		fn make() fn() Int {
			copy := Job("abc")
			return () => work(copy)
		}

		fn part(job Job) String {
			f := () => job.name
			return f()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 2)?
}

test "a closure result that is a part of its parameter needs a clone" {
	src := """
		type Person {
			name String
		}

		fn names(people List[Person]) Int {
			ns := people.map(p => p.name)
			return ns.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 1)?
}

test "a closure that outlives its statement takes its captures with it" {
	src := """
		fn keep(move f fn() Int) fn() Int {
			return f
		}

		fn bad() Int {
			s := "hello".clone()
			f := keep(() => s.length())
			print(s)
			return f()
		}

		fn borrowed(s String) fn() Int {
			return () => s.length()
		}

		fn fine() Int {
			s := "ok".clone()
			f := () => s.length()
			print(s)
			return f()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 2)?
}

test "a return ends the path: its field and the views of its value are fine" {
	src := """
		type Step {
			text String
			status Int
		}

		fn step() Step {
			return Step("a", 1)
		}

		fn run() String {
			var n = 0
			while n < 3 {
				res := step()
				if res.status == 1 { return res.text }
				n += 1
			}
			return ""
		}

		fn cut(move text String) String {
			lines := text.split("\\n")
			if lines.length() <= 3 { return text }
			return lines.join("")
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?
}

test "records the nodes that hand an owner on and the owner each local names" {
	src := """
		fn eat(move text String) Int {
			return text.length()
		}

		fn run() Int {
			s := "hello world, long enough to own"
			n := eat(s)
			return n
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?

	// `run` moves `s` once; `eat` hands `text.length()`'s receiver on by borrow.
	expect_equal(own.funcs[1].moves.length(), 1)?
	expect_equal(own.funcs[1].roots[0], 0)?
}
