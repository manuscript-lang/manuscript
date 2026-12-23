// conform: tags=ownership,tier-core
// conform: phase=test
// Regression tests for Round 9 compiler unwind, opt_loop, and packed alignment fixes:
// 1. Faulting statements (bounds check, interpolation to_string panic) drop live SSA locals
// 2. opt_loop does not hoist MOP_Call-escaped stack slots across memory-writing loops
// 3. extern packed structs support var-field mutation, boxed recursive optionals, and C-ptr transfer
// 4. Custom clone() panics, forwarding default-arg panics, and fallible default errors unwind cleanly
import (
	ConstPtr, Ptr, c_memory, const_pointer_to, pointer_to from "@std/c.ms",
	promise from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	expect_equal, expect_error, expect_true from "@std/test/test.ms",
)

extern fn memcpy(dst Ptr[UInt64], src ConstPtr[UInt64], n UInt) Ptr[UInt64]?

type GoodText {
	label String
}

fn GoodText.to_string() String {
	return self.label.repeat(32)
}

type BadText {
	n Int
}

fn BadText.to_string() String {
	panic(f"bad text {self.n}")
}

fn interp_fault() String! {
	g := GoodText(label: "ab")
	b := BadText(n: 7)
	return ok(f"{g}{b}")
}

fn escaped_slot_loop_oob() Int! {
	var n UInt64 = 0
	var zero UInt64 = 0
	p := memcpy(pointer_to(n), const_pointer_to(zero), 8)
	arr := [10, 20, 30, 40]
	var i UInt64 = 0
	var sum = 0

	while i < 4 {
		if p != null { p.write(1000) }
		sum += arr[i + n]
		i += 1
	}

	return ok(sum)
}

extern packed type PackedPair {
	tag UInt8
	val Int64
}

type PackedNode {
	pair PackedPair
	next PackedNode?
}

fn bump_i64(var x &Int64) Void {
	x += 100
}

type BoomClone {
	payload String
}

fn BoomClone.clone() BoomClone {
	panic(f"clone boom {self.payload.length()}")
}

fn run_boom_clone() Int! {
	x := BoomClone(payload: "z".repeat(48))
	_ := x.clone()
	return ok(123)
}

fn panic_default(n Int) String {
	panic(f"default boom {n}")
}

fn with_panicking_default(a String = "a".repeat(48), b String = panic_default(1)) Int {
	return (a.length().to_int() or 0) + (b.length().to_int() or 0)
}

fn fail_default() Int! {
	return error(Error("bad default", kind: "EINVAL"))
}

fn with_fallible_default(a String = "k".repeat(48), b Int = fail_default()?) Int! {
	return ok((a.length().to_int() or 0) + b)
}

test "interpolated to_string panic drops earlier converted parts without leaking" {
	err := expect_error(promise(() => interp_fault()).wait())?
	expect_equal(err.kind, "EIO")?
}

test "opt_loop does not hoist MOP_Call-escaped stack slots across loop writes" {
	err := expect_error(promise(() => escaped_slot_loop_oob()).wait())?
	expect_equal(err.kind, "EIO")?
}

test "extern packed struct supports var field mutation, boxed optionals, and Ptr copy" {
	var p = PackedPair(tag: 7, val: 42)
	bump_i64(p.val)
	expect_equal(p.tag, 7)?
	expect_equal(p.val, 142)?

	var mem = c_memory[PackedPair](1)?
	mem[0] = p

	dst := mem[0]
	expect_equal(dst.tag, 7)?
	expect_equal(dst.val, 142)?

	n := PackedNode(
		pair: p, next: PackedNode(pair: PackedPair(tag: 9, val: 999), next: null)
	)
	expect_equal(n.pair.val, 142)?
	expect_true(n.next != null)?

	child := n.next

	if child != null {
		expect_equal(child.pair.tag, 9)?
		expect_equal(child.pair.val, 999)?
	}
}

test "custom clone panic, forwarding default panic, and fallible default unwind cleanly" {
	err1 := expect_error(promise(() => run_boom_clone()).wait())?
	expect_equal(err1.kind, "EIO")?

	err2 := expect_error(
		promise(
			() => {
				f := with_panicking_default
				return ok(f())
			}
		).wait()
	)?
	expect_equal(err2.kind, "EIO")?

	err3 := expect_error(with_fallible_default())?
	expect_equal(err3.kind, "EINVAL")?
}
