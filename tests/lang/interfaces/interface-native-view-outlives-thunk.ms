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

// The same view through a type parameter bounded by the interface.
fn first_byte[T Writable](value &T) UInt {
	data := value.view_bytes()
	return data.length() * 1000 + data.get(0).to_uint64()
}

test "a native view through a bound type parameter borrows the caller's value" {
	expect_equal(first_byte("abc"), 3097)?

	long := "a text long enough to live on the heap, not inline"
	expect_equal(first_byte(long), 50097)?
	expect_equal(first_byte("abc".to_bytes()), 3097)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
