// ms: allow_effect std.env.read
import (
	env from "@std/os/env.ms",
	expect_equal from "@std/test/test.ms",
)

test "receives signed INT64_MIN seed" {
	expect_equal(env("MS_TEST_SEED"), "-9223372036854775808")?
}
