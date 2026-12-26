// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Promise, promise from "@std/concurrency/promise.ms",
	expect_equal from "@std/test/test.ms",
)

test "iterating a list of promises closes lifted optional locals without ABI mismatch" {
	var tasks = List[Promise[Int]]()

	for i in 1..4 {
		v := i
		tasks.append(promise(() => ok(v)))
	}

	var total = 0
	for task in tasks {
		total += task.wait().get_or(0)
	}
	expect_equal(total, 6)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
