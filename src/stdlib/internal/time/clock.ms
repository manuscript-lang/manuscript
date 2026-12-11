// ms: allow_effect ffi

// The monotonic clock, read from libuv directly: the same source the scheduler uses for
// its deadlines. A reading is an unsigned count of nanoseconds from an arbitrary
// origin.
extern fn uv_hrtime() UInt64

// The nanosecond count of the process start, on the same clock; 0 before it is set.
extern fn msrt_start_nanos() Int

// Nanoseconds on the monotonic clock; only differences mean anything.
export fn monotonic_ns() UInt {
	return uv_hrtime()
}

// Nanoseconds since the process started.
export fn process_nanos() UInt {
	origin := msrt_start_nanos().to_uint64() or 0
	now := uv_hrtime()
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
