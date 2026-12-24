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

// --- C1 positive: owned move generic T Clonable with escaping closure works cleanly ---
fn stash_owned[T Clonable](var out &List[T], x T) Void {
	out.append(x.clone())
	out.append(x)
}

test "C1 owned generic closure clone works without leaks" {
	var fs List[fn() UInt] = []
	base := "owned_closure_heap_payload_for_c1_positive_test".clone()
	f := () => base.length()
	stash_owned(fs, f)
	expect_equal(fs.length(), 2)?
	expect_equal(fs[0](), 47)?
	expect_equal(fs[1](), 47)?
}

// --- C2A: Fallible default returning Err drops & closes later unevaluated HIR_MOVE args ---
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

fn maybe_num(should_fail Bool) UInt! {
	if should_fail { return error(Error(message: "default failed")) }
	return ok(7)
}

fn take_with_fallible_default(
	fail_flag Bool, first String, n UInt = maybe_num(fail_flag)?,
	later_str String = "fallback", later_res TrackedRes? = null
) UInt! {
	res_len := match later_res {
		null => "".length()
		r => r.name.length()
	}

	return ok(n + first.length() + later_str.length() + res_len)
}

test "C2A fallible default Err drops later moved String and closes later moved resource once" {
	raw := calloc(1, 8)
	expect_true(raw != null)?
	if raw == null { return ok() }

	log := raw
	log.write(0)

	s1 := "first_moved_heap_string_payload_for_c2a_test".clone()
	s2 := "later_moved_heap_string_payload_for_c2a_test".clone()
	r := TrackedRes(
		id: 5, name: "tracked_res_heap_payload_for_c2a_test".clone(), log: log
	)
	got := take_with_fallible_default(true, s1, later_str: s2, later_res: r)
	expect_true(got.is_error())?
	expect_equal(log.read(), 5)?

	s3 := "ok_first_heap_string_payload_for_c2a_test".clone()
	s4 := "ok_later_heap_string_payload_for_c2a_test".clone()
	r2 := TrackedRes(
		id: 8, name: "tracked_res_ok_heap_payload_for_c2a_test".clone(), log: log
	)
	got_ok := take_with_fallible_default(false, s3, later_str: s4, later_res: r2)
	expect_true(got_ok.is_ok())?
	expect_equal(log.read(), 58)?
	free(raw)
}

// --- C2B: Panicking earlier operand drops later moved non-slotted SSA locals ---
type BoomClone {
	tag String
}

fn BoomClone.clone() BoomClone {
	panic("boom clone")
	return BoomClone(tag: "")
}

type BcPair {
	a BoomClone
	b String
}

fn consume_bc(a BoomClone, b String) UInt => a.tag.length() + b.length()

fn consume_borrow_move(a &String, b String) UInt => a.length() + b.length()

fn c2b_call() UInt {
	bcs := [BoomClone(tag: "boom_clone_heap_payload_for_c2b_test".clone())]
	s := "later_call_arg_heap_payload_for_c2b_test".clone()
	return consume_bc(bcs[0], s)
}

fn c2b_call_idx(xs &List[String]) UInt {
	s := "later_call_idx_heap_payload_for_c2b_test".clone()
	return consume_borrow_move(xs[9], s)
}

fn c2b_ctor() BcPair {
	bcs := [BoomClone(tag: "boom_clone_heap_payload_for_c2b_test".clone())]
	s := "later_ctor_arg_heap_payload_for_c2b_test".clone()
	return BcPair(a: bcs[0], b: s)
}

fn c2b_list() List[BoomClone] {
	bcs := [BoomClone(tag: "boom_clone_heap_payload_for_c2b_test".clone())]
	b2 := BoomClone(tag: "later_list_elem_heap_payload_for_c2b_test".clone())
	return [bcs[0], b2]
}

fn c2b_map() Map[String, String] {
	xs := ["alpha_heap_payload_string_for_c2b_test".clone()]
	s := "later_map_val_heap_payload_for_c2b_test".clone()
	return {xs[9]: s}
}

fn c2b_closure(bc &BoomClone) UInt {
	s := "later_closure_cap_heap_payload_for_c2b_test".clone()
	var out List[fn() UInt] = []
	f := () => bc.tag.length() + s.length()
	out.append(f)
	return out[0]()
}

test "C2B panicking earlier operand drops later moved SSA locals without leaks" {
	bc := BoomClone(tag: "boom_clone_heap_payload_for_c2b_test".clone())
	xs := ["alpha_heap_payload_string_for_c2b_test".clone()]
	void expect_fault(() => { void c2b_call() })?
	void expect_fault(() => { void c2b_call_idx(xs) })?
	void expect_fault(() => { void c2b_ctor() })?
	void expect_fault(() => { void c2b_list() })?
	void expect_fault(() => { void c2b_map() })?
	void expect_fault(() => { void c2b_closure(bc) })?
}

// --- C3: Interface method with fallible parameter default ---
fn fail_default() UInt! => error(Error(message: "iface default failed"))

fn ok_default() UInt! => ok(7)

interface Runner {
	fn run_fail(n UInt = fail_default()?, label String = "none") UInt!
	fn run_ok(n UInt = ok_default()?, label String = "none") UInt!
}

type ImplRunner {
	offset UInt
}

fn ImplRunner.run_fail(n UInt = fail_default()?, label String = "none") UInt! {
	return ok(self.offset + n + label.length())
}

fn ImplRunner.run_ok(n UInt = ok_default()?, label String = "none") UInt! {
	return ok(self.offset + n + label.length())
}

fn invoke_runner_fail(r &Runner, label String) UInt! {
	return r.run_fail(label: label)
}

fn invoke_runner_ok(r &Runner, label String) UInt! {
	return r.run_ok(label: label)
}

test "C3 interface method with fallible parameter default handles Ok and Err cleanly" {
	r := ImplRunner(offset: 100)
	s_err := "iface_fallible_default_err_heap_payload_test".clone()
	res_err := invoke_runner_fail(r, s_err)
	expect_true(res_err.is_error())?

	s_ok := "iface_fallible_default_ok_heap_payload_test".clone()
	res_ok := invoke_runner_ok(r, s_ok)
	expect_equal(res_ok?, 150)?
}
