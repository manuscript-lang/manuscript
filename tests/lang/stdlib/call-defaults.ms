// conform: tags=testing,tier-io
// conform: phase=test
import (
	parse_int from "@std/math/math.ms",
	http_client, resolve_dns from "@std/net/net.ms",
	run from "@std/os/process.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

test "http_client, resolve_dns, parse_int and run take their defaults" {
	client := http_client()?
	client.close()?
	expect_equal(parse_int("42")?, 42)?

	records := resolve_dns("127.0.0.1")?
	expect_equal(records[0].value, "127.0.0.1")?

	output := run("true").wait()?
	expect_true(output.exit_code == 0)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
