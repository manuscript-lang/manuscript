// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal, expect_value from "@std/test/test.ms"

test "String affix methods work without importing their source module" {
	suffix := expect_value("prefix".cut_prefix("pre").clone())?
	expect_equal(suffix, "fix")?

	prefix := expect_value("prefix".cut_suffix("fix").clone())?
	expect_equal(prefix, "pre")?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
