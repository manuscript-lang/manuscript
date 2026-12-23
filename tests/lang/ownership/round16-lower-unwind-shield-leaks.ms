// conform: tags=ownership,tier-core
// conform: phase=run
// Regression tests for Batch 16B lowering, unwind, shield, and leak fixes:
// 1. Default-arg lowering reallocating hir->funcs while lowering caller/nested defaults.
// 2. ReadStream `for` loop unwrapping boxed Result on ok and cleaning up locals/resources on error.
// 3. Map/Set `from_entries` unwind dropping partially constructed container and cloned key.
// 4. Generic reassignment parking (`replaced_old`) dropping parked old value on unwind.
// 5. Resource boxed in a non-Closeable interface shielding its close() during unwind.
// 6. Panic inside shielded close() (both Void and Void!) unwinding cleanly without using undef,
//    while still running sibling resource closers.
import (
	map_from_entries from "@std/collections/collections.ms",
	panic from "@std/core.ms",
	expect_fault from "@std/test/test.ms",
)

fn def_leaf(a Int = 1 + 2, b String = "x".repeat(4)) String {
	return f"{a}:{b}"
}

fn def_mid(
	a String = def_leaf(), b String = def_leaf(a: 4), c String = def_leaf(b: "yy"),
	d String = def_leaf(a: 7, b: "zz")
) String {
	return f"{a}|{b}|{c}|{d}"
}

fn def_outer(
	x String = def_mid(), y String = def_mid(a: "A"), z String = def_mid(b: "B"),
	w String = def_mid(c: "C")
) String {
	return f"{x}/{y}/{z}/{w}"
}

type BigItem {
	a, b, c String
	d Int
}

type MarkerRes {
	name, payload String
}

fn move MarkerRes.close() Void! {
	print(f"close:{self.name}")
	return ok(void)
}

type FailingStream {
	step Int
	tag String
}

fn var FailingStream.next() BigItem?! {
	self.step += 1
	if self.step <= 3 {
		return ok(BigItem(
			a: "alpha-".repeat(8), b: "beta-".repeat(8), c: "gamma-".repeat(8),
			d: self.step
		))
	}

	return error(Error(kind: "EIO", message: "stream-fail"))
}

fn move FailingStream.close() Void! {
	print(f"close:{self.tag}")
	return ok(void)
}

fn walk_failing_stream() Int! {
	outer_str := "outer-heap-".repeat(8)
	res := MarkerRes(name: "outer-res", payload: "res-".repeat(6))
	var total = 0
	for item in FailingStream(step: 0, tag: "stream") {
		total += item.d + (item.a.length().to_int() or 0)
	}
	void outer_str
	void res
	return ok(total)
}

type FlakyKey {
	id Int
	tag String
}

fn FlakyKey.hash() Int {
	return self.id
}

fn FlakyKey.equals(other &FlakyKey) Bool {
	return self.id == other.id
}

fn FlakyKey.clone() FlakyKey {
	if self.id == 2 {
		panic("flaky-key-clone")
	}
	return FlakyKey(id: self.id, tag: self.tag.clone())
}

fn run_map_from_entries_unwind() Void {
	entries := [
		MapEntry(key: FlakyKey(id: 0, tag: "k0-".repeat(8)), value: "v0-".repeat(8)),
		MapEntry(key: FlakyKey(id: 1, tag: "k1-".repeat(8)), value: "v1-".repeat(8)),
		MapEntry(key: FlakyKey(id: 2, tag: "k2-".repeat(8)), value: "v2-".repeat(8))
	]
	m := map_from_entries(entries)
	print(m.length())
}

fn overwrite_from_list[T Clonable](initial T, xs &List[T], idx UInt) T {
	var cur = initial
	cur = xs[idx].clone()
	return cur
}

fn run_generic_parked_unwind() Void {
	xs := ["elem-".repeat(8)]
	got := overwrite_from_list("old-parked-".repeat(8), xs, 99)
	print(got)
}

interface Worker {
	fn work() Int
}

fn helper_step(tag &String) String {
	print(f"step:{tag}")
	return "step-".repeat(8)
}

type BoxedRes {
	name, payload String
}

fn BoxedRes.work() Int {
	return self.payload.length().to_int() or 0
}

fn move BoxedRes.close() Void! {
	s := helper_step(self.name)
	if s.length() > 0 {
		print(f"done:{self.name}")
	}
	return ok(void)
}

fn run_boxed_res_unwind() Void {
	w Worker := BoxedRes(name: "boxed", payload: "boxed-".repeat(8))
	if w.work() > 0 {
		panic("boxed-res-boom")
	}
}

fn panicking_helper() String {
	panic("close-helper-boom")
}

type BoomCloser {
	name, data String
}

fn move BoomCloser.close() Void! {
	print(f"enter:{self.name}")

	s := panicking_helper()
	if s.length() > 999 {
		return error(Error(kind: "EIO", message: s))
	}

	return ok(void)
}

fn run_in_shield_normal_close_panic() Void {
	sib := MarkerRes(name: "sib-normal", payload: "sib-".repeat(8))
	boom := BoomCloser(name: "boom-normal", data: "boom-".repeat(8))
	void sib
	void boom
}

fn run_in_shield_unwind_close_panic() Void {
	sib := MarkerRes(name: "sib-unwind", payload: "sib2-".repeat(8))
	boom := BoomCloser(name: "boom-unwind", data: "boom2-".repeat(8))
	void sib
	void boom
	panic("outer-boom")
}

fn main() Void {
	defaults := def_outer()
	print(
		f"defaults:{defaults.contains("3:xxxx|4:xxxx|3:yy|7:zz") and defaults.contains("/A|4:xxxx|3:yy|7:zz")}"
	)

	sr := walk_failing_stream()
	print(f"stream-err:{sr.is_error()}")

	m1 := expect_fault(run_map_from_entries_unwind).get_or("")
	print(f"map-fault:{m1.contains("flaky-key-clone")}")

	m2 := expect_fault(run_generic_parked_unwind).get_or("")
	print(f"generic-fault:{m2.contains("index")}")

	m3 := expect_fault(run_boxed_res_unwind).get_or("")
	print(f"boxed-fault:{m3.contains("boxed-res-boom")}")

	m4 := expect_fault(run_in_shield_normal_close_panic).get_or("")
	print(f"shield-normal-fault:{m4.contains("close-helper-boom")}")

	m5 := expect_fault(run_in_shield_unwind_close_panic).get_or("")
	print(f"shield-unwind-fault:{m5.contains("outer-boom")}")
}
