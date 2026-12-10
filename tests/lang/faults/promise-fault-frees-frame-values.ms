// conform: tags=testing,tier-io
// conform: phase=test
import (
	promise from "@std/concurrency/promise.ms",
	memory_usage from "@std/os/system.ms",
	expect_ok, expect_true from "@std/test/test.ms",
)

fn faulting() UInt! {
	big := "x".repeat(1000000)
	xs List[UInt] := []
	n := xs[big.length()]
	return ok(big.length() + n)
}

test "a promise that faults releases the values its frames own" {
	before := (expect_ok(memory_usage())?).resident
	for i in 0..60 {
		void promise[UInt](() => faulting()).wait()
	}

	// Each leaked fault kept 1 MB, so 60 faults would grow the process by 60 MB.
	now := (expect_ok(memory_usage())?).resident
	grown := if now > before { now - before } else { 0 }
	expect_true(grown < 20000000)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
