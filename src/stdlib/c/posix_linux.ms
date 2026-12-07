// ms: allow_effect ffi

// Linux bindings: the C library calls and layouts the standard library's OS wrappers
// use, declared once. `import ... from "@std/c/posix.ms"` loads this file on Linux and
// `posix_macos.ms` on macOS. `tests/checks/c-layout` compares every layout with the C
// compiler's `sizeof`, `_Alignof` and `offsetof`.
import Ptr from "@std/c.ms"

// `struct timespec`: whole seconds and nanoseconds.
export extern type Timespec {
	// Whole seconds since the clock's origin; the origin depends on the clock.
	sec Int64
	// Nanoseconds after `sec`, 0 to 999999999.
	nsec Int64
}

// `clockid_t` values `clock_gettime` takes.
export CLOCK_REALTIME Int32 := 0
// The clock that never steps backwards and ignores wall-clock changes.
export CLOCK_MONOTONIC Int32 := 1

// Reads clock `clock` into `out`. Returns 0 on success, -1 on failure.
export extern fn clock_gettime(
	clock Int32,
	out Ptr[Timespec],
) Int32 from "clock_gettime"

// The calling process's id.
export extern fn getpid() Int32 from "getpid"
