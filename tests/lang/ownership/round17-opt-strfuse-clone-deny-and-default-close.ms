// conform: tags=ownership,tier-core
// conform: phase=run
// Regression tests for Batch 17A:
// 1. opt_strfuse Pass 2 must not sink unstable string views past consuming leaf calls (UAF).
// 2. Cloning closures or bound methods capturing non-Clonable drop-only values faults cleanly
//    instead of bitwise-copying raw buffers (UAF / double-free).
// 3. Fallible default argument returning Err closes earlier moved resource arguments in LIFO order.
import (
	Ptr from "@std/c.ms",
	expect_fault from "@std/test/test.ms",
)

fn strfuse_view_trigger(x &String) String {
	s := x + "0123456789abcdef0123456789abcdef"
	a := x + "prefix_0123456789abcdef"
	v := s.view(0, 20)
	tmp := v + "_suffix"
	s2 := s + "_grow_0123456789abcdef0123456789abcdef0123456789abcdef"
	a2 := a + tmp
	return f"{a2}|{s2.length()}"
}

fn make_nonclonable_closure() fn() Int {
	xs List[Ptr[Int]?] := [null, null]
	return () => xs.length().to_int() or 0
}

fn make_nonclonable_bound() fn() UInt {
	xs List[Ptr[Int]?] := [null, null, null]
	return xs.length
}

fn run_clone_closure() Void {
	f := make_nonclonable_closure()
	g := f.clone()
	print(f() + g())
}

fn run_clone_bound() Void {
	f := make_nonclonable_bound()
	g := f.clone()
	print(f() + g())
}

type TrackRes {
	id Int
	label String
}

fn move TrackRes.close() Void! {
	print(f"close:{self.id}:{self.label}")
	return ok(void)
}

type ScalarRes {
	id Int
}

fn move ScalarRes.close() Void! {
	print(f"scalar-close:{self.id}")
	return ok(void)
}

fn fail_default() Int! {
	return error(Error(kind: "EIO", message: "default-boom"))
}

fn refused_two(a TrackRes, b ScalarRes, tail Int = fail_default()?) Int! {
	return ok(a.id + b.id + tail)
}

fn main() Void {
	print(f"strfuse:{strfuse_view_trigger("head_")}")

	m1 := expect_fault(run_clone_closure).get_or("")
	print(f"closure-deny:{m1.contains("one owner")}")

	m2 := expect_fault(run_clone_bound).get_or("")
	print(f"bound-deny:{m2.contains("one owner")}")

	res := refused_two(TrackRes(id: 1, label: "first-".repeat(4)), ScalarRes(id: 2))
	print(f"default-err:{res.is_error()}")
}
