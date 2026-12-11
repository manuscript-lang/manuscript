// conform: tags=interfaces,testing,tier-core
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	Writable from "@std/core.ms",
	expect_equal from "@std/test/test.ms",
)

// A view through an interface borrows the caller's value, not a copy in the table's
// thunk, so it stays valid after the dispatched call returns.
fn kept(w &Writable) Bytes {
	return w.view_bytes().clone()
}

test "a native view through an interface borrows the caller's value" {
	short := "hi there"
	expect_equal(kept(short).decode_utf8(), "hi there")?

	long := "a text long enough to live on the heap, not inline"
	expect_equal(kept(long).decode_utf8(), long)?
	expect_equal(kept(short.to_bytes()).decode_utf8(), "hi there")?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
