// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	CSize, Ptr from "@std/c.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

extern fn malloc(size CSize) Ptr[UInt8]?

extern fn realloc(block Ptr[UInt8]?, size CSize) Ptr[UInt8]?

extern fn free(block Ptr[UInt8]?) Void

extern fn ms_alloc(size CSize) Ptr[UInt8]?

extern fn ms_free(block Ptr[UInt8]?) Void

// A program has one allocator: a block is freed or resized by either name and the heap
// stays whole.
test "libc and runtime allocation names share one heap" {
	for round in 0..2000 {
		a := malloc(48)
		expect_true(a != null)?
		ms_free(a)

		b := ms_alloc(200)
		free(b)

		grown := realloc(ms_alloc(32), 70000)
		expect_true(grown != null)?
		ms_free(grown)
	}

	expect_equal(1, 1)?
}
