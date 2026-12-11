// ms: allow_effect ffi

// The memory the standard library owns: blocks come from the runtime heap (`ms_alloc`),
// so the leak counters see them and a block is freed by the allocator that made it.
// Libc `malloc` and
// `free` are for memory a C library hands over or takes back.

import CInt, CSize, ConstPtr, Ptr from "@std/c.ms"

// ms: allow MSL143 a fresh block has no C type until the caller names one
export extern fn ms_alloc(size CSize) Ptr[Void]

// ms: allow MSL143 a fresh block has no C type until the caller names one
export extern fn ms_alloc_zeroed(size CSize) Ptr[Void]

// Frees a block from `ms_alloc` or `ms_alloc_zeroed`; null is allowed.
// ms: allow MSL143 a block of any C type is freed the same way
export extern fn ms_free(ptr Ptr[Void]?) Void

// ms: allow MSL143 memcpy copies memory of any C type
export extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

// ms: allow MSL143 memset fills memory of any C type
export extern fn memset(dst Ptr[Void], c CInt, n CSize) Ptr[Void]?

// ms: allow MSL143 memcmp compares memory of any C type
export extern fn memcmp(a, b ConstPtr[Void], n CSize) CInt
