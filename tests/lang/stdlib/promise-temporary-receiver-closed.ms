// conform: tags=testing,tier-io
// conform: phase=test
import (
	memory_usage from "@std/os/system.ms",
	expect_ok from "@std/test/test.ms",
	sleep from "@std/time.ms",
)

// A promise made and waited on in one expression has no name, so the statement that
// ends it closes it; each unclosed promise kept its table row.
test "an unnamed promise waited on in place is closed" {
	for i in 0..100 {
		void sleep(1.milliseconds()).wait()
	}

	before := (expect_ok(memory_usage())?).heap_used
	for i in 0..3000 {
		void sleep(1.milliseconds()).wait()
	}

	now := (expect_ok(memory_usage())?).heap_used
	grown := if now > before { now - before } else { 0 }
	if grown > 2000000 {
		return error(Error(f"heap grew {grown} bytes over 3000 waits"))
	}
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
