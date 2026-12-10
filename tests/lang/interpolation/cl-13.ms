// conform: tags=formatter,interpolation,modules,stdlib-testing,strings,testing,tier-core,try-result
// conform: phase=test,parse
// conform: origin=tests/e2e/testdata/accept/cl-13.ms
import expect_equal from "@std/test/test.ms"

fn echo(hold value &String) &String {
	return value
}

test "text source forms" {
	expect_equal(echo("{literal}"), "{literal}")?
	expect_equal("\u{1F600}", "😀")?
	expect_equal(f"value: {3}", "value: 3")?

	no_value Void := void
	void no_value
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
