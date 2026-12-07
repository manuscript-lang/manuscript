// conform: tags=formatter,modules,stdlib-testing,testing,tier-core,try-result
// conform: phase=test,parse
// conform: origin=tests/e2e/e2e_test.go:68 TestRuntimeFaults
import expect_equal from "@std/test/test.ms"

test "failed assertion" {
	expect_equal(2 + 3, expected: 6)?
}
// expect-exit: 1
// expect-tests: passed=0 failed=1
