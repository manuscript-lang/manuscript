// conform: tags=diagnostics
// conform: phase=check
import expect_equal from "@std/test/test.ms"

test "failed assertion" {
	expect_equal(2 + 3, expected: 6)?
}
// expect-exit: 0
