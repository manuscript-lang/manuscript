// ms: allow_effect ffi

// Every native of the time domain that Manuscript code calls: the one place these C
// functions are declared.

import CLastError, CSize, ConstPtr, Ptr from "@std/c.ms"

// The monotonic clock: the same source the scheduler uses for its deadlines. A reading
// is an unsigned count of nanoseconds from an arbitrary origin.
export extern fn ms_host_hrtime() UInt

// The nanosecond count of the process start, on the same clock; 0 before it is set.
export extern fn msrt_start_nanos() Int

export extern fn ms_tzdata_at(off CSize) ConstPtr[UInt8]

export extern fn ms_tzdata_len() CSize

// Windows only: the time zone and environment.
export extern fn SetLastError(err_code UInt32) Void

export extern fn GetEnvironmentVariableW(
	name ConstPtr[UInt16], buf Ptr[UInt16], size UInt32
) CLastError[UInt32]

export extern fn GetDynamicTimeZoneInformation(out Ptr[UInt8]) UInt32
