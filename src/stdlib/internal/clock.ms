// ms: allow_effect ffi

// The monotonic clock, read from libuv directly: the same source the scheduler uses for
// its deadlines.
extern fn uv_hrtime() UInt64

// Nanoseconds on the monotonic clock; only differences mean anything.
export fn monotonic_ns() Int {
	return uv_hrtime().to_int() or 0
}
