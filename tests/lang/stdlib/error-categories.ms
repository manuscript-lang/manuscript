// conform: tags=testing,tier-io
// conform: phase=test
import (
	filled from "@std/collections/collections.ms",
	hex_decode from "@std/data/encoding.ms",
	canonicalize from "@std/os/fs.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

// Standard failures are Error values whose kind callers compare, whatever package
// raised them.

fn is_missing(cause Error) Bool {
	return cause.kind == "ENOENT"
}

test "failures of different packages share one kind vocabulary" {
	expect_true(is_missing(canonicalize("/no/such/path/for/manuscript").err()))?
	expect_equal(hex_decode(text: "zz", max_bytes: 10).err().kind, "EBADMSG")?
	expect_equal(hex_decode(text: "aa", max_bytes: -1).err().kind, "EINVAL")?
}

test "a limit failure keeps its kind through try" {
	allocation := filled(value: 1, count: 268435457)
	expect_equal(allocation.err().kind, "EOVERFLOW")?
}

test "an Error built by hand compares by message, kind and details" {
	left := Error("same", kind: "ETIMEDOUT", details: {"op": "read"})
	right := Error("same", kind: "ETIMEDOUT", details: {"op": "read"})
	expect_equal(left, right)?
	expect_equal(left == Error("same", kind: "ETIMEDOUT"), false)?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
