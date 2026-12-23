// conform: tags=lists,faults,numbers,stdlib-testing,testing,tier-core
// conform: phase=test
import (
	promise from "@std/concurrency/promise.ms",
	expect_equal from "@std/test/test.ms",
)

fn stencil_sum(n UInt) Int {
	a := (0..n * n).map(i => (i % 11).to_int() or 0)
	var b = (0..n * n).map(_i => 0)

	for y in 1..n - 1 {
		for x in 1..n - 1 {
			i := y * n + x
			b[i] = a[i] + a[i - 1] + a[i + 1] + a[i - n] + a[i + n]
		}
	}

	return b.sum()
}

fn oob_on_last_iter() Int! {
	a := [10, 20, 30, 40]
	var acc = 0
	for i in 0..5 {
		acc += a[i]
	}
	return ok(acc)
}

fn underflow_in_loop() Int! {
	a := [10, 20, 30, 40]
	var acc = 0
	for i in 0..4 {
		acc += a[i - 2]
	}
	return ok(acc)
}

test "versioned stencil loop computes exact result" {
	expect_equal(stencil_sum(8), 918)?
}

test "zero-trip loop with out-of-range body does not fault" {
	a := [1, 2, 3]
	var sum = 0
	for i in 5..5 {
		sum += a[i + 100] + a[i - 100]
	}
	for i in 10..2 {
		sum += a[i + 100]
	}
	expect_equal(sum, 0)?
}

test "out-of-bounds and underflow inside versioned loops still fault" {
	p1 := promise(() => oob_on_last_iter())
	p2 := promise(() => underflow_in_loop())
	expect_equal(p1.wait().is_ok(), false)?
	expect_equal(p2.wait().is_ok(), false)?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
