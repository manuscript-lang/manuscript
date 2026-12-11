// ms: allow_effect ffi

// Every native of the time domain that Manuscript code calls: the one place these C
// functions are declared.

import CSize, ConstPtr from "@std/c.ms"

// The monotonic clock: the same source the scheduler uses for its deadlines. A reading
// is an unsigned count of nanoseconds from an arbitrary origin.
export extern fn ms_host_hrtime() UInt

// The nanosecond count of the process start, on the same clock; 0 before it is set.
export extern fn msrt_start_nanos() Int

export extern fn ms_tzdata_at(off CSize) ConstPtr[UInt8]

export extern fn ms_tzdata_len() CSize
