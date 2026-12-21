// ms: allow_effect ffi

import (
	pointer_to from "@std/c.ms",

	ms_host_hrtime, ms_os_wall_clock,
	msrt_start_nanos from "@std/internal/abi/process.ms",
)

// Nanoseconds on the monotonic clock; only differences mean anything.
export fn monotonic_ns() UInt {
	return ms_host_hrtime()
}

// Whole seconds on the UTC wall clock.
export fn wall_clock_seconds() Int {
	var sec = 0
	var nsec = 0
	ms_os_wall_clock(pointer_to(sec), pointer_to(nsec))
	return sec
}

// Nanoseconds since the process started.
export fn process_nanos() UInt {
	origin := msrt_start_nanos().to_uint64() or 0
	now := ms_host_hrtime()
	return if origin == 0 or now <= origin { 0 } else { now - origin }
}

// Nanoseconds of `limit` still unspent `started` readings ago; 0 once it has passed.
export fn nanos_left(started, limit UInt) UInt {
	spent := monotonic_ns() - started
	return if spent >= limit { 0 } else { limit - spent }
}

// `nanos` as a signed count, saturating at the largest `Int`.
export fn clamp_int(nanos UInt) Int {
	return nanos.to_int() or 9223372036854775807
}

// Division rounded toward negative infinity, and its non-negative remainder for a
// positive divisor; calendar math needs both for times before 1970.
export fn floor_div(a, b Int) Int {
	q := a / b
	if a % b != 0 and (a < 0) != (b < 0) { return q - 1 }

	return q
}

export fn floor_mod(a, b Int) Int {
	return a - floor_div(a, b) * b
}
