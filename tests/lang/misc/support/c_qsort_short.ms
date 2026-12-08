// ms: allow_effect ffi

// `qsort` declared a second time, over 16-bit elements. The test imports it under another
// name.
import CFn, CInt, CShort, CSize, ConstPtr, Ptr from "@std/c.ms"

export extern fn qsort(
	base Ptr[CShort],
	count,
	width CSize,
	compare CFn[fn(ConstPtr[CShort], ConstPtr[CShort]) CInt],
) Void
