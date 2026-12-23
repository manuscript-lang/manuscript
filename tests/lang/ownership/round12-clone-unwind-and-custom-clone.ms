// conform: tags=ownership
// conform: phase=test
import (
	promise from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	expect_equal, expect_error from "@std/test/test.ms",
)

// --- 1. Plain-field type with custom clone() must be invoked everywhere ---
type Counter {
	n Int
}

fn Counter.clone() Counter {
	return Counter(n: self.n + 1)
}

type CounterWrap {
	c Counter
}

fn dup_generic[T Clonable](x &T) T {
	return x.clone()
}

fn take_counter(c Counter) Int {
	return c.n
}

test "plain-field custom clone runs across generics, containers, closures, and arrays" {
	c := Counter(n: 10)
	expect_equal(c.clone().n, 11)?
	expect_equal(dup_generic(c).n, 11)?

	// Copy-use must invoke Counter.clone() and opt_own must not elide it
	c2 := c
	expect_equal(c2.n, 11)?
	expect_equal(take_counter(c.clone()), 11)?
	expect_equal(c.n, 10)?

	// List[Counter].clone() must not memcpy via buf_is_plain
	xs := [Counter(n: 1), Counter(n: 2)]
	xs2 := xs.clone()
	expect_equal(xs2[0].n, 2)?
	expect_equal(xs2[1].n, 3)?

	// Array[Counter, 2].clone() must call Counter.clone()
	arr Array[Counter, 2] := [Counter(n: 5), Counter(n: 6)]
	arr2 := arr.clone()
	expect_equal(arr2[0].n, 6)?
	expect_equal(arr2[1].n, 7)?

	// Array fill Array[Counter, 3](fill: val) clones Counter for the first 2 slots
	filled := Array[Counter, 3](fill: Counter(n: 20))
	expect_equal(filled[0].n, 21)?
	expect_equal(filled[1].n, 21)?
	expect_equal(filled[2].n, 20)?

	// Map[String, Counter].clone() must use custom TypeDesc slot_copy
	m := {"a": Counter(n: 30)}
	m2 := m.clone()
	expect_equal(m2["a"].n, 31)?

	// Borrowed lookup on Map[Counter, Int] must not clone the key or slot
	km := {Counter(n: 1): 100}
	expect_equal(km[Counter(n: 1)], 100)?
	expect_equal(km.get_or(Counter(n: 1), 0), 100)?

	// Record and Option wrappers containing plain custom-clone type
	w := CounterWrap(c: Counter(n: 40))
	w2 := w.clone()
	expect_equal(w2.c.n, 41)?

	opt Counter? := Counter(n: 50)
	opt2 := opt.clone()
	expect_equal((opt2 or Counter(n: 0)).n, 51)?

	// Escaping closure capturing Counter and cloning the closure
	f := escape_int_fn(() => c.n)
	f2 := f.clone()
	expect_equal(f(), 11)?
	expect_equal(f2(), 12)?

	// Keep c alive past f creation so f clones c (and last-use move does not clone)
	expect_equal(take_counter(c), 10)?
}

fn escape_int_fn(move f fn() Int) fn() Int {
	return f
}

fn run_esc_closure_boom() Int! {
	s := "cap-str-".repeat(8)
	b := BoomClone(tag: "cap-boom-".repeat(8), boom: true)
	f := escape_int_fn(
		() => (s.length().to_int() or 0) + (b.tag.length().to_int() or 0)
	)
	return ok(f() + (s.length().to_int() or 0) + (b.tag.length().to_int() or 0))
}

// --- 2-7. Panicking custom clone() unwind cleanup ---
type BoomClone {
	tag String
	boom Bool
}

fn BoomClone.clone() BoomClone {
	if self.boom {
		panic("boom-clone")
	}
	return BoomClone(tag: self.tag.clone(), boom: self.boom)
}

test "panicking Array[T, N].clone() frees earlier elements and array buffer" {
	r := promise(
		() => {
			arr Array[BoomClone, 3] := [
				BoomClone(tag: "elem0-".repeat(8), boom: false),
				BoomClone(tag: "elem1-".repeat(8), boom: true),
				BoomClone(tag: "elem2-".repeat(8), boom: false)
			]
			_ := arr.clone()
			return ok(0)
		}
	).wait()
	_ := expect_error(r)?
}

enum Chain {
	Nil
	Cons(item BoomClone, next Chain)
}

enum OptChain {
	Node(item BoomClone, next OptChain?)
}

fn make_panicking_chain(boom Bool) Chain {
	if boom {
		panic("boom-make-chain")
	}
	return Chain.Cons(
		item: BoomClone(tag: "ok-".repeat(8), boom: false), next: Chain.Nil
	)
}

