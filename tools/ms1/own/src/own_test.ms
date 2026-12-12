import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ownership from "./check.ms",
	parking_funcs from "./park.ms",
	check_ast from "@hir/check.ms",
	HK_MATCH, HK_RETURN, HirModule from "@hir/hir.ms",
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

// The index of the function called `name`.
fn with_name(hir &HirModule, name &String) Int {
	for f in hir.funcs {
		if f.name == name { return f.id.to_int() }
	}
	return -1
}

// A call that may park is followed by a test of the cancel state; the locals live at it
// are what a cancelled task closes there.
test "a call that may park records the owners live at it" {
	src := """
		fn waits(g fn(Int) Int) Int {
			text := "held"
			got := g(1)
			return got + text.length()
		}

		fn relays(g fn(Int) Int) Int => waits(g)

		fn pure(x Int) Int => x
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	parks := parking_funcs(hir)
	expect_equal(parks[with_name(hir, "waits")], true)?
	expect_equal(parks[with_name(hir, "relays")], true)?
	expect_equal(parks[with_name(hir, "pure")], false)?

	own := check_ownership(hir)
	waits := own.funcs[with_name(hir, "waits")]
	expect_equal(waits.unwind_nodes.length(), 1)?
	expect_equal(waits.unwind_drops.length(), 1)?
	expect_equal(own.funcs[with_name(hir, "pure")].unwind_nodes.length(), 0)?
}

// An owner moved before the call is not closed at it.
test "a call that may park does not close what was moved" {
	src := """
		fn keep(s String) Int => s.length()

		fn waits(g fn(Int) Int) Int {
			text := "held"
			n := keep(text.clone())
			got := g(n)
			return got
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	waits := own.funcs[with_name(hir, "waits")]
	expect_equal(waits.unwind_nodes.length(), 1)?
	expect_equal(waits.unwind_drops.length(), 1)?
}

// A binding that a branch not taken never gave a value has nothing to close.
test "the close of a binding not taken is skipped" {
	src := """
		type Res {
			n Int
		}

		fn move Res.close() Void {
			void self.n
		}

		fn run(maybe Res?) Void {
			if r := maybe {
				r.close()
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_true(own.funcs[with_name(hir, "run")].skip_closes.length() >= 1)?
}

test "bound or-view cannot be moved without clone" {
	src := """
		type Box {
			s String
		}

		fn first_box(xs List[String]) Box {
			v := xs.first() or "none"
			return Box(v)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 1)?
	expect_true(own.diags[0].message.starts_with("`v` is a view of another value"))?
}

test "assigning list element to var or field requires clone" {
	src := """
		type Box {
			s String
		}

		fn last(xs List[String]) String {
			var best = ""
			best = xs[xs.length() - 1]
			return best
		}

		fn boxed(xs List[String]) Box {
			var b = Box("")
			b.s = xs[0]
			return b
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 2)?
	expect_true(
		own.diags[0].message.starts_with(
			"`xs[xs.length() - 1]` belongs to `xs`"
		)
	)?
	expect_true(own.diags[1].message.starts_with("`xs[0]` belongs to `xs`"))?
}

test "a borrow-returning function named like a module-prefixed one is shown as written" {
	src := """
		type Holder {
			items List[String]
		}

		fn mid__first(hold h Holder) &String {
			return h.items[0]
		}

		fn keep(h Holder) String {
			var s = mid__first(h)
			return s
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_true(own.diags.length() > 0)?
	expect_true(
		own.diags[0].message.starts_with(
			"`mid__first` returns a reference into"
		)
	)?
}

test "zero-local function still plans temp drops" {
	src := """
		fn use_list(xs List[Int]) Int => xs.length()

		fn run() Void {
			void use_list([1, 2, 3])
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?
	expect_true(own.funcs[with_name(hir, "run")].temp_nodes.length() >= 1)?
}

test "map get and list filter temporaries appear in temp_nodes" {
	src := """
		fn run(m Map[String, List[Int]], xs List[String]) Int {
			a := (m.get("k") or []).length()
			b := xs.filter(s => not s.is_empty()).length()
			return a + b
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?
	expect_true(own.funcs[with_name(hir, "run")].temp_nodes.length() >= 3)?
}

test "nullable wrap of a field is a view and is not dropped at exit" {
	src := """
		type Row {
			name String
		}

		fn use_wrapped() Int {
			r := Row("hello")
			o String? := r.name
			return (o or "").length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?
	expect_equal(own.funcs[0].exit_drops.length(), 1)?

	r_idx := (
		hir.funcs[0].local_names.find_index(n => n == "r") or 18446744073709551615
	).to_int_wrapping()
	expect_true(r_idx >= 0)?
	expect_equal(own.funcs[0].exit_drops[0].local_id.to_int(), r_idx)?
}

test "var-receiver bound method closure passes ownership check" {
	src := """
		type Counter {
			n Int
		}

		fn var Counter.bump() Int {
			self.n += 1
			return self.n
		}

		fn run() Int {
			var c = Counter(0)
			bump := c.bump
			return bump()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?
}

test "ok_or moves its owned nullable argument without double-dropping and rejects use after move" {
	good := """
		fn take_opt(move x String?) String! {
			var opt = x
			chosen := ok_or(opt, Error("missing"))?
			return ok(chosen)
		}
	"""
	good_hir := check_ast(parse(0, good))
	expect_equal(good_hir.diags.length(), 0)?

	good_own := check_ownership(good_hir, [], [good])
	expect_equal(good_own.diags.length(), 0)?
	expect_equal(good_own.funcs[0].exit_drops.length(), 0)?

	bad := """
		fn bad_opt(move x String?) String! {
			var opt = x
			chosen := ok_or(opt, Error("missing"))?
			if opt != null { return ok(chosen) }
			return ok(chosen)
		}
	"""
	bad_hir := check_ast(parse(0, bad))
	expect_equal(bad_hir.diags.length(), 0)?

	bad_own := check_ownership(bad_hir, [], [bad])
	expect_equal(bad_own.diags.length(), 1)?
}

test "ok_or of a fresh nullable has no premature temp drop while discarded ok_or drops" {
	src := """
		fn make() String? => "hi"

		fn take_fresh() String! {
			return ok_or(make(), Error("missing"))
		}

		fn discard_ok_or(move opt String?) Void {
			void ok_or(opt, Error("missing"))
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?
	expect_equal(own.funcs[with_name(hir, "take_fresh")].temp_nodes.length(), 0)?
	expect_equal(own.funcs[with_name(hir, "discard_ok_or")].temp_nodes.length(), 1)?
}

test "unwind_drops are emitted in reverse declaration order (LIFO)" {
	src := """
		fn waits(g fn() Int) Int {
			first := "a".clone()
			second := "b".clone()
			third := "c".clone()
			got := g()
			return got + first.length() + second.length() + third.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?

	fi := with_name(hir, "waits")
	waits := own.funcs[fi]
	expect_equal(waits.unwind_drops.length(), 3)?

	first_id := (
		hir.funcs[fi].local_names.find_index(n => n == "first") or 18446744073709551615
	).to_int_wrapping()
	second_id := (
		hir.funcs[fi].local_names.find_index(n => n == "second") or 18446744073709551615
	).to_int_wrapping()
	third_id := (
		hir.funcs[fi].local_names.find_index(n => n == "third") or 18446744073709551615
	).to_int_wrapping()
	expect_true(first_id >= 0 and second_id > first_id and third_id > second_id)?
	expect_equal(waits.unwind_drops[0].local_id.to_int(), third_id)?
	expect_equal(waits.unwind_drops[1].local_id.to_int(), second_id)?
	expect_equal(waits.unwind_drops[2].local_id.to_int(), first_id)?
}

test "parking_funcs marks functions with faulting view, scalar_at, and callback ops" {
	src := """
		fn str_view_fn(s String) String => s.view(0, 1)

		fn bytes_view_fn(b Bytes) Bytes => b.view(0, 1)

		fn scalar_at_fn(s String) Int => s.scalar_at(0)

		fn sort_cmp_fn(var xs List[Int]) Void {
			xs.sort((a, b) => 0)
		}

		fn map_update_fn(var m Map[String, Int]) Void {
			m.update("k", 0, v => v)
		}

		fn checked_add_fn(x Int) Int => x + 1

		fn leaf_fn(x Int) Int => x
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	parks := parking_funcs(hir)
	expect_equal(parks[with_name(hir, "str_view_fn")], true)?
	expect_equal(parks[with_name(hir, "bytes_view_fn")], true)?
	expect_equal(parks[with_name(hir, "scalar_at_fn")], true)?
	expect_equal(parks[with_name(hir, "sort_cmp_fn")], true)?
	expect_equal(parks[with_name(hir, "map_update_fn")], true)?
	expect_equal(parks[with_name(hir, "checked_add_fn")], true)?
	expect_equal(parks[with_name(hir, "leaf_fn")], false)?
}

test "try on ref-returning call accepts fresh temporary and rejects borrowed place without duplicate" {
	src := """
		fn pass(hold r String!String) &String!String => r

		fn make() String!String => ok("ok")

		fn fresh_ok() String!String {
			s := pass(make())?
			return ok(s.clone())
		}

		fn relay(value String!String) String!String {
			text := value?
			return ok(text + "x")
		}

		fn again(value String!String) String!String {
			text := pass(value)?
			return ok(text.clone())
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 2)?
	expect_true(own.diags[0].message.starts_with("`value` is a borrow, so `?`"))?
	expect_true(
		own.diags[1].message.starts_with(
			"the result of `pass(..)` is a borrow of its arguments"
		)
	)?
}

test "match binding from owned temporary can be moved" {
	src := """
		fn next() String?! => ok("msg")

		fn take(move s String) Void {
			void s
		}

		fn run() Void! {
			match next()? {
				msg => take(msg)
				null => return ok()
			}
			return ok()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?
}

test "ref-field record and list returns enforce hold and reject clone or mixed owners" {
	src := """
		type Cursor {
			items &List[String]
			at Int
		}

		fn make(names List[String]) Cursor {
			return Cursor(names, 0)
		}

		fn copy(hold names List[String]) Cursor {
			c := Cursor(names, 0)
			return c.clone()
		}

		fn mix(hold names List[String]) List[Cursor] {
			local := ["x"]
			var out = List[Cursor]()
			out.append(Cursor(names, 0))
			out.append(Cursor(local, 1))
			return out
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 4)?
	expect_true(
		own.diags[0].message.starts_with("a `&` result points into an argument")
	)?
	expect_true(
		own
		.diags[1]
		.message
		.starts_with(
			"a `&` result must be a part of a `hold` argument, but this body returns a new value"
		)
	)?
	expect_true(
		own.diags[2].message.starts_with(
			"a value with a `&` field looks at another value"
		)
	)?
	expect_true(
		own
		.diags[3]
		.message
		.starts_with(
			"a `&` result must be a part of a `hold` argument, but this body also puts a value it owns"
		)
	)?
}

test "trim views of map lookup, local, and closure param are rejected cleanly" {
	src := """
		fn of_map(values Map[String, String]) String {
			return values["k"].trim()
		}

		fn of_local() String {
			text := "  hi  "
			return text.trim()
		}

		fn of_closure(lines List[String]) List[String] {
			return lines.map(line => line.trim())
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 3)?
	expect_true(
		own.diags[0].message.starts_with(
			"the result is a part of `values`, so the signature must say `hold`"
		)
	)?
	expect_true(own.diags[1].message.starts_with("cannot return a view of `text`"))?
	expect_true(own.diags[2].message.starts_with("cannot return a view of `line`"))?
}

test "var taking ref-call or or-fallback reports once without duplicate held-borrow diag" {
	src := """
		fn r(hold s String) &String => s

		fn r_opt(hold s String) &String? => s

		fn reassign() Void {
			base := "base"
			var x = "own"
			x = r(base)
			void x
		}

		fn var_or(base String) String {
			var x = r_opt(base) or "d"
			return x
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 2)?
	expect_true(own.diags[0].message.starts_with("`r` returns a reference into `base`"))?
	expect_true(
		own.diags[1].message.starts_with(
			"`r_opt` returns a reference into `base`"
		)
	)?
}

test "nullable wrap of a field allows reading the field afterward without copy error" {
	src := """
		type Row {
			name String
		}

		fn use_wrapped() Int {
			r := Row("hello")
			o String? := r.name
			return (o or "").length() + r.name.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?
	expect_equal(own.funcs[0].exit_drops.length(), 1)?

	r_idx := (
		hir.funcs[0].local_names.find_index(n => n == "r") or 18446744073709551615
	).to_int_wrapping()
	expect_true(r_idx >= 0)?
	expect_equal(own.funcs[0].exit_drops[0].local_id.to_int(), r_idx)?
}

test "Map.get binding and Map.get or fallback are owned and dropped at exit" {
	src := """
		fn run() Int {
			var m = Map[String, String]()
			m.add("k", "val")
			got := m.get("k")
			a := m.get("k") or "fb"
			return (got or "").length() + a.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?

	got_idx := (
		hir.funcs[0].local_names.find_index(n => n == "got") or 18446744073709551615
	).to_int_wrapping()
	a_idx := (
		hir.funcs[0].local_names.find_index(n => n == "a") or 18446744073709551615
	).to_int_wrapping()
	expect_true(got_idx >= 0 and a_idx >= 0)?
	expect_true(own.funcs[0].exit_drops.any(d => d.local_id.to_int() == got_idx))?
	expect_true(own.funcs[0].exit_drops.any(d => d.local_id.to_int() == a_idx))?
}

test "lazy default parameter using ? checks against enclosing Result return type" {
	src := """
		fn failed_value() Int! {
			return error(Error("expected-default-error"))
		}

		fn stopped(var values List[Int], extra Int = failed_value()?) Int! {
			return ok(values.length() + extra)
		}

		fn call_default() Int! {
			var values = [1]
			return stopped(values)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?
}

test "match on move param moves scrutinee without exit drop at return" {
	src := """
		fn remap(move r String!String) String!String {
			match r {
				ok(value) => return ok(value)
				error(cause) => return error(cause)
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?

	fi := with_name(hir, "remap")
	facts := own.funcs[fi]
	r_id := (
		hir.funcs[fi].local_names.find_index(n => n == "r") or 18446744073709551615
	).to_int_wrapping()
	val_id := (
		hir.funcs[fi].local_names.find_index(n => n == "value") or 18446744073709551615
	).to_int_wrapping()
	cause_id := (
		hir.funcs[fi].local_names.find_index(n => n == "cause") or 18446744073709551615
	).to_int_wrapping()
	expect_true(r_id >= 0 and val_id >= 0 and cause_id >= 0)?
	expect_equal(facts.owner_locals[val_id], true)?
	expect_equal(facts.owner_locals[cause_id], true)?

	var r_drops_at_return = 0
	for site in facts.exit_drops {
		if (
			site.local_id.to_int() == r_id
			and hir.tags[site.hir_node.to_int()] == HK_RETURN
		) {
			r_drops_at_return += 1
		}
	}
	expect_equal(r_drops_at_return, 0)?
}

test "match on named local used after match keeps payload as view" {
	src := """
		fn peek(move r String!String) Int {
			var n = 0
			match r {
				ok(s) => n = s.length()
				error(e) => n = e.length()
			}
			match r {
				ok(s2) => return n + s2.length()
				error(e2) => return n + e2.length()
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?

	fi := with_name(hir, "peek")
	facts := own.funcs[fi]
	r_id := (
		hir.funcs[fi].local_names.find_index(n => n == "r") or 18446744073709551615
	).to_int_wrapping()
	s_id := (
		hir.funcs[fi].local_names.find_index(n => n == "s") or 18446744073709551615
	).to_int_wrapping()
	e_id := (
		hir.funcs[fi].local_names.find_index(n => n == "e") or 18446744073709551615
	).to_int_wrapping()
	s2_id := (
		hir.funcs[fi].local_names.find_index(n => n == "s2") or 18446744073709551615
	).to_int_wrapping()
	e2_id := (
		hir.funcs[fi].local_names.find_index(n => n == "e2") or 18446744073709551615
	).to_int_wrapping()
	expect_true(r_id >= 0 and s_id >= 0 and e_id >= 0 and s2_id >= 0 and e2_id >= 0)?
	expect_equal(facts.owner_locals[s_id], false)?
	expect_equal(facts.owner_locals[e_id], false)?
	expect_equal(facts.owner_locals[s2_id], true)?
	expect_equal(facts.owner_locals[e2_id], true)?

	var r_drops_at_return = 0
	for site in facts.exit_drops {
		if (
			site.local_id.to_int() == r_id
			and hir.tags[site.hir_node.to_int()] == HK_RETURN
		) {
			r_drops_at_return += 1
		}
	}
	expect_equal(r_drops_at_return, 0)?
}

test "match with mixed taking and fallthrough arms flags scrutinee and drops arm binding" {
	src := """
		fn mixed(move r String!String) Int {
			var n = 0
			match r {
				ok(s) => n = s.length()
				error(_) => n = 1
			}
			return n
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?

	fi := with_name(hir, "mixed")
	facts := own.funcs[fi]
	r_id := (
		hir.funcs[fi].local_names.find_index(n => n == "r") or 18446744073709551615
	).to_int_wrapping()
	scrut_id := (
		hir.funcs[fi].local_names.find_index(n => n == "__match_scrut")
		or 18446744073709551615
	).to_int_wrapping()
	s_id := (
		hir.funcs[fi].local_names.find_index(n => n == "s") or 18446744073709551615
	).to_int_wrapping()
	expect_true(r_id >= 0 and scrut_id >= 0 and s_id >= 0)?
	expect_equal(facts.owner_locals[s_id], true)?
	expect_equal(facts.needs_drop_flag[scrut_id], true)?

	var r_drops = 0
	for site in facts.exit_drops {
		if site.local_id.to_int() == r_id { r_drops += 1 }
	}
	expect_equal(r_drops, 0)?

	var match_moved = false
	for mn in facts.move_nodes {
		if hir.tags[mn.to_int()] == HK_MATCH { match_moved = true }
	}
	expect_true(match_moved)?

	var s_dropped_at_match = false
	for site in facts.exit_drops {
		if (
			site.local_id.to_int() == s_id
			and hir.tags[site.hir_node.to_int()] == HK_MATCH
		) {
			s_dropped_at_match = true
		}
	}
	expect_true(s_dropped_at_match)?
}

test "partial field move skips only moved field close and drops remaining live fields" {
	src := """
		type Door {
			id Int
		}

		fn move Door.close() Void! {
			void self.id
			return ok(void)
		}

		type Room {
			first Door
			second Door
			label String
		}

		fn take_second(move r Room) Door {
			return r.second
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?

	facts := own.funcs[with_name(hir, "take_second")]

	// Only `r.second`'s field-close sub-statement is skipped, not the whole `Room`
	// close.
	expect_equal(facts.skip_closes.length(), 1)?
	expect_true(not hir.scope_closes.contains(facts.skip_closes[0]))?

	// Remaining live non-copy fields (`r.label`, `r.first`) get field-place exit drops.
	expect_true(facts.exit_drops.length() >= 1)?
	expect_true(facts.place_parent.length() > 1)?
}

test "nested field move skips only the moved leaf close and drops remaining live fields" {
	src := """
		type Door {
			id Int
		}

		fn move Door.close() Void! {
			void self.id
			return ok(void)
		}

		type Yard {
			a Door
			b Door
		}

		type Manor {
			y Yard
			c Door
			name String
		}

		fn take_nested() Door {
			e := Manor(Yard(Door(1), Door(2)), Door(3), "manor")
			return e.y.b
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?

	facts := own.funcs[with_name(hir, "take_nested")]

	// Only `e.y.b`'s close is skipped; `e.c` and `e.y.a` remain active.
	expect_equal(facts.skip_closes.length(), 1)?
	expect_true(not hir.scope_closes.contains(facts.skip_closes[0]))?

	// Remaining live fields (`e.name`, `e.c`, `e.y.a`) get field-place exit drops.
	expect_true(facts.exit_drops.length() >= 1)?
}

test "conditional field move guards field close with a field drop flag" {
	src := """
		type Gate {
			id Int
		}

		fn move Gate.close() Void! {
			void self.id
			return ok(void)
		}

		type Yard {
			front Gate
			back Gate
		}

		fn keep_gate(move g Gate) Void {
			void g.id
		}

		fn maybe_back(flag Bool) Void {
			y := Yard(Gate(7), Gate(8))
			if flag {
				keep_gate(y.back)
			}
			keep_gate(y.front)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?

	facts := own.funcs[with_name(hir, "maybe_back")]

	// `y.front` is definitely moved (1 skipped close), `y.back` is ST_MAYBE (1 cond close).
	expect_equal(facts.skip_closes.length(), 1)?
	expect_equal(facts.cond_closes.length(), 1)?
	expect_equal(facts.move_nodes.length(), 1)?
}

test "partial field move before returning sibling field of closing record passes" {
	src := """
		type Gate {
			id Int
		}

		fn move Gate.close() Void {
			void self.id
		}

		type Yard {
			front Gate
			back Gate
		}

		fn keep_gate(move g Gate) Void {
			void g.id
		}

		fn maybe_back(flag Bool) Gate {
			y := Yard(Gate(7), Gate(8))
			if flag {
				keep_gate(y.back)
			}
			return y.front
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?
}

test "returning field of borrowed parameter through desugared return temp still errors" {
	src := """
		type Gate {
			id Int
		}

		fn move Gate.close() Void {
			void self.id
		}

		type Yard {
			front Gate
			back Gate
		}

		fn bad(y Yard) Gate {
			_other := Yard(Gate(1), Gate(2))
			return y.front
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 1)?
	expect_true(own.diags[0].message.starts_with("`y.front` belongs to `y`"))?
}

test "synthesized struct close helpers emit no exit_drops on close temps" {
	src := """
		interface Work {
			fn label() String
		}

		type Res {
			tag String
		}

		fn move Res.close() Void {
			void self.tag
		}

		type ListHolder {
			items List[Res]
			name String
		}

		fn ListHolder.label() String => return self.name

		type OptHolder {
			opt Res?
			name String
		}

		fn OptHolder.label() String => return self.name

		fn use_holders() String {
			w1 Work := ListHolder([Res("a")], "list")
			w2 Work := OptHolder(Res("b"), "opt")
			return w1.label() + w2.label()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?

	var checked = 0

	for f in hir.funcs {
		if not f.name.starts_with("__struct_close_") { continue }

		checked += 1

		for ff in own.funcs {
			if ff.fn_id == f.id {
				expect_equal(ff.exit_drops.length(), 0)?
				expect_equal(ff.overwrite_drops.length(), 0)?
			}
		}
	}

	expect_true(checked >= 2)?
}

test "closure capturing list or string for List.contains passes while real move still errors" {
	ok_src := """
		fn has_any(have, want List[String]) Bool => want.any(item => have.contains(item))
		fn has_str(xs List[String], needle String) Bool => xs.any(item => [item].contains(needle))
	"""
	ok_hir := check_ast(parse(0, ok_src))
	expect_equal(ok_hir.diags.length(), 0)?

	ok_own := check_ownership(ok_hir)
	expect_equal(ok_own.diags.length(), 0)?

	bad_src := """
		fn take(move s String) Void {
			void s
		}

		fn bad(xs List[String], needle String) Bool => xs.any(item => {
			void item
			take(needle)
			return true
		})
	"""
	bad_hir := check_ast(parse(0, bad_src))
	expect_equal(bad_hir.diags.length(), 0)?

	bad_own := check_ownership(bad_hir)
	expect_equal(bad_own.diags.length(), 1)?
	expect_true(bad_own.diags[0].message.contains("that captures it runs again"))?
}

test "returning an escaping bound method value does not self-overlap its capture" {
	src := """
		type Marker {
			id Int
			log String
		}

		fn move Marker.close() Void {
			void self.log
		}

		fn Marker.status() Int => self.id

		fn escaped(log String) fn() Int {
			value := Marker(id: 4, log: log.clone())
			return value.status
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?
}

test "copy-capturing closure local still gets an exit drop to free its heap env" {
	src := """
		fn count_below(xs List[Int], limit Int) Int {
			pred := (c Int) => c < limit
			var n = 0
			for x in xs {
				if pred(x) { n += 1 }
			}
			return n
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?

	fi := with_name(hir, "count_below")
	pred_id := (
		hir.funcs[fi].local_names.find_index(n => n == "pred") or 18446744073709551615
	).to_int_wrapping()
	expect_true(pred_id >= 0)?
	expect_true(own.funcs[fi].exit_drops.any(d => d.local_id.to_int() == pred_id))?
}

test "value-returned list of view records gets an exit drop to free its backing buffer" {
	src := """
		type Ref {
			name &String
		}

		fn refs(hold names List[String]) List[Ref] {
			var out = List[Ref]()
			for i in 0..names.length().to_int_wrapping() {
				out.append(Ref(names[i]))
			}
			return out
		}

		fn run() Int {
			names := ["abc", "def"]
			rs := refs(names)
			return rs[0].name.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?

	fi := with_name(hir, "run")
	rs_id := (
		hir.funcs[fi].local_names.find_index(n => n == "rs") or 18446744073709551615
	).to_int_wrapping()
	expect_true(rs_id >= 0)?
	expect_true(own.funcs[fi].exit_drops.any(d => d.local_id.to_int() == rs_id))?
}

test "synthesized list to_string accumulator gets overwrite and exit drops" {
	src := """
		fn run(xs List[Int]) Void {
			void f"{xs}"
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?

	fi := with_name(hir, "run")
	acc := (
		hir.funcs[fi].local_names.find_index(n => n.starts_with("__la_"))
		or 18446744073709551615
	).to_int_wrapping()
	expect_true(acc >= 0)?
	expect_true(own.funcs[fi].overwrite_drops.any(d => d.local_id.to_int() == acc))?
	expect_true(own.funcs[fi].exit_drops.any(d => d.local_id.to_int() == acc))?
}

test "calling a mutating method on a map element repeatedly leaves the map usable" {
	src := """
		fn run() Int {
			var groups = Map[Int, List[Int]]()
			groups[0] = [1]
			for i in 0..3 {
				groups[0].append(i)
			}
			groups[0].append(9)
			return groups.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.map(d => d.message.clone()), [])?
}
