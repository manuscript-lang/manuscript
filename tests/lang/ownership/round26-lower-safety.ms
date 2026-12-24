// conform: tags=ownership,tier-core
// conform: phase=test
// ms: allow_effect ffi
import (
	CSize, Ptr from "@std/c.ms",
	panic from "@std/core.ms",
	expect_equal, expect_fault, expect_true from "@std/test/test.ms",
)

extern fn calloc(count, size CSize) Ptr[Int]?

extern fn free(ptr Ptr[Int]?) Void

// --- C0: Borrowed &Interface fields in structs/enums drop cleanly without leaks ---
interface Labelled {
	fn label() String
}

type Tag {
	text String
}

fn Tag.label() String => self.text.clone()

type TagView {
	inner &Labelled
}

enum TagChoice {
	None
	Some(view TagView)
}

test "C0 borrowed interface fields in structs and enums drop without leaks" {
	var t1 = Tag(text: "heap_payload_for_c0_interface_view_drop_check")
	var t2 = Tag(text: "second_payload_for_c0_interface_view_drop_check")
	var v = TagView(inner: t1)
	expect_equal(v.inner.label(), "heap_payload_for_c0_interface_view_drop_check")?
	v.inner = t2
	expect_equal(v.inner.label(), "second_payload_for_c0_interface_view_drop_check")?
	c := TagChoice.Some(view: TagView(inner: t1))
	got := match c {
		TagChoice.None => ""
		TagChoice.Some(view) => view.inner.label()
	}
	expect_equal(got, "heap_payload_for_c0_interface_view_drop_check")?
}

// --- C2: Non-null optional constant returned from &List[Int]? is not misclassified as null ---
CONST_LIST_OPT List[Int]? := [99, 100]

fn pick_const_opt(hold xs &List[Int], use_const Bool) &List[Int]? {
	if use_const { return CONST_LIST_OPT }
	return xs
}

test "C2 returning non-null optional constant from &T? preserves value" {
	xs := [7, 8]
	p := pick_const_opt(xs, true)
	expect_true(p != null)?
	if p != null { expect_equal(p[0], 99)? }
	q := pick_const_opt(xs, false)
	expect_true(q != null)?
	if q != null { expect_equal(q[0], 7)? }
}

// --- C3: Type-set field overwrite moves out old resource/String without leaking or double-closing ---
type TrackedRes {
	id Int
	name String
	log Ptr[Int]?
}

fn move TrackedRes.close() Void! {
	lg := self.log
	if lg != null {
		lg.write(lg.read() * 10 + self.id)
	}
	return ok()
}

type ResBox {
	res TrackedRes
	label String
}

type HolderA {
	box ResBox
}

type HolderB {
	box ResBox
}

type AnyHolder = HolderA | HolderB

fn replace_holder[T AnyHolder](var h &T, next TrackedRes, next_label String) Void {
	h.box.res = next
	h.box.label = next_label
}

fn boom_res(log Ptr[Int]?) TrackedRes {
	_ := log
	panic("replace boom")
	return TrackedRes(id: 9, name: "never", log: null)
}

fn replace_holder_panic[T AnyHolder](var h &T, log Ptr[Int]?) Void {
	h.box.res = boom_res(log)
}

test "C3 type-set field overwrite closes old resource once with zero leaks" {
	raw := calloc(1, 8)
	expect_true(raw != null)?
	if raw == null { return ok() }
	log := raw
	log.write(0)
	if true {
		var ha = HolderA(
			box: ResBox(
				res: TrackedRes(id: 1, name: "old_res_payload_longer_than_inline_cap", log: log),
				label: "old_label_payload_longer_than_inline_cap",
			),
		)
		replace_holder(
			ha,
			TrackedRes(id: 2, name: "new_res_payload_longer_than_inline_cap", log: log),
			"new_label_payload_longer_than_inline_cap",
		)
		expect_equal(ha.box.res.id, 2)?
		expect_equal(ha.box.label, "new_label_payload_longer_than_inline_cap")?
	}
	expect_equal(log.read(), 12)?

	// Unwind during RHS of type-set field overwrite must close old resource once, not twice.
	log.write(0)
	void expect_fault(() => {
		var hb = HolderB(
			box: ResBox(
				res: TrackedRes(id: 3, name: "unwind_res_payload_longer_than_inline_cap", log: log),
				label: "unwind_label_payload_longer_than_inline_cap",
			),
		)
		replace_holder_panic(hb, log)
	}, "replace boom")?
	expect_equal(log.read(), 3)?
	free(log)
}

