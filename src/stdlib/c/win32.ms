// ms: allow_effect ffi

// Windows bindings: the system calls and layouts the standard library's OS wrappers
// use, declared once. Import it only from a file Windows selects (`name_windows.ms`).
// `tests/checks/c-layout` compares every layout with the C compiler's `sizeof`, `_Alignof`
// and `offsetof`.
import Ptr from "@std/c.ms"

// `FILETIME`: 100-nanosecond ticks since 1601-01-01 UTC, split in two halves.
export extern type FileTime {
	// The low 32 bits of the tick count.
	low UInt32
	// The high 32 bits of the tick count.
	high UInt32
}

// Writes the current UTC time, to the best resolution the system has, into `out`.
export extern fn GetSystemTimePreciseAsFileTime(
	out Ptr[FileTime]
) Void from "GetSystemTimePreciseAsFileTime"

// The calling process's id.
export extern fn GetCurrentProcessId() UInt32 from "GetCurrentProcessId"