test "panicking chained recursive enum clone cleans up cloned prefix at k=0 and k>0" {
	// k == 0: head node panics
	r0 := promise(
		() => {
			c := Chain.Cons(
				item: BoomClone(tag: "head-".repeat(8), boom: true), next: Chain.Nil
			)
			_ := c.clone()
			return ok(0)
		}
	).wait()
	_ := expect_error(r0)?

	// k == 2: 3rd node panics after cloning 2 prefix nodes
	r2 := promise(
		() => {
			c := Chain.Cons(
				item: BoomClone(tag: "n0-".repeat(8), boom: false),
				next: Chain.Cons(
					item: BoomClone(
						tag: "n1-".repeat(8), boom: false
					),
					next: Chain.Cons(
						item: BoomClone(tag: "n2-".repeat(8), boom: true),
						next: Chain.Nil
					),
				),
			)
			_ := c.clone()
			return ok(0)
		}
	).wait()
	_ := expect_error(r2)?

	// Optional tail chain: 2nd node panics after cloning 1st node
	ro := promise(
		() => {
			c := OptChain.Node(
				item: BoomClone(tag: "o0-".repeat(8), boom: false),
				next: OptChain.Node(
					item: BoomClone(tag: "o1-".repeat(8), boom: true), next: null
				),
			)
			_ := c.clone()
			return ok(0)
		}
	).wait()
	_ := expect_error(ro)?

	// Optimizer last-use drop hoisting must not drop undef call/clone results on unwind
	// path
	rc1 := promise(
		() => {
			_ := make_panicking_chain(true)
			return ok(0)
		}
	).wait()
	_ := expect_error(rc1)?

	rc2 := promise(
		() => {
			c := make_panicking_chain(true)

			match c {
				Chain.Nil => { return ok(0) } Chain.Cons(item, _) => { return ok(
					item.tag.length().to_int() or 0
				) } } }
	).wait()
	_ := expect_error(rc2)?
}

test "panicking array fill, closure capture, load operand, and fn adapter clone do not leak" {
	// Array fill Array[BoomClone, 3](fill: b) panicking on clone
	rf := promise(
		() => {
			keep := "keep-fill-".repeat(8)
			b := BoomClone(tag: "fill-".repeat(8), boom: true)
			_ := Array[BoomClone, 3](fill: b)
			return ok(keep.length().to_int() or 0)
		}
	).wait()
	_ := expect_error(rf)?

	// Escaping closure capturing owned String before panicking BoomClone (both live
	// after closure creation)
	rc := promise(() => run_esc_closure_boom()).wait()
	_ := expect_error(rc)?

	// Borrowed copy (hl_load_operand) with another live String local
	rl := promise(
		() => {
			keep := "keep-load-".repeat(8)
			b := BoomClone(tag: "load-boom-".repeat(8), boom: true)
			b2 := b
			return ok(
				(keep.length().to_int() or 0) + (
					b.tag.length().to_int() or 0
				) + (b2.tag.length().to_int() or 0)
			)
		}
	).wait()
	_ := expect_error(rl)?

	// Adapted closure (String, &OptChain = def) -> fn(String, var &OptChain) unwinding
	// on arg 1 clone drops moved arg 0
	ra := promise(
		() => {
			base := fn(
				s String,
				c &OptChain = OptChain.Node(
					item: BoomClone(tag: "", boom: false), next: null
				),
			) Int => (
				(opt_chain_item_tag(c).length().to_int() or 0)
				+ (s.length().to_int() or 0)
			)
			return ok(call_var_opt(base))
		}
	).wait()
	_ := expect_error(ra)?
}

fn call_var_opt(f fn(String, var &OptChain) Int) Int {
	var node = OptChain.Node(
		item: BoomClone(tag: "adapt-boom-".repeat(8), boom: true), next: null
	)
	return f("moved-arg-".repeat(8), node)
}

fn opt_chain_item_tag(c &OptChain) String {
	match c {
		OptChain.Node(item, _) => { return item.tag.clone() }
	}
}

fn opt_chain_tag(node &OptChain?) String {
	match node {
		null => { return "" }
		c => { return opt_chain_item_tag(c) }
	}
}

test "Map holding nullable boxed recursive enum clones and drops without tag corruption" {
	var m Map[Int, OptChain?] = {}
	m[1] = OptChain.Node(item: BoomClone(tag: "m1-".repeat(8), boom: false), next: null)
	m[2] = null

	m2 := m.clone()
	expect_equal(m2.length(), 2)?

	node := m2[1]
	expect_equal(opt_chain_tag(node), "m1-".repeat(8))?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
