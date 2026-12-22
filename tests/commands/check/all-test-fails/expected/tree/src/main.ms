import expect_equal from "@std/test/test.ms"

fn main() Int {
	return 0
}

test "failing check test" {
	expect_equal(1, 2)?
}
