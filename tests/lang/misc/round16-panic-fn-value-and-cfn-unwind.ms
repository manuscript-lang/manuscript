// conform: tags=testing,tier-core
// conform: phase=test
// Regression tests for taking `panic` as a function value and propagating panics
// out of indirect `CFn` calls without leaking live locals or storing undef.
import (
	c_fn from "@std/c.ms",
	panic from "@std/core.ms",
	expect_contains, expect_equal, expect_fault from "@std/test/test.ms",
)

fn call_with_panic(f fn(&String) Never) Void {
	f("fn-val-boom")
}

fn run_panic_fn_value() Void {
	p := panic
	call_with_panic(p)
}

fn c_cb_panic(x Int32) Int32 {
	if x < 0 {
		panic("cfn-cb-boom")
	}
	return x + 1
}

fn run_cfn_panic() Void {
	owned := "heap-string-".repeat(8)
	cb := c_fn(c_cb_panic)
	got := cb(-1)
	if got == 999 {
		print(owned)
	}
}

test "panic can be used as a function value" {
	msg := expect_fault(run_panic_fn_value)?
	expect_contains(msg, "fn-val-boom")?
}

test "indirect CFn call propagates callback panics and cleans up locals" {
	cb := c_fn(c_cb_panic)
	expect_equal(cb(41), 42)?

	msg := expect_fault(run_cfn_panic)?
	expect_contains(msg, "cfn-cb-boom")?
}
