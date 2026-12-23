// conform: tags=ownership,alternatives,maps,control-flow,lowering,promises,tier-core
// conform: phase=test
// Regression tests for Round 7 compiler fixes:
// 1. opt_loop MOP_AltGet hoisting on boxed Optional[Node]
// 2. opt_loop multi-edge latch/preheader edge_target
// 3. hir_own seed_killed_from_succ with HP_INDEX and HRV_MAKE_CLOSURE
// 4. hir_query str_iter_chk_expr with projected var args & mutating iface ops
// 5. hir_lower_iter boxed Optional in HIT_MAP_SET
// 6. enum holding borrowed interface wrapper without cloning non-Clonable concrete types
// 7. hir_lower_iter projected HIR_MOVE unwind cleanup & const.view conditional arms
import (
	promise from "@std/concurrency/promise.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

type BoxNode {
	val Int
	xs List[Int]
	next BoxNode?
}

fn sum_opt(node BoxNode?, n Int) Int {
	var total = 0
	var i = 0

	while i < n {
		if node != null { total += node.xs[i] }
		i += 1
	}

	return total
}

test "opt_loop does not hoist payload AltGet out of conditional on boxed Optional" {
	expect_equal(sum_opt(null, 3), 0)?

	n := BoxNode(val: 1, xs: [10, 20, 30], next: null)
	expect_equal(sum_opt(n, 3), 60)?
}

fn multi_edge_sum(xs &List[Int], n Int, jump_neg Bool) Int {
	var i = 0
	var acc = 0

	while i < n {
		acc += xs[i]

		if jump_neg and i == 1 {
			i = -100
			continue
		}

		i += 1
	}

	return acc
}

test "opt_loop rejects multi-edge latches so bounds checks still fire" {
	xs := [10, 20, 30]
	expect_equal(multi_edge_sum(xs, 3, false), 60)?

	p := promise(() => ok(multi_edge_sum(xs.clone(), 3, true)))
	expect_equal(p.wait().is_ok(), false)?
}

fn read_str(s &String) UInt {
	return s.length()
}

test "hir_own kill seeding preserves HP_INDEX keys and closure captures across blocks" {
	var m = Map[String, UInt]()
	k_init := "key_long_".repeat(6)
	m.add(k_init.clone(), 42)

	var k = k_init
	var got UInt = 0
	if true { got = read_str(k) }
	got += m[k]
	k = "replacement_".repeat(6)
	expect_equal(got, 54 + 42)?
	expect_equal(k.length(), 72)?

	var s = "captured_long_".repeat(5)
	var n UInt = 0
	if true { n = read_str(s) }

	f := fn() UInt { return s.length() }
	n += f()
	s = "updated_long_".repeat(5)
	expect_equal(n, 140)?
	expect_equal(s.length(), 65)?
}

fn overwrite_str(var s &String) Void {
	s = "overwritten_value_".repeat(4)
}

interface MapMutator {
	var fn wipe() Void
}

type MapBox {
	data Map[String, String]
}

fn var MapBox.wipe() Void {
	self.data.clear()
}

fn make_mutator(data Map[String, String]) MapMutator {
	return MapBox(data: data)
}

test "streaming map entries falls back when mutated via var index arg" {
	var m = Map[String, String]()
	m.add("k1".repeat(16), "v1".repeat(24))
	m.add("k2".repeat(16), "v2".repeat(24))

	var lens UInt = 0

	for entry in m.entries() {
		overwrite_str(m["k1".repeat(16)])
		lens += entry.value.length()
	}

	expect_equal(lens, 96)?
	expect_equal(m["k1".repeat(16)].length(), 72)?

	var mb_data = Map[String, String]()
	mb_data.add("a".repeat(32), "b".repeat(32))

	var m2 Map[String, MapMutator] = {"k".repeat(32): make_mutator(mb_data)}
	var seen = 0

	for entry in m2.entries() {
		m2["k".repeat(32)].wipe()
		seen += 1
	}

	expect_equal(seen, 1)?
}

type RecEntry {
	id Int
	nested MapEntry[String, RecEntry]?
}

test "iterating map with boxed Optional MapEntry does not leak" {
	var m = Map[String, RecEntry]()
	m.add("first_key_".repeat(5), RecEntry(id: 1, nested: null))
	m.add("second_key".repeat(5), RecEntry(id: 2, nested: null))

	var sum = 0
	for entry in m.entries() { sum += entry.value.id }
	expect_equal(sum, 3)?
}

interface TextSource {
	fn text_len() UInt
}

type NonClonableHandle {
	label String
	closed Bool = false
}

fn var NonClonableHandle.close() Void! {
	self.closed = true
	return ok(void)
}

fn NonClonableHandle.text_len() UInt {
	return self.label.length()
}

type SourceRef {
	src &TextSource
}

enum SourceHolder {
	Empty
	Borrowed(ref SourceRef)
}

fn measure_holder(h SourceHolder) UInt {
	match h {
		SourceHolder.Empty => return 0
		SourceHolder.Borrowed(ref) => return ref.src.text_len()
	}
}

test "enum borrowed interface field does not clone non-Clonable concrete resource" {
	var h = NonClonableHandle(label: "resource_payload_".repeat(4))
	r1 := SourceRef(src: h)
	r2 := SourceRef(src: r1.src)
	expect_equal(r2.src.text_len(), 68)?

	holder := SourceHolder.Borrowed(ref: SourceRef(src: h))
	expect_equal(measure_holder(holder), 68)?
	h.close()?
	expect_true(h.closed)?
}

CONST_ALPHA String := "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
CONST_BETA String := "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"

fn pick_const(flag Bool) String {
	s := if flag { CONST_ALPHA } else { CONST_BETA }
	return s.slice(0, 4).clone()
}

test "conditional const.view arms do not leak" {
	expect_equal(pick_const(true), "ABCD")?
	expect_equal(pick_const(false), "ABCD")?
}