// --- C4: Map literal insert unwind drops already-evaluated owned key ---
type BoomClone {
	tag String
}

fn BoomClone.clone() BoomClone {
	panic("map val clone boom")
	return BoomClone(tag: self.tag.clone())
}

test "C4 map literal drops evaluated key when value clone unwinds" {
	void expect_fault(() => {
		xs := [BoomClone(tag: "boom_val_longer_than_inline_cap_123456")]
		k1 := "owned_map_key_one_longer_than_inline_cap_123456"
		m Map[String, BoomClone] := {k1: xs[0]}
		_ := m.length()
	}, "map val clone boom")?
}

// --- C5A: Fallible default unwind with panicking close() does not double-close or double-free ---
type BoomCloseRes {
	name String
	log Ptr[Int]?
}

fn move BoomCloseRes.close() Void! {
	lg := self.log
	if lg != null {
		lg.write(lg.read() + 1)
	}
	panic("close boom")
	return ok()
}

fn fail_default() Int! => error(Error("default failed"))

fn take_fallible(s String, r BoomCloseRes, x Int = fail_default()?) Int! {
	_ := s
	_ := r
	return ok(x)
}

test "C5A fallible default unwind with panicking closer closes once with zero leaks" {
	raw := calloc(1, 8)
	expect_true(raw != null)?
	if raw == null { return ok() }
	log := raw
	log.write(0)
	void expect_fault(() => {
		s := "moved_string_before_fallible_default_longer_than_inline"
		r := BoomCloseRes(name: "boom_close_payload_longer_than_inline", log: log)
		void take_fallible(s, r)
	}, "close boom")?
	expect_equal(log.read(), 1)?
	free(log)
}

// --- C5B: var interface box unwind + panicking clone array fill & closure capture unwind ---
interface Counter {
	var fn bump() Void
}

type BoxCounter {
	n Int
	label String
}

fn var BoxCounter.bump() Void {
	self.n += 1
}

fn panic_arg() Int {
	panic("later arg boom")
	return 0
}

fn take_var_iface_and_boom(var c &Counter, x Int = panic_arg()) Int {
	c.bump()
	return x
}

type CountingClone {
	id Int
	name String
	fail_at Int
	log Ptr[Int]?
}

fn CountingClone.clone() CountingClone {
	lg := self.log
	if lg != null {
		n := lg.read() + 1
		lg.write(n)
		if n >= self.fail_at {
			panic("clone boom")
		}
	}
	return CountingClone(id: self.id, name: self.name.clone(), fail_at: self.fail_at, log: self.log)
}

fn make_cl(var r1 &CountingClone, var r2 &CountingClone) fn() Int => fn() Int => r1.id + r2.id

test "C5B var interface arg box and panicking array fill and closure capture unwind cleanly" {
	// 1. var interface box slot cleaned up when a later default arg unwinds.
	void expect_fault(() => {
		void take_var_iface_and_boom(BoxCounter(n: 0, label: "var_iface_box_payload_longer_than_inline"))
	}, "later arg boom")?

	raw := calloc(1, 8)
	expect_true(raw != null)?
	if raw == null { return ok() }
	log := raw

	// 2. Array fill Array[CountingClone, 3](fill: r) frees orig and prior clones when 2nd clone panics.
	log.write(0)
	void expect_fault(() => {
		r := CountingClone(id: 1, name: "array_fill_payload_longer_than_inline_cap", fail_at: 2, log: log)
		arr := Array[CountingClone, 3](fill: r)
		_ := arr.length()
	}, "clone boom")?
	expect_equal(log.read(), 2)?

	// 3. Escaping closure capturing two var &CountingClones frees first clone when second panics.
	log.write(0)
	void expect_fault(() => {
		var r1 = CountingClone(id: 1, name: "cap_one_payload_longer_than_inline_cap", fail_at: 2, log: log)
		var r2 = CountingClone(id: 2, name: "cap_two_payload_longer_than_inline_cap", fail_at: 2, log: log)
		f := make_cl(r1, r2)
		_ := f()
	}, "clone boom")?
	expect_equal(log.read(), 2)?
	free(log)
}
